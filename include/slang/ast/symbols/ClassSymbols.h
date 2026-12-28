//------------------------------------------------------------------------------
//! @file ClassSymbols.h
//! @brief Class-related symbol definitions
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include "slang/ast/Constraints.h"
#include "slang/ast/Scope.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/syntax/SyntaxFwd.h"
#include "slang/util/FlatMap.h"
#include "slang/util/Function.h"

namespace slang::ast {

class ASTContext;
class Constraint;
class Expression;
class ForwardingTypedefSymbol;
class GenericClassDefSymbol;

/// Represents a class property declaration (i.e. a member variable).
class SLANG_EXPORT ClassPropertySymbol final : public VariableSymbol {
public:
    Visibility visibility;
    RandMode randMode = RandMode::None;

    ClassPropertySymbol(std::string_view name, SourceLocation loc, VariableLifetime lifetime,
                        Visibility visibility);

    void serializeTo(ASTSerializer& serializer) const;

    static void fromSyntax(const Scope& scope, const syntax::ClassPropertyDeclarationSyntax& syntax,
                           SmallVectorBase<const ClassPropertySymbol*>& results);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::ClassProperty; }
};

/// Represents a class definition type.
class SLANG_EXPORT ClassType final : public Type, public Scope {
public:
    /// If the class type was specialized from a generic class, this is
    /// a pointer to that generic class definition.
    const GenericClassDefSymbol* genericClass = nullptr;

    /// The list of generic parameters for this class specialization, if any.
    std::span<const Symbol* const> genericParameters;

    /// A variable that points to the instance of this class itself, which is
    /// used by non-static class property initializers that refers to the
    /// special "this" handle. Subroutines and constraint blocks have their
    /// own "thisVar" members.
    const VariableSymbol* thisVar = nullptr;

    /// Set to true if the class is an abstract class (declared with the
    /// "virtual" keyword).
    bool isAbstract = false;

    /// Set to true if the class is an interface class.
    bool isInterface = false;

    /// Set to true if this class is marked final (i.e. it cannot be extended).
    bool isFinal = false;

    /// Set to true if this class type was created from an uninstantiated
    /// specialization of a generic class.
    bool isUninstantiated = false;

    ClassType(Compilation& compilation, std::string_view name, SourceLocation loc);

    /// If this class derives from a base class, returns that type. Otherwise returns null.
    const Type* getBaseClass() const {
        ensureElaborated();
        return baseClass;
    }

    /// Returns true if this class or any of its ancestors declares a base class that
    /// failed to resolve, which means that it may be missing members that it was
    /// supposed to inherit.
    bool hasInvalidBaseClass() const;

    /// Gets the list of interface classes that this class implements.
    /// If this class is itself an interface class, this is instead the list of
    /// interface classes that it extends from, if any.
    ///
    /// Note that this list is flattened from the full set of all interfaces implemented
    /// by any base classes or interface class parents, up the inheritance hierarchy.
    std::span<const Type* const> getImplementedInterfaces() const {
        ensureElaborated();
        return implementsIfaces;
    }

    /// Gets the list of interface classes that this class implements, as declared
    /// in the class type declaration (i.e. it does not include any parent interfaces
    /// inherited from the ones in the declaration).
    /// If this class is itself an interface class, this is instead the list of
    /// interface classes that it extends from, if any.
    std::span<const Type* const> getDeclaredInterfaces() const {
        ensureElaborated();
        return declaredIfaces;
    }

    /// If this class has a base class with a constructor, gets the expression used to
    /// invoke that method. Otherwise returns nullptr.
    const Expression* getBaseConstructorCall() const;

    /// Gets the class constructor function, if it has an explicit constructor.
    /// Otherwise returns nullptr.
    const SubroutineSymbol* getConstructor() const;

    /// Gets $bits of the type. Returns zero if the type does not have a statically known size.
    uint64_t getBitstreamWidth() const {
        if (!cachedBitstreamWidth)
            computeSize();
        return *cachedBitstreamWidth;
    }

    /// Returns true if this class type has recursive cycles in its
    /// properties (i.e. properties with the same type as this class,
    /// directly or indirectly).
    bool hasCycles() const {
        if (!cachedHasCycles)
            computeCycles();
        return *cachedHasCycles;
    }

    /// An iterator for properties of a class type.
    class property_iterator : public iterator_facade<property_iterator> {
    public:
        /// Constructs a default iterator that points nowhere.
        property_iterator() : current(nullptr) {}

        /// Constructs an iterator pointing at the given child symbol in the scope.
        ///
        /// @note If the given symbol is not of the desired type the iterator
        /// will be advanced until one is found or the end of the scope is reached.
        property_iterator(const Symbol* firstSymbol) : current(firstSymbol) { skipToNext(); }

        /// Dereferences the iterator, resolving it to a symbol.
        const ClassPropertySymbol& dereference() const;

        /// Advances the iterator to the next symbol in the scope
        /// that is of the desired type.
        void increment() {
            current = current->getNextSibling();
            skipToNext();
        }

        /// @returns true if the given iterator is equal to this one.
        bool equals(const property_iterator& other) const { return current == other.current; }

    private:
        void skipToNext();

        const Symbol* current;
    };

    /// Gets an iterator range for all properties of the class, including those
    /// inherited from parent classes.
    std::ranges::subrange<property_iterator> properties() const {
        ensureElaborated();
        return {getFirstMember(), nullptr};
    }

    static const Symbol& fromSyntax(const Scope& scope,
                                    const syntax::ClassDeclarationSyntax& syntax);

    void addForwardDecl(const ForwardingTypedefSymbol& decl) const;
    const ForwardingTypedefSymbol* getFirstForwardDecl() const { return firstForward; }

    /// Checks all forward declarations for validity when considering the target type
    /// of this alias. Any inconsistencies will issue diagnostics.
    void checkForwardDecls() const;

    /// SVMake K-1635: true if something that is part of the design asked for this specialization of
    /// a generic class. All specializations are members of the generic class whoever asked for
    /// them, so a design element that is excluded from the design (see
    /// PackageSymbol::isExcludedFromDesign) leaves its specializations behind; this tells them apart.
    ///
    /// Every asker is remembered, not just the first one: the innermost enclosing specialization
    /// (a ClassType), else the enclosing package (a PackageSymbol), else the design itself, which
    /// is always live. @a isLive is called for each asking specialization and package until it
    /// returns true. Requests from uninstantiated scopes are not remembered, apart from the fact
    /// that there was one from a class in such a scope (see isRequestedOutside).
    ///
    /// The body that a virtual interface type makes is no instance, so it asks for nothing either
    /// (SVMake K-4835): what it names is asked for by whoever gets hold of one of its classes
    /// through the virtual interface (see noteAccess).
    ///
    /// A specialization with no known asker counts as requested; one that only classes in
    /// uninstantiated scopes asked for does not.
    bool isRequestedBy(function_ref<bool(const Symbol& asker)> isLive) const;

    /// SVMake K-4812: true if a class in an uninstantiated scope (the body of a definition that
    /// nothing instantiates, or a generate block that is not selected) asked for this
    /// specialization, or the body of a virtual interface type did. Others may have asked for it too.
    bool isRequestedOutside() const { return requestedOutside; }

    /// SVMake K-1635, K-4812: excludes this specialization from the elaborated design. No visitor
    /// reaches it any more (see Symbol::visit), and so the AnalysisManager doesn't either; names
    /// still find it, and its generic class still lists it.
    ///
    /// Call this once all requests are known. A later request from a part of the design that isn't
    /// excluded takes the specialization back in; isRequestedLate is true then.
    /// Limit: only the specialization itself comes back, not the ones that its body or its
    /// arguments asked for before; a caller that sees isRequestedLate has to look at those itself.
    void excludeFromDesign() const { excludedFromDesign = true; }
    bool isExcludedFromDesign() const { return excludedFromDesign; }
    bool isRequestedLate() const { return requestedLate; }

    /// SVMake K-4835: notes that an expression in @a scope selected something of the given type
    /// from a virtual interface. That names every class in the type, as if the class were written
    /// there, and, for a class declared in the interface, whatever the interface's body names.
    static void noteAccess(const Type& type, const Scope& scope);

    /// SVMake K-5203: how deep a virtual interface type named in the given scope is, in terms of
    /// the max instance depth. A specialization is as deep as the scope that made it, so that a
    /// recursion of specializations through virtual interfaces comes to an end.
    static uint32_t getVirtualIfaceDepth(const Scope& scope);

    ConstantValue getDefaultValueImpl() const;

    void serializeTo(ASTSerializer& serializer) const;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::ClassType; }

private:
    friend class Scope;
    friend class GenericClassDefSymbol;
    friend class Compilation;
    friend class ClassBuilder;

    void populate(const Scope& scope, const syntax::ClassDeclarationSyntax& syntax);
    void addBuiltInMethods(const Scope& scope);
    void inheritMembers(function_ref<void(const Symbol&)> insertCB) const;
    void handleExtends(const syntax::ExtendsClauseSyntax& extendsClause, const ASTContext& context,
                       function_ref<void(const Symbol&)> insertCB) const;
    void handleImplements(const syntax::ImplementsClauseSyntax& implementsClause,
                          const ASTContext& context,
                          function_ref<void(const Symbol&)> insertCB) const;
    void computeSize() const;
    void computeCycles() const;

    mutable const Type* baseClass = nullptr;
    mutable const Symbol* baseConstructor = nullptr;
    mutable const ForwardingTypedefSymbol* firstForward = nullptr;
    mutable std::span<const Type* const> implementsIfaces;
    mutable std::span<const Type* const> declaredIfaces;
    mutable std::optional<const Expression*> baseConstructorCall;
    mutable std::optional<uint64_t> cachedBitstreamWidth;
    mutable std::optional<bool> cachedHasCycles;
    mutable uint32_t specializationDepth = 0;
    mutable bool resolvingBaseClass = false;


    // The specialization of a class in whose scope this specialization was requested, if any.
    // Chains of these detect specializations of mutually recursive generic classes that never
    // reach a fixed point (SVMake FRONT, D-063).
    mutable const ClassType* specializationRequester = nullptr;

    // See getVirtualIfaceDepth.
    uint32_t virtualIfaceDepth = 0;

    // One scope that asked for this specialization (SVMake K-1635). Allocated in the compilation.
    struct Request {
        const Symbol* asker;
        const Request* next;
    };
    void noteRequest(const Scope& scope) const;

    mutable const Request* requests = nullptr;
    mutable bool requestedByDesign = false;
    mutable bool requestedOutside = false;
    mutable bool requestedLate = false;
    mutable bool excludedFromDesign = false;

    // The specialization that is listed for this one's parameters: this one, or the one that was
    // already there when this one was made only to find that out. Null if it was given up.
    const ClassType* listedAs = nullptr;
    SymbolIndex headerIndex;
};

namespace detail {

// This would ideally be a private member of GenericClassDefSymbol but
// MSVC has a bug using the Hasher object in boost::unordered_flat_map
// when that's the case so it's separated here for now.
class ClassSpecializationKey {
public:
    /// The resolved value of a type parameter in a specialization.
    struct TypeParam {
        /// The canonical type of the parameter.
        const Type* type;

        /// True if the parameter took its default value instead of
        /// being given one in the specialization.
        bool isDefault;
    };

    /// @a paramTypes holds the type of each value parameter. Its isDefault flag is true unless
    /// the type was inferred from a value given in the specialization: a declared type depends
    /// only on earlier parameters, which are compared too.
    ClassSpecializationKey(std::span<const ConstantValue* const> paramValues,
                           std::span<const TypeParam> paramTypes,
                           std::span<const TypeParam> typeParams);

    size_t hash() const { return savedHash; }

    bool operator==(const ClassSpecializationKey& other) const;

private:
    std::span<const ConstantValue* const> paramValues;
    std::span<const TypeParam> paramTypes;
    std::span<const TypeParam> typeParams;
    size_t savedHash;
};

struct ClassSpecializationHasher {
    size_t operator()(const ClassSpecializationKey& key) const { return key.hash(); }
};

} // namespace detail

/// Represents a generic class definition, which is a parameterized class that has not
/// yet had its parameter values specified. This is a not a type -- the generic class
/// must first be specialized in order to be a type usable in expressions and declarations.
class SLANG_EXPORT GenericClassDefSymbol final : public Symbol {
public:
    using SpecializeFunc = function_ref<void(Compilation&, ClassType&, SourceLocation)>;

    /// Set to true if the generic class is an interface class.
    bool isInterface = false;

    GenericClassDefSymbol(std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::GenericClassDef, name, loc) {}
    GenericClassDefSymbol(std::string_view name, SourceLocation loc,
                          SpecializeFunc specializeFunc) :
        Symbol(SymbolKind::GenericClassDef, name, loc), specializeFunc{specializeFunc} {}

    /// Gets the default specialization for the class, or nullptr if the generic
    /// class has no default specialization (because some parameters are not defaulted).
    const Type* getDefaultSpecialization(const Scope& scope) const;

    /// Gets the specialization for the class given the specified parameter value
    /// assignments. The result is cached and reused if requested more than once.
    const Type& getSpecialization(const ASTContext& context,
                                  const syntax::ParameterValueAssignmentSyntax& syntax) const;

    /// Forces a specialization with all parameters set to invalid values. This allows
    /// determining members that aren't dependent on parameters.
    const Type& getInvalidSpecialization() const;

    /// Gets the number of specializations that have been made for this generic class.
    size_t numSpecializations() const { return specMap.size(); }

    /// Gets a snapshot of the specializations created so far for the generic class, in the
    /// order they were created -- deterministic, unlike the hash map's own order, which follows
    /// pointer values and so changes from run to run. A copy is returned because visiting or
    /// otherwise elaborating a specialization can create new specializations, which would
    /// invalidate a live iterator.
    SmallVector<const Type*> specializations() const;

    /// Gets one of the first @a numSpecializations specializations, in the order in which they were
    /// made (SVMake K-5203).
    const Type& getSpecialization(size_t index) const { return *specOrder[index]; }

    void addForwardDecl(const ForwardingTypedefSymbol& decl) const;
    const ForwardingTypedefSymbol* getFirstForwardDecl() const { return firstForward; }

    /// Checks all forward declarations for validity when considering the target type
    /// of this alias. Any inconsistencies will issue diagnostics.
    void checkForwardDecls() const;

    /// Adds a new parameter declaration to the generic class. This is only used for
    /// programmatically constructed generic classes (not sourced from syntax).
    /// Behavior is undefined if this generic class has already been instantiated and used.
    void addParameterDecl(const DefinitionSymbol::ParameterDecl& decl);

    /// Gets the list of parameter declarations for this class.
    std::span<const DefinitionSymbol::ParameterDecl> getParameterDecls() const {
        return paramDecls;
    }

    void serializeTo(ASTSerializer& serializer) const;

    static const Symbol& fromSyntax(const Scope& scope,
                                    const syntax::ClassDeclarationSyntax& syntax);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::GenericClassDef; }

private:
    friend class ClassType;

    const Type* getSpecializationImpl(const ASTContext& context, SourceLocation instanceLoc,
                                      bool forceInvalidParams,
                                      const syntax::ParameterValueAssignmentSyntax* syntax) const;

    SmallVector<DefinitionSymbol::ParameterDecl, 8> paramDecls;

    using SpecMap = flat_hash_map<detail::ClassSpecializationKey, const Type*,
                                  detail::ClassSpecializationHasher>;
    mutable SpecMap specMap;
    mutable SmallVector<const Type*, 4> specOrder;
    mutable SpecMap uninstantiatedSpecMap;
    mutable std::optional<const Type*> defaultSpecialization;
    mutable flat_hash_set<std::pair<const ClassType*, const Symbol*>> knownRequests;
    mutable const ForwardingTypedefSymbol* firstForward = nullptr;
    mutable uint32_t recursionDepth = 0;
    SpecializeFunc specializeFunc;
};

/// Specifies various flags that can apply to constraint bocks.
enum class SLANG_EXPORT ConstraintBlockFlags : uint8_t {
    /// No specific flags specified.
    None = 0,

    /// The constraint is 'pure', meaning it requires
    /// an implementation in derived classes.
    Pure = 1 << 1,

    /// The conbstraint is static, meaning it is shared across
    /// all object instances.
    Static = 1 << 2,

    /// The constraint block was declared extern, either
    /// implicitly or explicitly.
    Extern = 1 << 3,

    /// The constraint block was explicitly declared extern, which
    /// means an out-of-block body is required instead of optional.
    ExplicitExtern = 1 << 4,

    /// The constraint is marked 'initial', which means it should not
    /// override a base class constraint.
    Initial = 1 << 5,

    /// The constraint is marked 'extends', which means it must override
    /// a base class constraint.
    Extends = 1 << 6,

    /// The constraint is marked 'final', which means it cannot be
    /// overridden in a derived class.
    Final = 1 << 7
};
SLANG_BITMASK(ConstraintBlockFlags, Final)

/// Represents a named constraint block declaration within a class.
class SLANG_EXPORT ConstraintBlockSymbol final : public Symbol, public Scope {
public:
    /// If this is a non-static constraint block, this is a variable
    /// that represents the 'this' class handle.
    const VariableSymbol* thisVar = nullptr;

    /// Various flags that control constraint block behavior.
    bitmask<ConstraintBlockFlags> flags;

    ConstraintBlockSymbol(Compilation& compilation, std::string_view name, SourceLocation loc);

    const Constraint& getConstraints() const;
    SymbolIndex getOutOfBlockIndex() const { return outOfBlockIndex; }

    void serializeTo(ASTSerializer& serializer) const;

    static ConstraintBlockSymbol* fromSyntax(const Scope& scope,
                                             const syntax::ConstraintDeclarationSyntax& syntax);

    static ConstraintBlockSymbol& fromSyntax(const Scope& scope,
                                             const syntax::ConstraintPrototypeSyntax& syntax);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::ConstraintBlock; }

    template<typename TVisitor>
    void visitExprs(TVisitor&& visitor) const {
        getConstraints().visit(visitor);
    }

private:
    void addThisVar(const Type& type);

    mutable const Constraint* constraint = nullptr;
    mutable SymbolIndex outOfBlockIndex{0};
};

} // namespace slang::ast
