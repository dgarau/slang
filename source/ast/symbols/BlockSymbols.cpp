//------------------------------------------------------------------------------
// BlockSymbols.cpp
// Contains block-related hierarchy symbol definitions
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "slang/ast/symbols/BlockSymbols.h"

#include "slang/ast/ASTSerializer.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Lookup.h"
#include "slang/ast/Symbol.h"
#include "slang/ast/TimingControl.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/OperatorExpressions.h"
#include "slang/ast/statements/ConditionalStatements.h"
#include "slang/ast/statements/LoopStatements.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/AnalogSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/LookupDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxVisitor.h"
#include "slang/util/String.h"

namespace slang::ast {

using namespace parsing;
using namespace syntax;

const Statement& StatementBlockSymbol::getStatement(const ASTContext& parentContext,
                                                    Statement::StatementContext& stmtCtx) const {
    if (!stmt) {
        ensureElaborated();
        if (stmt)
            return *stmt;

        auto syntax = getSyntax();
        if (!syntax || syntax->kind == SyntaxKind::RsRule ||
            syntax->kind == SyntaxKind::ConditionalPattern) {

            auto& bs = BlockStatement::makeEmpty(parentContext.getCompilation());
            bs.blockSymbol = this;
            stmt = &bs;
        }
        else {
            ASTContext context = parentContext;
            context.scope = this;
            context.lookupIndex = SymbolIndex(UINT32_MAX);

            auto oldBlocks = std::exchange(stmtCtx.blocks, blocks);
            auto guard = ScopeGuard([&] { stmtCtx.blocks = oldBlocks; });

            stmt = &Statement::bindBlock(*this, *syntax, context, stmtCtx);
        }
    }
    return *stmt;
}

static std::pair<std::string_view, SourceLocation> getLabel(const StatementSyntax& syntax,
                                                            SourceLocation defaultLoc) {
    if (syntax.label) {
        auto token = syntax.label->name;
        return {token.valueText(), token.location()};
    }

    return {""sv, defaultLoc};
}

static StatementBlockSymbol* createBlock(
    const Scope& scope, const StatementSyntax& syntax, std::string_view name, SourceLocation loc,
    StatementBlockKind blockKind = StatementBlockKind::Sequential,
    std::optional<VariableLifetime> lifetime = {}) {

    if (!lifetime.has_value()) {
        auto& scopeSym = scope.asSymbol();
        switch (scopeSym.kind) {
            case SymbolKind::StatementBlock:
                lifetime = scopeSym.as<StatementBlockSymbol>().defaultLifetime;
                break;
            case SymbolKind::Subroutine:
                lifetime = scopeSym.as<SubroutineSymbol>().defaultLifetime;
                break;
            default:
                lifetime = VariableLifetime::Static;
                if (auto def = scopeSym.getDeclaringDefinition())
                    lifetime = def->defaultLifetime;
                break;
        }
    }

    auto& comp = scope.getCompilation();
    auto result = comp.emplace<StatementBlockSymbol>(comp, name, loc, blockKind, *lifetime);
    result->setSyntax(syntax);
    result->setAttributes(scope, syntax.attributes);
    return result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const BlockStatementSyntax& syntax) {
    std::string_view name;
    SourceLocation loc;
    if (syntax.blockName) {
        auto token = syntax.blockName->name;
        name = token.valueText();
        loc = token.location();
    }
    else {
        std::tie(name, loc) = getLabel(syntax, syntax.begin.location());
    }

    auto result = createBlock(scope, syntax, name, loc,
                              SemanticFacts::getStatementBlockKind(syntax));

    result->blocks = Statement::createAndAddBlockItems(*result, syntax.items);
    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const ForLoopStatementSyntax& syntax) {
    auto [name, loc] = getLabel(syntax, syntax.forKeyword.location());
    auto result = createBlock(scope, syntax, name, loc);

    // If one entry is a variable declaration, they must all be.
    // We'll only enter this function if we have variable decls.
    auto& comp = scope.getCompilation();
    const VariableSymbol* lastVar = nullptr;
    result->addEnumChildren(syntax);
    for (auto init : syntax.initializers) {
        auto& var = VariableSymbol::fromSyntax(comp, init->as<ForVariableDeclarationSyntax>(),
                                               lastVar);

        lastVar = &var;
        result->addMember(var);
    }

    result->blocks = Statement::createAndAddBlockItems(*result, *syntax.statement,
                                                       /* labelHandled */ false);
    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const ForeachLoopStatementSyntax& syntax) {
    auto [name, loc] = getLabel(syntax, syntax.keyword.location());
    auto result = createBlock(scope, syntax, name, loc);
    result->addEnumChildren(syntax);
    result->blocks = Statement::createAndAddBlockItems(*result, *syntax.statement,
                                                       /* labelHandled */ false);

    // This block needs elaboration to collect iteration variables.
    result->setNeedElaboration();

    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const ConditionalStatementSyntax& syntax) {
    // Each matches clause gets its own block with its own variables.
    auto& comp = scope.getCompilation();
    StatementBlockSymbol* first = nullptr;
    StatementBlockSymbol* curr = nullptr;

    // The enclosing scope declares enums up to the first pattern. After that, each
    // condition is bound in the block of the most recent pattern before it, and
    // each pattern in its own block.
    for (auto cond : syntax.predicate->conditions) {
        if (curr)
            curr->addEnumMembers(*cond->expr);

        if (cond->matchesClause) {
            auto block = comp.emplace<StatementBlockSymbol>(
                comp, ""sv, cond->matchesClause->getFirstToken().location(),
                StatementBlockKind::Sequential, VariableLifetime::Automatic);
            block->addEnumMembers(*cond->matchesClause);

            // Each block needs elaboration to collect pattern variables.
            block->setNeedElaboration();
            block->setSyntax(*cond);

            if (!first) {
                first = curr = block;
            }
            else {
                curr->addMember(*block);
                curr = block;
            }
        }
    }

    // The most nested block gets the actual statement items. If it's already a sequential
    // block we can just use that, otherwise we need to fabricate one.
    StatementBlockSymbol* block;
    if (syntax.statement->kind == SyntaxKind::SequentialBlockStatement ||
        syntax.statement->kind == SyntaxKind::ParallelBlockStatement) {

        block = &StatementBlockSymbol::fromSyntax(scope,
                                                  syntax.statement->as<BlockStatementSyntax>());
    }
    else {
        block = comp.emplace<StatementBlockSymbol>(comp, ""sv,
                                                   syntax.statement->getFirstToken().location(),
                                                   StatementBlockKind::Sequential,
                                                   VariableLifetime::Automatic);
        block->setSyntax(*syntax.statement);
        block->setAttributes(scope, syntax.attributes);
        block->blocks = Statement::createAndAddBlockItems(*block, *syntax.statement,
                                                          /* labelHandled */ false);
    }

    SLANG_ASSERT(curr && first);
    curr->addMember(*block);

    return *first;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const PatternCaseItemSyntax& syntax) {
    auto& comp = scope.getCompilation();
    auto result = comp.emplace<StatementBlockSymbol>(comp, ""sv, syntax.getFirstToken().location(),
                                                     StatementBlockKind::Sequential,
                                                     VariableLifetime::Automatic);
    result->setSyntax(syntax);
    result->addEnumChildren(syntax);
    result->blocks = Statement::createAndAddBlockItems(*result, *syntax.statement,
                                                       /* labelHandled */ false);

    // This block needs elaboration to collect pattern variables.
    result->setNeedElaboration();

    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const RandSequenceStatementSyntax& syntax) {
    auto [name, loc] = getLabel(syntax, syntax.randsequence.location());
    auto result = createBlock(scope, syntax, name, loc, StatementBlockKind::Sequential,
                              VariableLifetime::Automatic);

    for (auto prod : syntax.productions) {
        // Return types are visible here; arguments and rules go in the production.
        if (prod->dataType)
            result->addEnumMembers(*prod->dataType);

        if (prod->name.valueText().empty())
            continue;

        auto& symbol = RandSeqProductionSymbol::fromSyntax(scope, *prod);
        result->addMember(symbol);
    }

    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const RsRuleSyntax& syntax) {
    auto& comp = scope.getCompilation();
    auto result = comp.emplace<StatementBlockSymbol>(comp, ""sv, syntax.getFirstToken().location(),
                                                     StatementBlockKind::Sequential,
                                                     VariableLifetime::Automatic);
    result->setSyntax(syntax);
    result->setNeedElaboration();

    for (auto prod : syntax.prods) {
        if (prod->kind == SyntaxKind::RsCodeBlock) {
            result->addMember(
                StatementBlockSymbol::fromSyntax(scope, prod->as<RsCodeBlockSyntax>()));
        }
    }

    if (syntax.weightClause && syntax.weightClause->codeBlock) {
        result->addMember(StatementBlockSymbol::fromSyntax(
            scope, syntax.weightClause->codeBlock->as<RsCodeBlockSyntax>()));
    }

    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromSyntax(const Scope& scope,
                                                       const RsCodeBlockSyntax& syntax) {
    auto& comp = scope.getCompilation();
    auto result = comp.emplace<StatementBlockSymbol>(comp, ""sv, syntax.getFirstToken().location(),
                                                     StatementBlockKind::Sequential,
                                                     VariableLifetime::Automatic);
    result->setSyntax(syntax);
    result->blocks = Statement::createAndAddBlockItems(*result, syntax.items);
    return *result;
}

StatementBlockSymbol& StatementBlockSymbol::fromLabeledStmt(const Scope& scope,
                                                            const StatementSyntax& syntax) {
    auto [name, loc] = getLabel(syntax, {});
    auto result = createBlock(scope, syntax, name, loc);
    result->blocks = Statement::createAndAddBlockItems(*result, syntax, /* labelHandled */ true);
    return *result;
}

void StatementBlockSymbol::elaborateVariables(function_ref<void(const Symbol&)> insertCB) const {
    SLANG_ASSERT(!stmt);

    auto syntax = getSyntax();
    if (!syntax)
        return;

    auto createInvalid = [&] {
        auto& comp = getCompilation();
        auto& result = *comp.emplace<BlockStatement>(InvalidStatement::Instance, blockKind,
                                                     SourceRange());
        result.blockSymbol = this;
        return comp.emplace<InvalidStatement>(&result);
    };

    if (syntax->kind == SyntaxKind::RsRule) {
        // Create variables to hold results from all non-void productions
        // invoked by this rule.
        SmallVector<const Symbol*> vars;
        RandSeqProductionSymbol::createRuleVariables(syntax->as<RsRuleSyntax>(), *this, vars);
        for (auto var : vars)
            insertCB(*var);
    }
    else if (syntax->kind == SyntaxKind::ForeachLoopStatement) {
        SmallVector<ForeachLoopStatement::LoopDim, 4> dims;
        ASTContext context(*this, LookupLocation::max);

        if (!ForeachLoopStatement::buildLoopDims(*syntax->as<ForeachLoopStatementSyntax>().loopList,
                                                 context, dims)) {
            // If building loop dims failed we don't want to later proceed with trying to
            // bind the statement again, so just set to invalid here.
            stmt = createInvalid();
        }

        for (auto& dim : dims) {
            if (dim.loopVar)
                insertCB(*dim.loopVar);
        }
    }
    else if (syntax->kind == SyntaxKind::ConditionalPattern) {
        ASTContext context(*this, LookupLocation::max);

        auto& cond = syntax->as<ConditionalPatternSyntax>();
        SLANG_ASSERT(cond.matchesClause);

        SmallVector<const PatternVarSymbol*> vars;
        if (!Pattern::createPatternVars(context, *cond.matchesClause->pattern, *cond.expr, vars))
            stmt = createInvalid();

        for (auto var : vars)
            insertCB(*var);
    }
    else if (syntax->kind == SyntaxKind::PatternCaseItem) {
        ASTContext context(*this, LookupLocation::max);
        SLANG_ASSERT(syntax->parent);
        auto& caseSyntax = syntax->parent->as<CaseStatementSyntax>();

        SmallVector<const PatternVarSymbol*> vars;
        if (!Pattern::createPatternVars(context, *syntax->as<PatternCaseItemSyntax>().pattern,
                                        *caseSyntax.expr, vars)) {
            stmt = createInvalid();
        }

        for (auto var : vars)
            insertCB(*var);
    }
}

ProceduralBlockSymbol::ProceduralBlockSymbol(SourceLocation loc, ProceduralBlockKind procedureKind,
                                             bool isFromAssertion) :
    Symbol(SymbolKind::ProceduralBlock, "", loc), procedureKind(procedureKind),
    isFromAssertion(isFromAssertion) {
}

const Statement& ProceduralBlockSymbol::getBody() const {
    if (!stmt) {
        SLANG_ASSERT(!isConstructing);

        isConstructing = true;
        auto guard = ScopeGuard([this] { isConstructing = false; });

        auto scope = getParentScope();
        SLANG_ASSERT(scope && (stmtSyntax || vamsCounter));

        ASTContext context(*scope, LookupLocation::after(*this));
        context.setProceduralBlock(*this);

        if (vamsCounter) {
            stmt = &bindVamsBody(context);
            return *stmt;
        }

        if (procedureKind == ProceduralBlockKind::Final)
            context.flags |= ASTFlags::Final;

        Statement::StatementContext stmtCtx(context);
        stmtCtx.blocks = blocks;

        stmt = &Statement::bind(*stmtSyntax, context, stmtCtx);

        // If statement creation fails we may leave some blocks behind; clear them out
        // so that we don't get spurious asserts about it.
        if (stmt->bad())
            stmtCtx.blocks = {};
    }
    return *stmt;
}

ProceduralBlockSymbol& ProceduralBlockSymbol::createProceduralBlock(
    Scope& scope, ProceduralBlockKind kind, SourceLocation location, bool isFromAssertion,
    const MemberSyntax& syntax, const StatementSyntax& stmtSyntax) {

    auto& comp = scope.getCompilation();
    auto result = comp.emplace<ProceduralBlockSymbol>(location, kind, isFromAssertion);
    result->setSyntax(syntax);
    result->setAttributes(scope, syntax.attributes);
    result->stmtSyntax = &stmtSyntax;

    SmallVector<const SyntaxNode*> extraMembers;
    SmallVector<const SyntaxNode*> enumSyntax;
    result->blocks = Statement::createBlockItems(scope, stmtSyntax, /* labelHandled */ false,
                                                 extraMembers, enumSyntax);

    // Enums go first so that the blocks can see them.
    for (auto node : enumSyntax)
        scope.addEnumMembers(*node);
    for (auto b : result->blocks)
        scope.addMember(*b);
    for (auto member : extraMembers)
        scope.addMembers(*member);

    return *result;
}

// SVMake VAMS P0.4 C6: one hidden A2D event variable per `cross(...)`, `above(...)`,
// `timer(...)` or `absdelta(...)` call in a digital procedural block (VAMS-2023 7.3.5, 8.4). The binder turns a digital `@(cross(...))` into a
// SignalEventControl on it (SignalEventControl::analogEvent). Made here, at scope construction,
// so every scope that holds the block (each instance body, each generate block) gets its own,
// numbered in source order whether or not its body is ever bound. `cross` lexes as a keyword
// (and parses as a system name) only in Verilog-AMS source, so this is VAMS-only by syntax. A
// cross() that is not a valid digital event control (`posedge cross(...)`, `x = cross(...)`)
// is an error at binding and leaves its variable unused.
//
// SVMake VAMS-OWED (C6F-L3): the walk runs only when the compilation has a VAMS definition. A
// `cross` call binds to the analog builtin only inside a VAMS scope (Lookup.cpp, isVamsScope), so
// without one no hidden variable could be used. The gate is compilation-wide, not per scope: a
// generate block gets its members before it is attached to its parent, so a parent walk from
// here would read "not VAMS" inside every generate block.
//
// SVMake VAMS SYNC-2: the same walk serves the bodies of the tasks and functions of a module, and
// makes two more kinds of variable: one for the value of each access function (`V(a)`; not in the
// arguments of cross() and its like, which analog code evaluates), and one, among the A2D ones,
// for each `@(x)` whose x an analog block of the module may assign in an event statement. Whether
// it does is decided at binding (SignalEventControl::assignedVariable).
static void addVamsHiddenVariables(Scope& scope, const SyntaxNode& syntax) {
    struct Visitor : public SyntaxVisitor<Visitor> {
        Scope& scope;
        Compilation& comp;
        const flat_hash_set<std::string_view>* assigned = nullptr;
        bool isVams;
        bool inEvent = false;
        explicit Visitor(Scope& scope) :
            scope(scope), comp(scope.getCompilation()), isVams(isVamsScope(scope)) {}

        static bool isMonitoredEvent(TokenKind kind) {
            return kind == TokenKind::CrossKeyword || kind == TokenKind::AboveKeyword ||
                   kind == TokenKind::TimerKeyword || kind == TokenKind::AbsDeltaKeyword;
        }

        void handle(const InvocationExpressionSyntax& inv) {
            using enum Compilation::VamsHidden;
            auto start = inv.sourceRange().start();
            const bool outer = inEvent;
            if (inv.left->kind == SyntaxKind::SystemName) {
                auto kind = inv.left->as<SystemNameSyntax>().systemIdentifier.kind;
                if (isMonitoredEvent(kind)) {
                    comp.makeVamsHiddenVariable(scope, A2DEvent, start);
                    inEvent = true;
                }
                else if ((kind == TokenKind::PotentialKeyword || kind == TokenKind::FlowKeyword) &&
                         !inEvent) {
                    comp.makeVamsHiddenVariable(scope, Read, start);
                }
            }
            else if (inv.left->kind == SyntaxKind::IdentifierName && isVams && !inEvent &&
                     comp.isAccessNameSyntax(
                         inv.left->as<IdentifierNameSyntax>().identifier.valueText())) {
                comp.makeVamsHiddenVariable(scope, Read, start);
            }
            visitDefault(inv);
            inEvent = outer;
        }

        void term(const SyntaxNode& control, const ExpressionSyntax& expr) {
            if (expr.kind != SyntaxKind::IdentifierName || !isVams)
                return;
            auto name = expr.as<IdentifierNameSyntax>().identifier.valueText();
            if (!assigned) {
                auto module = control.parent;
                while (module && !ModuleDeclarationSyntax::isKind(module->kind))
                    module = module->parent;
                if (!module)
                    return;
                assigned = &comp.getVamsEventAssignedNames(*module);
            }
            if (assigned->contains(name)) {
                comp.makeVamsHiddenVariable(scope, Compilation::VamsHidden::A2DEvent,
                                            control.sourceRange().start());
            }
        }

        void handle(const EventControlSyntax& control) {
            term(control, *control.eventName);
            visitDefault(control);
        }

        void handle(const SignalEventExpressionSyntax& control) {
            if (!control.edge)
                term(control, *control.expr);
            visitDefault(control);
        }
    };

    auto& compilation = scope.getCompilation();
    if (!compilation.hasVamsDefinitions())
        return;
    compilation.noteVamsA2DWalk();
    Visitor visitor(scope);
    syntax.visit(visitor);
}

void addVamsSubroutineVariables(Scope& scope, const FunctionDeclarationSyntax& syntax) {
    auto kind = scope.asSymbol().kind;
    if ((kind != SymbolKind::InstanceBody && kind != SymbolKind::GenerateBlock) ||
        !scope.getCompilation().hasVamsDefinitions()) {
        return;
    }
    for (auto item : syntax.items)
        addVamsHiddenVariables(scope, *item);
}

// SVMake VAMS SYNC-2: an analog block waits for the events of digital code (VAMS-2023 7.3.4) and
// triggers named events. The digital side decides what is an event, by a process of its own for
// each digital term of an event control and for each trigger. None in a loop: a term there may
// depend on the genvar.
void addVamsAnalogEvents(Scope& scope, const StatementSyntax& stmtSyntax) {
    struct Visitor : public SyntaxVisitor<Visitor> {
        Scope& scope;
        Compilation& comp;
        explicit Visitor(Scope& scope) : scope(scope), comp(scope.getCompilation()) {}

        void handle(const ForLoopStatementSyntax&) {}
        void handle(const LoopStatementSyntax&) {}
        void handle(const DoWhileStatementSyntax&) {}
        void handle(const ForeachLoopStatementSyntax&) {}
        void handle(const ForeverStatementSyntax&) {}

        void add(const SyntaxNode& syntax, Compilation::VamsHidden kind) {
            auto start = syntax.sourceRange().start();
            auto process = comp.emplace<ProceduralBlockSymbol>(start, ProceduralBlockKind::Always,
                                                               /* isFromAssertion */ false);
            process->vamsCounter = &comp.makeVamsHiddenVariable(scope, kind, start);
            process->vamsSyntax = &syntax;
            process->vamsTrigger = kind == Compilation::VamsHidden::A2DEvent;
            process->setSyntax(syntax);
            scope.addMember(*process);
        }

        void term(const SyntaxNode& control, const ExpressionSyntax& expr) {
            auto e = &expr;
            if (e->kind == SyntaxKind::InvocationExpression)
                e = e->as<InvocationExpressionSyntax>().left;
            if (e->kind != SyntaxKind::SystemName)
                add(control, Compilation::VamsHidden::D2AEvent);
        }

        // The terms, as collectEvents in TimingControl.cpp finds them.
        void terms(const SyntaxNode& expr) {
            switch (expr.kind) {
                case SyntaxKind::ParenthesizedEventExpression:
                    terms(*expr.as<ParenthesizedEventExpressionSyntax>().expr);
                    break;
                case SyntaxKind::BinaryEventExpression:
                    terms(*expr.as<BinaryEventExpressionSyntax>().left);
                    terms(*expr.as<BinaryEventExpressionSyntax>().right);
                    break;
                case SyntaxKind::SignalEventExpression:
                    term(expr, *expr.as<SignalEventExpressionSyntax>().expr);
                    break;
                default:
                    break;
            }
        }

        void handle(const TimingControlStatementSyntax& syntax) {
            auto& control = *syntax.timingControl;
            if (control.kind == SyntaxKind::EventControl)
                term(control, *control.as<EventControlSyntax>().eventName);
            else if (control.kind == SyntaxKind::EventControlWithExpression)
                terms(*control.as<EventControlWithExpressionSyntax>().expr);
            syntax.statement->visit(*this);
        }

        void handle(const EventTriggerStatementSyntax& syntax) {
            if (syntax.kind == SyntaxKind::BlockingEventTriggerStatement)
                add(syntax, Compilation::VamsHidden::A2DEvent);
        }
    };

    Visitor visitor(scope);
    stmtSyntax.visit(visitor);
}

const Statement& ProceduralBlockSymbol::bindVamsBody(const ASTContext& context) const {
    auto& comp = context.getCompilation();
    auto range = vamsSyntax->sourceRange();
    auto& counter = *comp.emplace<NamedValueExpression>(*vamsCounter, range);
    const TimingControl* timing;
    const Statement* body;
    if (vamsTrigger) {
        timing = comp.emplace<SignalEventControl>(EdgeKind::None, counter, nullptr, range);
        Statement::StatementContext stmtCtx(context);
        body = &EventTriggerStatement::fromSyntax(comp,
                                                  vamsSyntax->as<EventTriggerStatementSyntax>(),
                                                  context, stmtCtx);
    }
    else {
        if (vamsSyntax->kind == SyntaxKind::EventControl) {
            timing = &TimingControl::bind(vamsSyntax->as<TimingControlSyntax>(), context);
        }
        else {
            ASTContext eventContext(context);
            eventContext.flags |= ASTFlags::AssignmentDisallowed;
            timing = &EventListControl::fromSyntax(comp, *vamsSyntax, eventContext);
        }
        auto& next = *comp.emplace<UnaryExpression>(UnaryOperator::Postincrement, *counter.type,
                                                    counter, range, range);
        body = comp.emplace<ExpressionStatement>(next, range);
    }
    auto result = comp.emplace<TimedStatement>(*timing, *body, range);
    if (timing->bad() || body->bad())
        return *comp.emplace<InvalidStatement>(result);
    return *result;
}

ProceduralBlockSymbol& ProceduralBlockSymbol::fromSyntax(Scope& scope,
                                                         const ProceduralBlockSyntax& syntax) {
    auto& result = createProceduralBlock(scope, SemanticFacts::getProceduralBlockKind(syntax.kind),
                                         syntax.keyword.location(), /* isFromAssertion */ false,
                                         syntax, *syntax.statement);
    addVamsHiddenVariables(scope, *syntax.statement);
    return result;
}

ProceduralBlockSymbol& ProceduralBlockSymbol::fromSyntax(
    Scope& scope, const ImmediateAssertionMemberSyntax& syntax) {
    return createProceduralBlock(scope, ProceduralBlockKind::Always,
                                 syntax.getFirstToken().location(), /* isFromAssertion */ true,
                                 syntax, *syntax.statement);
}

ProceduralBlockSymbol& ProceduralBlockSymbol::fromSyntax(
    Scope& scope, const ConcurrentAssertionMemberSyntax& syntax) {
    return createProceduralBlock(scope, ProceduralBlockKind::Always,
                                 syntax.getFirstToken().location(), /* isFromAssertion */ true,
                                 syntax, *syntax.statement);
}

void ProceduralBlockSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("procedureKind", toString(procedureKind));
    serializer.write("body", getBody());
}

static std::pair<std::string_view, SourceLocation> getGenerateBlockName(const SyntaxNode& node) {
    if (node.kind == SyntaxKind::GenerateBlock) {
        // Try to find a name for this block. Generate blocks allow the name to be specified twice
        // (for no good reason) so check both locations.
        const GenerateBlockSyntax& block = node.as<GenerateBlockSyntax>();
        if (block.label) {
            auto token = block.label->name;
            return {token.valueText(), token.location()};
        }

        if (block.beginName) {
            auto token = block.beginName->name;
            return {token.valueText(), token.location()};
        }
    }

    return {""sv, node.getFirstToken().location()};
}

static void addBlockMembers(GenerateBlockSymbol& block, const SyntaxNode& syntax) {
    if (syntax.kind != SyntaxKind::GenerateBlock) {
        block.addMembers(syntax);
    }
    else {
        for (auto member : syntax.as<GenerateBlockSyntax>().members)
            block.addMembers(*member);
    }

    // SVMake VAMS CONN-1: the disciplines are applied by the elaboration of the block.
    if (!block.isUninstantiated)
        block.noteDisciplineOverrides();
}

static void createCondGenBlock(Compilation& compilation, const SyntaxNode& syntax,
                               const ASTContext& context, uint32_t constructIndex,
                               bool isUninstantiated,
                               const SyntaxList<AttributeInstanceSyntax>& attributes,
                               SmallVectorBase<GenerateBlockSymbol*>& results,
                               GenerateBranchKind branchKind, const Expression* conditionExpr,
                               std::span<const Expression* const> caseItemExprs) {
    // [27.5] If a generate block in a conditional generate construct consists of only one item
    // that is itself a conditional generate construct and if that item is not surrounded by
    // begin-end keywords, then this generate block is not treated as a separate scope. The
    // generate construct within this block is said to be directly nested. The generate blocks
    // of the directly nested construct are treated as if they belong to the outer construct.
    switch (syntax.kind) {
        case SyntaxKind::IfGenerate:
            GenerateBlockSymbol::fromSyntax(compilation, syntax.as<IfGenerateSyntax>(), context,
                                            constructIndex, isUninstantiated, results);
            return;
        case SyntaxKind::CaseGenerate:
            GenerateBlockSymbol::fromSyntax(compilation, syntax.as<CaseGenerateSyntax>(), context,
                                            constructIndex, isUninstantiated, results);
            return;
        default:
            break;
    }

    auto [name, loc] = getGenerateBlockName(syntax);
    if (name.empty()) {
        auto range = syntax.kind == SyntaxKind::GenerateBlock
                         ? syntax.as<GenerateBlockSyntax>().begin.range()
                         : syntax.sourceRange();
        context.addDiag(diag::UnnamedGenerate, range);
    }

    auto block = compilation.emplace<GenerateBlockSymbol>(compilation, name, loc, constructIndex,
                                                          isUninstantiated);
    block->setSyntax(syntax);
    block->setAttributes(*context.scope, attributes);
    block->branchKind = branchKind;
    block->conditionExpression = conditionExpr;
    block->caseItemExpressions = caseItemExprs;
    results.push_back(block);

    // Set the parent now so that members created below can walk up to the
    // containing instance (e.g. to find the default subroutine lifetime).
    // The block will be properly linked into the scope by our caller.
    block->setParent(*context.scope);
    addBlockMembers(*block, syntax);
}

void GenerateBlockSymbol::fromSyntax(Compilation& compilation, const IfGenerateSyntax& syntax,
                                     const ASTContext& context, uint32_t constructIndex,
                                     bool isUninstantiated,
                                     SmallVectorBase<GenerateBlockSymbol*>& results) {
    std::optional<bool> selector;
    auto& cond = Expression::bind(*syntax.condition, context);
    ConstantValue cv = context.eval(cond);
    if (cv && context.requireBooleanConvertible(cond) && !isUninstantiated)
        selector = cv.isTrue();

    createCondGenBlock(compilation, *syntax.block, context, constructIndex,
                       !selector.has_value() || !selector.value(), syntax.attributes, results,
                       GenerateBranchKind::IfTrue, &cond, {});
    if (syntax.elseClause) {
        createCondGenBlock(compilation, *syntax.elseClause->clause, context, constructIndex,
                           !selector.has_value() || selector.value(), syntax.attributes, results,
                           GenerateBranchKind::IfFalse, &cond, {});
    }
}

void GenerateBlockSymbol::fromSyntax(Compilation& compilation, const CaseGenerateSyntax& syntax,
                                     const ASTContext& context, uint32_t constructIndex,
                                     bool isUninstantiated,
                                     SmallVectorBase<GenerateBlockSymbol*>& results) {

    SmallVector<const ExpressionSyntax*> expressions;
    const SyntaxNode* defBlock = nullptr;
    for (auto item : syntax.items) {
        switch (item->kind) {
            case SyntaxKind::StandardCaseItem: {
                auto& sci = item->as<StandardCaseItemSyntax>();
                for (auto es : sci.expressions)
                    expressions.push_back(es);
                break;
            }
            case SyntaxKind::DefaultCaseItem:
                // The parser already errored for duplicate defaults,
                // so just ignore if it happens here.
                defBlock = item->as<DefaultCaseItemSyntax>().clause;
                break;
            default:
                SLANG_UNREACHABLE;
        }
    }

    SmallVector<const Expression*> bound;
    if (!Expression::bindMembershipExpressions(
            context, TokenKind::CaseKeyword, /* requireIntegral */ false,
            /* unwrapUnpacked */ false, /* allowTypeReferences */ true, /* allowValueRange */ true,
            *syntax.condition, expressions, bound)) {
        return;
    }

    auto boundIt = bound.begin();
    auto condExpr = *boundIt++;

    const Type* condType = nullptr;
    ConstantValue condVal = context.eval(*condExpr);
    if (!condVal) {
        if (condExpr->kind == ExpressionKind::TypeReference)
            condType = &condExpr->as<TypeReferenceExpression>().targetType;

        // An error has already been reported if we can't figure out the condition.
        if (!condType || condType->isError())
            return;
    }

    // Adds the condition value (or type, for type references) to a diagnostic.
    auto addCondArgs = [&](Diagnostic& diag) {
        if (condType)
            diag << "type"sv << *condType;
        else
            diag << "value"sv << condVal;
    };

    SourceRange matchRange;
    const Expression* dupWarnedExpr = nullptr;
    bool found = false;
    bool warned = false;

    for (auto item : syntax.items) {
        if (item->kind != SyntaxKind::StandardCaseItem)
            continue;

        // Check each case expression to see if it matches the condition value,
        // and collect the bound item expressions so they can be preserved on
        // the resulting block.
        bool currentFound = false;
        const Expression* currentMatchExpr = nullptr;
        SourceRange currentMatchRange;
        auto& sci = item->as<StandardCaseItemSyntax>();

        SmallVector<const Expression*> itemExprs;
        itemExprs.reserve(sci.expressions.size());
        for (size_t i = 0; i < sci.expressions.size(); i++) {
            // Have to keep incrementing the iterator here so that we stay in sync.
            auto expr = *boundIt++;
            itemExprs.push_back(expr);
            ConstantValue val = context.eval(*expr);

            bool match = val && val == condVal;
            if (!val && condType && expr->kind == ExpressionKind::TypeReference)
                match = expr->as<TypeReferenceExpression>().targetType.isMatching(*condType);

            if (!currentFound && match) {
                currentFound = true;
                currentMatchExpr = expr;
                currentMatchRange = expr->sourceRange;
            }
        }

        auto itemExprSpan = itemExprs.copy(compilation);

        if (currentFound && !found) {
            // This is the first match for this entire case generate.
            found = true;
            matchRange = currentMatchRange;
            createCondGenBlock(compilation, *sci.clause, context, constructIndex, isUninstantiated,
                               syntax.attributes, results, GenerateBranchKind::CaseItem, condExpr,
                               itemExprSpan);
        }
        else {
            // If we previously found a block, this block also matched, which we should warn about.
            if (currentFound && !warned) {
                auto& diag = context.addDiag(diag::CaseGenerateDup, currentMatchRange);
                addCondArgs(diag);
                diag.addNote(diag::NotePreviousMatch, matchRange);
                dupWarnedExpr = currentMatchExpr;
                warned = true;
            }

            // This block is not taken, so create it as uninstantiated.
            createCondGenBlock(compilation, *sci.clause, context, constructIndex, true,
                               syntax.attributes, results, GenerateBranchKind::CaseItem, condExpr,
                               itemExprSpan);
        }
    }

    // Check the items for general lint issues. We skip reporting a duplicate
    // for an item that we already warned about above as matching more than once.
    if (condVal) {
        auto addDiag = [&](DiagCode code, SourceRange range) -> Diagnostic& {
            return context.addDiag(code, range);
        };

        auto dupFilter = [&](const Expression& expr, const ConstantValue&) {
            return &expr != dupWarnedExpr;
        };

        EvalContext evalCtx(context);
        CaseStatement::ItemAnalysis itemAnalysis;
        CaseStatement::analyzeItems(evalCtx, CaseStatementCondition::Normal, *condExpr,
                                    std::span(bound).subspan(1), defBlock != nullptr,
                                    /* isStatement */ false, itemAnalysis, addDiag, dupFilter);
    }

    if (defBlock) {
        // Only instantiated if no other blocks were instantiated.
        createCondGenBlock(compilation, *defBlock, context, constructIndex,
                           isUninstantiated || found, syntax.attributes, results,
                           GenerateBranchKind::CaseDefault, condExpr, {});
    }
    else if (!found) {
        auto& diag = context.addDiag(diag::CaseGenerateNoBlock, condExpr->sourceRange);
        addCondArgs(diag);
    }
}

GenerateBlockSymbol& GenerateBlockSymbol::fromSyntax(const Scope& scope,
                                                     const GenerateBlockSyntax& syntax,
                                                     uint32_t constructIndex) {
    // This overload is only called for the illegal case of a generate block
    // without a condition attached.
    auto [name, loc] = getGenerateBlockName(syntax);
    auto& comp = scope.getCompilation();
    auto block = comp.emplace<GenerateBlockSymbol>(comp, name, loc, constructIndex,
                                                   scope.isUninstantiated());
    block->setSyntax(syntax);
    block->setAttributes(scope, syntax.attributes);
    block->setParent(scope);

    for (auto member : syntax.members)
        block->addMembers(*member);

    return *block;
}

static std::string createGenBlkName(uint32_t constructIndex, const Scope& parent) {
    std::string base = "genblk";
    std::string index = std::to_string(constructIndex);
    std::string current = base + index;

    // Look in the name map directly instead of using find() so that we also
    // see names that are taken by explicit imports and forwarding typedefs.
    auto& nameMap = parent.getNameMap();
    while (true) {
        auto it = nameMap.find(current);
        if (it == nameMap.end())
            break;

        // Sibling generate from if or case statement and not actually a name collision
        auto symbol = it->second;
        if (symbol->kind == SymbolKind::GenerateBlock &&
            symbol->as<GenerateBlockSymbol>().isUnnamed) {
            return current;
        }

        base += '0';
        current = base + index;
    }

    return current;
}

std::string GenerateBlockSymbol::getExternalName() const {
    if (!name.empty())
        return std::string(name);

    auto parent = getParentScope();
    SLANG_ASSERT(parent);

    return createGenBlkName(constructIndex, *parent);
}

void GenerateBlockSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("constructIndex", constructIndex);
    serializer.write("isUninstantiated", isUninstantiated);
    serializer.write("branchKind", toString(branchKind));
    if (auto cond = getConditionExpression())
        serializer.write("conditionExpression", *cond);
    if (!caseItemExpressions.empty()) {
        serializer.startArray("caseItemExpressions");
        for (auto expr : caseItemExpressions)
            serializer.serialize(*expr);
        serializer.endArray();
    }
}

static uint64_t getGenerateLoopCount(const Scope& parent) {
    uint64_t count = 0;
    const Scope* cur = &parent;
    do {
        const Symbol& sym = cur->asSymbol();
        if (sym.kind == SymbolKind::GenerateBlockArray) {
            auto& gba = sym.as<GenerateBlockArraySymbol>();
            if (!count)
                count = gba.entries.size();
            else
                count *= gba.entries.size();
        }
        else if (sym.kind != SymbolKind::GenerateBlock) {
            break;
        }

        cur = sym.getParentScope();
    } while (cur);

    return count ? count : 1;
}

// The values a genvar goes through, for a generate loop or a genvar loop of an analog block.
struct GenvarLoop {
    const Expression* initial = nullptr;
    const Expression* stop = nullptr;
    const Expression* iter = nullptr;
    const VariableSymbol* variable = nullptr;
    SmallVector<SVInt, 8> indices;
    bool complete = false; // the expressions are fine and the limit wasn't exceeded
    bool valid = false;    // the loop ended by its condition
    bool unknownStop = false;
};

// Evaluates a genvar loop. @a loopCount grows by @a baseCount for each step and is checked
// against the limit.
static GenvarLoop evalGenvarLoop(const ASTContext& context, SymbolIndex scopeIndex, Token genvar,
                                 const Symbol& genvarSym, const ExpressionSyntax& initialSyntax,
                                 SourceRange equalsRange, const ExpressionSyntax& stopSyntax,
                                 const ExpressionSyntax& iterSyntax, SourceRange keywordRange,
                                 SourceLocation loc, uint64_t baseCount, uint64_t& loopCount) {
    GenvarLoop result;
    auto& comp = context.getCompilation();
    const uint64_t loopLimit = comp.getOptions().maxGenerateSteps;

    // Bind the initialization expression.
    auto& initial = Expression::bindRValue(comp.getIntegerType(), initialSyntax, equalsRange,
                                           context);
    result.initial = &initial;
    ConstantValue initialVal = context.eval(initial);
    if (!initialVal)
        return result;

    // Fabricate a local variable that will serve as the loop iteration variable.
    auto& iterScope = *comp.emplace<StatementBlockSymbol>(comp, "", loc,
                                                          StatementBlockKind::Sequential,
                                                          VariableLifetime::Automatic);
    auto& local = *comp.emplace<VariableSymbol>(genvar.valueText(), genvar.location(),
                                                VariableLifetime::Automatic);
    local.setType(comp.getIntegerType());
    local.flags |= VariableFlags::CompilerGenerated;

    iterScope.setTemporaryParent(*context.scope, scopeIndex);
    iterScope.addMember(local);

    if (auto sx = genvarSym.getSyntax())
        local.setSyntax(*sx);
    result.variable = &local;

    // Any enums in these expressions need to be able to see the loop variable.
    iterScope.addEnumMembers(stopSyntax);
    iterScope.addEnumMembers(iterSyntax);

    // Bind the stop and iteration expressions so we can reuse them on each iteration.
    ASTContext iterContext(iterScope, LookupLocation::max);
    auto& stopExpr = Expression::bind(stopSyntax, iterContext);
    auto& iterExpr = Expression::bind(iterSyntax, iterContext, ASTFlags::AssignmentAllowed);
    result.stop = &stopExpr;
    result.iter = &iterExpr;
    if (stopExpr.bad() || iterExpr.bad())
        return result;

    if (!context.requireBooleanConvertible(stopExpr))
        return result;

    // Create storage for the iteration variable.
    EvalContext evalContext(iterContext, EvalFlags::RequireConstant);
    evalContext.pushEmptyFrame();

    auto loopVal = evalContext.createLocal(&local, initialVal);
    if (loopVal->integer().hasUnknown())
        iterContext.addDiag(diag::GenvarUnknownBits, genvar.range()) << *loopVal;

    // Generate blocks! In the first pass we evaluate all indices for correctness,
    // letting us enforce the loop limit to detect infinite loops before trying
    // to generate more hierarchy.
    SmallSet<SVInt, 8> usedValues;
    while (true) {
        loopCount += baseCount;
        if (loopCount > loopLimit) {
            context.addDiag(diag::MaxGenerateStepsExceeded, keywordRange);
            return result;
        }

        auto stop = stopExpr.eval(evalContext);
        if (stop.bad() || !stop.isTrue()) {
            result.valid = !stop.bad();
            result.unknownStop = stop.isInteger() && stop.hasUnknown();
            break;
        }

        result.indices.emplace_back(loopVal->integer());
        auto pair = usedValues.emplace(loopVal->integer());
        if (!pair.second) {
            if (context.flags.has(ASTFlags::AnalogBlock)) {
                context.addDiag(diag::GenvarLoopEndless, genvar.range())
                    << genvar.valueText() << *loopVal;
            }
            else {
                iterContext.addDiag(diag::GenvarDuplicate, genvar.range()) << *loopVal;
            }
            break;
        }

        if (!iterExpr.eval(evalContext))
            break;

        if (loopVal->integer().hasUnknown()) {
            iterContext.addDiag(diag::GenvarUnknownBits, genvar.range()) << *loopVal;
            break;
        }
    }

    // If we never ran the iteration expression, run it once to ensure
    // we've collected all errors.
    if (result.indices.empty())
        iterExpr.eval(evalContext);

    evalContext.reportAllDiags();
    result.complete = true;
    return result;
}

GenerateBlockArraySymbol& GenerateBlockArraySymbol::fromSyntax(Compilation& comp,
                                                               const LoopGenerateSyntax& syntax,
                                                               SymbolIndex scopeIndex,
                                                               const ASTContext& context,
                                                               uint32_t constructIndex) {
    auto [name, loc] = getGenerateBlockName(*syntax.block);
    auto result = comp.emplace<GenerateBlockArraySymbol>(comp, name, loc, constructIndex);
    result->setSyntax(syntax);
    result->setAttributes(*context.scope, syntax.attributes);

    // Set the parent now so that members of the blocks created below can walk up
    // to the containing instance. The array will be properly linked into the scope
    // by our caller.
    result->setParent(*context.scope);

    auto genvar = syntax.identifier;
    if (genvar.isMissing())
        return *result;

    if (name.empty()) {
        auto range = syntax.block->kind == SyntaxKind::GenerateBlock
                         ? syntax.block->as<GenerateBlockSyntax>().begin.range()
                         : syntax.keyword.range();
        context.addDiag(diag::UnnamedGenerate, range);
    }

    auto genvarSyntax = comp.emplace<IdentifierNameSyntax>(genvar);

    // Walk up the tree a bit to see if we're nested inside another generate loop.
    // If we are, we'll include that parent's array size in our decision about
    // wether we've looped too many times within one generate block.
    const uint64_t baseCount = getGenerateLoopCount(*context.scope);

    // If the loop initializer has a `genvar` keyword, we can use the name directly
    // Otherwise we need to do a lookup to make sure we have the actual genvar somewhere.
    const Symbol* genvarSym = nullptr;
    if (!syntax.genvar) {
        auto symbol = Lookup::unqualifiedAt(*context.scope, genvar.valueText(),
                                            context.getLocation(), genvar.range());
        if (!symbol)
            return *result;

        if (symbol->kind != SymbolKind::Genvar) {
            auto& diag = context.addDiag(diag::NotAGenvar, genvar.range());
            diag << genvar.valueText();
            diag.addNote(diag::NoteDeclarationHere, symbol->location);
            return *result;
        }

        comp.noteReference(*symbol);
        genvarSym = symbol;
    }
    else {
        // Fabricate a genvar symbol to live in this array since it was declared inline.
        auto genvarSymbol = comp.emplace<GenvarSymbol>(genvar.valueText(), genvar.location());
        genvarSymbol->setSyntax(*genvarSyntax);
        result->addMember(*genvarSymbol);
        genvarSym = genvarSymbol;
    }

    SmallVector<const GenerateBlockSymbol*> entries;
    auto createBlock = [&, blockLoc = loc](ConstantValue value, bool isUninstantiated) {
        // Spec: each generate block gets their own scope, with an implicit
        // localparam of the same name as the genvar.
        auto block = comp.emplace<GenerateBlockSymbol>(comp, "", blockLoc, (uint32_t)entries.size(),
                                                       isUninstantiated);
        auto implicitParam = comp.emplace<ParameterSymbol>(genvar.valueText(), genvar.location(),
                                                           true /* isLocal */, false /* isPort */);
        implicitParam->setSyntax(*genvarSyntax);
        comp.noteReference(*implicitParam);

        block->addMember(*implicitParam);
        block->setSyntax(*syntax.block);
        block->branchKind = GenerateBranchKind::LoopIteration;
        block->setParent(*result);

        addBlockMembers(*block, *syntax.block);

        implicitParam->setType(comp.getIntegerType());
        implicitParam->setValue(comp, std::move(value), /* needsCoercion */ false);
        implicitParam->setIsFromGenvar(true);

        block->arrayIndex = &implicitParam->getValue().integer();
        entries.push_back(block);
    };

    uint64_t loopCount = 0;
    auto loop = evalGenvarLoop(context, scopeIndex, genvar, *genvarSym, *syntax.initialExpr,
                               syntax.equals.range(), *syntax.stopExpr, *syntax.iterationExpr,
                               syntax.keyword.range(), loc, baseCount, loopCount);
    result->initialExpression = loop.initial;
    result->loopVariable = loop.variable;
    result->stopExpression = loop.stop;
    result->iterExpression = loop.iter;
    result->valid = loop.valid;
    if (!loop.complete)
        return *result;

    // If the generate loop completed successfully, go through and create blocks.
    if (result->valid) {
        bool isUninstantiated = context.scope->isUninstantiated();
        for (auto& index : loop.indices)
            createBlock(index, isUninstantiated);
    }

    result->entries = entries.copy(comp);
    if (entries.empty()) {
        // Create block and add it so visitors can access the uninstantiated block; by
        // default diags from uninstantiated blocks are suppressed, so this is safe. This is used
        // for things like unused checking and with CompilationFlags::ElaborateUninstantiated.
        // It is still inacessible from gen_arr[0] due to how lookups work.
        createBlock(SVInt(32, 0, true), true);
        result->addMember(*entries[0]);
    }
    else {
        for (auto entry : entries)
            result->addMember(*entry);
    }

    return *result;
}

std::string GenerateBlockArraySymbol::getExternalName() const {
    if (!name.empty())
        return std::string(name);

    auto parent = getParentScope();
    SLANG_ASSERT(parent);

    return createGenBlkName(constructIndex, *parent);
}

void GenerateBlockArraySymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("constructIndex", constructIndex);
    if (initialExpression)
        serializer.write("initialExpression", *initialExpression);
    if (stopExpression)
        serializer.write("stopExpression", *stopExpression);
    if (iterExpression)
        serializer.write("iterExpression", *iterExpression);
    if (loopVariable)
        serializer.writeLink("loopVariable", *loopVariable);
}

// ----- SVMake VAMS FRONT-1: loops of analog blocks -----

// The place of a block made for a loop in the scope that holds the loop: after everything that the
// loop can see. LookupLocation::after adds one, so the largest index has to stay free.
static SymbolIndex getLoopBlockIndex(const ASTContext& context) {
    return SymbolIndex(std::min(uint32_t(context.getLocation().getIndex()), UINT32_MAX - 1));
}

Statement* StatementBlockSymbol::tryUnrollGenvarLoop(const ForLoopStatementSyntax& syntax,
                                                     const ASTContext& context,
                                                     Statement::StatementContext& stmtCtx) {
    // The name in `for (name = ...` says which kind of loop this is.
    if (syntax.initializers.empty() ||
        !BinaryExpressionSyntax::isKind(syntax.initializers[0]->kind)) {
        return nullptr;
    }

    auto& init = syntax.initializers[0]->as<BinaryExpressionSyntax>();
    if (init.left->kind != SyntaxKind::IdentifierName)
        return nullptr;

    auto genvar = init.left->as<IdentifierNameSyntax>().identifier;
    LookupResult found;
    Lookup::name(init.left->as<NameSyntax>(), context, LookupFlags::NoUndeclaredError, found);
    if (!found.found)
        return nullptr;

    auto& comp = context.getCompilation();
    auto fail = [&]() -> Statement* {
        return comp.emplace<InvalidStatement>(nullptr);
    };

    auto& symbol = *found.found;
    if (symbol.kind == SymbolKind::Parameter && symbol.as<ParameterSymbol>().isFromGenvar()) {
        auto& diag = context.addDiag(diag::GenvarLoopSameGenvar, genvar.range());
        diag << genvar.valueText();
        return fail();
    }
    if (symbol.kind != SymbolKind::Genvar)
        return nullptr;
    comp.noteReference(symbol);

    // A.6.2, A.6.4: only an analog_statement can be an analog_loop_generate_statement. The grammar has
    // none in the statement of an event control either, but the example of 5.5.2 has one there: its
    // body is unrolled, and what an event's statement can't hold stays an error in it (SVMake VD-126).
    if (context.flags.has(ASTFlags::AnalogInitial)) {
        context.addDiag(diag::GenvarLoopNotAllowed, syntax.forKeyword.range())
            << "an analog initial block"sv;
        return fail();
    }

    if (init.kind != SyntaxKind::AssignmentExpression || syntax.initializers.size() != 1 ||
        syntax.steps.size() != 1 || !syntax.stopExpr) {
        context.addDiag(diag::GenvarLoopSyntax, syntax.forKeyword.range());
        return fail();
    }

    // An earlier loop ran into the limit, and that was reported.
    if (stmtCtx.numGenvarSteps > comp.getOptions().maxGenerateSteps)
        return fail();

    const auto scopeIndex = getLoopBlockIndex(context);
    auto loop = evalGenvarLoop(context, scopeIndex, genvar, symbol, *init.right,
                               init.operatorToken.range(), *syntax.stopExpr, *syntax.steps[0],
                               syntax.forKeyword.range(), syntax.forKeyword.location(),
                               /* baseCount */ 1, stmtCtx.numGenvarSteps);
    if (loop.unknownStop) {
        context.addDiag(diag::GenvarLoopUnknownCondition, syntax.stopExpr->sourceRange())
            << genvar.valueText();
        return fail();
    }
    if (!loop.complete || !loop.valid)
        return fail();

    // break and continue don't reach through a genvar loop.
    const auto savedFlags = stmtCtx.flags;
    const auto savedBlocks = stmtCtx.blocks;
    stmtCtx.flags &= ~StatementFlags::InLoop;
    auto guard = ScopeGuard([&] {
        stmtCtx.flags = savedFlags;
        stmtCtx.blocks = savedBlocks;
    });

    bool anyBad = false;
    SmallVector<const Statement*> iterations;
    for (auto& index : loop.indices) {
        auto block = comp.emplace<StatementBlockSymbol>(comp, "", syntax.forKeyword.location(),
                                                        StatementBlockKind::Sequential,
                                                        VariableLifetime::Static);
        block->isAnalogLoopBlock = true;
        block->setSyntax(syntax);
        block->setTemporaryParent(*context.scope, scopeIndex);

        auto value = comp.emplace<ParameterSymbol>(genvar.valueText(), genvar.location(),
                                                   /* isLocal */ true, /* isPort */ false);
        value->setSyntax(*init.left);
        value->setType(comp.getIntegerType());
        value->setValue(comp, index, /* needsCoercion */ false);
        value->setIsFromGenvar(true);
        comp.noteReference(*value);
        block->addMember(*value);
        block->blocks = Statement::createAndAddBlockItems(*block, *syntax.statement,
                                                          /* labelHandled */ false);

        auto blockContext = context;
        blockContext.scope = block;
        blockContext.lookupIndex = SymbolIndex(UINT32_MAX);
        blockContext.flags |= ASTFlags::AnalogGenvarLoop;

        stmtCtx.blocks = block->blocks;
        auto& body = Statement::bind(*syntax.statement, blockContext, stmtCtx);
        auto stmt = comp.emplace<BlockStatement>(body, StatementBlockKind::Sequential,
                                                 syntax.sourceRange());
        stmt->blockSymbol = block;
        stmt->syntax = &syntax;
        block->stmt = stmt;
        iterations.push_back(stmt);
        anyBad |= body.bad();

        // The other iterations have the same errors, and a nested loop could go on for long.
        if (anyBad)
            break;
    }

    auto result = comp.emplace<StatementList>(iterations.copy(comp), syntax.sourceRange());
    auto header = comp.emplace<StatementList::GenvarLoopHeader>();
    header->variable = loop.variable;
    header->initial = loop.initial;
    header->stop = loop.stop;
    header->iter = loop.iter;
    header->indices = loop.indices.copy(comp);
    result->genvarLoop = header;
    if (anyBad)
        return comp.emplace<InvalidStatement>(result);
    return result;
}

std::span<const StatementBlockSymbol* const> StatementBlockSymbol::createAnalogLoopBlocks(
    const ForLoopStatementSyntax& syntax, const ASTContext& context) {

    // The enums and checker instances that can come back here are not part of Verilog-AMS.
    SmallVector<const SyntaxNode*> extraMembers;
    SmallVector<const SyntaxNode*> enumSyntax;
    auto blocks = Statement::createBlockItems(*context.scope, *syntax.statement,
                                              /* labelHandled */ false, extraMembers, enumSyntax);
    for (auto node : extraMembers)
        context.addDiag(diag::NotAllowedInAnalogLoop, node->sourceRange()) << "this item"sv;
    for (auto node : enumSyntax)
        context.addDiag(diag::NotAllowedInAnalogLoop, node->sourceRange()) << "an enumeration"sv;

    const auto scopeIndex = getLoopBlockIndex(context);
    for (auto block : blocks) {
        // const_cast is fine; the blocks were made just now.
        auto mutableBlock = const_cast<StatementBlockSymbol*>(block);
        mutableBlock->isAnalogLoopBlock = true;
        mutableBlock->setTemporaryParent(*context.scope, scopeIndex);
    }
    return blocks;
}

} // namespace slang::ast
