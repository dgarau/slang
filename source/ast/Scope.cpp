//------------------------------------------------------------------------------
// Scope.cpp
// Base class for symbols that represent lexical scopes
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "slang/ast/Scope.h"

#include "slang/ast/Compilation.h"
#include "slang/ast/Expression.h"
#include "slang/ast/symbols/AnalogSymbols.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CheckerSymbols.h"
#include "slang/ast/symbols/ClassSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/CoverSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/SpecifySymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/types/NetType.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/LookupDiags.h"
#include "slang/diagnostics/ParserDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxVisitor.h"
#include "slang/util/SmallVector.h"
#include "slang/util/TimeTrace.h"

namespace {

using namespace slang;
using namespace slang::syntax;
using namespace slang::ast;

// This is a placeholder symbol that we insert into a scope's member list where we need to
// later pull it out and replace it with a real member (that can't be known until full elaboration).
class DeferredMemberSymbol : public Symbol {
public:
    const SyntaxNode& node;

    explicit DeferredMemberSymbol(const SyntaxNode& node) :
        Symbol(SymbolKind::DeferredMember, "", SourceLocation()), node(node) {}

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::DeferredMember; }
};

} // namespace

namespace slang::ast {

using namespace parsing;
using namespace syntax;

static size_t countMembers(const SyntaxNode& syntax);
static bool declaresModportExports(const ModportDeclarationSyntax& syntax);
static std::string_view getIdentifierName(const NamedTypeSyntax& syntax);

Scope::Scope(Compilation& compilation_, const Symbol* thisSym_) :
    compilation(compilation_), thisSym(thisSym_), nameMap(compilation.allocSymbolMap()) {
}

const NetType& Scope::getDefaultNetType() const {
    const Scope* current = this;
    do {
        auto& sym = current->asSymbol();
        switch (sym.kind) {
            case SymbolKind::Package:
                return sym.as<PackageSymbol>().defaultNetType;
            default:
                if (sym.kind == SymbolKind::InstanceBody)
                    return sym.as<InstanceBodySymbol>().getDefinition().defaultNetType;
                else
                    current = sym.getParentScope();
                break;
        }
    } while (current);

    return getCompilation().getNetType(TokenKind::Unknown);
}

std::optional<TimeScale> Scope::getTimeScale() const {
    const Scope* current = this;
    // SVMake IO-D1f-a3: the outermost class or subroutine below a compilation unit on the way up.
    const Symbol* unitMember = nullptr;
    do {
        auto& sym = current->asSymbol();
        switch (sym.kind) {
            case SymbolKind::CompilationUnit: {
                // A `timeunit` declaration is the unit's own scale and wins. Without one, a class or a
                // subroutine declared at the unit takes the `timescale directive in force where it began.
                auto& unit = sym.as<CompilationUnitSymbol>();
                auto& declared = unit.timeScale;
                // David Garau, 2026-10-08 (c1e): a unit's own elements take the unit's scale, which is the FIRST of
                // its timeunit declarations and `timescale directives (getUnitTimeScale), not the directive in force
                // where the element began. An element declared before any directive has none of its own (R1) unless the
                // unit declares a half (below).
                auto directive = unitMember
                                     ? getCompilation().getMemberDirectiveTimeScale(unitMember->getSyntax())
                                     : std::nullopt;
                // A checker is a design element: the directive in force at its declaration (3.2, 22.7).
                if (directive && unitMember->kind == SymbolKind::Checker)
                    return directive;
                // SVMake W4-TU (K-595 review HIGH-1): a unit that DECLARES a half has one scale, the merged one, for
                // every reader -- an element declared before the first directive (R1) included -- so the scale
                // checked (checkInferredTimeScale) is the one used. It used to be the declared half with the other
                // default-filled, inverted and never checked.
                // (A module or package taking the unit's scale under 3.14.2.3 c) reads the declaration itself, in
                // SemanticFacts::populateTimeScale, as upstream does.)
                if (unit.declaresTimeUnit() || unit.declaresTimePrecision())
                    return getCompilation().getUnitTimeScale(unit);
                if (!directive)
                    return declared;
                return getCompilation().getUnitTimeScale(unit);
            }
            case SymbolKind::Package:
                return sym.as<PackageSymbol>().timeScale;
            case SymbolKind::CheckerInstanceBody: {
                // A checker is a design element: its time scale is the one of its DECLARATION (SVMake c1e), not
                // of the scope that instantiates it.
                auto& checker = sym.as<CheckerInstanceBodySymbol>().checker;
                auto declScope = checker.getParentScope();
                if (declScope && declScope->asSymbol().kind == SymbolKind::CompilationUnit)
                    unitMember = &checker;
                current = declScope;
                break;
            }
            case SymbolKind::InstanceBody:
                return sym.as<InstanceBodySymbol>().getDefinition().timeScale;
            default: {
                auto parent = sym.getParentScope();
                if (parent && parent->asSymbol().kind == SymbolKind::CompilationUnit &&
                    (sym.kind == SymbolKind::ClassType || sym.kind == SymbolKind::Subroutine ||
                     sym.kind == SymbolKind::GenericClassDef)) {
                    unitMember = &sym;
                }
                current = parent;
                break;
            }
        }
    } while (current);

    return getCompilation().getDefaultTimeScale();
}

bool Scope::isProceduralContext() const {
    switch (asSymbol().kind) {
        case SymbolKind::ProceduralBlock:
        case SymbolKind::StatementBlock:
        case SymbolKind::Subroutine:
            return true;
        default:
            return false;
    }
}

const InstanceBodySymbol* Scope::getContainingInstance() const {
    auto currScope = this;
    while (currScope && currScope->asSymbol().kind != SymbolKind::InstanceBody)
        currScope = currScope->asSymbol().getParentScope();

    if (currScope)
        return &currScope->asSymbol().as<InstanceBodySymbol>();

    return nullptr;
}

const Symbol* Scope::getContainingInstanceOrChecker() const {
    auto currScope = this;
    do {
        auto& sym = currScope->asSymbol();
        if (sym.kind == SymbolKind::InstanceBody || sym.kind == SymbolKind::CheckerInstanceBody)
            return &sym;
        currScope = sym.getParentScope();
    } while (currScope);

    return nullptr;
}

const CompilationUnitSymbol* Scope::getCompilationUnit() const {
    auto currScope = this;
    while (currScope && currScope->asSymbol().kind != SymbolKind::CompilationUnit)
        currScope = currScope->asSymbol().getParentScope();

    if (currScope)
        return &currScope->asSymbol().as<CompilationUnitSymbol>();

    return nullptr;
}

bool Scope::isUninstantiated() const {
    // In linting mode all contexts are considered uninstantiated.
    if (getCompilation().hasFlag(CompilationFlags::LintMode))
        return true;

    auto currScope = this;
    do {
        auto& sym = currScope->asSymbol();
        switch (sym.kind) {
            case SymbolKind::InstanceBody:
                return sym.as<InstanceBodySymbol>().flags.has(InstanceFlags::Uninstantiated);
            case SymbolKind::CheckerInstanceBody:
                return sym.as<CheckerInstanceBodySymbol>().flags.has(InstanceFlags::Uninstantiated);
            case SymbolKind::GenerateBlock:
                return sym.as<GenerateBlockSymbol>().isUninstantiated;
            case SymbolKind::ClassType:
                return sym.as<ClassType>().isUninstantiated;
            default:
                break;
        }
        currScope = sym.getParentScope();
    } while (currScope);

    return false;
}

Diagnostic& Scope::addDiag(DiagCode code, SourceLocation location) const {
    return compilation.addDiag(Diagnostic(*thisSym, code, location));
}

Diagnostic& Scope::addDiag(DiagCode code, SourceRange sourceRange) const {
    Diagnostic diag(*thisSym, code, sourceRange.start());
    diag << sourceRange;
    return compilation.addDiag(std::move(diag));
}

void Scope::addDiags(const Diagnostics& diags) const {
    for (auto& diag : diags) {
        Diagnostic copy = diag;
        copy.symbol = thisSym;
        compilation.addDiag(copy);
    }
}

void Scope::addMembers(const SyntaxNode& syntax) {
    addEnumMembers(syntax);

    switch (syntax.kind) {
        case SyntaxKind::ModuleDeclaration:
        case SyntaxKind::InterfaceDeclaration:
        case SyntaxKind::ProgramDeclaration: {
            // Definitions exist in their own namespace and are tracked in the Compilation.
            LookupLocation ll(this, lastMember ? uint32_t(lastMember->getIndex()) + 1 : 1);
            compilation.createDefinition(*this, ll, syntax.as<ModuleDeclarationSyntax>());

            if (thisSym->kind != SymbolKind::Root && thisSym->kind != SymbolKind::CompilationUnit &&
                syntax.kind != SyntaxKind::InterfaceDeclaration) {
                addDeferredMembers(syntax);
            }
            break;
        }
        case SyntaxKind::PackageDeclaration: {
            // Packages exist in their own namespace and are tracked in the Compilation.
            auto& package = compilation.createPackage(*this, syntax.as<ModuleDeclarationSyntax>());
            addMember(package);
            break;
        }
        case SyntaxKind::UdpDeclaration:
            // Primitives exist in their own namespace and are tracked in the Compilation.
            compilation.createPrimitive(*this, syntax.as<UdpDeclarationSyntax>());
            break;
        case SyntaxKind::ConfigDeclaration:
            // Config blocks exist in their own namespace and are tracked in the Compilation.
            addMember(compilation.createConfigBlock(*this, syntax.as<ConfigDeclarationSyntax>()));
            break;
        case SyntaxKind::PackageImportDeclaration: {
            auto& importDecl = syntax.as<PackageImportDeclarationSyntax>();
            for (auto item : importDecl.items) {
                if (item->item.kind == TokenKind::Star) {
                    addWildcardImport(*item, importDecl.attributes);
                }
                else {
                    auto import = compilation.emplace<ExplicitImportSymbol>(
                        item->package.valueText(), item->item.valueText(), item->item.location());

                    import->setSyntax(*item);
                    import->setAttributes(*this, importDecl.attributes);
                    addMember(*import);
                }
            }
            break;
        }
        case SyntaxKind::PackageExportDeclaration: {
            // Package exports are tracked separately by PackageSymbol so that they don't collide
            // with ordinary package members in this scope's name map. One outside of a package
            // has nothing to export from, but the package it names must still exist.
            if (asSymbol().kind != SymbolKind::Package) {
                compilation.noteNonPackageExport(syntax.as<PackageExportDeclarationSyntax>(),
                                                 *this);
            }
            break;
        }
        case SyntaxKind::HierarchyInstantiation:
        case SyntaxKind::PrimitiveInstantiation:
        case SyntaxKind::CheckerInstantiation:
        case SyntaxKind::AnsiPortList:
        case SyntaxKind::NonAnsiPortList:
        case SyntaxKind::IfGenerate:
        case SyntaxKind::CaseGenerate:
        case SyntaxKind::LoopGenerate:
        case SyntaxKind::GenerateBlock:
        case SyntaxKind::ContinuousAssign:
        case SyntaxKind::ClockingItem:
        case SyntaxKind::DefaultClockingReference:
        case SyntaxKind::DefaultDisableDeclaration:
        case SyntaxKind::SpecifyBlock:
        case SyntaxKind::CoverCross:
        case SyntaxKind::NetAlias:
        case SyntaxKind::BindDirective:
        case SyntaxKind::ClockingDeclaration:
            addDeferredMembers(syntax);
            break;
        case SyntaxKind::UserDefinedNetDeclaration:
            addDeferredMembers(syntax);
            needsPrepass = true;
            break;
        // SVMake VAMS P0.1: Verilog-AMS declarations.
        case SyntaxKind::NatureDeclaration:
            compilation.addNature(syntax.as<NatureDeclarationSyntax>(), *this);
            break;
        case SyntaxKind::DisciplineDeclaration:
            compilation.addDiscipline(syntax.as<DisciplineDeclarationSyntax>(), *this);
            break;
        case SyntaxKind::ConnectRulesDeclaration:
            compilation.addConnectRules(syntax.as<ConnectRulesDeclarationSyntax>(), *this);
            break;
        case SyntaxKind::GroundDeclaration:
        case SyntaxKind::HierarchicalDisciplineDeclaration:
            addDeferredMembers(syntax);
            needsPrepass = true;
            break;
        case SyntaxKind::AnalogBlock:
            addMember(AnalogBlockSymbol::fromSyntax(*this, syntax.as<AnalogBlockSyntax>()));
            break;
        case SyntaxKind::AnalogFunctionDeclaration: {
            auto& declaration = syntax.as<AnalogFunctionDeclarationSyntax>();
            auto [subroutine, _] = SubroutineSymbol::fromSyntax(compilation, *declaration.function,
                                                                *this, /* outOfBlock */ false);
            if (subroutine) {
                subroutine->setAttributes(*this, declaration.attributes);
                addMember(*subroutine);
            }
            break;
        }
        case SyntaxKind::ParameterAliasDeclaration:
            addMember(ParameterAliasSymbol::fromSyntax(
                *this, syntax.as<ParameterAliasDeclarationSyntax>()));
            break;
        case SyntaxKind::BranchDeclaration: {
            SmallVector<const BranchSymbol*> branches;
            BranchSymbol::fromSyntax(*this, syntax.as<BranchDeclarationSyntax>(), branches);
            for (auto branch : branches)
                addMember(*branch);
            break;
        }
        case SyntaxKind::PortDeclaration:
            addDeferredMembers(syntax);
            break;
        case SyntaxKind::ModportDeclaration:
            addDeferredMembers(syntax);
            hasModportExports |= declaresModportExports(syntax.as<ModportDeclarationSyntax>());
            break;
        case SyntaxKind::FunctionDeclaration:
        case SyntaxKind::TaskDeclaration: {
            auto [subroutine, isExternIfaceMethod] = SubroutineSymbol::fromSyntax(
                compilation, syntax.as<FunctionDeclarationSyntax>(), *this, /* outOfBlock */ false);

            if (isExternIfaceMethod) {
                linkMember(subroutine, lastMember, true);
                setNeedElaboration();
                isUncacheable = true;
            }
            else if (subroutine) {
                addMember(*subroutine);
                if (!subroutine->isAnalog) // SVMake VAMS SYNC-2
                    addVamsSubroutineVariables(*this, syntax.as<FunctionDeclarationSyntax>());
            }
            break;
        }
        case SyntaxKind::DataDeclaration: {
            // If this declaration has a named type we need to defer adding it because it
            // may actually be a user-defined net declaration or malformed interface port decl.
            auto& dataDecl = syntax.as<DataDeclarationSyntax>();
            if (dataDecl.type->kind == SyntaxKind::NamedType && dataDecl.modifiers.empty()) {
                addDeferredMembers(syntax);
                needsPrepass = true;
                break;
            }

            SmallVector<VariableSymbol*> symbols;
            VariableSymbol::fromSyntax(compilation, dataDecl, *this, /* isCheckerFreeVar */ false,
                                       symbols);
            for (auto symbol : symbols)
                addMember(*symbol);
            break;
        }
        case SyntaxKind::NetDeclaration: {
            // SVMake VAMS FRONT-2: `wire electrical a;` needs a lookup of the name, which has to
            // wait until the scope is elaborated.
            if (syntax.as<NetDeclarationSyntax>().type->kind == SyntaxKind::NamedType &&
                isVamsScope(*this)) {
                addDeferredMembers(syntax);
                needsPrepass = true;
                break;
            }

            SmallVector<const NetSymbol*> nets;
            NetSymbol::fromSyntax(*this, syntax.as<NetDeclarationSyntax>(), nets);
            for (auto net : nets)
                addMember(*net);
            break;
        }
        case SyntaxKind::CheckerDataDeclaration: {
            SmallVector<VariableSymbol*> symbols;
            VariableSymbol::fromSyntax(compilation, *syntax.as<CheckerDataDeclarationSyntax>().data,
                                       *this, /* isCheckerFreeVar */ true, symbols);
            for (auto symbol : symbols)
                addMember(*symbol);
            break;
        }
        case SyntaxKind::ParameterDeclarationStatement: {
            SmallVector<Symbol*> params;
            ParameterSymbolBase::fromLocalSyntax(*this,
                                                 syntax.as<ParameterDeclarationStatementSyntax>(),
                                                 params);
            for (auto param : params) {
                addMember(*param);

                // Parameters in named blocks and subroutines can be the target of
                // defparams [23.10.2]. We're not part of the hierarchy yet, so any
                // overrides get applied once we're elaborated.
                if (auto p = param->as_if<ParameterSymbol>(); p && !p->isLocalParam())
                    setNeedElaboration();
            }
            break;
        }
        case SyntaxKind::AlwaysBlock:
        case SyntaxKind::AlwaysCombBlock:
        case SyntaxKind::AlwaysLatchBlock:
        case SyntaxKind::AlwaysFFBlock:
        case SyntaxKind::InitialBlock:
        case SyntaxKind::FinalBlock:
            addMember(ProceduralBlockSymbol::fromSyntax(*this, syntax.as<ProceduralBlockSyntax>()));
            break;
        case SyntaxKind::ConcurrentAssertionMember:
            addMember(ProceduralBlockSymbol::fromSyntax(
                *this, syntax.as<ConcurrentAssertionMemberSyntax>()));
            break;
        case SyntaxKind::ImmediateAssertionMember:
            addMember(ProceduralBlockSymbol::fromSyntax(
                *this, syntax.as<ImmediateAssertionMemberSyntax>()));
            break;
        case SyntaxKind::EmptyMember:
            addMember(
                EmptyMemberSymbol::fromSyntax(compilation, *this, syntax.as<EmptyMemberSyntax>()));
            break;
        case SyntaxKind::TypedefDeclaration:
            addMember(TypeAliasType::fromSyntax(*this, syntax.as<TypedefDeclarationSyntax>()));
            break;
        case SyntaxKind::ForwardTypedefDeclaration: {
            auto& symbol = ForwardingTypedefSymbol::fromSyntax(
                *this, syntax.as<ForwardTypedefDeclarationSyntax>());
            addMember(symbol);
            setNeedElaboration();
            break;
        }
        case SyntaxKind::GenerateRegion:
            for (auto member : syntax.as<GenerateRegionSyntax>().members)
                addMembers(*member);
            break;
        case SyntaxKind::NetTypeDeclaration:
            addMember(NetType::fromSyntax(*this, syntax.as<NetTypeDeclarationSyntax>()));
            break;
        case SyntaxKind::TimeUnitsDeclaration:
        case SyntaxKind::PackageExportAllDeclaration:
            // These are handled elsewhere; just ignore here.
            break;
        case SyntaxKind::GenvarDeclaration: {
            SmallVector<const GenvarSymbol*> genvars;
            GenvarSymbol::fromSyntax(*this, syntax.as<GenvarDeclarationSyntax>(), genvars);
            for (auto genvar : genvars)
                addMember(*genvar);
            break;
        }
        case SyntaxKind::ClassDeclaration:
            addMember(ClassType::fromSyntax(*this, syntax.as<ClassDeclarationSyntax>()));
            break;
        case SyntaxKind::ClassPropertyDeclaration: {
            auto& cpd = syntax.as<ClassPropertyDeclarationSyntax>();
            switch (cpd.declaration->kind) {
                case SyntaxKind::DataDeclaration: {
                    SmallVector<const ClassPropertySymbol*> symbols;
                    ClassPropertySymbol::fromSyntax(*this, cpd, symbols);
                    for (auto symbol : symbols)
                        addMember(*symbol);
                    break;
                }
                case SyntaxKind::TypedefDeclaration:
                    addMember(TypeAliasType::fromSyntax(*this, cpd));
                    break;
                case SyntaxKind::ForwardTypedefDeclaration: {
                    auto& symbol = ForwardingTypedefSymbol::fromSyntax(*this, cpd);
                    addMember(symbol);
                    setNeedElaboration();
                    break;
                }
                case SyntaxKind::ParameterDeclarationStatement: {
                    SmallVector<Symbol*> params;
                    ParameterSymbolBase::fromLocalSyntax(
                        *this, cpd.declaration->as<ParameterDeclarationStatementSyntax>(), params);
                    for (auto param : params)
                        addMember(*param);
                    break;
                }
                case SyntaxKind::PackageImportDeclaration:
                    addMembers(*cpd.declaration);
                    break;
                default:
                    // All other possible member kinds here are illegal and will
                    // be diagnosed in the parser, so just ignore them.
                    break;
            }
            break;
        }
        case SyntaxKind::ClassMethodDeclaration: {
            // Constructors need to be deferred because they may need to
            // inherit arguments from their base class.
            auto& cmds = syntax.as<ClassMethodDeclarationSyntax>();
            if (cmds.declaration->prototype->name->getLastToken().kind == TokenKind::NewKeyword)
                addDeferredMembers(syntax);
            else if (auto subroutine = SubroutineSymbol::fromSyntax(compilation, cmds, *this))
                addMember(*subroutine);
            break;
        }
        case SyntaxKind::ClassMethodPrototype: {
            // Constructor prototypes are deferred for the same reason
            // as constructor declarations above.
            auto& proto = syntax.as<ClassMethodPrototypeSyntax>();
            if (proto.prototype->name->getLastToken().kind == TokenKind::NewKeyword)
                addDeferredMembers(syntax);
            else
                addMember(MethodPrototypeSymbol::fromSyntax(*this, proto));
            break;
        }
        case SyntaxKind::ElabSystemTask:
            addMember(
                ElabSystemTaskSymbol::fromSyntax(compilation, syntax.as<ElabSystemTaskSyntax>()));
            break;
        case SyntaxKind::DPIImport:
            addMember(
                SubroutineSymbol::fromSyntax(compilation, syntax.as<DPIImportSyntax>(), *this));
            break;
        case SyntaxKind::DPIExport:
            compilation.noteDPIExportDirective(syntax.as<DPIExportSyntax>(), *this);
            break;
        case SyntaxKind::ConstraintDeclaration:
            if (auto sym = ConstraintBlockSymbol::fromSyntax(
                    *this, syntax.as<ConstraintDeclarationSyntax>())) {
                addMember(*sym);
            }
            break;
        case SyntaxKind::ConstraintPrototype:
            addMember(
                ConstraintBlockSymbol::fromSyntax(*this, syntax.as<ConstraintPrototypeSyntax>()));
            break;
        case SyntaxKind::DefParam: {
            SmallVector<const DefParamSymbol*> defparams;
            DefParamSymbol::fromSyntax(*this, syntax.as<DefParamSyntax>(), defparams);
            for (auto defparam : defparams)
                addMember(*defparam);
            break;
        }
        case SyntaxKind::SpecparamDeclaration: {
            SmallVector<const SpecparamSymbol*> params;
            SpecparamSymbol::fromSyntax(*this, syntax.as<SpecparamDeclarationSyntax>(), params);
            for (auto param : params)
                addMember(*param);
            break;
        }
        case SyntaxKind::SequenceDeclaration:
            addMember(SequenceSymbol::fromSyntax(*this, syntax.as<SequenceDeclarationSyntax>()));
            break;
        case SyntaxKind::PropertyDeclaration:
            addMember(PropertySymbol::fromSyntax(*this, syntax.as<PropertyDeclarationSyntax>()));
            break;
        case SyntaxKind::LetDeclaration:
            addMember(LetDeclSymbol::fromSyntax(*this, syntax.as<LetDeclarationSyntax>()));
            break;
        case SyntaxKind::CheckerDeclaration:
            addMember(CheckerSymbol::fromSyntax(*this, syntax.as<CheckerDeclarationSyntax>()));
            break;
        case SyntaxKind::CovergroupDeclaration: {
            const Symbol* classProperty = nullptr;
            addMember(CovergroupType::fromSyntax(*this, syntax.as<CovergroupDeclarationSyntax>(),
                                                 classProperty));
            if (classProperty)
                addMember(*classProperty);
            break;
        }
        case SyntaxKind::Coverpoint:
            addMember(CoverpointSymbol::fromSyntax(*this, syntax.as<CoverpointSyntax>()));
            break;
        case SyntaxKind::CoverageBins:
            addMember(CoverageBinSymbol::fromSyntax(*this, syntax.as<CoverageBinsSyntax>()));
            break;
        case SyntaxKind::BinsSelection:
            addMember(CoverageBinSymbol::fromSyntax(*this, syntax.as<BinsSelectionSyntax>()));
            break;
        case SyntaxKind::ExternInterfaceMethod:
            addMember(
                MethodPrototypeSymbol::fromSyntax(*this, syntax.as<ExternInterfaceMethodSyntax>()));
            break;
        case SyntaxKind::PathDeclaration:
            addMember(TimingPathSymbol::fromSyntax(*this, syntax.as<PathDeclarationSyntax>()));
            break;
        case SyntaxKind::IfNonePathDeclaration:
            addMember(
                TimingPathSymbol::fromSyntax(*this, syntax.as<IfNonePathDeclarationSyntax>()));
            break;
        case SyntaxKind::ConditionalPathDeclaration:
            addMember(
                TimingPathSymbol::fromSyntax(*this, syntax.as<ConditionalPathDeclarationSyntax>()));
            break;
        case SyntaxKind::PulseStyleDeclaration:
            addMember(
                PulseStyleSymbol::fromSyntax(*this, syntax.as<PulseStyleDeclarationSyntax>()));
            break;
        case SyntaxKind::SystemTimingCheck:
            addMember(
                SystemTimingCheckSymbol::fromSyntax(*this, syntax.as<SystemTimingCheckSyntax>()));
            break;
        case SyntaxKind::AnonymousProgram:
            addMember(
                AnonymousProgramSymbol::fromSyntax(*this, syntax.as<AnonymousProgramSyntax>()));
            break;
        case SyntaxKind::ExternModuleDecl:
        case SyntaxKind::ExternUdpDecl:
            compilation.noteExternDefinition(*this, syntax);
            break;
        case SyntaxKind::WildcardPortList:
            // If we hit this case we've run into an error elsewhere.
            // Just silently ignore it here.
            break;
        case SyntaxKind::LibraryDeclaration:
        case SyntaxKind::LibraryIncludeStatement:
            // These are ignored here, they're only processed during
            // library map construction.
            break;
        default:
            SLANG_UNREACHABLE;
    }
}

const Symbol* Scope::find(std::string_view name) const {
    // Just do a simple lookup and return the result if we have one.
    ensureElaborated();
    auto it = nameMap->find(name);
    if (it == nameMap->end())
        return nullptr;

    // Unwrap the symbol if it's a transparent member. Don't return imported
    // symbols; this function is for querying direct members only.
    const Symbol* symbol = it->second;
    while (symbol->kind == SymbolKind::TransparentMember)
        symbol = &symbol->as<TransparentMemberSymbol>().wrapped;

    switch (symbol->kind) {
        case SymbolKind::ExplicitImport:
        case SymbolKind::ForwardingTypedef:
            return nullptr;
        case SymbolKind::MethodPrototype:
            return symbol->as<MethodPrototypeSymbol>().getSubroutine();
        case SymbolKind::ModportClocking:
            return symbol->as<ModportClockingSymbol>().target;
        default:
            return symbol;
    }
}

const Symbol* Scope::lookupName(std::string_view name, LookupLocation location,
                                bitmask<LookupFlags> flags) const {
    LookupResult result;
    ASTContext context(*this, location);
    Lookup::name(compilation.parseName(name), context, flags, result);
    SLANG_ASSERT(result.selectors.empty());
    return result.found;
}

static bool isEnumBoundary(const SyntaxNode& syntax) {
    // These all contain members or statements that will get their own
    // chance to declare enums in the scope that ends up owning them.
    switch (syntax.kind) {
        case SyntaxKind::ModuleDeclaration:
        case SyntaxKind::InterfaceDeclaration:
        case SyntaxKind::ProgramDeclaration:
        case SyntaxKind::PackageDeclaration:
        case SyntaxKind::CheckerDeclaration:
        case SyntaxKind::CovergroupDeclaration:
        case SyntaxKind::SequenceDeclaration:
        case SyntaxKind::PropertyDeclaration:
        case SyntaxKind::LetDeclaration:
        case SyntaxKind::GenerateRegion:
        case SyntaxKind::GenerateBlock:
        case SyntaxKind::AnonymousProgram:
        case SyntaxKind::BindDirective:
        case SyntaxKind::ExternModuleDecl:
        case SyntaxKind::RsCodeBlock:
        case SyntaxKind::ModportSubroutinePort:
            return true;
        case SyntaxKind::ConstraintDeclaration:
            // Constraint bodies are bound in the constraint block, which may
            // be far away from an out-of-block declaration.
            return true;
        case SyntaxKind::NonAnsiPortList:
        case SyntaxKind::CoverageOption:
            // These expressions are bound at a fixed location that can't see
            // anything else in the scope, so their enums get declared when bound.
            return true;
        case SyntaxKind::WithClause:
        case SyntaxKind::PatternCaseItem:
            // These can see iterators or pattern variables, so they
            // get declared wherever those get created.
            return true;
        default:
            return StatementSyntax::isKind(syntax.kind);
    }
}

static bool hasPattern(const ConditionalPredicateSyntax& predicate) {
    return std::ranges::any_of(predicate.conditions,
                               [](auto cond) { return cond->matchesClause != nullptr; });
}

void Scope::addEnumMembers(const SyntaxNode& syntax) {
    if (!syntax.containsEnum())
        return;

    // Attributes are bound in the scope containing the thing they're attached to,
    // even when that thing has a scope of its own.
    auto addAttributes = [this](const SyntaxNode& node) {
        if (MemberSyntax::isKind(node.kind)) {
            for (auto attr : node.as<MemberSyntax>().attributes)
                addEnumMembers(*attr);
        }
    };

    if (isEnumBoundary(syntax)) {
        addAttributes(syntax);
        return;
    }

    auto addClause = [this](const SyntaxNode& clause) {
        // If the clause is itself a conditional generate it's evaluated in
        // this scope; anything else gets wrapped in an implicit block.
        if (clause.kind == SyntaxKind::IfGenerate || clause.kind == SyntaxKind::CaseGenerate)
            addEnumMembers(clause);
    };

    switch (syntax.kind) {
        case SyntaxKind::ClassDeclaration: {
            auto& classSyntax = syntax.as<ClassDeclarationSyntax>();
            addAttributes(syntax);
            if (classSyntax.extendsClause)
                addEnumMembers(*classSyntax.extendsClause);
            if (classSyntax.implementsClause)
                addEnumMembers(*classSyntax.implementsClause);
            return;
        }
        case SyntaxKind::StructType:
        case SyntaxKind::UnionType:
            // Members go in the struct, but its dimensions are outside of it.
            for (auto dim : syntax.as<StructUnionTypeSyntax>().dimensions)
                addEnumMembers(*dim);
            return;
        case SyntaxKind::FunctionDeclaration:
        case SyntaxKind::TaskDeclaration:
            // The body goes in the subroutine itself.
            addAttributes(syntax);
            addEnumMembers(*syntax.as<FunctionDeclarationSyntax>().prototype);
            return;
        case SyntaxKind::FunctionPrototype:
            // The return type is visible to the parent, unlike the
            // arguments which also go in the subroutine or prototype.
            addEnumMembers(*syntax.as<FunctionPrototypeSyntax>().returnType);
            return;
        case SyntaxKind::ArrayOrRandomizeMethodExpression: {
            // The arguments of an array method's with clause can see its iterator,
            // and inline constraints can see members of the randomized object.
            addEnumMembers(*syntax.as<ArrayOrRandomizeMethodExpressionSyntax>().method);
            return;
        }
        case SyntaxKind::Coverpoint:
        case SyntaxKind::CoverCross:
            // Bins and options go in the coverpoint or cross itself. The rest is bound
            // at a location that can only see the covergroup's formal arguments, so
            // its enums get declared when it's bound.
            addAttributes(syntax);
            return;
        case SyntaxKind::LoopConstraint:
            // The body can see the iterators.
            addEnumMembers(*syntax.as<LoopConstraintSyntax>().loopList);
            return;
        case SyntaxKind::BinSelectWithFilterExpr: {
            // The filter can see iterators for the cross items.
            auto& filter = syntax.as<BinSelectWithFilterExprSyntax>();
            addEnumMembers(*filter.expr);
            if (filter.matchesClause)
                addEnumMembers(*filter.matchesClause);
            return;
        }
        case SyntaxKind::ConditionalPredicate:
            // Everything after the first pattern can see its variables.
            for (auto cond : syntax.as<ConditionalPredicateSyntax>().conditions) {
                addEnumMembers(*cond->expr);
                if (cond->matchesClause)
                    return;
            }
            return;
        case SyntaxKind::ConditionalExpression: {
            auto& cond = syntax.as<ConditionalExpressionSyntax>();
            addEnumMembers(*cond.predicate);
            for (auto attr : cond.attributes)
                addEnumMembers(*attr);
            if (!hasPattern(*cond.predicate))
                addEnumMembers(*cond.left);
            addEnumMembers(*cond.right);
            return;
        }
        case SyntaxKind::LoopGenerate:
            // The other expressions can see the genvar so they don't belong to us.
            addAttributes(syntax);
            addEnumMembers(*syntax.as<LoopGenerateSyntax>().initialExpr);
            return;
        case SyntaxKind::IfGenerate: {
            auto& ifGen = syntax.as<IfGenerateSyntax>();
            addAttributes(syntax);
            addEnumMembers(*ifGen.condition);
            addClause(*ifGen.block);
            if (ifGen.elseClause)
                addClause(*ifGen.elseClause->clause);
            return;
        }
        case SyntaxKind::CaseGenerate: {
            auto& caseGen = syntax.as<CaseGenerateSyntax>();
            addAttributes(syntax);
            addEnumMembers(*caseGen.condition);
            for (auto item : caseGen.items) {
                if (item->kind == SyntaxKind::StandardCaseItem) {
                    auto& sci = item->as<StandardCaseItemSyntax>();
                    for (auto expr : sci.expressions)
                        addEnumMembers(*expr);
                    addClause(*sci.clause);
                }
                else {
                    addClause(*item->as<DefaultCaseItemSyntax>().clause);
                }
            }
            return;
        }
        default:
            break;
    }

    for (size_t i = 0; i < syntax.getChildCount(); i++) {
        if (auto child = syntax.childNode(i))
            addEnumMembers(*child);
    }

    if (syntax.kind == SyntaxKind::EnumType) {
        EnumType::declareValues(*this, syntax.as<EnumTypeSyntax>(), [this](const Symbol& member) {
            addMember(*compilation.emplace<TransparentMemberSymbol>(member));
        });
    }
}

void Scope::addEnumChildren(const SyntaxNode& syntax) {
    if (!syntax.containsEnum())
        return;

    // Attributes on statements are special; they belong
    // to the enclosing scope even if the statement has its own.
    for (size_t i = 0; i < syntax.getChildCount(); i++) {
        if (auto child = syntax.childNode(i); child && child->kind != SyntaxKind::AttributeInstance)
            addEnumMembers(*child);
    }
}

void Scope::addDeferredMembers(const SyntaxNode& syntax) {
    auto sym = compilation.emplace<DeferredMemberSymbol>(syntax);
    addMember(*sym);
    setNeedElaboration();

    // We need to figure out how many new symbols could be inserted when we
    // later elaborate this deferred member, so that we can make room in the
    // index space such that no symbols need to overlap.
    sym->indexInScope += (uint32_t)countMembers(syntax);
}

static bool canLookupByName(SymbolKind kind) {
    switch (kind) {
        case SymbolKind::Port:
        case SymbolKind::MultiPort:
        case SymbolKind::Package:
        case SymbolKind::Primitive:
        case SymbolKind::ConfigBlock:
            return false;
        default:
            return true;
    }
}

void Scope::linkMember(const Symbol* member, const Symbol* at, bool incrementIndex) const {
    // The member may already have a parent scope without being linked into it; enum values
    // are declared in their enclosing scope and later become members of their enum type.
    SLANG_ASSERT(!member->nextInScope);

    if (!at) {
        member->indexInScope = SymbolIndex{1};
        member->nextInScope = std::exchange(firstMember, member);
    }
    else {
        member->indexInScope = at->indexInScope + (incrementIndex ? 1 : 0);
        member->nextInScope = std::exchange(at->nextInScope, member);
    }

    member->parentScope = this;
    if (!member->nextInScope)
        lastMember = member;
}

void Scope::insertMember(const Symbol* member, const Symbol* at, bool incrementIndex) const {
    linkMember(member, at, incrementIndex);

    // Add to the name map if the symbol has a name and can be looked up
    // by name in the default namespace. SVMake VAMS P0.4 C6: a hidden A2D event variable is
    // a member but is never visible to name lookup.
    if (!member->name.empty() && canLookupByName(member->kind) &&
        !(member->kind == SymbolKind::Variable &&
          member->as<VariableSymbol>().flags.has(VariableFlags::VamsA2D))) {
        auto pair = nameMap->emplace(member->name, member);
        if (!pair.second)
            handleNameConflict(*member, pair.first->second);
    }
}

void Scope::handleNameConflict(const Symbol& member, const Symbol*& existing) const {
    // We have a name collision; first check if this is ok (forwarding typedefs share a
    // name with the actual typedef) and if not give the user a helpful error message.
    if (existing->kind == SymbolKind::TypeAlias && member.kind == SymbolKind::ForwardingTypedef) {
        // Just add this forwarding typedef to a deferred list so we can process them
        // once we know the kind of symbol the alias points to.
        existing->as<TypeAliasType>().addForwardDecl(member.as<ForwardingTypedefSymbol>());
        return;
    }

    if (existing->kind == SymbolKind::ClassType && member.kind == SymbolKind::ForwardingTypedef) {
        // Class is already defined so nothing to do. When we elaborate the scope we will
        // check that the typedef had the correct 'class' specifier.
        existing->as<ClassType>().addForwardDecl(member.as<ForwardingTypedefSymbol>());
        return;
    }

    if (existing->kind == SymbolKind::GenericClassDef &&
        member.kind == SymbolKind::ForwardingTypedef) {
        // Class is already defined so nothing to do. When we elaborate the scope we will
        // check that the typedef had the correct 'class' specifier.
        existing->as<GenericClassDefSymbol>().addForwardDecl(member.as<ForwardingTypedefSymbol>());
        return;
    }

    if (existing->kind == SymbolKind::ForwardingTypedef) {
        if (member.kind == SymbolKind::ForwardingTypedef) {
            // Found another forwarding typedef; link it to the previous one.
            existing->as<ForwardingTypedefSymbol>().addForwardDecl(
                member.as<ForwardingTypedefSymbol>());
            return;
        }

        if (member.kind == SymbolKind::TypeAlias) {
            // We found the actual type for a previous forwarding declaration. Replace it in
            // the name map.
            member.as<TypeAliasType>().addForwardDecl(existing->as<ForwardingTypedefSymbol>());
            existing = &member;
            return;
        }

        if (member.kind == SymbolKind::ClassType) {
            member.as<ClassType>().addForwardDecl(existing->as<ForwardingTypedefSymbol>());
            existing = &member;
            return;
        }

        if (member.kind == SymbolKind::GenericClassDef) {
            member.as<GenericClassDefSymbol>().addForwardDecl(
                existing->as<ForwardingTypedefSymbol>());
            existing = &member;
            return;
        }
    }

    if (existing->kind == SymbolKind::ExplicitImport && member.kind == SymbolKind::ExplicitImport) {
        // These can't be checked until we can resolve the imports and
        // see if they point to the same symbol.
        compilation.noteNameConflict(member);
        return;
    }

    if (existing->kind == SymbolKind::GenerateBlock && member.kind == SymbolKind::GenerateBlock) {
        // If both are generate blocks and both are from the same generate construct, it's ok
        // for them to have the same name. We take the one that is instantiated.
        auto& gen1 = existing->as<GenerateBlockSymbol>();
        auto& gen2 = member.as<GenerateBlockSymbol>();
        if (gen1.constructIndex == gen2.constructIndex) {
            SLANG_ASSERT(gen1.isUninstantiated || gen2.isUninstantiated);
            if (gen1.isUninstantiated)
                existing = &member;
            return;
        }
    }

    // A formal argument (port) and its associated variable declaration get merged into one.
    // This is a pretty gross "feature" but oh well.
    if ((existing->kind == SymbolKind::FormalArgument || existing->kind == SymbolKind::Variable) &&
        (member.kind == SymbolKind::FormalArgument || member.kind == SymbolKind::Variable) &&
        member.kind != existing->kind) {

        // The lookup index should be whichever symbol is earlier.
        uint32_t index = std::min(uint32_t(existing->getIndex()), uint32_t(member.getIndex()));

        if (existing->kind == SymbolKind::FormalArgument) {
            if (const_cast<FormalArgumentSymbol&>(existing->as<FormalArgumentSymbol>())
                    .mergeVariable(member.as<VariableSymbol>())) {
                const_cast<Symbol*>(existing)->setIndex(SymbolIndex(index));
                return;
            }
        }
        else {
            if (const_cast<FormalArgumentSymbol&>(member.as<FormalArgumentSymbol>())
                    .mergeVariable(existing->as<VariableSymbol>())) {
                const_cast<Symbol*>(existing)->setIndex(SymbolIndex(index));
                existing = &member;
                return;
            }
        }
    }

    if (existing->isValue() && member.isValue()) {
        // We want to look at the symbol types here to provide nicer error messages, but
        // it might not be safe to resolve the type at this point (because we're in the
        // middle of elaborating the scope). Save the member for later reporting.
        compilation.noteNameConflict(member);
        return;
    }

    reportNameConflict(member, *existing);
}

void Scope::handleNameConflict(const Symbol& member) const {
    auto existing = nameMap->find(member.name)->second;
    SLANG_ASSERT(existing);
    if (member.kind == SymbolKind::ExplicitImport)
        checkImportConflict(member, *existing);
    else
        reportNameConflict(member, *existing);
}

void Scope::reportNameConflict(const Symbol& member, const Symbol& existing) const {
    Diagnostic* diag;
    if (existing.isValue() && member.isValue()) {
        const Type& memberType = member.as<ValueSymbol>().getType();
        const Type& existingType = existing.as<ValueSymbol>().getType();

        if (memberType.isError() || existingType.isError() || memberType.isMatching(existingType)) {
            diag = &addDiag(diag::Redefinition, member.location);
            (*diag) << member.name;
        }
        else {
            diag = &addDiag(diag::RedefinitionDifferentType, member.location);
            (*diag) << member.name << memberType << existingType;
        }
    }
    else {
        diag = &addDiag(diag::Redefinition, member.location);
        (*diag) << member.name;
    }
    diag->addNote(diag::NotePreviousDefinition, existing.location);
}

void Scope::checkImportConflict(const Symbol& member, const Symbol& existing) const {
    auto& mei = member.as<ExplicitImportSymbol>();
    auto& eei = existing.as<ExplicitImportSymbol>();

    auto s1 = mei.importedSymbol();
    auto s2 = eei.importedSymbol();
    if (!s1 || !s2)
        return;

    if (s1 == s2) {
        // Duplicate explicit imports are specifically allowed,
        // so just ignore the other one (with a warning).
        auto& diag = addDiag(diag::DuplicateImport, member.location);
        diag.addNote(diag::NotePreviousDefinition, existing.location);
    }
    else {
        reportNameConflict(member, existing);
    }
}

struct Scope::PortDisciplines {
    struct Line {
        const DisciplineSymbol* discipline;
        const DeclaratorSyntax* decl;
        const ImplicitTypeSyntax* type;
        SymbolIndex index;
    };

    // Discipline lines for ports whose I/O declaration has a type or a net type. Such a port makes
    // its own symbol, later than these lines are seen.
    SmallVector<Line> lines;

    // The names of those ports.
    std::optional<flat_hash_set<std::string_view>> typedPorts;
};

void Scope::elaborate() const {
    if (thisSym->kind == SymbolKind::InstanceBody && TimeTrace::isEnabled()) {
        TimeTrace::beginTrace("elaborate scope"sv, [&] { return thisSym->getHierarchicalPath(); });
    }

    SLANG_ASSERT(needsElaboration);
    needsElaboration = false;

    if (isUncacheable)
        compilation.noteCannotCache(*this);

    auto insertMembers = [this](auto& members, const Symbol* at) {
        // When we originally inserted the DeferredMemberSymbol we made room
        // in the index space for these new members. Back the index up by
        // the number of new members to make sure we insert in order.
        SLANG_ASSERT(at);
        at->indexInScope -= (uint32_t)members.size();
        for (auto member : members) {
            insertMember(member, at, true);
            at = member;
        }
    };

    auto insertMembersAndNets = [this](auto& members, auto& implicitNets, const Symbol* at) {
        SLANG_ASSERT(at);
        at->indexInScope -= (uint32_t)members.size() + 1;
        for (auto net : implicitNets) {
            insertMember(net, at, false);
            at = net;
        }

        at->indexInScope += 1;
        for (auto member : members) {
            insertMember(member, at, true);
            at = member;
        }
    };

    const bool hasNonAnsiPorts = thisSym->kind == SymbolKind::InstanceBody &&
                                 thisSym->as<InstanceBodySymbol>().getDefinition().hasNonAnsiPorts;
    SmallVector<std::pair<const SyntaxNode*, const Symbol*>> nonAnsiPortDecls;
    PortDisciplines portDisciplines;
    if (needsPrepass || hasNonAnsiPorts) {
        for (auto symbol = firstMember; symbol; symbol = symbol->nextInScope) {
            if (symbol->kind != SymbolKind::DeferredMember)
                continue;

            ASTContext context(*this, LookupLocation::before(*symbol));
            auto& node = symbol->as<DeferredMemberSymbol>().node;
            switch (node.kind) {
                case SyntaxKind::UserDefinedNetDeclaration: {
                    SmallVector<const NetSymbol*> nets;
                    NetSymbol::fromSyntax(context, node.as<UserDefinedNetDeclarationSyntax>(),
                                          nets);
                    insertMembers(nets, symbol);
                    break;
                }
                case SyntaxKind::NetDeclaration: {
                    SmallVector<const NetSymbol*> nets;
                    NetSymbol::fromSyntax(*this, node.as<NetDeclarationSyntax>(), nets);
                    insertMembers(nets, symbol);
                    break;
                }
                case SyntaxKind::DataDeclaration:
                    handleDataDeclaration(context, node.as<DataDeclarationSyntax>(), symbol,
                                          nonAnsiPortDecls, portDisciplines);
                    break;
                case SyntaxKind::GroundDeclaration:
                    handleGroundDeclaration(node.as<GroundDeclarationSyntax>(), symbol);
                    break;
                case SyntaxKind::HierarchicalDisciplineDeclaration:
                    handleHierarchicalDiscipline(
                        node.as<HierarchicalDisciplineDeclarationSyntax>(), symbol,
                        portDisciplines);
                    break;
                case SyntaxKind::PortDeclaration:
                    if (hasNonAnsiPorts)
                        nonAnsiPortDecls.push_back({&node, symbol});
                    break;
                default:
                    break;
            }
        }
    }

    // Allow interfaces to implicitly declare extern methods for
    // exported subroutines that are only declared in modports.
    if (hasModportExports)
        handleExportedMethods();

    // If this is a class type or covergroup type being elaborated let it inherit
    // members from parent classes. Inherited members get inserted at the beginning
    // of the scope with an overridden index of zero so everything can reference them.
    auto inheritMemberCB = [this](const Symbol& member) {
        insertMember(&member, nullptr, false);
        member.indexInScope = SymbolIndex{0};
    };
    if (thisSym->kind == SymbolKind::ClassType)
        thisSym->as<ClassType>().inheritMembers(inheritMemberCB);
    else if (thisSym->kind == SymbolKind::CovergroupType)
        thisSym->as<CovergroupType>().inheritMembers(inheritMemberCB);

    // Go through deferred instances and elaborate them now.
    SmallVector<const ModuleDeclarationSyntax*> nestedDefs;
    SmallVector<Symbol*> unnamedGenblks;
    const Symbol* prev = nullptr;
    uint32_t constructIndex = 1;
    bool usedPorts = false;

    for (auto symbol = firstMember; symbol; symbol = symbol->nextInScope) {
        if (symbol->kind != SymbolKind::DeferredMember) {
            if (symbol->kind == SymbolKind::ForwardingTypedef) {
                // Ignore forwarding typedefs that have further linked
                // forward declarations. We only want to process each
                // named typedef once.
                auto& fts = symbol->as<ForwardingTypedefSymbol>();
                if (symbol->name.empty() || fts.getNextForwardDecl())
                    continue;

                // Try to do a lookup by name; if the program is well-formed we'll find the
                // corresponding full typedef. If we don't, issue an error.
                auto it = nameMap->find(symbol->name);
                SLANG_ASSERT(it != nameMap->end());

                if (it->second->kind == SymbolKind::TypeAlias)
                    it->second->as<TypeAliasType>().checkForwardDecls();
                else if (it->second->kind == SymbolKind::ClassType)
                    it->second->as<ClassType>().checkForwardDecls();
                else if (it->second->kind == SymbolKind::GenericClassDef)
                    it->second->as<GenericClassDefSymbol>().checkForwardDecls();
                else
                    addDiag(diag::UnresolvedForwardTypedef, symbol->location) << symbol->name;
            }

            prev = symbol;
            continue;
        }

        ASTContext context(*this, LookupLocation::before(*symbol));
        auto& member = symbol->as<DeferredMemberSymbol>();
        switch (member.node.kind) {
            case SyntaxKind::HierarchyInstantiation: {
                SmallVector<const Symbol*> instances;
                SmallVector<const Symbol*> implicitNets;
                InstanceSymbol::fromSyntax(compilation,
                                           member.node.as<HierarchyInstantiationSyntax>(), context,
                                           instances, implicitNets);
                insertMembersAndNets(instances, implicitNets, symbol);
                break;
            }
            case SyntaxKind::PrimitiveInstantiation: {
                SmallVector<const Symbol*> instances;
                SmallVector<const Symbol*> implicitNets;
                PrimitiveInstanceSymbol::fromSyntax(member.node.as<PrimitiveInstantiationSyntax>(),
                                                    context, instances, implicitNets);
                insertMembersAndNets(instances, implicitNets, symbol);
                break;
            }
            case SyntaxKind::CheckerInstantiation: {
                SmallVector<const Symbol*> instances;
                SmallVector<const Symbol*> implicitNets;
                CheckerInstanceSymbol::fromSyntax(member.node.as<CheckerInstantiationSyntax>(),
                                                  context, instances, implicitNets,
                                                  InstanceFlags::None);
                insertMembersAndNets(instances, implicitNets, symbol);
                break;
            }
            case SyntaxKind::IfGenerate: {
                SmallVector<GenerateBlockSymbol*> blocks;
                GenerateBlockSymbol::fromSyntax(compilation, member.node.as<IfGenerateSyntax>(),
                                                context, constructIndex, isUninstantiated(),
                                                blocks);
                constructIndex++;
                insertMembers(blocks, symbol);
                for (auto block : blocks) {
                    if (block->isUnnamed && !block->isUninstantiated)
                        unnamedGenblks.push_back(block);
                }
                break;
            }
            case SyntaxKind::CaseGenerate: {
                SmallVector<GenerateBlockSymbol*> blocks;
                GenerateBlockSymbol::fromSyntax(compilation, member.node.as<CaseGenerateSyntax>(),
                                                context, constructIndex, isUninstantiated(),
                                                blocks);
                constructIndex++;
                insertMembers(blocks, symbol);
                for (auto block : blocks) {
                    if (block->isUnnamed && !block->isUninstantiated)
                        unnamedGenblks.push_back(block);
                }
                break;
            }
            case SyntaxKind::LoopGenerate: {
                auto array = &GenerateBlockArraySymbol::fromSyntax(
                    compilation, member.node.as<LoopGenerateSyntax>(), symbol->getIndex(), context,
                    constructIndex);
                auto members = {array};
                insertMembers(members, symbol);
                if (array->isUnnamed)
                    unnamedGenblks.push_back(array);
                constructIndex++;
                break;
            }
            case SyntaxKind::GenerateBlock: {
                // This case is invalid according to the spec but the parser only issues a
                // warning since some existing code does this anyway.
                auto block = &GenerateBlockSymbol::fromSyntax(*this,
                                                              member.node.as<GenerateBlockSyntax>(),
                                                              constructIndex);
                auto members = {block};
                insertMembers(members, symbol);
                if (block->isUnnamed)
                    unnamedGenblks.push_back(block);
                constructIndex++;
                break;
            }
            case SyntaxKind::AnsiPortList:
            case SyntaxKind::NonAnsiPortList: {
                SmallVector<const Symbol*> ports;
                SmallVector<std::pair<Symbol*, const Symbol*>, 4> implicitMembers;
                PortSymbol::fromSyntax(member.node.as<PortListSyntax>(), *this, ports,
                                       implicitMembers, nonAnsiPortDecls);
                insertMembers(ports, symbol);

                for (auto [implicitMember, insertionPoint] : implicitMembers)
                    insertMember(implicitMember, insertionPoint, false);

                // SVMake VAMS FRONT-2: `ddiscrete q;` for a port declared as `output reg q;`.
                for (auto& line : portDisciplines.lines) {
                    if (!attachDiscipline(*line.discipline, *line.decl, *line.type, line.index)) {
                        addDiag(diag::Redefinition, line.decl->name.range())
                            << line.decl->name.valueText();
                    }
                }

                // Let the instance know its list of ports. This is kind of annoying because it
                // inverts the dependency tree but it's better than giving all symbols a virtual
                // method just for this.
                asSymbol().as<InstanceBodySymbol>().setPorts(ports.copy(compilation));
                usedPorts = true;
                break;
            }
            case SyntaxKind::ContinuousAssign: {
                SmallVector<const Symbol*> symbols;
                SmallVector<const Symbol*> implicitNets;
                ContinuousAssignSymbol::fromSyntax(compilation,
                                                   member.node.as<ContinuousAssignSyntax>(),
                                                   context, symbols, implicitNets);
                insertMembersAndNets(symbols, implicitNets, symbol);
                break;
            }
            case SyntaxKind::ModportDeclaration: {
                SmallVector<const ModportSymbol*> results;
                ModportSymbol::fromSyntax(context, member.node.as<ModportDeclarationSyntax>(),
                                          results);
                insertMembers(results, symbol);
                break;
            }
            case SyntaxKind::ClockingItem: {
                SmallVector<const ClockVarSymbol*> vars;
                ClockVarSymbol::fromSyntax(*this, member.node.as<ClockingItemSyntax>(), vars);
                insertMembers(vars, symbol);
                break;
            }
            case SyntaxKind::DefaultClockingReference: {
                // No symbol to create here; instead, try to look up the clocking block
                // and register it as a default.
                compilation.noteDefaultClocking(context,
                                                member.node.as<DefaultClockingReferenceSyntax>());
                break;
            }
            case SyntaxKind::DefaultDisableDeclaration: {
                // No symbol to create here; instead, bind the expression and hand it
                // off to the compilation for tracking.
                auto& expr = Expression::bind(
                    *member.node.as<DefaultDisableDeclarationSyntax>().expr, context);

                if (!expr.bad()) {
                    if (!expr.type->isVoid())
                        context.requireBooleanConvertible(expr);

                    compilation.noteDefaultDisable(*this, expr);
                }
                break;
            }
            case SyntaxKind::PortDeclaration:
                // If this is a non-ansi module then there's no problem.
                if (hasNonAnsiPorts)
                    break;

                // Otherwise, there's a problem. Choose the error
                // based on whether we have any ports at all or not.
                if (usedPorts) {
                    addDiag(diag::PortDeclInANSIModule, member.node.sourceRange());
                }
                else {
                    for (auto decl : member.node.as<PortDeclarationSyntax>().declarators) {
                        // We'll report an error for just the first decl in each syntax entry,
                        // because it should be clear to the user that there aren't any ports
                        // at all in the module header.
                        auto name = decl->name.valueText();
                        if (!name.empty()) {
                            addDiag(diag::UnusedPortDecl, decl->sourceRange()) << name;
                            break;
                        }
                    }
                }
                break;
            case SyntaxKind::ModuleDeclaration:
            case SyntaxKind::ProgramDeclaration:
                // These have to wait until we've seen all instantiations.
                nestedDefs.push_back(&member.node.as<ModuleDeclarationSyntax>());
                break;
            case SyntaxKind::SpecifyBlock: {
                SmallVector<const Symbol*> implicitSymbols;
                auto& specify = SpecifyBlockSymbol::fromSyntax(*this,
                                                               member.node.as<SpecifyBlockSyntax>(),
                                                               implicitSymbols);

                auto members = {&specify};
                insertMembersAndNets(members, implicitSymbols, symbol);
                break;
            }
            case SyntaxKind::CoverCross: {
                SmallVector<const Symbol*> implicitMembers;
                auto& cross = CoverCrossSymbol::fromSyntax(*this,
                                                           member.node.as<CoverCrossSyntax>(),
                                                           implicitMembers);
                auto members = {&cross};
                insertMembersAndNets(members, implicitMembers, symbol);
                cross.addBody(member.node.as<CoverCrossSyntax>(), *this);
                break;
            }
            case SyntaxKind::NetAlias: {
                SmallVector<const Symbol*> implicitNets;
                auto& alias = NetAliasSymbol::fromSyntax(context, member.node.as<NetAliasSyntax>(),
                                                         implicitNets);
                auto members = {&alias};
                insertMembersAndNets(members, implicitNets, symbol);
                break;
            }
            case SyntaxKind::ClassMethodDeclaration: {
                auto subroutine = SubroutineSymbol::fromSyntax(
                    compilation, member.node.as<ClassMethodDeclarationSyntax>(), *this);
                if (subroutine) {
                    auto members = {subroutine};
                    insertMembers(members, symbol);
                }
                break;
            }
            case SyntaxKind::ClassMethodPrototype: {
                auto& proto = MethodPrototypeSymbol::fromSyntax(
                    *this, member.node.as<ClassMethodPrototypeSyntax>());
                auto members = {&proto};
                insertMembers(members, symbol);
                break;
            }
            case SyntaxKind::UserDefinedNetDeclaration:
            case SyntaxKind::NetDeclaration:
            case SyntaxKind::DataDeclaration:
            case SyntaxKind::GroundDeclaration:
                // Already handled above.
                break;
            case SyntaxKind::BindDirective:
                compilation.noteBindDirective(member.node.as<BindDirectiveSyntax>(), *this);
                break;
            case SyntaxKind::HierarchicalDisciplineDeclaration:
                compilation.noteHierarchicalDiscipline(
                    member.node.as<HierarchicalDisciplineDeclarationSyntax>(), *this);
                break;
            case SyntaxKind::ClockingDeclaration: {
                auto members = {&ClockingBlockSymbol::fromSyntax(
                    *this, member.node.as<ClockingDeclarationSyntax>())};
                insertMembers(members, symbol);
                break;
            }
            default:
                SLANG_UNREACHABLE;
        }

        // Unlink the deferred member from the list. We don't need it anymore.
        if (prev)
            prev->nextInScope = symbol->nextInScope;
        else
            firstMember = symbol->nextInScope;

        if (lastMember == symbol) {
            lastMember = symbol->nextInScope;
            if (!lastMember)
                lastMember = prev;
        }
    }

    for (auto symbol : unnamedGenblks) {
        auto updateName = [&](Symbol* symbol, const std::string& externalName) {
            auto span = compilation.copyFrom(
                std::span<const char>(externalName.data(), externalName.size()));
            symbol->name = std::string_view(span.data(), span.size());

            auto [it, inserted] = nameMap->emplace(symbol->name, symbol);
            SLANG_ASSERT(inserted);
        };

        if (auto block = symbol->as_if<GenerateBlockSymbol>())
            updateName(block, block->getExternalName());
        else if (auto array = symbol->as_if<GenerateBlockArraySymbol>())
            updateName(array, array->getExternalName());
    }

    // If there are nested definitions, go back through and find ones that
    // need to be implicitly instantiated.
    for (auto node : nestedDefs)
        handleNestedDefinition(*node);

    if (thisSym->kind == SymbolKind::StatementBlock) {
        // Allow statement blocks containing variables to include them in their member
        // list before allowing anyone else to access the contained statements.
        const Symbol* at = nullptr;
        thisSym->as<StatementBlockSymbol>().elaborateVariables([this, &at](const Symbol& member) {
            insertMember(&member, at, false);
            at = &member;
        });
    }
    else if (thisSym->kind == SymbolKind::InstanceBody) {
        // Allow instances to perform post-elaboration finalization.
        thisSym->as<InstanceBodySymbol>().finishElaboration(
            [this](const Symbol& member) { insertMember(&member, lastMember, true); });
    }

    if (thisSym->kind == SymbolKind::StatementBlock || thisSym->kind == SymbolKind::Subroutine)
        ParameterSymbolBase::applyDefParams(*this);

    // SVMake VAMS CONN-1: a declaration elsewhere can name the nets of this scope. Every member
    // exists now, implicit nets as well, and nothing has been bound to them yet.
    if (compilation.hasDisciplineOverrides())
        applyDisciplineOverrides();

    SLANG_ASSERT(!needsElaboration);
    if (thisSym->kind == SymbolKind::InstanceBody && TimeTrace::isEnabled())
        TimeTrace::endTrace();
}

NetSymbol* Scope::createDisciplineNet(const DisciplineSymbol& discipline,
                                      const DeclaratorSyntax& decl,
                                      const ImplicitTypeSyntax& typeSyntax) const {
    // SVMake VAMS P0.1: a net of the scope's default net type whose declared type is implicit
    // (logic, with the declaration's packed range when it has one).
    auto net = compilation.emplace<NetSymbol>(decl.name.valueText(), decl.name.location(),
                                              getDefaultNetType());
    net->setDeclaredType(typeSyntax);
    net->discipline = &discipline;

    // Nodeset initializers (`electrical a = 5.0;`, 3.6.3.2) are P1: reported, and not bound
    // as a digital initializer.
    if (decl.initializer) {
        addDiag(diag::VamsNotSupported, decl.initializer->sourceRange())
            << "net discipline initializers (nodesets)"sv;
        net->setSyntax(decl);
        net->getDeclaredType()->setDimensionSyntax(decl.dimensions);
    }
    else {
        net->setFromDeclarator(decl);
    }
    return net;
}

bool Scope::isTypedPort(std::string_view name, PortDisciplines& ports) const {
    if (thisSym->kind != SymbolKind::InstanceBody ||
        !thisSym->as<InstanceBodySymbol>().getDefinition().hasNonAnsiPorts) {
        return false;
    }

    if (!ports.typedPorts) {
        auto& names = ports.typedPorts.emplace();
        for (auto symbol = firstMember; symbol; symbol = symbol->nextInScope) {
            if (symbol->kind != SymbolKind::DeferredMember)
                continue;

            auto decl = symbol->as<DeferredMemberSymbol>().node.as_if<PortDeclarationSyntax>();
            if (!decl)
                continue;

            bool typed = false;
            if (auto var = decl->header->as_if<VariablePortHeaderSyntax>()) {
                typed = var->varKeyword || (var->dataType->kind != SyntaxKind::ImplicitType &&
                                            !DisciplineType::split(*this, *var->dataType).discipline);
            }
            else if (decl->header->kind == SyntaxKind::NetPortHeader) {
                typed = true;
            }

            if (typed) {
                for (auto declarator : decl->declarators)
                    names.emplace(declarator->name.valueText());
            }
        }
    }
    return ports.typedPorts->contains(name);
}

bool Scope::attachDiscipline(const DisciplineSymbol& discipline, const DeclaratorSyntax& decl,
                             const ImplicitTypeSyntax& type, SymbolIndex index) const {
    // VAMS-2023 3.6.3: "disciplines of nets and regs". The declaration of a net, a variable or a
    // port and the one of its discipline can stand in either order (6.5.2.2). Only a member of
    // this very scope counts: in a generate block the line declares a net of its own.
    if (thisSym->kind != SymbolKind::InstanceBody && thisSym->kind != SymbolKind::GenerateBlock)
        return false;

    auto symbol = find(decl.name.valueText());
    if (!symbol || (symbol->kind != SymbolKind::Net && symbol->kind != SymbolKind::Variable))
        return false;

    auto& value = symbol->as<ValueSymbol>();
    if (auto current = compilation.getDisciplineOf(value)) {
        // The same line twice is a plain redefinition.
        if (current == &discipline)
            return false;

        auto& diag = addDiag(diag::DisciplineConflict, decl.name.range());
        diag << value.name << current->name << discipline.name;
        diag.addNote(diag::NoteDeclarationHere, value.location);
        return true;
    }

    if (decl.initializer) {
        addDiag(diag::VamsNotSupported, decl.initializer->sourceRange())
            << "net discipline initializers (nodesets)"sv;
    }
    if (!decl.dimensions.empty())
        addDiag(diag::VamsNotSupported, decl.dimensions.sourceRange()) << "discipline of an array"sv;

    // Lookups between the two lines have to find the symbol, as for a port and its net.
    if (uint32_t(value.getIndex()) > uint32_t(index)) {
        auto& mut = const_cast<ValueSymbol&>(value);
        mut.getDeclaredType()->setOverrideIndex(value.getIndex());
        mut.setIndex(index);
    }

    compilation.setDiscipline({this, &value, &discipline, decl.name.range(), &type, index});
    return true;
}

void Scope::handleHierarchicalDiscipline(const HierarchicalDisciplineDeclarationSyntax& syntax,
                                         const Symbol*& insertionPoint,
                                         PortDisciplines& portDisciplines) const {
    // SVMake VAMS CONN-1: `electrical a, top.u.n;` (VAMS-2023 3.10). The names of this scope are
    // declared here, the others are resolved before the design is elaborated.
    auto name = syntax.discipline.valueText();
    auto discipline = compilation.getDiscipline(name);
    if (!discipline) {
        addDiag(diag::UnknownDiscipline, syntax.discipline.range()) << name;
        return;
    }
    if (!syntax.dimensions.empty()) {
        addDiag(diag::VamsNotSupported, syntax.dimensions.sourceRange())
            << "range in an out-of-module discipline declaration"sv;
        return;
    }

    SmallVector<const DeclaratorSyntax*> declarators;
    for (auto item : syntax.names) {
        if (auto decl = item->as_if<DeclaratorSyntax>())
            declarators.push_back(decl);
    }
    declareDisciplineNets(*discipline, declarators,
                          compilation.createEmptyTypeSyntax(syntax.discipline.location()),
                          syntax.attributes, insertionPoint, portDisciplines);
}

void Scope::declareDisciplineNets(const DisciplineSymbol& discipline,
                                  std::span<const DeclaratorSyntax* const> declarators,
                                  const ImplicitTypeSyntax& type,
                                  std::span<const AttributeInstanceSyntax* const> attributes,
                                  const Symbol*& insertionPoint,
                                  PortDisciplines& portDisciplines) const {
    insertionPoint->indexInScope -= (uint32_t)declarators.size();
    for (auto decl : declarators) {
        auto index = SymbolIndex(uint32_t(insertionPoint->indexInScope) + 1);
        if (attachDiscipline(discipline, *decl, type, index))
            continue;

        if (auto declName = decl->name.valueText();
            !find(declName) && isTypedPort(declName, portDisciplines)) {
            portDisciplines.lines.push_back({&discipline, decl, &type, index});
            continue;
        }

        auto net = createDisciplineNet(discipline, *decl, type);
        net->setAttributes(*this, attributes);
        insertMember(net, insertionPoint, true);
        insertionPoint = net;
    }
}

const HierarchyOverrideNode* Scope::getDisciplineOverrides() const {
    if (!compilation.hasDisciplineOverrides())
        return nullptr;

    for (auto scope = this;;) {
        auto& sym = scope->asSymbol();
        if (sym.kind == SymbolKind::InstanceBody)
            break;

        // Nothing below a checker or outside of an instance can be named.
        auto parent = sym.getParentScope();
        if ((sym.kind != SymbolKind::GenerateBlock && sym.kind != SymbolKind::GenerateBlockArray) ||
            !parent) {
            return nullptr;
        }
        scope = parent;
    }

    auto node = HierarchyOverrideNode::find(*this);
    return node && !node->disciplines.empty() ? node : nullptr;
}

void Scope::applyDisciplineOverrides() const {
    auto node = getDisciplineOverrides();
    if (!node)
        return;

    for (auto& [name, item] : node->disciplines) {
        auto symbol = find(name);
        if (!symbol || (symbol->kind != SymbolKind::Net && symbol->kind != SymbolKind::Variable))
            continue;

        // One from another module takes precedence over a declaration in this scope (VAMS-2023
        // 3.10). One from this module has the same level: two different ones are an error.
        auto& value = symbol->as<ValueSymbol>();
        auto plain = compilation.plainDisciplines
                         .try_emplace(&value, compilation.getDisciplineOf(value))
                         .first->second;
        if (item.isLocal && plain)
            continue;

        auto discipline = compilation.getDiscipline(item.syntax->discipline.valueText());
        if (discipline && compilation.getDisciplineOf(value) != discipline) {
            compilation.setDiscipline(
                {this, &value, discipline, item.name->sourceRange(), nullptr, value.getIndex()});
        }
    }
}

void Scope::handleGroundDeclaration(const GroundDeclarationSyntax& syntax,
                                    const Symbol*& insertionPoint) const {
    // SVMake VAMS P0.1: ground [ discipline_identifier ] [ range ] list_of_net_identifiers ;
    // (VAMS-2023 3.6.4). Without a discipline each name must be a net already declared with a
    // continuous discipline; with one, the nets are declared here.
    const DisciplineSymbol* discipline = nullptr;
    if (auto dname = syntax.discipline.valueText(); !dname.empty()) {
        discipline = compilation.getDiscipline(dname);
        if (!discipline) {
            addDiag(diag::UnknownDiscipline, syntax.discipline.range()) << dname;
            return;
        }
        if (!syntax.dimensions.empty()) {
            addDiag(diag::VamsNotSupported, syntax.dimensions.sourceRange())
                << "vector ground declarations"sv;
        }

        insertionPoint->indexInScope -= (uint32_t)syntax.declarators.size();
        auto& typeSyntax = compilation.createEmptyTypeSyntax(syntax.keyword.location());
        for (auto decl : syntax.declarators) {
            auto net = createDisciplineNet(*discipline, *decl, typeSyntax);
            net->setAttributes(*this, syntax.attributes);
            if (discipline->isContinuous())
                net->isGround = true;
            else
                addDiag(diag::GroundNotContinuous, decl->name.range()) << net->name;
            insertMember(net, insertionPoint, true);
            insertionPoint = net;
        }
        return;
    }

    for (auto decl : syntax.declarators) {
        auto name = decl->name.valueText();
        if (name.empty())
            continue;

        auto sym = find(name);
        if (!sym) {
            addDiag(diag::UndeclaredIdentifier, decl->name.range()) << name;
            continue;
        }

        // A declaration in another module (3.10) can be the one that gives the discipline.
        const DisciplineSymbol* netDiscipline = nullptr;
        if (sym->kind == SymbolKind::Net) {
            netDiscipline = sym->as<NetSymbol>().discipline;
            if (auto node = getDisciplineOverrides()) {
                if (auto it = node->disciplines.find(name); it != node->disciplines.end())
                    netDiscipline = compilation.getDiscipline(
                        it->second.syntax->discipline.valueText());
            }
        }

        if (!netDiscipline || !netDiscipline->isContinuous()) {
            addDiag(diag::GroundNotContinuous, decl->name.range()) << name;
            continue;
        }
        sym->as<NetSymbol>().isGround = true;
    }
}

void Scope::handleDataDeclaration(
    const ASTContext& context, const DataDeclarationSyntax& syntax, const Symbol*& insertionPoint,
    SmallVector<std::pair<const SyntaxNode*, const Symbol*>>& nonAnsiPortDecls,
    PortDisciplines& portDisciplines) const {

    auto insertMembers = [this, &insertionPoint](auto& members) {
        SLANG_ASSERT(insertionPoint);
        insertionPoint->indexInScope -= (uint32_t)members.size();
        for (auto member : members) {
            insertMember(member, insertionPoint, true);
            insertionPoint = member;
        }
    };

    // Try to look up the named type.
    auto& namedType = syntax.type->as<NamedTypeSyntax>();
    std::string_view name = getIdentifierName(namedType);
    auto symbol = Lookup::unqualified(*this, name);

    // SVMake VAMS P0.1: in Verilog-AMS source, a discipline name declares nets of that
    // discipline (VAMS-2023 3.6.3). A local symbol of the same name wins.
    if (auto split = symbol ? DisciplineType{} : DisciplineType::split(*this, namedType);
        split.discipline) {

        // 3.13.3: a net can not be declared local to a block.
        if (thisSym->kind == SymbolKind::StatementBlock)
            addDiag(diag::NetDeclaredInBlock, syntax.sourceRange());

        SmallVector<const DeclaratorSyntax*> declarators;
        for (auto decl : syntax.declarators)
            declarators.push_back(decl);
        declareDisciplineNets(*split.discipline, declarators, *split.type, syntax.attributes,
                              insertionPoint, portDisciplines);
        return;
    }

    // If we find a net type, this is actually one or more net symbols.
    if (symbol && symbol->kind == SymbolKind::NetType) {
        auto& netType = symbol->as<NetType>();
        insertionPoint->indexInScope -= (uint32_t)syntax.declarators.size();
        for (auto decl : syntax.declarators) {
            auto net = compilation.emplace<NetSymbol>(decl->name.valueText(), decl->name.location(),
                                                      netType);
            net->setFromDeclarator(*decl);
            net->setAttributes(*this, syntax.attributes);
            insertMember(net, insertionPoint, true);
            insertionPoint = net;
        }

        // Make sure we're not declared within a checker.
        const Scope* currScope = this;
        do {
            auto& sym = currScope->asSymbol();
            if (sym.kind == SymbolKind::InstanceBody)
                break;

            if (sym.kind == SymbolKind::CheckerInstanceBody) {
                addDiag(diag::NotAllowedInChecker, syntax.sourceRange());
                break;
            }

            currScope = sym.getParentScope();
        } while (currScope);

        return;
    }

    if (!symbol && namedType.name->kind == SyntaxKind::IdentifierName) {
        auto def = compilation.tryGetDefinition(name, *this).definition;
        if (def && def->kind == SymbolKind::Definition) {
            auto& defSym = def->as<DefinitionSymbol>();
            if (defSym.definitionKind == DefinitionKind::Interface &&
                thisSym->kind == SymbolKind::InstanceBody &&
                thisSym->as<InstanceBodySymbol>().getDefinition().hasNonAnsiPorts) {
                // If we're in an instance and have non-ansi ports then assume that this is
                // a non-ansi interface port definition.
                nonAnsiPortDecls.push_back({&syntax, insertionPoint});
                return;
            }

            // If we made it this far it's probably a malformed instantiation -- the user forgot
            // to include the parentheses. Let's just treat it like an instantiation instead, as
            // long as there are no decl initializers (which would never look like an
            // instantiation).
            if (std::ranges::none_of(syntax.declarators,
                                     [](auto decl) { return decl->initializer != nullptr; })) {
                SmallVector<const Symbol*> instances;
                InstanceSymbol::fromFixupSyntax(compilation, defSym, syntax, context, instances);
                insertMembers(instances);
                return;
            }
        }
    }

    // Otherwise it's just a normal variable declaration.
    SmallVector<VariableSymbol*> symbols;
    VariableSymbol::fromSyntax(compilation, syntax, *this, /* isCheckerFreeVar */ false, symbols);
    insertMembers(symbols);
}

namespace {

// Elaborates the generate blocks that are taken, so that the instances in them are counted.
void elaborateTakenBlocks(const Scope& scope) {
    for (auto& member : scope.members()) {
        if (auto block = member.as_if<GenerateBlockSymbol>(); block && !block->isUninstantiated)
            elaborateTakenBlocks(*block);
        else if (auto array = member.as_if<GenerateBlockArraySymbol>())
            elaborateTakenBlocks(*array);
    }
}

// Looks for explicit instantiations of a given (nested) module name.
struct NestedInstantiationFinder : public SyntaxVisitor<NestedInstantiationFinder> {
    std::string_view name;
    bool found = false;

    explicit NestedInstantiationFinder(std::string_view name) : name(name) {}

    void handle(const HierarchyInstantiationSyntax& syntax) {
        if (syntax.type.valueText() == name)
            found = true;
    }

    // `n #1 q();` parses as a primitive with a delay, and names a module when
    // bare value parameter assignments are allowed.
    void handle(const PrimitiveInstantiationSyntax& syntax) {
        if (syntax.type.kind == TokenKind::Identifier && syntax.type.valueText() == name)
            found = true;
    }

    // In a module that declares a nested module of that name itself, the name means
    // that one and not ours.
    void handle(const ModuleDeclarationSyntax& syntax) {
        for (auto member : syntax.members) {
            if (auto decl = member->as_if<ModuleDeclarationSyntax>();
                decl && decl->header->name.valueText() == name) {
                return;
            }
        }
        visitDefault(syntax);
    }

    // Don't descend into things that can't contain instantiations.
    void handle(const ExpressionSyntax&) {}
    void handle(const StatementSyntax&) {}
};

// Finds a bind directive in the scope, or in a generate block below it that is taken, that
// instantiates the given nested definition. The instance goes elsewhere, where nothing may have
// been elaborated yet. The name is looked up where the directive stands [23.11], so it has to
// come to this very definition.
bool isBoundFrom(const Scope& scope, const SyntaxNode& syntax, const DefinitionSymbol& def) {
    if (syntax.kind == SyntaxKind::BindDirective) {
        Token type;
        auto& instantiation = *syntax.as<BindDirectiveSyntax>().instantiation;
        if (instantiation.kind == SyntaxKind::HierarchyInstantiation)
            type = instantiation.as<HierarchyInstantiationSyntax>().type;
        else if (instantiation.kind == SyntaxKind::PrimitiveInstantiation)
            type = instantiation.as<PrimitiveInstantiationSyntax>().type;

        return type.kind == TokenKind::Identifier && type.valueText() == def.name &&
               scope.getCompilation().tryGetDefinition(def.name, scope).definition == &def;
    }

    auto anyOf = [&](auto& members) {
        return std::ranges::any_of(members, [&](const MemberSyntax* member) {
            // Blocks inside are found as members of the scope, if they are taken.
            return (member->kind == SyntaxKind::BindDirective ||
                    member->kind == SyntaxKind::GenerateRegion) &&
                   isBoundFrom(scope, *member, def);
        });
    };
    switch (syntax.kind) {
        case SyntaxKind::GenerateBlock:
            return anyOf(syntax.as<GenerateBlockSyntax>().members);
        case SyntaxKind::GenerateRegion:
            return anyOf(syntax.as<GenerateRegionSyntax>().members);
        case SyntaxKind::ModuleDeclaration:
        case SyntaxKind::InterfaceDeclaration:
        case SyntaxKind::ProgramDeclaration:
            return anyOf(syntax.as<ModuleDeclarationSyntax>().members);
        default:
            return false;
    }
}

bool isBoundFromTakenBlock(const Scope& scope, const DefinitionSymbol& def) {
    for (auto& member : scope.members()) {
        if (auto block = member.as_if<GenerateBlockSymbol>(); block && !block->isUninstantiated) {
            auto syntax = block->getSyntax();
            if ((syntax && isBoundFrom(*block, *syntax, def)) || isBoundFromTakenBlock(*block, def))
                return true;
        }
        else if (auto array = member.as_if<GenerateBlockArraySymbol>()) {
            if (isBoundFromTakenBlock(*array, def))
                return true;
        }
    }
    return false;
}

} // namespace

void Scope::handleNestedDefinition(const ModuleDeclarationSyntax& syntax) const {
    // We implicitly instantiate this definition if it has no ports
    // and hasn't been instantiated elsewhere [23.4] [24.3].
    auto& header = *syntax.header;
    if (header.ports) {
        if (header.ports->kind == SyntaxKind::AnsiPortList) {
            if (!header.ports->as<AnsiPortListSyntax>().ports.empty())
                return;
        }
        else if (header.ports->kind == SyntaxKind::NonAnsiPortList) {
            if (!header.ports->as<NonAnsiPortListSyntax>().ports.empty())
                return;
        }
        else {
            return;
        }
    }

    auto def = compilation.getDefinition(*this, syntax);
    if (!def || def->getInstanceCount() > 0)
        return;

    // A definition with a parameter that has no default
    // is never implicitly instantiated [6.20.1].
    for (auto& param : def->parameters) {
        if (!param.hasDefault())
            return;
    }

    // The definition may also be explicitly instantiated somewhere that hasn't been
    // elaborated yet [23.4]. In a generate block that counts only when the block is
    // taken (SVMake probe round 102): one that isn't creates no instance.
    elaborateTakenBlocks(*this);
    if (def->getInstanceCount() > 0)
        return;

    // A bind directive instantiates it explicitly too, wherever its target is (SVMake K-5127).
    if (auto bodySyntax = thisSym->getSyntax();
        (bodySyntax && isBoundFrom(*this, *bodySyntax, *def)) || isBoundFromTakenBlock(*this, *def)) {
        return;
    }

    // For a sibling nested module look through the syntax of the enclosing module.
    for (auto parent = syntax.parent; parent; parent = parent->parent) {
        if (parent->kind == SyntaxKind::ModuleDeclaration ||
            parent->kind == SyntaxKind::InterfaceDeclaration ||
            parent->kind == SyntaxKind::ProgramDeclaration) {
            NestedInstantiationFinder finder(def->name);
            for (auto member : parent->as<ModuleDeclarationSyntax>().members) {
                if (member != &syntax && (member->kind == SyntaxKind::ModuleDeclaration ||
                                          member->kind == SyntaxKind::HierarchyInstantiation)) {
                    member->visit(finder);
                }
            }

            if (finder.found)
                return;
            break;
        }
    }

    auto& inst = InstanceSymbol::createDefaultNested(*this, syntax);
    insertMember(&inst, lastMember, /* incrementIndex */ true);
}

void Scope::handleExportedMethods() const {
    SmallSet<std::string_view, 4> waitingForImport;
    SmallMap<std::string_view, const ModportSubroutinePortSyntax*, 4> foundImports;

    auto create = [&](const ModportSubroutinePortSyntax& syntax) {
        auto& symbol = MethodPrototypeSymbol::implicitExtern(*this, syntax);
        insertMember(&symbol, nullptr, true);
    };

    for (auto symbol = firstMember; symbol; symbol = symbol->nextInScope) {
        if (symbol->kind != SymbolKind::DeferredMember)
            continue;

        auto& node = symbol->as<DeferredMemberSymbol>().node;
        if (node.kind != SyntaxKind::ModportDeclaration)
            continue;

        for (auto item : node.as<ModportDeclarationSyntax>().items) {
            for (auto port : item->ports->ports) {
                if (port->kind != SyntaxKind::ModportSubroutinePortList)
                    continue;

                auto& portList = port->as<ModportSubroutinePortListSyntax>();
                bool isExport = portList.importExport.kind == TokenKind::ExportKeyword;

                for (auto subPort : portList.ports) {
                    switch (subPort->kind) {
                        case SyntaxKind::ModportNamedPort: {
                            // A simple named export is not enough to create a
                            // new extern prototype, but if an import has already
                            // declared it for us then we can take details from that.
                            // Otherwise remember it in case we see an import for it later.
                            if (isExport) {
                                auto& mnps = subPort->as<ModportNamedPortSyntax>();
                                auto name = mnps.name.valueText();
                                if (name.empty() || nameMap->find(name) != nameMap->end())
                                    break;

                                if (auto it = foundImports.find(name); it != foundImports.end())
                                    create(*it->second);
                                else
                                    waitingForImport.emplace(name);
                            }
                            break;
                        }
                        case SyntaxKind::ModportSubroutinePort: {
                            // If this is an export, see if this should create an implicit
                            // extern prototype. If it's an import then see if a previous
                            // export is waiting for it to be declared.
                            auto& msps = subPort->as<ModportSubroutinePortSyntax>();
                            auto name = msps.prototype->name->getLastToken().valueText();
                            if (name.empty() || nameMap->find(name) != nameMap->end())
                                break;

                            if (isExport) {
                                create(msps);
                            }
                            else {
                                if (waitingForImport.find(name) != waitingForImport.end())
                                    create(msps);
                                else
                                    foundImports.emplace(name, &msps);
                            }
                            break;
                        }
                        default:
                            SLANG_UNREACHABLE;
                    }
                }
            }
        }
    }
}

void Scope::addWildcardImport(const PackageImportItemSyntax& item,
                              std::span<const AttributeInstanceSyntax* const> attributes) {
    if (importData) {
        // Check for redundant import statements.
        for (auto import : importData->wildcardImports) {
            if (import->packageName == item.package.valueText()) {
                if (!import->packageName.empty()) {
                    auto& diag = addDiag(diag::DuplicateImport, item.item.location());
                    diag.addNote(diag::NotePreviousDefinition, import->location);
                }
                return;
            }
        }
    }

    auto import = compilation.emplace<WildcardImportSymbol>(item.package.valueText(),
                                                            item.item.location());

    import->setSyntax(item);
    import->setAttributes(*this, attributes);
    addMember(*import);
    addWildcardImport(*import);
}

void Scope::addWildcardImport(const WildcardImportSymbol& item) {
    if (!importData)
        importData = compilation.allocWildcardImportData();
    importData->wildcardImports.push_back(&item);
}

static std::string_view getIdentifierName(const NamedTypeSyntax& syntax) {
    if (syntax.name->kind == SyntaxKind::IdentifierName)
        return syntax.name->as<IdentifierNameSyntax>().identifier.valueText();

    if (syntax.name->kind == SyntaxKind::ClassName)
        return syntax.name->as<ClassNameSyntax>().identifier.valueText();

    return ""sv;
}

static size_t countGenMembers(const SyntaxNode& syntax) {
    switch (syntax.kind) {
        case SyntaxKind::IfGenerate: {
            auto& ifGen = syntax.as<IfGenerateSyntax>();
            size_t count = countGenMembers(*ifGen.block);
            if (ifGen.elseClause)
                count += countGenMembers(*ifGen.elseClause->clause);

            return count;
        }
        case SyntaxKind::CaseGenerate: {
            auto& caseGen = syntax.as<CaseGenerateSyntax>();
            size_t count = 0;
            for (auto item : caseGen.items) {
                switch (item->kind) {
                    case SyntaxKind::StandardCaseItem:
                        count += countGenMembers(*item->as<StandardCaseItemSyntax>().clause);
                        break;
                    case SyntaxKind::DefaultCaseItem:
                        count += countGenMembers(*item->as<DefaultCaseItemSyntax>().clause);
                        break;
                    default:
                        SLANG_UNREACHABLE;
                }
            }
            return count;
        }
        default: {
            return 1;
        }
    }
}

static size_t countMembers(const SyntaxNode& syntax) {
    // Note that the +1s on some of these are to make a slot for implicit
    // nets that get created to live.
    switch (syntax.kind) {
        case SyntaxKind::HierarchyInstantiation:
            return syntax.as<HierarchyInstantiationSyntax>().instances.size() + 1;
        case SyntaxKind::PrimitiveInstantiation:
            return syntax.as<PrimitiveInstantiationSyntax>().instances.size() + 1;
        case SyntaxKind::CheckerInstantiation:
            return syntax.as<CheckerInstantiationSyntax>().instances.size() + 1;
        case SyntaxKind::ContinuousAssign:
            return syntax.as<ContinuousAssignSyntax>().assignments.size() + 1;
        case SyntaxKind::AnsiPortList:
            return syntax.as<AnsiPortListSyntax>().ports.size();
        case SyntaxKind::NonAnsiPortList:
            return syntax.as<NonAnsiPortListSyntax>().ports.size();
        case SyntaxKind::ModportDeclaration:
            return syntax.as<ModportDeclarationSyntax>().items.size();
        case SyntaxKind::DataDeclaration:
            return syntax.as<DataDeclarationSyntax>().declarators.size();
        case SyntaxKind::UserDefinedNetDeclaration:
            return syntax.as<UserDefinedNetDeclarationSyntax>().declarators.size();
        case SyntaxKind::NetDeclaration:
            return syntax.as<NetDeclarationSyntax>().declarators.size();
        case SyntaxKind::GroundDeclaration:
            return syntax.as<GroundDeclarationSyntax>().declarators.size();
        case SyntaxKind::HierarchicalDisciplineDeclaration:
            // At most: only the names of this scope get a net.
            return syntax.as<HierarchicalDisciplineDeclarationSyntax>().names.size();
        case SyntaxKind::PortDeclaration:
            return syntax.as<PortDeclarationSyntax>().declarators.size();
        case SyntaxKind::ClockingItem:
            return syntax.as<ClockingItemSyntax>().decls.size();
        case SyntaxKind::IfGenerate:
        case SyntaxKind::CaseGenerate:
            return countGenMembers(syntax);
        case SyntaxKind::BindDirective:
        case SyntaxKind::LoopGenerate:
        case SyntaxKind::GenerateBlock:
        case SyntaxKind::DefaultClockingReference:
        case SyntaxKind::DefaultDisableDeclaration:
        case SyntaxKind::ModuleDeclaration:
        case SyntaxKind::ProgramDeclaration:
        case SyntaxKind::ClassMethodDeclaration:
        case SyntaxKind::ClassMethodPrototype:
        case SyntaxKind::ClockingDeclaration:
            return 1;
        case SyntaxKind::SpecifyBlock:
        case SyntaxKind::CoverCross:
        case SyntaxKind::NetAlias:
            return 2;
        default:
            SLANG_UNREACHABLE;
    }
}

static bool declaresModportExports(const ModportDeclarationSyntax& syntax) {
    for (auto item : syntax.items) {
        for (auto port : item->ports->ports) {
            if (port->kind == SyntaxKind::ModportSubroutinePortList) {
                auto& portList = port->as<ModportSubroutinePortListSyntax>();
                if (portList.importExport.kind == TokenKind::ExportKeyword)
                    return true;
            }
        }
    }
    return false;
}

} // namespace slang::ast
