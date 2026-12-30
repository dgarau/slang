//------------------------------------------------------------------------------
//! @file CompilationUnitSymbols.h
//! @brief Contains compilation unit-related symbol definitions
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include "slang/ast/Compilation.h"
#include "slang/ast/Scope.h"
#include "slang/ast/Symbol.h"
#include "slang/syntax/SyntaxFwd.h"

namespace slang::syntax {
class SyntaxTree;
}

namespace slang::ast {

class ConfigBlockSymbol;
class Expression;
class InstanceSymbol;
class Type;

/// The root of a single compilation unit.
class SLANG_EXPORT CompilationUnitSymbol final : public Symbol, public Scope {
public:
    std::optional<TimeScale> timeScale;
    const SourceLibrary& sourceLibrary;

    /// Set if the unit declares its own time scale or contains constructs whose
    /// behavior depends on it, such as subroutines or classes. Only such units
    /// contribute to the simulation time unit.
    bool usesTimeScale = false;

    CompilationUnitSymbol(Compilation& compilation, const SourceLibrary& sourceLibrary);

    void addMembers(const syntax::SyntaxNode& syntax);

    void serializeTo(ASTSerializer&) const {}

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::CompilationUnit; }

    /// SVMake IO-D1f-a3: which halves of the unit's time scale a `timeunit` / `timeprecision` declaration set.
    bool declaresTimeUnit() const { return unitsRange.has_value(); }
    bool declaresTimePrecision() const { return precisionRange.has_value(); }

    /// SVMake W4-TU (K-595): once the unit's members are added, a unit that declares exactly ONE half of its time
    /// scale is refused (InvalidInferredTimeScale, as a module is) when the scale it uses (Compilation::getUnitTimeScale)
    /// has a precision coarser than its unit (3.14).
    void checkInferredTimeScale();

    /// SVMake W4-TU: a module, program, interface or package declared with no directive in force took this unit's
    /// DECLARED scale whole (3.14.2.3 c), the missing half default-filled); checkInferredTimeScale checks that pair too.
    void noteDeclaredScaleInherited() const { declaredScaleInherited = true; }

private:
    // Used for tracking whether a time scale directive is first in scope.
    bool anyMembers = false;
    mutable bool declaredScaleInherited = false;
    std::optional<SourceRange> unitsRange;
    std::optional<SourceRange> precisionRange;
};

/// A SystemVerilog package construct.
class SLANG_EXPORT PackageSymbol final : public Symbol, public Scope {
public:
    const NetType& defaultNetType;
    std::optional<TimeScale> timeScale;
    VariableLifetime defaultLifetime;
    bool hasExportAll = false;

    /// Set if the package declares its own time scale (including via a `timescale
    /// directive) or contains constructs whose behavior depends on it, such as
    /// subroutines or classes. Only such packages contribute to the simulation
    /// time unit.
    bool usesTimeScale = false;

    PackageSymbol(Compilation& compilation, std::string_view name, SourceLocation loc,
                  const NetType& defaultNetType, VariableLifetime defaultLifetime);

    /// Searches for a symbol by name, in the context of importing from the package.
    /// This is similar to a call to find() but also includes symbols that have been
    /// exported from the package.
    const Symbol* findForImport(std::string_view name) const;

    /// Validates this package's export declarations and populates the export maps.
    /// Idempotent; does nothing if the package has no export declarations.
    void resolveExports() const;

    /// SVMake K-1236: true when the tool has excluded this package from the elaborated design (nothing in
    /// the design references it). An excluded package keeps its symbol, its members and its lookups, but
    /// Symbol::visit does not dispatch to a visitor for it, so no member walk over a compilation unit
    /// (ASTVisitor, the AnalysisManager's scope visitor, a tool's own visitor) reaches its members.
    bool isExcludedFromDesign() const { return excludedFromDesign; }

    /// SVMake K-1236: excludes this package from the elaborated design (see isExcludedFromDesign). Nothing in
    /// slang calls it.
    void excludeFromDesign() const { excludedFromDesign = true; }

    void serializeTo(ASTSerializer&) const {}

    static PackageSymbol& fromSyntax(const Scope& scope,
                                     const syntax::ModuleDeclarationSyntax& syntax,
                                     const NetType& defaultNetType,
                                     std::optional<TimeScale> directiveTimeScale);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Package; }

private:
    mutable bool excludedFromDesign = false;

    struct ExportData {
        // All `export p::x` and `export p::*` declaration items in source order.
        std::span<const syntax::PackageImportItemSyntax* const> decls;

        // Explicit exports that have been imported and validated, keyed by exported member name.
        SymbolMap* explicitExportSyms = nullptr;

        // Validated star exports, keyed by exported package name.
        SymbolMap* wildcardExportPackages = nullptr;

        // Tracks whether the export declarations have been validated and maps populated.
        mutable bool resolved = false;
    };

    // Optional package export state, present only when the package has explicit
    // or star export declaration items.
    ExportData* exportData = nullptr;
};

/// Represents the entirety of a design, along with all contained compilation units.
class SLANG_EXPORT RootSymbol final : public Symbol, public Scope {
public:
    std::span<const InstanceSymbol* const> topInstances;
    std::span<const CompilationUnitSymbol* const> compilationUnits;

    explicit RootSymbol(Compilation& compilation) :
        Symbol(SymbolKind::Root, "$root", SourceLocation()), Scope(compilation, this) {}

    void serializeTo(ASTSerializer&) const {}

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Root; }
};

/// Represents a module, interface, or program definition.
class SLANG_EXPORT DefinitionSymbol final : public Symbol {
public:
    /// Information about a single parameter declaration.
    struct ParameterDecl {
        union {
            const syntax::ParameterDeclarationSyntax* valueSyntax;
            const syntax::TypeParameterDeclarationSyntax* typeSyntax;
            const Type* givenType;
        };

        union {
            const syntax::DeclaratorSyntax* valueDecl;
            const syntax::TypeAssignmentSyntax* typeDecl;
            const Expression* givenInitializer;
        };

        /// The name of the parameter.
        std::string_view name;

        /// The source location where the parameter is defined.
        SourceLocation location;

        /// Attributes associated with the parameter.
        std::span<const syntax::AttributeInstanceSyntax* const> attributes;

        /// True if this is a type parameter.
        bool isTypeParam;

        /// True if this is a localparam.
        bool isLocalParam;

        /// True if this parameter is declared in the definition's port list.
        bool isPortParam;

        /// True if there is a syntax node associated with this parameter. This controls
        /// which members of the unions are valid.
        bool hasSyntax;

        /// Constructs a new ParameterDecl instance.
        ParameterDecl(const Scope& scope, const syntax::ParameterDeclarationSyntax& syntax,
                      const syntax::DeclaratorSyntax& decl, bool isLocal, bool isPort,
                      std::span<const syntax::AttributeInstanceSyntax* const> attributes);

        /// Constructs a new ParameterDecl instance.
        ParameterDecl(const Scope& scope, const syntax::TypeParameterDeclarationSyntax& syntax,
                      const syntax::TypeAssignmentSyntax& decl, bool isLocal, bool isPort,
                      std::span<const syntax::AttributeInstanceSyntax* const> attributes);

        /// Constructs a new ParameterDecl instance.
        ParameterDecl(std::string_view name, SourceLocation location, const Type& givenType,
                      bool isLocal, bool isPort, const Expression* givenInitializer);

        /// Constructs a new ParameterDecl instance.
        ParameterDecl(std::string_view name, SourceLocation location, bool isLocal, bool isPort,
                      const Type* defaultType);

        /// Indicates whether this parameter has a default value expression.
        bool hasDefault() const;
    };

    /// The default nettype for implicit nets within this definition.
    const NetType& defaultNetType;

    /// The kind of definition (module, interface, or program).
    DefinitionKind definitionKind;

    /// The default lifetime for variables declared within this definition.
    VariableLifetime defaultLifetime;

    /// The drive setting to use for unconnected nets within this definition.
    UnconnectedDrive unconnectedDrive;

    /// Whether this definition is a cell definition.
    bool cellDefine = false;

    /// SVMake VAMS P0.1: the definition was parsed as Verilog-AMS source text.
    bool isVams = false;

    /// SVMake VAMS FRONT-2: declared with `connectmodule` (VAMS-2023 7.5). Such a module is never
    /// a top of the design.
    bool isConnectModule = false;

    /// SVMake VAMS FRONT-1: the rise and fall time, in seconds, of the transition filters of the
    /// definition that name none: the value of the `default_transition directive in force
    /// (VAMS-2023 10.3).
    std::optional<double> defaultTransition;

    /// SVMake VAMS FRONT-2: the disciplines of the `default_discipline directives in force at the
    /// definition, for its discrete signals without a discipline (VAMS-2023 3.8, 10.2).
    std::vector<parsing::DefaultDiscipline> defaultDisciplines;

    /// SVMake VAMS FRONT-1: other names of the parameters (VAMS-2023 3.4.7).
    struct ParameterAlias {
        std::string_view name;
        std::string_view target;
    };
    SmallVector<ParameterAlias, 2> parameterAliases;

    /// The timescale specified for this definition, or nullopt if none
    /// is explicitly specified.
    std::optional<TimeScale> timeScale;

    /// A list of parameters declared by this definition.
    SmallVector<ParameterDecl, 8> parameters;

    /// A list of ports declared by this definition.
    const syntax::PortListSyntax* portList;

    /// If this definition uses a wildcard port list, this is the header of the
    /// extern declaration from which its ports, parameters, and package imports
    /// are taken. Otherwise nullptr.
    const syntax::ModuleHeaderSyntax* externHeader = nullptr;

    /// A set of modport names declared by this definition.
    flat_hash_set<std::string_view> modports;

    /// A set of bind directives that apply to all instances of this definition.
    std::vector<BindDirectiveInfo> bindDirectives;

    /// The syntax tree that contains this definition, or nullptr if constructed
    /// outside of any specific syntax tree.
    const syntax::SyntaxTree* syntaxTree;

    /// The source library that contains the definition.
    const SourceLibrary& sourceLibrary;

    /// Indicates whether this definition has non-ansi port declarations.
    bool hasNonAnsiPorts;

    /// Constructs a new instance of the DefinitionSymbol class.
    DefinitionSymbol(const Scope& scope, LookupLocation lookupLocation,
                     const syntax::ModuleDeclarationSyntax& syntax, const NetType& defaultNetType,
                     UnconnectedDrive unconnectedDrive, bool cellDefine,
                     std::optional<TimeScale> directiveTimeScale,
                     const syntax::SyntaxTree* syntaxTree);

    /// Returns a string description of the definition kind, such as "module",
    /// "interface", or "program".
    std::string_view getKindString() const;

    /// Returns a string description of the definition kind, including an
    /// indefinite article. e.g. "a module", "an interface".
    std::string_view getArticleKindString() const;

    /// Returns the number of times the definition has been instantiated so far
    /// in the visited design.
    size_t getInstanceCount() const { return instanceCount; }

    /// Notes that the definition has been instantiated @a count more times.
    void noteInstantiated(size_t count = 1) const { instanceCount += count; }

    void serializeTo(ASTSerializer& serializer) const;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Definition; }

private:
    mutable size_t instanceCount = 0;
};

/// A rule that controls how a specific cell or instance in the design is configured.
struct SLANG_EXPORT ConfigRule {
    /// A list of libraries to use to look up definitions.
    std::optional<std::span<const SourceLibrary* const>> liblist;

    /// Contains information about how to look up a specific cell for this rule.
    struct CellId {
        /// The library containing the cell (or empty to specify
        /// that other logic should be used to find the library).
        std::string_view lib;

        /// The name of the cell.
        std::string_view name;

        /// The source range where this cell id was declared.
        SourceRange sourceRange;

        /// If true, this ID targets a config block specifically.
        bool targetConfig = false;
    };

    /// A specific cell to use for this instance or definition lookup.
    CellId useCell;

    /// Parameter overrides to apply to the instance.
    const syntax::ParameterValueAssignmentSyntax* paramOverrides = nullptr;

    /// Parameter overrides of the other clauses that select the same instance. They apply too,
    /// by name, where neither @a paramOverrides nor an earlier list here names the parameter.
    std::span<const syntax::ParameterValueAssignmentSyntax* const> cellParamOverrides;

    /// Set for the rule of a nested configuration's top cell if its parameter overrides come from
    /// the use clause that selected the nested configuration; they are evaluated in the
    /// configuration of that clause.
    bool paramsFromUseClause = false;

    /// One of the clauses that select an instance.
    struct Source {
        /// The syntax node of the clause.
        const syntax::SyntaxNode* syntax = nullptr;

        /// The library of the cell that its use clause names, if it names one.
        const SourceLibrary* library = nullptr;
    };

    /// Set if the rule isn't one clause by itself: all the clauses that had a say, with those
    /// that named a cell which a further cell clause replaced.
    std::span<const Source> sources;

    /// The syntax node that created this config rule.
    not_null<const syntax::SyntaxNode*> syntax;

    /// A flag that marks whether this rule has been used during elaboration.
    mutable bool isUsed = false;

    explicit ConfigRule(const syntax::SyntaxNode& syntax) : syntax(&syntax) {}
};

/// Represents a config block declaration.
class SLANG_EXPORT ConfigBlockSymbol final : public Symbol, public Scope {
public:
    struct TopCell {
        const DefinitionSymbol& definition;
        const ConfigRule* rule = nullptr;
        SourceRange sourceRange;

        TopCell(const DefinitionSymbol& definition, SourceRange sourceRange) :
            definition(definition), sourceRange(sourceRange) {}
    };

    struct CellOverride {
        flat_hash_map<const SourceLibrary*, ConfigRule*> specificLibRules;
        ConfigRule* defaultRule = nullptr;
    };

    struct InstanceOverride {
        /// Child nodes, keyed by instance or generate block name. An iteration of
        /// a generate loop is keyed by its index in brackets, e.g. "[0]", as a
        /// child of the node for the loop's name.
        flat_hash_map<std::string_view, InstanceOverride> childNodes;
        ConfigRule* rule = nullptr;

        /// Finds the child node for the given symbol in an instance path, or nullptr if none.
        const InstanceOverride* findChild(const Symbol& symbol) const;
    };

    /// A flag that marks whether this config block has been used during elaboration.
    mutable bool isUsed = false;

    ConfigBlockSymbol(Compilation& compilation, std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::ConfigBlock, name, loc), Scope(compilation, this) {}

    std::span<const TopCell> getTopCells() const {
        if (!resolved)
            resolve();
        return topCells;
    }

    std::span<const SourceLibrary* const> getDefaultLiblist() const {
        if (!resolved)
            resolve();
        return defaultLiblist;
    }

    const flat_hash_map<std::string_view, CellOverride>& getCellOverrides() const {
        if (!resolved)
            resolve();
        return cellOverrides;
    }

    const flat_hash_map<std::string_view, InstanceOverride>& getInstanceOverrides() const {
        if (!resolved)
            resolve();
        return instanceOverrides;
    }

    /// Returns true if the cell rules of the other block select the same cells and libraries.
    /// Parameter overrides are never the same in two blocks, as each block evaluates its own.
    bool hasSameCellRules(const ConfigBlockSymbol& other) const;

    const ConfigRule* findRuleFromSyntax(const syntax::SyntaxNode& syntax) const;

    /// Finds the node of the instance rules for the given scope, with @a root as the instance
    /// that their paths start at. Returns nullptr if there is none.
    /// If a start node is given, that is the node of the root.
    const InstanceOverride* findInstanceNode(const InstanceSymbol& root, const Scope& scope,
                                             const InstanceOverride* startNode = nullptr) const;

    /// Combines two rules that select the same instance: @a other supplies what @a rule
    /// does not state. That goes for each parameter by name, unless @a rule resets them all
    /// with an empty list; no parameter is taken if @a takeParams is false. Marks @a rule as
    /// used, and @a other if it supplies anything.
    const ConfigRule& combineRules(const ConfigRule& rule, const ConfigRule& other,
                                   bool takeParams = true) const;

    void checkUnusedRules() const;

    static ConfigBlockSymbol& fromSyntax(const Scope& scope,
                                         const syntax::ConfigDeclarationSyntax& syntax);

    void serializeTo(ASTSerializer& serialize) const;

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::ConfigBlock; }

private:
    void resolve() const;
    void registerRules(const InstanceOverride& node) const;

    mutable std::span<const TopCell> topCells;
    mutable std::span<const SourceLibrary* const> defaultLiblist;
    mutable flat_hash_map<std::string_view, CellOverride> cellOverrides;
    mutable flat_hash_map<std::string_view, InstanceOverride> instanceOverrides;
    mutable flat_hash_map<const syntax::SyntaxNode*, const ConfigRule*> ruleBySyntax;
    mutable bool resolved = false;
};

/// Contains information about a resolved configuration rule
/// that affects an instance and the hierarchy underneath it.
struct SLANG_EXPORT ResolvedConfig {
    /// A specific configuration to use for this hierarchy.
    const ConfigBlockSymbol& useConfig;

    /// The root instance of this particular configuration hierarchy.
    const InstanceSymbol& rootInstance;

    /// A list of libraries to use to look up definitions.
    std::span<const SourceLibrary* const> liblist;

    /// Set when this configuration binds the body of a virtual interface type
    /// (SVMake FIELD-d2): its root is the virtual instance itself, no instance-path
    /// rule applies, and a cell the configuration cannot resolve falls back to the
    /// lookup without a configuration.
    bool isVirtualIface = false;

    /// Set for an instance bound to a place outside of the hierarchy that this configuration
    /// describes (23.11): no instance-path rule applies, as they start at its root.
    bool isOutsideRoot = false;

    /// If the body of a virtual interface type stands for an instance that arrives in it, the
    /// instance rules for what is inside of that instance.
    const ConfigBlockSymbol::InstanceOverride* instanceNode = nullptr;

    ResolvedConfig(const ConfigBlockSymbol& useConfig, const InstanceSymbol& rootInstance);
};

} // namespace slang::ast
