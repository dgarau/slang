//------------------------------------------------------------------------------
//! @file AnalogSymbols.h
//! @brief SVMake VAMS P0.1: Verilog-AMS (Accellera VAMS-2023) symbols
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include <optional>

#include "slang/ast/SemanticFacts.h"
#include "slang/ast/Symbol.h"
#include "slang/syntax/SyntaxFwd.h"
#include "slang/util/Function.h"
#include "slang/util/Hash.h"
#include "slang/util/SmallVector.h"

namespace slang::ast {

class ASTContext;
class ASTSerializer;
class DefinitionSymbol;
class Expression;
class HierarchicalReference;
class InstanceBodySymbol;
class InstanceSymbol;
class NetSymbol;
class PortSymbol;
class Scope;
class Statement;
class StatementBlockSymbol;
class SubroutineSymbol;
class DisciplineSymbol;
class ValueSymbol;
class VariableSymbol;

/// True if @a scope belongs to a definition parsed as Verilog-AMS source text
/// (DefinitionSymbol::isVams). Compilation-unit scopes are never VAMS scopes.
SLANG_EXPORT bool isVamsScope(const Scope& scope);

/// A data type that names a discipline: `electrical` or `electrical [3:0]`.
struct SLANG_EXPORT DisciplineType {
    const DisciplineSymbol* discipline = nullptr;

    /// What is left of the type without the discipline: an implicit type, with the range.
    const syntax::ImplicitTypeSyntax* type = nullptr;

    /// Splits @a syntax. In a scope that is not Verilog-AMS, or when the name is no discipline
    /// or is declared as something else there, the result has no discipline.
    static DisciplineType split(const Scope& scope, const syntax::DataTypeSyntax& syntax);
};

/// One use of a discipline whose rules need the types, or the natures, and so have to wait until
/// the scope has been elaborated.
struct SLANG_EXPORT DisciplineUse {
    const Scope* scope;
    const ValueSymbol* symbol;
    const DisciplineSymbol* discipline;
    SourceRange range;

    /// The type of the discipline's own line when the symbol has another declaration, else null.
    const syntax::ImplicitTypeSyntax* type = nullptr;
    SymbolIndex index{0};

    void check() const;
};

/// True if @a syntax is part of an analog block. The answer comes from the syntax alone, since
/// it is asked for before the symbols of the block are attached to their scope.
SLANG_EXPORT bool isInAnalogBlock(const syntax::SyntaxNode& syntax);

/// Checks the rules for analog functions that need the bound body (VAMS-2023 4.7.1, 4.7.3).
class SLANG_EXPORT AnalogFunctionChecker {
public:
    /// Checks @a function, and what it calls, once.
    void check(const SubroutineSymbol& function);

private:
    enum class State { Active, Done };
    flat_hash_map<const SubroutineSymbol*, State> states;
};

/// A Verilog-AMS nature (VAMS-2023 3.6.1). Natures are owned by the Compilation
/// (Compilation::getNatures), not by any scope's name map; their parent scope is the
/// compilation unit that declared them, used only to bind attribute expressions.
class SLANG_EXPORT NatureSymbol final : public Symbol {
public:
    /// A user-defined attribute (3.6.1.3).
    struct UserAttribute {
        std::string_view name;
        const syntax::ExpressionSyntax* value = nullptr;
    };

    NatureSymbol(std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::Nature, name, loc) {}

    /// The parent nature, or null for a base nature.
    const NatureSymbol* getParent() const;

    /// The base nature: this nature for a base nature, else the parent's base.
    const NatureSymbol& getBase() const;

    /// The access function name (inherited from the parent).
    std::string_view getAccessName() const;

    /// The units string (inherited from the parent).
    std::string_view getUnits() const;

    /// The absolute tolerance (inherited from the parent when not set).
    std::optional<double> getAbsTol() const;

    /// The time-derivative and time-integral natures (default: the nature itself).
    const NatureSymbol* getDdtNature() const;
    const NatureSymbol* getIdtNature() const;

    std::span<const UserAttribute> getUserAttributes() const;

    /// Resolves everything and issues this nature's diagnostics.
    void check() const;

    void serializeTo(ASTSerializer& serializer) const;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Nature; }

private:
    void resolve() const;

    mutable bool resolved = false;
    mutable bool resolving = false;
    mutable const NatureSymbol* parent = nullptr;
    mutable std::string_view accessName;
    mutable std::string_view units;
    mutable std::optional<double> abstol;
    mutable std::string_view ddtName;
    mutable std::string_view idtName;
    mutable std::span<const UserAttribute> userAttributes;
};

/// A Verilog-AMS discipline (VAMS-2023 3.6.2). Owned by the Compilation, like natures.
class SLANG_EXPORT DisciplineSymbol final : public Symbol {
public:
    enum class Domain { Unspecified, Discrete, Continuous };

    DisciplineSymbol(std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::Discipline, name, loc) {}

    const NatureSymbol* getPotential() const;
    const NatureSymbol* getFlow() const;

    /// The declared domain binding.
    Domain getDomain() const;

    /// The domain in effect: the declared one, else continuous when a nature is bound.
    Domain getEffectiveDomain() const;

    bool isContinuous() const { return getEffectiveDomain() == Domain::Continuous; }

    /// No domain binding and no natures (3.6.2.3).
    bool isDomainless() const;

    /// No natures bound (3.6.2.3).
    bool isNatureless() const;

    /// Discipline compatibility, VAMS-2023 3.11.1.
    bool isCompatibleWith(const DisciplineSymbol& other) const;

    /// Nature compatibility, VAMS-2023 3.11.1 (a null nature is a non-existent binding).
    static bool areCompatible(const NatureSymbol* a, const NatureSymbol* b);

    void check() const;

    void serializeTo(ASTSerializer& serializer) const;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Discipline; }

private:
    void resolve() const;

    mutable bool resolved = false;
    mutable const NatureSymbol* potential = nullptr;
    mutable const NatureSymbol* flow = nullptr;
    mutable Domain domain = Domain::Unspecified;
};

/// SVMake VAMS FRONT-2: a block of connect rules (VAMS-2023 7.7), of which the statements are
/// resolved. Whether the disciplines fit the ports of the module is left to its insertion.
class SLANG_EXPORT ConnectRulesSymbol final : public Symbol {
public:
    /// `connect module ...;` (7.7.1).
    struct Insertion {
        const syntax::ConnectInsertionSyntax* syntax = nullptr;
        const DefinitionSymbol* module = nullptr;

        /// The mode is `split`, not `merged` (7.7.4).
        bool isSplit = false;

        /// The disciplines and directions that replace the ones of the module's ports: null and
        /// nullopt where the statement has none.
        const DisciplineSymbol* disciplines[2] = {};
        std::optional<ArgumentDirection> directions[2];
    };

    /// `connect a, b resolveto c;` (7.7.2).
    struct Resolution {
        const syntax::ConnectResolutionSyntax* syntax = nullptr;
        std::span<const DisciplineSymbol* const> disciplines;

        /// Null for `resolveto exclude`.
        const DisciplineSymbol* target = nullptr;
    };

    ConnectRulesSymbol(std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::ConnectRules, name, loc) {}

    /// The statements without an error, in the order of the source text.
    std::span<const Insertion> getInsertions() const;
    std::span<const Resolution> getResolutions() const;

    /// Resolves everything and issues this block's diagnostics.
    void check() const { resolve(); }

    void serializeTo(ASTSerializer& serializer) const;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::ConnectRules; }

private:
    void resolve() const;
    bool checkParameters(const Scope& scope, const DefinitionSymbol& module,
                         const syntax::ParameterValueAssignmentSyntax& syntax) const;

    mutable bool resolved = false;
    mutable std::span<const Insertion> insertions;
    mutable std::span<const Resolution> resolutions;
};

/// One terminal of a branch or of a branch access function: a net with a continuous
/// discipline, optionally with a constant bit index.
struct SLANG_EXPORT AnalogTerminal {
    const Expression* expr = nullptr;
    const NetSymbol* net = nullptr;
    std::optional<int32_t> index;

    bool sameAs(const AnalogTerminal& other) const {
        return net && net == other.net && index == other.index;
    }

    /// Binds @a syntax as a terminal and checks it; returns an empty terminal (net == null)
    /// after issuing a diagnostic when it is not one.
    static AnalogTerminal bind(const syntax::ExpressionSyntax& syntax, const ASTContext& context);

    /// Binds a terminal of `u.branch(a, b)`: a net of @a instance. The hierarchical reference
    /// @a path leads to some net of that instance.
    static AnalogTerminal bind(const syntax::ExpressionSyntax& syntax,
                               const InstanceSymbol& instance, const HierarchicalReference& path,
                               const ASTContext& context);

    /// Binds a terminal of a branch declaration, which can be a vector net or a part of one
    /// (VAMS-2023 3.12). Gives one terminal per scalar net, from the left end, and nothing after a
    /// diagnostic. @a isVector is set unless the terminal is a single scalar net.
    static void bindAll(const syntax::ExpressionSyntax& syntax, const ASTContext& context,
                        SmallVectorBase<AnalogTerminal>& results, bool& isVector);

private:
    void check(const NetSymbol& candidate, std::optional<int32_t> bit, const ASTContext& context);
};

/// The port of a port branch, `<p>` (VAMS-2023 3.12.1, 5.4.3), or nothing after a diagnostic.
struct SLANG_EXPORT PortBranch {
    const PortSymbol* port = nullptr;
    const DisciplineSymbol* discipline = nullptr;

    static PortBranch bind(const syntax::PortBranchExpressionSyntax& syntax,
                           const ASTContext& context);

    /// Binds a port of another instance.
    static PortBranch bind(const syntax::PortBranchExpressionSyntax& syntax,
                           const InstanceBodySymbol& body, const ASTContext& context);
};

/// A named Verilog-AMS branch (VAMS-2023 3.12): `branch (a, b) name;`.
class SLANG_EXPORT BranchSymbol final : public Symbol {
public:
    BranchSymbol(std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::Branch, name, loc) {}

    /// The positive terminal.
    const AnalogTerminal& getPositive() const;

    /// The negative terminal, or null when the branch goes to implicit ground.
    const AnalogTerminal* getNegative() const;

    /// The port of a port branch, `branch (<p>) name;`, else null. A port branch has no terminals
    /// (the positive one is empty), since its flow is not the flow of the net.
    const PortSymbol* getPort() const;

    /// The branch discipline (from its terminals), or null on error.
    const DisciplineSymbol* getDiscipline() const;

    /// The range of the indices of a vector branch: the declared one, or [0:n-1] (VAMS-2023 3.12).
    /// Nothing for a scalar branch. The getters of the terminals give those of the leftmost
    /// element of a vector branch.
    std::optional<ConstantRange> getRange() const;

    /// The scalar branch with the declared @a index, or null if there is none. It is named
    /// `br[index]` and its parent scope is the one of this branch, whose members don't include it.
    /// For a single element without a declared range it is this branch itself.
    const BranchSymbol* getElement(int32_t index) const;

    void serializeTo(ASTSerializer& serializer) const;

    static void fromSyntax(const Scope& scope, const syntax::BranchDeclarationSyntax& syntax,
                           SmallVectorBase<const BranchSymbol*>& results);

    /// The most scalar branches that one declaration makes.
    static constexpr size_t MaxElements = 4096;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Branch; }

private:
    void resolve() const;

    mutable bool resolved = false;
    mutable std::optional<ConstantRange> range;
    mutable std::span<const BranchSymbol* const> elements;
    mutable AnalogTerminal positive;
    mutable std::optional<AnalogTerminal> negative;
    mutable const PortSymbol* port = nullptr;
    mutable const DisciplineSymbol* discipline = nullptr;
};

/// A Verilog-AMS analog block (VAMS-2023 5.2): `analog <statement>` or
/// `analog initial <statement>`. A SymbolKind of its own, so consumers that handle
/// procedural blocks do not treat analog code as digital code by default.
class SLANG_EXPORT AnalogBlockSymbol final : public Symbol {
public:
    bool isInitial;

    AnalogBlockSymbol(SourceLocation loc, bool isInitial) :
        Symbol(SymbolKind::AnalogBlock, "", loc), isInitial(isInitial) {}

    const Statement& getBody() const;
    std::span<const StatementBlockSymbol* const> getBlocks() const { return blocks; }

    void serializeTo(ASTSerializer& serializer) const;

    static AnalogBlockSymbol& fromSyntax(Scope& scope, const syntax::AnalogBlockSyntax& syntax);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::AnalogBlock; }

    template<typename TVisitor>
    decltype(auto) visitStmts(TVisitor&& visitor) const;

private:
    const syntax::StatementSyntax* stmtSyntax = nullptr;
    std::span<const StatementBlockSymbol* const> blocks;
    mutable const Statement* stmt = nullptr;
    mutable bool isConstructing = false;
};

/// SVMake VAMS SYNC-2: makes the hidden variables (Compilation::VamsHidden) of the body of a task
/// or function declared in @a scope, if that is part of a module.
void addVamsSubroutineVariables(Scope& scope, const syntax::FunctionDeclarationSyntax& syntax);

/// SVMake VAMS SYNC-2: makes the counters and processes for the digital events that the analog
/// block with the statement @a stmtSyntax waits for, and for the named events it triggers.
void addVamsAnalogEvents(Scope& scope, const syntax::StatementSyntax& stmtSyntax);

/// SVMake VAMS SYNC-2: calls @a visit with each name that an event statement of an analog block in
/// @a syntax assigns (the name before any select); not with a name declared in a block around it.
void forEachAnalogEventAssignment(const syntax::SyntaxNode& syntax,
                                  function_ref<void(parsing::Token)> visit);

/// SVMake VAMS SYNC-2: true if an analog block assigns @a variable in an event statement.
bool isAssignedInAnalogEvent(const VariableSymbol& variable);

} // namespace slang::ast
