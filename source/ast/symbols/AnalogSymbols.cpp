//------------------------------------------------------------------------------
// AnalogSymbols.cpp
// SVMake VAMS P0.1: Verilog-AMS (Accellera VAMS-2023) symbols
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "slang/ast/symbols/AnalogSymbols.h"

#include <fmt/format.h>

#include "slang/ast/ASTContext.h"
#include "slang/ast/ASTSerializer.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/Expression.h"
#include "slang/ast/Lookup.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/expressions/SelectExpressions.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/LookupDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxFacts.h"
#include "slang/syntax/SyntaxVisitor.h"
#include "slang/util/String.h"

namespace slang::ast {

using namespace syntax;
using namespace parsing;

bool isInAnalogBlock(const SyntaxNode& syntax) {
    for (auto node = syntax.parent; node; node = node->parent) {
        if (node->kind == SyntaxKind::AnalogBlock)
            return true;
        if (!StatementSyntax::isKind(node->kind) && MemberSyntax::isKind(node->kind))
            return false;
    }
    return false;
}

void AnalogFunctionChecker::check(const SubroutineSymbol& function) {
    auto [it, inserted] = states.emplace(&function, State::Active);
    if (!inserted)
        return;

    auto scope = function.getParentScope();
    SLANG_ASSERT(scope);

    auto formals = function.getArguments();
    if (formals.empty())
        scope->addDiag(diag::AnalogFunctionNoFormal, function.location) << function.name;
    for (auto formal : formals) {
        auto& type = formal->getType();
        auto elem = &type;
        while (elem->isUnpackedArray())
            elem = elem->getArrayElementType();
        if (!elem->isError() && !elem->isFloating() && !elem->isString() &&
            !elem->isMatching(scope->getCompilation().getIntegerType())) {
            scope->addDiag(diag::AnalogFunctionFormalType, formal->location) << formal->name;
        }
    }

    auto isOwn = [&](const Symbol& symbol) {
        for (auto s = symbol.getParentScope(); s; s = s->asSymbol().getParentScope()) {
            if (&s->asSymbol() == &function)
                return true;
        }
        return false;
    };

    // A walk with a memo: every function is entered once, however many calls there are.
    SmallVector<std::pair<const SubroutineSymbol*, SourceRange>> callees;
    ASTContext context(function, LookupLocation::max);
    auto& body = function.getBody();
    if (!body.bad()) {
        body.visit(makeVisitor(
            [&](auto& visitor, const CallExpression& call) {
                if (!call.isSystemCall()) {
                    auto callee = std::get<0>(call.subroutine);
                    if (callee->isAnalog)
                        callees.push_back({callee, call.sourceRange});
                }
                visitor.visitDefault(call);
            },
            [&](auto&, const ValueExpressionBase& value) {
                auto& symbol = value.symbol;
                if ((VariableSymbol::isKind(symbol.kind) || symbol.kind == SymbolKind::Net) &&
                    !isOwn(symbol)) {
                    context.addDiag(diag::AnalogFunctionReference, value.sourceRange)
                        << symbol.name << function.name;
                }
            }));
    }

    for (auto [callee, range] : callees) {
        if (auto state = states.find(callee); state == states.end())
            check(*callee);
        else if (state->second == State::Active)
            context.addDiag(diag::AnalogFunctionRecursion, range) << callee->name;
    }
    states[&function] = State::Done;
}

bool isVamsScope(const Scope& scope) {
    const Scope* current = &scope;
    while (current) {
        auto& sym = current->asSymbol();
        switch (sym.kind) {
            case SymbolKind::InstanceBody:
                return sym.as<InstanceBodySymbol>().getDefinition().isVams;
            case SymbolKind::CompilationUnit:
            case SymbolKind::Root:
            case SymbolKind::Package:
                return false;
            default:
                break;
        }
        current = sym.getParentScope();
    }
    return false;
}

// ----- Disciplines in declarations -----

DisciplineType DisciplineType::split(const Scope& scope, const DataTypeSyntax& syntax) {
    // SVMake VAMS P0.1: `electrical [3:0] bus;` parses as a named type with a select on the name.
    if (syntax.kind != SyntaxKind::NamedType || !isVamsScope(scope))
        return {};

    Token identifier;
    const IdentifierSelectNameSyntax* select = nullptr;
    auto& name = *syntax.as<NamedTypeSyntax>().name;
    if (name.kind == SyntaxKind::IdentifierSelectName) {
        select = &name.as<IdentifierSelectNameSyntax>();
        identifier = select->identifier;
    }
    else if (name.kind == SyntaxKind::IdentifierName) {
        identifier = name.as<IdentifierNameSyntax>().identifier;
    }
    else {
        return {};
    }

    // A local symbol of the same name wins.
    auto& comp = scope.getCompilation();
    auto discipline = comp.getDiscipline(identifier.valueText());
    if (!discipline || Lookup::unqualified(scope, identifier.valueText()))
        return {};

    // The range becomes the packed dimension (VAMS-2023 3.6.3).
    SmallVector<VariableDimensionSyntax*> dims;
    if (select) {
        for (auto sel : select->selectors) {
            if (!sel->selector || sel->selector->kind != SyntaxKind::SimpleRangeSelect) {
                scope.addDiag(diag::VamsNotSupported, sel->sourceRange())
                    << "discipline net declarations with this range"sv;
                continue;
            }
            auto clone = deepClone(*sel->selector, comp);
            auto spec = comp.emplace<RangeDimensionSpecifierSyntax>(*clone);
            dims.push_back(comp.emplace<VariableDimensionSyntax>(sel->openBracket, spec,
                                                                 sel->closeBracket));
        }
    }

    DisciplineType result;
    result.discipline = discipline;
    result.type = comp.emplace<ImplicitTypeSyntax>(
        Token(), SyntaxList<VariableDimensionSyntax>(comp, dims),
        Token(comp, TokenKind::Placeholder, {}, {}, identifier.location()));
    return result;
}

void DisciplineUse::check() const {
    auto& name = symbol->name;
    if (symbol->kind == SymbolKind::Variable) {
        // 3.6.3: disciplines of nets and regs. The discipline of a reg is a digital one (7.2.3).
        if (discipline->isContinuous()) {
            scope->addDiag(diag::DisciplineOnVariable, range) << name << discipline->name;
            return;
        }

        auto& ct = symbol->getType().getCanonicalType();
        if (ct.isError())
            return;
        if (ct.kind != SymbolKind::ScalarType && ct.kind != SymbolKind::PackedArrayType) {
            scope->addDiag(diag::DisciplineNotReg, range) << name << symbol->getType();
            return;
        }
    }
    else if (discipline->isContinuous()) {
        // A digital driver on an analog net needs a connect module. One that stands in the
        // declaration itself is seen nowhere else, so refuse it here.
        auto syntax = symbol->getSyntax();
        auto notSupported = [&](std::string_view what) {
            scope->addDiag(diag::VamsNotSupported, range) << what;
        };

        const DeclaratorSyntax* decl = syntax ? syntax->as_if<DeclaratorSyntax>() : nullptr;
        if (decl && decl->initializer) {
            notSupported("assignment (a digital driver) in the declaration of a net with a "
                         "continuous discipline"sv);
            return;
        }

        if (decl && decl->parent && decl->parent->kind == SyntaxKind::NetDeclaration) {
            auto& netDecl = decl->parent->as<NetDeclarationSyntax>();
            if (netDecl.strength || netDecl.delay) {
                notSupported("strength or delay (of a digital driver) in the declaration of a net "
                             "with a continuous discipline"sv);
                return;
            }

            // Only a net type written there: with `default_nettype the net is an analog one.
            switch (netDecl.netType.kind) {
                case TokenKind::Supply0Keyword:
                case TokenKind::Supply1Keyword:
                case TokenKind::Tri0Keyword:
                case TokenKind::Tri1Keyword:
                case TokenKind::TriRegKeyword:
                    notSupported(fmt::format("'{}' net with a continuous discipline",
                                             netDecl.netType.valueText()));
                    return;
                default:
                    break;
            }
        }
    }

    if (type) {
        auto& declared = symbol->getType();
        auto& own = scope->getCompilation().getType(
            *type, ASTContext(*scope, LookupLocation(scope, uint32_t(index))));
        if (declared.isError() || own.isError())
            return;

        if (declared.isUnpackedArray()) {
            scope->addDiag(diag::VamsNotSupported, range) << "discipline of an array"sv;
        }
        else if (declared.isIntegral() && own.isIntegral()) {
            // 6.5.2.2: the ranges of the declarations are equal.
            auto isVector = [](const Type& t) {
                return t.getCanonicalType().kind == SymbolKind::PackedArrayType;
            };
            if (isVector(declared) != isVector(own) ||
                declared.getFixedRange() != own.getFixedRange() ||
                declared.getBitWidth() != own.getBitWidth()) {
                scope->addDiag(diag::DisciplineRangeMismatch, range) << name;
            }
        }
    }
}

// ----- NatureSymbol -----

static std::string_view nameValue(const ExpressionSyntax& expr) {
    if (expr.kind == SyntaxKind::IdentifierName)
        return expr.as<IdentifierNameSyntax>().identifier.valueText();
    return {};
}

void NatureSymbol::resolve() const {
    if (resolved || resolving)
        return;
    resolving = true;

    auto scope = getParentScope();
    auto syntax = getSyntax();
    SLANG_ASSERT(scope && syntax);
    auto& comp = scope->getCompilation();
    auto& decl = syntax->as<NatureDeclarationSyntax>();
    ASTContext context(*scope, LookupLocation::max);

    // parent_nature ::= nature_identifier | discipline_identifier . potential_or_flow
    if (auto pc = decl.parent) {
        auto parentName = pc->name.valueText();
        if (pc->dot) {
            auto disc = comp.getDiscipline(parentName);
            if (!disc) {
                if (!parentName.empty())
                    scope->addDiag(diag::UnknownDiscipline, pc->name.range()) << parentName;
            }
            else {
                parent = pc->potentialOrFlow.kind == TokenKind::FlowKeyword ? disc->getFlow()
                                                                            : disc->getPotential();
            }
        }
        else if (!parentName.empty()) {
            parent = comp.getNature(parentName);
            if (!parent)
                scope->addDiag(diag::UnknownNature, pc->name.range()) << parentName;
        }

        if (parent) {
            parent->resolve();
            if (parent == this || parent->resolving) {
                // A cycle in the parent chain.
                scope->addDiag(diag::NatureCycle, pc->name.range()) << name;
                parent = nullptr;
            }
        }
    }

    bool hasAccess = false, hasUnits = false, hasAbsTol = false;
    SmallVector<UserAttribute> users;
    for (auto item : decl.items) {
        auto attrName = item->name.valueText();
        auto& value = *item->value;
        switch (item->name.kind) {
            case TokenKind::AccessKeyword: {
                // 3.6.1.2: an identifier, by name; a derived nature cannot change it.
                auto name = nameValue(value);
                if (name.empty()) {
                    scope->addDiag(diag::NatureAttributeNotName, value.sourceRange()) << attrName;
                }
                else if (parent) {
                    scope->addDiag(diag::NatureAttributeChanged, item->name.range()) << attrName;
                }
                else {
                    accessName = name;
                }
                hasAccess = true;
                break;
            }
            case TokenKind::UnitsKeyword: {
                // 3.6.1.2: a string; a derived nature cannot define or change it.
                if (parent) {
                    scope->addDiag(diag::NatureAttributeChanged, item->name.range()) << attrName;
                    break;
                }
                auto& expr = Expression::bind(value, context);
                auto cv = context.eval(expr);
                if (expr.bad()) {
                }
                else if (!expr.isImplicitString() && !cv.isString()) {
                    scope->addDiag(diag::NatureUnitsNotString, value.sourceRange());
                }
                else if (cv) {
                    auto str = cv.isString() ? cv.str() : cv.convertToStr().str();
                    auto mem = (char*)comp.allocate(str.size(), 1);
                    std::ranges::copy(str, mem);
                    units = std::string_view(mem, str.size());
                }
                hasUnits = true;
                break;
            }
            case TokenKind::AbsTolKeyword: {
                auto& expr = Expression::bind(value, context);
                if (expr.bad()) {
                }
                else if (expr.kind == ExpressionKind::StringLiteral || !expr.type->isNumeric()) {
                    scope->addDiag(diag::NatureAbsTolNotNumeric, value.sourceRange());
                }
                else if (auto cv = context.eval(expr)) {
                    abstol = cv.convertToReal().real();
                }
                hasAbsTol = true;
                break;
            }
            case TokenKind::DdtNatureKeyword:
            case TokenKind::IdtNatureKeyword: {
                auto name = nameValue(value);
                if (name.empty()) {
                    scope->addDiag(diag::NatureAttributeNotName, value.sourceRange()) << attrName;
                    break;
                }
                if (!comp.getNature(name))
                    scope->addDiag(diag::UnknownNature, value.sourceRange()) << name;
                if (item->name.kind == TokenKind::DdtNatureKeyword)
                    ddtName = name;
                else
                    idtName = name;
                break;
            }
            default:
                users.push_back({attrName, &value});
                break;
        }
    }
    userAttributes = users.copy(comp);

    if (parent) {
        // Inherited attributes (3.6.1.1, 3.6.1.2).
        accessName = parent->getAccessName();
        units = parent->getUnits();
        if (!hasAbsTol)
            abstol = parent->getAbsTol();
        if (ddtName.empty() && parent->getDdtNature() != parent)
            ddtName = parent->getDdtNature() ? parent->getDdtNature()->name : ""sv;
        if (idtName.empty() && parent->getIdtNature() != parent)
            idtName = parent->getIdtNature() ? parent->getIdtNature()->name : ""sv;
    }
    else if (!decl.parent) {
        // 3.6.1.2: abstol, access and units are required for all base natures.
        auto missing = [&](std::string_view attr) {
            scope->addDiag(diag::NatureMissingAttribute, location) << name << attr;
        };
        if (!hasAbsTol)
            missing("abstol"sv);
        if (!hasAccess)
            missing("access"sv);
        if (!hasUnits)
            missing("units"sv);
    }

    resolving = false;
    resolved = true;
}

const NatureSymbol* NatureSymbol::getParent() const {
    resolve();
    return parent;
}

const NatureSymbol& NatureSymbol::getBase() const {
    auto current = this;
    for (int depth = 0; depth < 64; depth++) {
        auto p = current->getParent();
        if (!p)
            break;
        current = p;
    }
    return *current;
}

std::string_view NatureSymbol::getAccessName() const {
    resolve();
    return accessName;
}

std::string_view NatureSymbol::getUnits() const {
    resolve();
    return units;
}

std::optional<double> NatureSymbol::getAbsTol() const {
    resolve();
    return abstol;
}

const NatureSymbol* NatureSymbol::getDdtNature() const {
    resolve();
    if (ddtName.empty())
        return this;
    return getParentScope()->getCompilation().getNature(ddtName);
}

const NatureSymbol* NatureSymbol::getIdtNature() const {
    resolve();
    if (idtName.empty())
        return this;
    return getParentScope()->getCompilation().getNature(idtName);
}

std::span<const NatureSymbol::UserAttribute> NatureSymbol::getUserAttributes() const {
    resolve();
    return userAttributes;
}

void NatureSymbol::check() const {
    resolve();
}

void NatureSymbol::serializeTo(ASTSerializer& serializer) const {
    if (auto p = getParent())
        serializer.writeLink("parent", *p);
    serializer.write("access", getAccessName());
    serializer.write("units", getUnits());
    if (auto a = getAbsTol())
        serializer.write("abstol", *a);
    if (auto d = getDdtNature(); d && d != this)
        serializer.writeLink("ddtNature", *d);
    if (auto i = getIdtNature(); i && i != this)
        serializer.writeLink("idtNature", *i);
}

// ----- ConnectRulesSymbol -----

bool ConnectRulesSymbol::checkParameters(const Scope& scope, const DefinitionSymbol& module,
                                         const ParameterValueAssignmentSyntax& syntax) const {
    // The parameters that an instance can set.
    SmallVector<std::string_view> settable;
    for (auto& param : module.parameters) {
        if (!param.isLocalParam)
            settable.push_back(param.name);
    }

    bool good = true;
    auto checkValue = [&](const ExpressionSyntax& expr) {
        ASTContext context(scope, LookupLocation::max);
        auto& value = Expression::bind(expr, context);
        if (value.bad())
            good = false;
        else if (!context.tryEval(value)) {
            scope.addDiag(diag::ConnectParameterNotConstant, expr.sourceRange());
            good = false;
        }
    };

    size_t ordered = 0;
    SmallSet<std::string_view, 4> seen;
    for (auto param : syntax.parameters) {
        if (param->kind == SyntaxKind::OrderedParamAssignment) {
            if (!seen.empty()) {
                scope.addDiag(diag::MixingOrderedAndNamedParams, param->sourceRange());
                return false;
            }
            ordered++;
            checkValue(*param->as<OrderedParamAssignmentSyntax>().expr);
            continue;
        }

        if (ordered) {
            scope.addDiag(diag::MixingOrderedAndNamedParams, param->sourceRange());
            return false;
        }

        auto& named = param->as<NamedParamAssignmentSyntax>();
        auto paramName = named.name.valueText();
        if (paramName.empty())
            return false;

        // 3.4.7: an alias stands for its parameter.
        auto target = paramName;
        for (auto& alias : module.parameterAliases) {
            if (alias.name == paramName)
                target = alias.target;
        }

        if (std::ranges::find(settable, target) == settable.end()) {
            scope.addDiag(diag::ConnectUnknownParameter, named.name.range())
                << module.name << paramName;
            good = false;
        }
        else if (!seen.insert(target).second) {
            scope.addDiag(diag::DuplicateParamAssignment, named.name.range()) << paramName;
            good = false;
        }
        if (named.expr)
            checkValue(*named.expr);
    }

    if (ordered > settable.size()) {
        scope.addDiag(diag::TooManyParamAssignments, syntax.sourceRange())
            << module.name << ordered << settable.size();
        good = false;
    }
    return good;
}

void ConnectRulesSymbol::resolve() const {
    if (resolved)
        return;
    resolved = true;

    auto scope = getParentScope();
    auto syntax = getSyntax();
    SLANG_ASSERT(scope && syntax);
    auto& comp = scope->getCompilation();

    // Null with a diagnostic if there is no such discipline.
    auto findDiscipline = [&](Token token) -> const DisciplineSymbol* {
        auto disciplineName = token.valueText();
        if (disciplineName.empty())
            return nullptr;
        auto result = comp.getDiscipline(disciplineName);
        if (!result)
            scope->addDiag(diag::UnknownDiscipline, token.range()) << disciplineName;
        return result;
    };

    auto addInsertion = [&](const ConnectInsertionSyntax& item) -> std::optional<Insertion> {
        Insertion result;
        result.syntax = &item;
        result.isSplit = item.mode.kind == TokenKind::SplitKeyword;

        auto moduleName = item.module.valueText();
        if (moduleName.empty())
            return std::nullopt;

        bool good = true;
        auto def = comp.tryGetDefinition(moduleName, *scope).definition;
        if (!def) {
            scope->addDiag(diag::ConnectUnknownModule, item.module.range()) << moduleName;
            good = false;
        }
        else if (def->kind != SymbolKind::Definition ||
                 !def->as<DefinitionSymbol>().isConnectModule) {
            auto& diag = scope->addDiag(diag::ConnectNotConnectModule, item.module.range());
            diag << moduleName;
            diag.addNote(diag::NoteDeclarationHere, def->location);
            good = false;
        }
        else {
            result.module = &def->as<DefinitionSymbol>();
            if (item.parameters)
                good = checkParameters(*scope, *result.module, *item.parameters);
        }

        if (item.first && item.second) {
            const ConnectPortSyntax* ports[] = {item.first, item.second};
            for (int i = 0; i < 2; i++) {
                result.disciplines[i] = findDiscipline(ports[i]->discipline);
                good &= result.disciplines[i] != nullptr;
                if (ports[i]->direction)
                    result.directions[i] = SemanticFacts::getDirection(ports[i]->direction.kind);
            }

            // 7.8: one shall be discrete and the other continuous.
            if (result.disciplines[0] && result.disciplines[1] &&
                result.disciplines[0]->isContinuous() == result.disciplines[1]->isContinuous()) {
                scope->addDiag(diag::ConnectTwoDisciplines,
                               SourceRange(item.first->sourceRange().start(),
                                           item.second->sourceRange().end()));
                good = false;
            }

            using enum ArgumentDirection;
            auto a = result.directions[0], b = result.directions[1];
            if (!((!a && !b) || (a == In && b == Out) || (a == Out && b == In) ||
                  (a == InOut && b == InOut))) {
                scope->addDiag(diag::ConnectDirections,
                               SourceRange(item.first->sourceRange().start(),
                                           item.second->sourceRange().end()));
                good = false;
            }
        }
        return good ? std::optional(result) : std::nullopt;
    };

    auto addResolution = [&](const ConnectResolutionSyntax& item) -> std::optional<Resolution> {
        Resolution result;
        result.syntax = &item;

        bool good = true;
        SmallVector<const DisciplineSymbol*> list;
        for (auto token : item.disciplines) {
            if (token.kind == TokenKind::Identifier) {
                list.push_back(findDiscipline(token));
                good &= list.back() != nullptr;
            }
        }
        result.disciplines = list.copy(comp);

        if (item.target.kind == TokenKind::Identifier) {
            result.target = findDiscipline(item.target);
            good &= result.target != nullptr;
        }
        return good ? std::optional(result) : std::nullopt;
    };

    SmallVector<Insertion> insertionList;
    SmallVector<Resolution> resolutionList;
    for (auto item : syntax->as<ConnectRulesDeclarationSyntax>().items) {
        if (item->kind == SyntaxKind::ConnectInsertion) {
            if (auto insertion = addInsertion(item->as<ConnectInsertionSyntax>()))
                insertionList.push_back(*insertion);
        }
        else if (auto resolution = addResolution(item->as<ConnectResolutionSyntax>())) {
            resolutionList.push_back(*resolution);
        }
    }
    insertions = insertionList.copy(comp);
    resolutions = resolutionList.copy(comp);
}

std::span<const ConnectRulesSymbol::Insertion> ConnectRulesSymbol::getInsertions() const {
    resolve();
    return insertions;
}

std::span<const ConnectRulesSymbol::Resolution> ConnectRulesSymbol::getResolutions() const {
    resolve();
    return resolutions;
}

void ConnectRulesSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.startArray("insertions");
    for (auto& insertion : getInsertions()) {
        serializer.startObject();
        serializer.write("module", insertion.module->name);
        serializer.write("mode", insertion.isSplit ? "split"sv : "merged"sv);
        serializer.endObject();
    }
    serializer.endArray();

    serializer.startArray("resolutions");
    for (auto& resolution : getResolutions()) {
        serializer.startObject();
        serializer.write("target", resolution.target ? resolution.target->name : "exclude"sv);
        serializer.endObject();
    }
    serializer.endArray();
}

// ----- DisciplineSymbol -----

void DisciplineSymbol::resolve() const {
    if (resolved)
        return;
    resolved = true;

    auto scope = getParentScope();
    auto syntax = getSyntax();
    SLANG_ASSERT(scope && syntax);
    auto& comp = scope->getCompilation();
    auto& decl = syntax->as<DisciplineDeclarationSyntax>();

    bool sawPotential = false, sawFlow = false, sawDomain = false;
    for (auto item : decl.items) {
        switch (item->kind) {
            case SyntaxKind::DisciplineNatureBinding: {
                auto& nb = item->as<DisciplineNatureBindingSyntax>();
                bool isFlow = nb.potentialOrFlow.kind == TokenKind::FlowKeyword;
                bool& seen = isFlow ? sawFlow : sawPotential;
                if (seen) {
                    scope->addDiag(diag::DisciplineDuplicateBinding, nb.potentialOrFlow.range())
                        << name << (isFlow ? "flow nature"sv : "potential nature"sv);
                    break;
                }
                seen = true;

                auto natureName = nb.nature.valueText();
                auto nature = comp.getNature(natureName);
                if (!nature) {
                    if (!natureName.empty())
                        scope->addDiag(diag::UnknownNature, nb.nature.range()) << natureName;
                }
                else if (isFlow) {
                    flow = nature;
                }
                else {
                    potential = nature;
                }
                break;
            }
            case SyntaxKind::DisciplineDomainBinding: {
                auto& db = item->as<DisciplineDomainBindingSyntax>();
                if (sawDomain) {
                    scope->addDiag(diag::DisciplineDuplicateBinding, db.domain.range())
                        << name << "domain"sv;
                    break;
                }
                sawDomain = true;
                domain = db.value.kind == TokenKind::DiscreteKeyword ? Domain::Discrete
                                                                     : Domain::Continuous;
                break;
            }
            default:
                // Attribute overrides (3.6.2.5) are stored in the syntax; their semantics
                // are P1.
                break;
        }
    }

    // 3.6.2.2: a domain of discrete with a nature binding is an error.
    if (domain == Domain::Discrete && (potential || flow))
        scope->addDiag(diag::DisciplineDiscreteNature, location) << name;

    if (potential && flow && !potential->getAccessName().empty() &&
        potential->getAccessName() == flow->getAccessName()) {
        scope->addDiag(diag::DisciplineAccessConflict, location)
            << name << potential->getAccessName();
    }
}

const NatureSymbol* DisciplineSymbol::getPotential() const {
    resolve();
    return potential;
}

const NatureSymbol* DisciplineSymbol::getFlow() const {
    resolve();
    return flow;
}

DisciplineSymbol::Domain DisciplineSymbol::getDomain() const {
    resolve();
    return domain;
}

DisciplineSymbol::Domain DisciplineSymbol::getEffectiveDomain() const {
    resolve();
    if (domain != Domain::Unspecified)
        return domain;
    // 3.6.2.2: the default domain is continuous for a discipline that binds natures.
    return (potential || flow) ? Domain::Continuous : Domain::Unspecified;
}

bool DisciplineSymbol::isNatureless() const {
    resolve();
    return !potential && !flow;
}

bool DisciplineSymbol::isDomainless() const {
    resolve();
    return domain == Domain::Unspecified && isNatureless();
}

bool DisciplineSymbol::areCompatible(const NatureSymbol* a, const NatureSymbol* b) {
    // Self rule, non-existent binding rule.
    if (a == b || !a || !b)
        return true;

    // Base nature rule and derived nature rule: compatible when they share a base.
    if (&a->getBase() == &b->getBase())
        return true;

    // Units value rule.
    auto ua = a->getUnits(), ub = b->getUnits();
    return !ua.empty() && ua == ub;
}

bool DisciplineSymbol::isCompatibleWith(const DisciplineSymbol& other) const {
    // Self rule.
    if (this == &other)
        return true;

    // Domainless discipline rule.
    if (isDomainless() || other.isDomainless())
        return true;

    // Domain incompatibility rule.
    if (getEffectiveDomain() != other.getEffectiveDomain())
        return false;

    // Natureless discipline rule (same domain established above).
    if (isNatureless() || other.isNatureless())
        return true;

    // Potential and flow incompatibility rules.
    return areCompatible(getPotential(), other.getPotential()) &&
           areCompatible(getFlow(), other.getFlow());
}

void DisciplineSymbol::check() const {
    resolve();
}

void DisciplineSymbol::serializeTo(ASTSerializer& serializer) const {
    if (auto p = getPotential())
        serializer.writeLink("potential", *p);
    if (auto f = getFlow())
        serializer.writeLink("flow", *f);
    switch (getDomain()) {
        case Domain::Discrete:
            serializer.write("domain", "discrete"sv);
            break;
        case Domain::Continuous:
            serializer.write("domain", "continuous"sv);
            break;
        case Domain::Unspecified:
            break;
    }
}

// ----- AnalogTerminal -----

// An upward name can resolve to another symbol in each instance, so its scope must not share a
// cached body. Value expressions note this themselves.
static const HierarchicalReference* noteUpward(const LookupResult& result, const Expression* expr,
                                               const ASTContext& context) {
    auto& comp = context.getCompilation();
    auto ref = comp.emplace<HierarchicalReference>(HierarchicalReference::fromLookup(comp, result));
    ref->expr = expr;
    if (ref->isUpward())
        comp.noteUpwardReference(*context.scope, *ref);
    return ref;
}

AnalogTerminal AnalogTerminal::bind(const ExpressionSyntax& syntax, const ASTContext& context) {
    AnalogTerminal result;
    auto& expr = Expression::bind(syntax, context);
    result.expr = &expr;
    if (expr.bad())
        return result;

    const Expression* base = &expr;
    std::optional<int32_t> index;
    if (expr.kind == ExpressionKind::ElementSelect) {
        auto& es = expr.as<ElementSelectExpression>();
        base = &es.value();
        auto cv = context.tryEval(es.selector());
        if (!cv.isInteger()) {
            context.addDiag(diag::BranchTerminalNotNet, expr.sourceRange);
            return result;
        }
        index = cv.integer().as<int32_t>();
    }

    // A net of another instance is a terminal like any other (5.5.4).
    if (!ValueExpressionBase::isKind(base->kind) ||
        base->as<ValueExpressionBase>().symbol.kind != SymbolKind::Net) {
        context.addDiag(diag::BranchTerminalNotNet, expr.sourceRange);
        return result;
    }

    auto& net = base->as<ValueExpressionBase>().symbol.as<NetSymbol>();
    result.check(net, index, context);
    return result;
}

void AnalogTerminal::check(const NetSymbol& candidate, std::optional<int32_t> bit,
                           const ASTContext& context) {
    if (!candidate.discipline || !candidate.discipline->isContinuous()) {
        context.addDiag(diag::BranchTerminalNoDiscipline, expr->sourceRange) << candidate.name;
        return;
    }

    if (!bit && candidate.getType().getBitWidth() > 1) {
        context.addDiag(diag::BranchVectorAccess, expr->sourceRange) << candidate.name;
        return;
    }

    net = &candidate;
    index = bit;
}

void AnalogTerminal::bindAll(const ExpressionSyntax& syntax, const ASTContext& context,
                             SmallVectorBase<AnalogTerminal>& results, bool& isVector) {
    auto& expr = Expression::bind(syntax, context);
    if (expr.bad())
        return;

    const Expression* base = &expr;
    if (expr.kind == ExpressionKind::RangeSelect)
        base = &expr.as<RangeSelectExpression>().value();
    if (!ValueExpressionBase::isKind(base->kind) ||
        base->as<ValueExpressionBase>().symbol.kind != SymbolKind::Net) {
        results.push_back(bind(syntax, context)); // an element, or an error
        return;
    }

    auto& candidate = base->as<ValueExpressionBase>().symbol.as<NetSymbol>();
    auto& type = candidate.getType();
    if (!candidate.discipline || !candidate.discipline->isContinuous() || type.isScalar() ||
        !type.isIntegral() || !type.hasFixedRange()) {
        results.push_back(bind(syntax, context));
        return;
    }

    auto part = type.getFixedRange();
    if (type.getBitWidth() != part.fullWidth()) {
        context.addDiag(diag::VamsNotSupported, expr.sourceRange)
            << "branch terminals of several dimensions"sv;
        return;
    }
    if (base != &expr) {
        auto& select = expr.as<RangeSelectExpression>();
        auto left = context.evalInteger(select.left());
        auto right = context.evalInteger(select.right());
        if (!left || !right)
            return;

        std::optional<ConstantRange> selected = ConstantRange{*left, *right};
        if (select.getSelectionKind() != RangeSelectionKind::Simple) {
            selected = ConstantRange::getIndexedRange(
                *left, *right, part.isDescending(),
                select.getSelectionKind() == RangeSelectionKind::IndexedUp);
        }
        // Binding has reported a part outside of the range, unless that was turned off.
        if (!selected || !part.containsPoint(selected->left) ||
            !part.containsPoint(selected->right)) {
            context.addDiag(diag::BranchTerminalNotNet, expr.sourceRange);
            return;
        }
        part = *selected;
    }

    isVector = true;
    const uint64_t count = part.fullWidth();
    for (uint64_t i = 0; i < count && i <= BranchSymbol::MaxElements; i++) {
        AnalogTerminal terminal;
        terminal.expr = &expr;
        terminal.net = &candidate;
        terminal.index = part.isDescending() ? int32_t(part.left - int64_t(i))
                                             : int32_t(part.left + int64_t(i));
        results.push_back(terminal);
    }
}

AnalogTerminal AnalogTerminal::bind(const ExpressionSyntax& syntax, const InstanceSymbol& instance,
                                    const HierarchicalReference& path, const ASTContext& context) {
    // 5.5.5: the terminals of `u.branch(a, b)` are nets of `u`, so names of the reader's scope
    // must not be found. An index is a constant of the reader.
    auto& comp = context.getCompilation();
    auto range = syntax.sourceRange();
    AnalogTerminal result;

    Token name;
    std::optional<int32_t> index;
    if (syntax.kind == SyntaxKind::IdentifierName) {
        name = syntax.as<IdentifierNameSyntax>().identifier;
    }
    else if (syntax.kind == SyntaxKind::IdentifierSelectName) {
        auto& select = syntax.as<IdentifierSelectNameSyntax>();
        if (select.selectors.size() == 1 && select.selectors[0]->selector &&
            select.selectors[0]->selector->kind == SyntaxKind::BitSelect) {
            auto& expr = Expression::bind(
                *select.selectors[0]->selector->as<BitSelectSyntax>().expr, context);
            if (expr.bad())
                return result;
            if (auto cv = context.tryEval(expr); cv.isInteger())
                index = cv.integer().as<int32_t>();
            if (index)
                name = select.identifier;
        }
    }

    if (!name) {
        context.addDiag(diag::HierarchicalBranchTerminal, range);
        return result;
    }
    if (name.isMissing())
        return result;

    auto symbol = instance.body.find(name.valueText());
    if (!symbol) {
        context.addDiag(diag::UndeclaredIdentifier, name.range()) << name.valueText();
        return result;
    }
    if (symbol->kind != SymbolKind::Net) {
        context.addDiag(diag::HierarchicalBranchTerminal, range);
        return result;
    }

    auto& candidate = symbol->as<NetSymbol>();
    if (index) {
        auto& type = candidate.getType();
        if (type.isError())
            return result;
        if (!type.isIntegral() || type.isScalar() ||
            !type.getFixedRange().containsPoint(*index)) {
            context.addDiag(diag::HierarchicalBranchTerminal, range);
            return result;
        }
    }

    // @a path ends with another net of the instance.
    HierarchicalReference ref = path;
    SmallVector<HierarchicalReference::Element> elements;
    if (!path.path.empty())
        elements.append_range(path.path.subspan(0, path.path.size() - 1));
    elements.push_back(HierarchicalReference::Element(candidate));
    ref.path = elements.copy(comp);
    ref.target = &candidate;
    result.expr = comp.emplace<HierarchicalValueExpression>(*context.scope, candidate, ref, range);
    result.check(candidate, index, context);
    return result;
}

// ----- PortBranch -----

static PortBranch portBranchOf(const Symbol& symbol, SourceRange range, const ASTContext& context) {
    auto notPort = [&] {
        context.addDiag(diag::PortBranchNotPort, range) << symbol.name;
        return PortBranch{};
    };

    auto scope = symbol.getParentScope();
    if (!scope || scope->asSymbol().kind != SymbolKind::InstanceBody)
        return notPort();

    const PortSymbol* found = nullptr;
    auto consider = [&](const PortSymbol& port) {
        if (!found && port.internalSymbol == &symbol)
            found = &port;
    };
    for (auto port : scope->asSymbol().as<InstanceBodySymbol>().getPortList()) {
        if (port->kind == SymbolKind::Port) {
            consider(port->as<PortSymbol>());
        }
        else if (port->kind == SymbolKind::MultiPort) {
            for (auto part : port->as<MultiPortSymbol>().ports)
                consider(*part);
        }
    }
    if (!found)
        return notPort();

    auto net = symbol.as_if<NetSymbol>();
    if (!net || !net->discipline || !net->discipline->isContinuous()) {
        context.addDiag(diag::BranchTerminalNoDiscipline, range) << symbol.name;
        return {};
    }
    if (net->getType().getBitWidth() > 1) {
        context.addDiag(diag::VamsNotSupported, range) << "vector port branches"sv;
        return {};
    }
    return {found, net->discipline};
}

PortBranch PortBranch::bind(const PortBranchExpressionSyntax& syntax, const ASTContext& context) {
    auto& name = *syntax.port;
    LookupResult result;
    Lookup::name(name, context, LookupFlags::ForceHierarchical, result);
    result.reportDiags(context);
    if (!result.found)
        return {};
    if (!result.selectors.empty()) {
        context.addDiag(diag::VamsNotSupported, name.sourceRange()) << "vector port branches"sv;
        return {};
    }

    auto branch = portBranchOf(*result.found, name.sourceRange(), context);
    if (branch.port)
        noteUpward(result, nullptr, context);
    return branch;
}

PortBranch PortBranch::bind(const PortBranchExpressionSyntax& syntax,
                            const InstanceBodySymbol& body, const ASTContext& context) {
    auto& name = *syntax.port;
    if (name.kind != SyntaxKind::IdentifierName) {
        context.addDiag(diag::HierarchicalBranchTerminal, name.sourceRange());
        return {};
    }

    auto identifier = name.as<IdentifierNameSyntax>().identifier;
    if (identifier.isMissing())
        return {};

    auto symbol = body.find(identifier.valueText());
    if (!symbol) {
        context.addDiag(diag::UndeclaredIdentifier, identifier.range()) << identifier.valueText();
        return {};
    }
    return portBranchOf(*symbol, name.sourceRange(), context);
}

// ----- BranchSymbol -----

void BranchSymbol::fromSyntax(const Scope& scope, const BranchDeclarationSyntax& syntax,
                              SmallVectorBase<const BranchSymbol*>& results) {
    auto& comp = scope.getCompilation();
    for (auto decl : syntax.declarators) {
        auto branch = comp.emplace<BranchSymbol>(decl->name.valueText(), decl->name.location());
        branch->setSyntax(syntax);
        branch->setAttributes(scope, syntax.attributes);
        results.push_back(branch);
    }
}

void BranchSymbol::resolve() const {
    if (resolved)
        return;
    resolved = true;

    auto scope = getParentScope();
    auto syntax = getSyntax();
    SLANG_ASSERT(scope && syntax);
    auto& decl = syntax->as<BranchDeclarationSyntax>();
    if (decl.terminals.empty())
        return;

    // Only the first declarator reports the extra-terminal, same-terminal and compatibility
    // errors, so `branch (a,b) x, y;` reports them once.
    bool first = decl.declarators.empty() || decl.declarators[0]->name.location() == location;
    ASTContext context(*scope, LookupLocation::after(*this), ASTFlags::NonProcedural);

    // 3.12.1: branch ( < port_identifier > )
    for (auto terminal : decl.terminals) {
        if (terminal->kind != SyntaxKind::PortBranchExpression)
            continue;
        if (decl.terminals.size() > 1) {
            if (first)
                context.addDiag(diag::PortBranchTerminals, terminal->sourceRange());
            return;
        }
        auto branch = PortBranch::bind(terminal->as<PortBranchExpressionSyntax>(), context);
        port = branch.port;
        discipline = branch.discipline;
        return;
    }

    SmallVector<AnalogTerminal> pos, neg;
    bool posVector = false, negVector = false;
    AnalogTerminal::bindAll(*decl.terminals[0], context, pos, posVector);
    if (decl.terminals.size() > 1)
        AnalogTerminal::bindAll(*decl.terminals[1], context, neg, negVector);
    if (decl.terminals.size() > 2) {
        if (first)
            context.addDiag(diag::BranchTooManyTerminals, decl.terminals[2]->sourceRange());
        return;
    }

    if (pos.empty() || !pos[0].net || (decl.terminals.size() > 1 && (neg.empty() || !neg[0].net)))
        return;

    // 3.12: a terminal that is a scalar net is shared by all elements; two vectors have one size.
    const size_t size = posVector ? pos.size() : negVector ? neg.size() : 1;
    if (size > MaxElements) {
        context.addDiag(diag::BranchTooLarge, location) << name << MaxElements;
        return;
    }
    if (posVector && negVector && pos.size() != neg.size()) {
        context.addDiag(diag::BranchTerminalSizes, location) << name << pos.size() << neg.size();
        return;
    }

    std::optional<ConstantRange> declared;
    for (auto declarator : decl.declarators) {
        if (declarator->name.location() != location || declarator->dimensions.empty())
            continue;
        if (declarator->dimensions.size() > 1) {
            context.addDiag(diag::BranchDimensions, declarator->dimensions[1]->sourceRange());
            return;
        }
        auto dim = context.evalDimension(*declarator->dimensions[0], /* requireRange */ true,
                                         /* isPacked */ true);
        if (!dim.isRange())
            return;
        auto dimRange = declarator->dimensions[0]->sourceRange();
        if (!posVector && !negVector) {
            context.addDiag(diag::BranchRangeScalar, dimRange) << name;
            return;
        }
        if (dim.range.fullWidth() != size) {
            context.addDiag(diag::BranchRangeSize, dimRange)
                << dim.range.left << dim.range.right << name << size;
            return;
        }
        declared = dim.range;
    }

    for (size_t i = 0; i < size && !neg.empty(); i++) {
        if (pos[posVector ? i : 0].sameAs(neg[negVector ? i : 0])) {
            if (first)
                scope->addDiag(diag::BranchSameTerminal, decl.terminals[1]->sourceRange());
            return;
        }
    }

    positive = pos[0];
    if (!neg.empty())
        negative = neg[0];

    auto pd = positive.net->discipline;
    if (negative) {
        auto nd = negative->net->discipline;
        if (!pd->isCompatibleWith(*nd)) {
            if (first) {
                scope->addDiag(diag::BranchDisciplineMismatch, decl.terminals[1]->sourceRange())
                    << pd->name << nd->name;
            }
            return;
        }
        // A natureless discipline takes the other terminal's natures.
        if (pd->isNatureless())
            pd = nd;
    }
    discipline = pd;

    if (!posVector && !negVector)
        return;
    range = declared ? *declared : ConstantRange{0, int32_t(size) - 1};
    if (size == 1 && !declared)
        return; // a net [0:0] makes a scalar branch too, and one branch has two names

    auto& comp = scope->getCompilation();
    SmallVector<const BranchSymbol*> made;
    for (size_t i = 0; i < size; i++) {
        const int32_t at = range->isDescending() ? range->left - int32_t(i)
                                                 : range->left + int32_t(i);
        const std::string text = fmt::format("{}[{}]", name, at);
        auto element = comp.emplace<BranchSymbol>(
            toStringView(comp.copyFrom(std::span<const char>(text.data(), text.size()))), location);
        element->setSyntax(*syntax);
        element->setParent(*scope, getIndex());
        element->resolved = true;
        element->positive = pos[posVector ? i : 0];
        if (!neg.empty())
            element->negative = neg[negVector ? i : 0];
        element->discipline = pd;
        made.push_back(element);
    }
    elements = made.copy(comp);
}

std::optional<ConstantRange> BranchSymbol::getRange() const {
    resolve();
    return range;
}

const BranchSymbol* BranchSymbol::getElement(int32_t index) const {
    resolve();
    if (!range || !range->containsPoint(index))
        return nullptr;
    if (elements.empty())
        return this;
    return elements[size_t(range->isDescending() ? int64_t(range->left) - index
                                                 : int64_t(index) - range->left)];
}

const AnalogTerminal& BranchSymbol::getPositive() const {
    resolve();
    return positive;
}

const AnalogTerminal* BranchSymbol::getNegative() const {
    resolve();
    return negative ? &*negative : nullptr;
}

const PortSymbol* BranchSymbol::getPort() const {
    resolve();
    return port;
}

const DisciplineSymbol* BranchSymbol::getDiscipline() const {
    resolve();
    return discipline;
}

void BranchSymbol::serializeTo(ASTSerializer& serializer) const {
    if (auto& p = getPositive(); p.expr)
        serializer.write("positive", *p.expr);
    if (auto n = getNegative(); n && n->expr)
        serializer.write("negative", *n->expr);
    if (auto p = getPort())
        serializer.writeLink("port", *p);
    if (auto r = getRange())
        serializer.write("range", r->toString());
    if (auto d = getDiscipline())
        serializer.writeLink("discipline", *d);
}

} // namespace slang::ast

// ----- SVMake VAMS P0.1 C3: analog blocks, branch access, contributions -----

#include "slang/ast/EvalContext.h"
#include "slang/ast/Lookup.h"
#include "slang/ast/Statement.h"
#include "slang/ast/SystemSubroutine.h"
#include "slang/ast/statements/MiscStatements.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/diagnostics/ConstEvalDiags.h"
#include "slang/util/ScopeGuard.h"

namespace slang::ast {

using namespace syntax;
using namespace parsing;

AnalogBlockSymbol& AnalogBlockSymbol::fromSyntax(Scope& scope, const AnalogBlockSyntax& syntax) {
    auto& comp = scope.getCompilation();
    auto result = comp.emplace<AnalogBlockSymbol>(syntax.keyword.location(),
                                                  syntax.initial.kind == TokenKind::InitialKeyword);
    result->setSyntax(syntax);
    result->setAttributes(scope, syntax.attributes);
    result->stmtSyntax = syntax.statement;

    SmallVector<const SyntaxNode*> extraMembers;
    SmallVector<const SyntaxNode*> enumSyntax;
    result->blocks = Statement::createBlockItems(scope, *syntax.statement,
                                                 /* labelHandled */ false, extraMembers,
                                                 enumSyntax);
    for (auto node : enumSyntax)
        scope.addEnumMembers(*node);
    for (auto b : result->blocks)
        scope.addMember(*b);
    for (auto member : extraMembers)
        scope.addMembers(*member);

    if (!result->isInitial)
        addVamsAnalogEvents(scope, *syntax.statement); // SVMake VAMS SYNC-2
    return *result;
}

void forEachAnalogEventAssignment(const SyntaxNode& syntax, function_ref<void(Token)> found) {
    struct Visitor : public SyntaxVisitor<Visitor> {
        function_ref<void(Token)> found;
        bool inAnalog = false, inEvent = false;
        SmallVector<std::string_view> locals;
        explicit Visitor(function_ref<void(Token)> found) : found(found) {}

        void handle(const AnalogBlockSyntax& block) {
            inAnalog = !block.initial;
            visitDefault(block);
            inAnalog = false;
        }

        void handle(const TimingControlStatementSyntax& timed) {
            const bool outer = std::exchange(inEvent, inAnalog);
            timed.statement->visit(*this);
            inEvent = outer;
        }

        void handle(const BlockStatementSyntax& block) {
            auto count = locals.size();
            for (auto item : block.items) {
                if (item->kind == SyntaxKind::DataDeclaration) {
                    for (auto decl : item->as<DataDeclarationSyntax>().declarators)
                        locals.push_back(decl->name.valueText());
                }
            }
            visitDefault(block);
            locals.resize(count);
        }

        void target(const ExpressionSyntax& expr) {
            if (!inEvent)
                return;
            Token name;
            if (expr.kind == SyntaxKind::IdentifierName)
                name = expr.as<IdentifierNameSyntax>().identifier;
            else if (expr.kind == SyntaxKind::IdentifierSelectName)
                name = expr.as<IdentifierSelectNameSyntax>().identifier;
            if (name && std::ranges::find(locals, name.valueText()) == locals.end())
                found(name);
        }

        void handle(const BinaryExpressionSyntax& expr) {
            if (SyntaxFacts::isAssignmentOperator(expr.kind))
                target(*expr.left);
            visitDefault(expr);
        }
    };

    Visitor visitor(found);
    syntax.visit(visitor);
}

static bool isAssignedInAnalogEvent(const Scope& scope, const VariableSymbol& variable) {
    for (auto& member : scope.members()) {
        if (member.kind == SymbolKind::AnalogBlock) {
            auto syntax = member.getSyntax();
            bool found = false;
            forEachAnalogEventAssignment(*syntax, [&](Token name) {
                found |= name.valueText() == variable.name;
            });
            if (found && Lookup::unqualified(scope, variable.name) == &variable)
                return true;
        }
        else if (member.kind == SymbolKind::GenerateBlock) {
            auto& block = member.as<GenerateBlockSymbol>();
            if (!block.isUninstantiated && isAssignedInAnalogEvent(block, variable))
                return true;
        }
        else if (member.kind == SymbolKind::GenerateBlockArray) {
            for (auto entry : member.as<GenerateBlockArraySymbol>().entries) {
                if (isAssignedInAnalogEvent(*entry, variable))
                    return true;
            }
        }
    }
    return false;
}

bool isAssignedInAnalogEvent(const VariableSymbol& variable) {
    auto scope = variable.getParentScope();
    return scope &&
           (scope->asSymbol().kind == SymbolKind::InstanceBody ||
            scope->asSymbol().kind == SymbolKind::GenerateBlock) &&
           isAssignedInAnalogEvent(*scope, variable);
}

const Statement& AnalogBlockSymbol::getBody() const {
    if (!stmt) {
        SLANG_ASSERT(!isConstructing);
        isConstructing = true;
        auto guard = ScopeGuard([this] { isConstructing = false; });

        auto scope = getParentScope();
        SLANG_ASSERT(scope && stmtSyntax);

        ASTContext context(*scope, LookupLocation::after(*this));
        context.flags |= ASTFlags::AnalogBlock;
        if (isInitial)
            context.flags |= ASTFlags::AnalogInitial;

        Statement::StatementContext stmtCtx(context);
        stmtCtx.blocks = blocks;
        auto& comp = scope->getCompilation();
        const auto indirect = comp.getIndirectContributionCount();
        stmt = &Statement::bind(*stmtSyntax, context, stmtCtx);
        if (comp.getIndirectContributionCount() != indirect)
            IndirectContributionStatement::checkConditions(*stmt, context);
        if (stmt->bad())
            stmtCtx.blocks = {};
    }
    return *stmt;
}

void AnalogBlockSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("isInitial", isInitial);
    serializer.write("body", getBody());
}

// The instance of `u.branch(a, b)`, or null after a diagnostic. An upward name depends on what comes
// after its first part (IEEE 1800 23.8), so the lookup is the one of `u.a`.
static const InstanceSymbol* findBranchInstance(const HierarchicalBranchExpressionSyntax& syntax,
                                                HierarchicalReference& path,
                                                const ASTContext& context) {
    auto range = syntax.instance->sourceRange();
    auto notInstance = [&] {
        context.addDiag(diag::HierarchicalBranchNotInstance, range) << syntax.instance->toString();
        return nullptr;
    };
    if (!NameSyntax::isKind(syntax.instance->kind))
        return notInstance();
    if (syntax.terminals.empty())
        return nullptr;

    Token terminal;
    const ExpressionSyntax* first = syntax.terminals[0];
    if (first->kind == SyntaxKind::PortBranchExpression)
        first = first->as<PortBranchExpressionSyntax>().port;
    if (first->kind == SyntaxKind::IdentifierName)
        terminal = first->as<IdentifierNameSyntax>().identifier;
    else if (first->kind == SyntaxKind::IdentifierSelectName)
        terminal = first->as<IdentifierSelectNameSyntax>().identifier;
    if (!terminal) {
        context.addDiag(diag::HierarchicalBranchTerminal, first->sourceRange());
        return nullptr;
    }
    if (terminal.isMissing())
        return nullptr;

    auto& comp = context.getCompilation();
    auto left = deepClone(syntax.instance->as<NameSyntax>(), comp);
    auto right = comp.emplace<IdentifierNameSyntax>(terminal);
    auto& name = *comp.emplace<ScopedNameSyntax>(*left, syntax.dot, *right);

    LookupResult result;
    Lookup::name(name, context, LookupFlags::ForceHierarchical, result);
    result.reportDiags(context);
    if (!result.found)
        return nullptr;

    auto scope = result.found->getParentScope();
    if (!scope || scope->asSymbol().kind != SymbolKind::InstanceBody || !result.selectors.empty())
        return notInstance();

    path = *noteUpward(result, nullptr, context);
    return scope->asSymbol().as<InstanceBodySymbol>().parentInstance;
}

Expression& BranchAccessExpression::fromSyntax(Compilation& comp, std::string_view name,
                                               std::optional<Access> generic,
                                               const InvocationExpressionSyntax& invocation,
                                               const ASTContext& context) {
    auto range = invocation.sourceRange();
    auto bad = [&]() -> Expression& { return badExpr(comp, nullptr); };

    // 4.7.1: an analog function doesn't use access functions.
    if (context.flags.has(ASTFlags::AnalogFunction)) {
        context.addDiag(diag::AnalogFunctionSyntax, range) << "an access function"sv;
        return bad();
    }

    // 5.2.1: an analog initial block has no statements with access functions.
    if (context.flags.has(ASTFlags::AnalogInitial)) {
        context.addDiag(diag::NotAllowedInAnalogInitial, range) << "an access function"sv;
        return bad();
    }

    // 4.4: a branch identifier, or one or two net expressions.
    SmallVector<const ExpressionSyntax*, 2> args;
    if (invocation.arguments) {
        for (auto param : invocation.arguments->parameters) {
            if (param->kind != SyntaxKind::OrderedArgument) {
                context.addDiag(diag::AccessFunctionArgs, param->sourceRange());
                return bad();
            }
            auto expr = context.requireSimpleExpr(*param->as<OrderedArgumentSyntax>().expr);
            if (!expr)
                return bad();
            args.push_back(expr);
        }
    }
    if (args.empty() || args.size() > 2) {
        context.addDiag(diag::AccessFunctionArgs, range);
        return bad();
    }

    const BranchSymbol* branch = nullptr;
    const Expression* branchIndex = nullptr;

    // 5.5.2: the access is to one element of a vector branch. Returns false after an error.
    auto selectElement = [&](std::span<const ElementSelectSyntax* const> selectors,
                             SourceRange where) {
        if (!branch->getDiscipline())
            return true; // reported where the branch is declared
        auto indices = branch->getRange();
        if (selectors.empty()) {
            if (!indices || branch->getElement(indices->left) == branch)
                return true;
            context.addDiag(diag::BranchVectorAccess, where) << branch->name;
            return false;
        }
        if (!indices) {
            context.addDiag(diag::BranchNotVector, where) << branch->name;
            return false;
        }
        if (selectors.size() != 1 || !selectors[0]->selector ||
            selectors[0]->selector->kind != SyntaxKind::BitSelect) {
            context.addDiag(diag::BranchElementSelect, where);
            return false;
        }

        branchIndex = &Expression::bind(*selectors[0]->selector->as<BitSelectSyntax>().expr,
                                        context);
        auto index = context.evalInteger(*branchIndex);
        if (!index)
            return false;
        auto element = branch->getElement(*index);
        if (!element) {
            context.addDiag(diag::BranchIndexRange, where)
                << *index << branch->name << indices->left << indices->right;
            return false;
        }
        branch = element;
        return true;
    };

    if (args.size() == 1 && args[0]->kind == SyntaxKind::IdentifierName) {
        auto argName = args[0]->as<IdentifierNameSyntax>().identifier.valueText();
        auto sym = Lookup::unqualifiedAt(*context.scope, argName, context.getLocation(),
                                         args[0]->sourceRange());
        if (sym && sym->kind == SymbolKind::Branch) {
            branch = &sym->as<BranchSymbol>();
            if (!selectElement({}, args[0]->sourceRange()))
                return bad();
        }
    }
    else if (args.size() == 1 && args[0]->kind == SyntaxKind::IdentifierSelectName) {
        auto& select = args[0]->as<IdentifierSelectNameSyntax>();
        auto sym = Lookup::unqualifiedAt(*context.scope, select.identifier.valueText(),
                                         context.getLocation(), args[0]->sourceRange());
        if (sym && sym->kind == SymbolKind::Branch) {
            branch = &sym->as<BranchSymbol>();
            SmallVector<const ElementSelectSyntax*> selectors;
            for (auto selector : select.selectors)
                selectors.push_back(selector);
            if (!selectElement(selectors, args[0]->sourceRange()))
                return bad();
        }
    }
    else if (args.size() == 1 && args[0]->kind == SyntaxKind::ScopedName) {
        // 5.5.5: `V(u.br)`, a named branch of another instance. Anything else is a net, and is
        // bound (and reported) as one below.
        LookupResult result;
        Lookup::name(args[0]->as<NameSyntax>(), context,
                     LookupFlags::ForceHierarchical | LookupFlags::NoUndeclaredError, result);
        if (result.found && result.found->kind == SymbolKind::Branch) {
            result.reportDiags(context);
            branch = &result.found->as<BranchSymbol>();
            noteUpward(result, nullptr, context);

            SmallVector<const ElementSelectSyntax*> selectors;
            for (auto& selector : result.selectors) {
                auto element = std::get_if<const ElementSelectSyntax*>(&selector);
                if (!element) {
                    context.addDiag(diag::BranchElementSelect, args[0]->sourceRange());
                    return bad();
                }
                selectors.push_back(*element);
            }
            if (!selectElement(selectors, args[0]->sourceRange()))
                return bad();
        }
    }

    AnalogTerminal positive;
    std::optional<AnalogTerminal> negative;
    const DisciplineSymbol* discipline = nullptr;
    const PortSymbol* port = nullptr;
    const InstanceSymbol* instance = nullptr;
    HierarchicalReference instancePath;

    // 5.5.5: `V(u.branch(a, b))`, an unnamed branch of another instance.
    if (args.size() == 1 && args[0]->kind == SyntaxKind::HierarchicalBranchExpression) {
        auto& syntax = args[0]->as<HierarchicalBranchExpressionSyntax>();
        if (syntax.terminals.size() > 2) {
            context.addDiag(diag::AccessFunctionArgs, syntax.sourceRange());
            return bad();
        }

        instance = findBranchInstance(syntax, instancePath, context);
        if (!instance)
            return bad();

        args.clear();
        for (auto terminal : syntax.terminals)
            args.push_back(terminal);
    }

    auto terminal = [&](const ExpressionSyntax& syntax) {
        return instance ? AnalogTerminal::bind(syntax, *instance, instancePath, context)
                        : AnalogTerminal::bind(syntax, context);
    };

    const ExpressionSyntax* portSyntax = nullptr;
    for (auto arg : args) {
        if (arg->kind == SyntaxKind::PortBranchExpression)
            portSyntax = arg;
    }

    if (portSyntax) {
        if (args.size() > 1) {
            context.addDiag(diag::PortBranchTerminals, portSyntax->sourceRange());
            return bad();
        }
        auto& pb = portSyntax->as<PortBranchExpressionSyntax>();
        auto bound = instance ? PortBranch::bind(pb, instance->body, context)
                              : PortBranch::bind(pb, context);
        if (!bound.port)
            return bad();
        port = bound.port;
        discipline = bound.discipline;
    }
    else if (branch) {
        discipline = branch->getDiscipline();
        if (!discipline)
            return bad();
        positive = branch->getPositive();
        if (auto n = branch->getNegative())
            negative = *n;
        port = branch->getPort();
    }
    else {
        positive = terminal(*args[0]);
        if (!positive.net)
            return bad();
        discipline = positive.net->discipline;

        if (args.size() == 2) {
            negative = terminal(*args[1]);
            if (!negative->net)
                return bad();
            if (positive.sameAs(*negative)) {
                context.addDiag(diag::BranchSameTerminal, args[1]->sourceRange());
                return bad();
            }
            auto nd = negative->net->discipline;
            if (!discipline->isCompatibleWith(*nd)) {
                context.addDiag(diag::BranchDisciplineMismatch, args[1]->sourceRange())
                    << discipline->name << nd->name;
                return bad();
            }
            if (discipline->isNatureless())
                discipline = nd;
        }
    }

    // The access function name comes from the discipline's natures (4.4), never hard-coded.
    Access access = Access::Potential;
    const NatureSymbol* nature = nullptr;
    if (generic) {
        access = *generic;
        nature = access == Access::Potential ? discipline->getPotential() : discipline->getFlow();
    }
    else if (auto p = discipline->getPotential(); p && p->getAccessName() == name) {
        nature = p;
    }
    else if (auto f = discipline->getFlow(); f && f->getAccessName() == name) {
        access = Access::Flow;
        nature = f;
    }

    if (!nature) {
        std::string_view shown = name;
        if (generic)
            shown = *generic == Access::Potential ? "potential"sv : "flow"sv;
        context.addDiag(diag::AccessFunctionMismatch, range) << shown << discipline->name;
        return bad();
    }

    // 5.4.3: only the flow through a port can be accessed.
    if (port && access == Access::Potential) {
        context.addDiag(diag::PortBranchPotential, range);
        return bad();
    }

    auto result = comp.emplace<BranchAccessExpression>(comp.getRealType(), access, *nature,
                                                       *discipline, branch, positive, negative,
                                                       name, range);
    result->port = port;
    result->branchIndex = branchIndex;
    result->owner = instance ? &instance->body : nullptr;
    if (!context.flags.has(ASTFlags::AnalogBlock)) { // SVMake VAMS SYNC-2
        result->digitalValue = comp.findVamsHiddenVariable(
            *context.scope, Compilation::VamsHidden::Read, range.start());
    }
    return *result;
}

ConstantValue BranchAccessExpression::evalImpl(EvalContext& context) const {
    context.addDiag(diag::ConstEvalNonConstVariable, sourceRange)
        << (accessName.empty() ? (access == Access::Potential ? "potential"sv : "flow"sv)
                               : accessName);
    return nullptr;
}

bool BranchAccessExpression::isEquivalentImpl(const BranchAccessExpression& rhs) const {
    auto sameTerminal = [](const AnalogTerminal& a, const AnalogTerminal& b) {
        return a.net == b.net && a.index == b.index;
    };
    if (access != rhs.access || nature != rhs.nature || branch != rhs.branch ||
        port != rhs.port || owner != rhs.owner) {
        return false;
    }
    if (!sameTerminal(positive, rhs.positive) || negative.has_value() != rhs.negative.has_value())
        return false;
    return !negative || sameTerminal(*negative, *rhs.negative);
}

void BranchAccessExpression::serializeTo(ASTSerializer& serializer) const {
    serializer.write("access", access == Access::Potential ? "potential"sv : "flow"sv);
    serializer.writeLink("nature", *nature);
    serializer.writeLink("discipline", *discipline);
    if (branch)
        serializer.writeLink("branch", *branch);
    if (positive.expr)
        serializer.write("positive", *positive.expr);
    if (negative && negative->expr)
        serializer.write("negative", *negative->expr);
    if (port)
        serializer.writeLink("port", *port);
    if (owner && owner->parentInstance)
        serializer.writeLink("owner", *owner->parentInstance);
}

// The rules that direct and indirect contributions share. @a op is the operator token's range.
static bool checkContribution(const Expression& lhs, const Expression& rhs, SourceRange op,
                              const ASTContext& context) {
    // An analog_expression is numeric; a string literal would convert as a bit vector.
    if (rhs.unwrapImplicitConversions().kind == ExpressionKind::StringLiteral ||
        !rhs.unwrapImplicitConversions().type->isNumeric()) {
        context.addDiag(diag::ContributionValueNotNumeric, rhs.sourceRange);
        return false;
    }

    // 5.6: the target is a branch access function call (branch_lvalue).
    if (lhs.kind != ExpressionKind::BranchAccess) {
        context.addDiag(diag::ContributionTargetNotBranch, lhs.sourceRange);
        return false;
    }

    // 5.4.3: a port branch can not be contributed to.
    if (lhs.as<BranchAccessExpression>().port) {
        context.addDiag(diag::PortBranchContribution, lhs.sourceRange);
        return false;
    }

    if (!context.flags.has(ASTFlags::AnalogBlock)) {
        context.addDiag(diag::ContributionOutsideAnalog, op);
        return false;
    }

    if (context.flags.has(ASTFlags::AnalogEvent)) {
        context.addDiag(diag::ContributionInEventStatement, op);
        return false;
    }

    // 5.9: a loop that is no genvar loop has no contributions.
    if (context.flags.has(ASTFlags::AnalogLoop)) {
        context.addDiag(diag::NotAllowedInAnalogLoop, op)
            << "a contribution statement"sv;
        return false;
    }

    // analog initial takes an analog_function_statement, which has no contributions.
    if (context.flags.has(ASTFlags::AnalogInitial)) {
        context.addDiag(diag::ContributionInAnalogInitial, op);
        return false;
    }

    return true;
}

Statement& ContributionStatement::fromSyntax(Compilation& comp,
                                             const ContributionStatementSyntax& syntax,
                                             const ASTContext& context) {
    // analog initial takes an analog_function_statement, which has no contributions (5.2.1);
    // report that before the target's own analog-initial error.
    if (context.flags.has(ASTFlags::AnalogInitial) && context.flags.has(ASTFlags::AnalogBlock)) {
        context.addDiag(diag::ContributionInAnalogInitial, syntax.op.range());
        auto& lhs = *comp.emplace<InvalidExpression>(nullptr, comp.getErrorType());
        return badStmt(comp, comp.emplace<ContributionStatement>(lhs, lhs, syntax.sourceRange()));
    }

    auto& lhs = Expression::bind(*syntax.lhs, context);
    auto& rhs = Expression::bindRValue(comp.getRealType(), *syntax.rhs, syntax.op.range(),
                                       context);
    auto result = comp.emplace<ContributionStatement>(lhs, rhs, syntax.sourceRange());
    if (lhs.bad() || rhs.bad())
        return badStmt(comp, result);

    if (!checkContribution(lhs, rhs, syntax.op.range(), context))
        return badStmt(comp, result);

    return *result;
}

Statement::EvalResult ContributionStatement::evalImpl(EvalContext& context) const {
    context.addDiag(diag::ConstEvalTimedStmtNotConst, sourceRange);
    return EvalResult::Fail;
}

void ContributionStatement::serializeTo(ASTSerializer& serializer) const {
    serializer.write("lhs", lhs);
    serializer.write("rhs", rhs);
}

Statement& IndirectContributionStatement::fromSyntax(
    Compilation& comp, const IndirectContributionStatementSyntax& syntax,
    const ASTContext& context) {

    auto range = syntax.sourceRange();
    if (context.flags.has(ASTFlags::AnalogInitial) && context.flags.has(ASTFlags::AnalogBlock)) {
        context.addDiag(diag::ContributionInAnalogInitial, syntax.colon.range());
        auto& bad = *comp.emplace<InvalidExpression>(nullptr, comp.getErrorType());
        return badStmt(comp, comp.emplace<IndirectContributionStatement>(bad, bad, bad, range));
    }

    auto& target = Expression::bind(*syntax.target, context);
    auto& probe = Expression::bind(*syntax.probe, context);
    auto& value = Expression::bindRValue(comp.getRealType(), *syntax.value,
                                         syntax.equality.range(), context);
    auto result = comp.emplace<IndirectContributionStatement>(target, probe, value, range);
    if (target.bad() || probe.bad() || value.bad())
        return badStmt(comp, result);

    if (!checkContribution(target, value, syntax.colon.range(), context))
        return badStmt(comp, result);

    // "The left-hand side of the equality operator must either be an access function, or ddt, idt
    // or idtmod applied to an access function."
    auto isProbe = [](const Expression& expr) {
        if (expr.kind == ExpressionKind::BranchAccess)
            return true;
        auto call = expr.as_if<CallExpression>();
        if (!call || !call->isSystemCall() || call->arguments().empty())
            return false;
        switch (std::get<CallExpression::SystemCallInfo>(call->subroutine).subroutine->analogKind) {
            case AnalogBuiltinKind::Ddt:
            case AnalogBuiltinKind::Idt:
            case AnalogBuiltinKind::IdtMod:
                return call->arguments()[0]->unwrapImplicitConversions().kind ==
                       ExpressionKind::BranchAccess;
            default:
                return false;
        }
    };
    if (!isProbe(probe)) {
        context.addDiag(diag::IndirectContributionProbe, probe.sourceRange);
        return badStmt(comp, result);
    }

    comp.noteIndirectContribution();
    return *result;
}

namespace {

// Finds the indirect contributions of a block and what the conditions around each depend on.
// Loops are not looked at: a genvar loop is unrolled, and any other one has no contributions.
struct IndirectConditionVisitor
    : public ASTVisitor<IndirectConditionVisitor, VisitFlags::Statements> {
    enum Dependence { Constant, Analysis, VaryingAnalysis, Dynamic };

    const ASTContext& context;
    Dependence current = Constant;
    std::string_view analysisName;

    explicit IndirectConditionVisitor(const ASTContext& context) : context(context) {}

    void handle(const IndirectContributionStatement& stmt) {
        switch (current) {
            case Constant:
                break;
            case Analysis:
                context.addDiag(diag::VamsNotSupported, stmt.sourceRange)
                    << "indirect contribution in a conditional statement with analysis()"sv;
                break;
            case VaryingAnalysis:
                context.addDiag(diag::IndirectContributionAnalysis, stmt.sourceRange)
                    << analysisName;
                break;
            case Dynamic:
                context.addDiag(diag::IndirectContributionCondition, stmt.sourceRange);
                break;
        }
    }

    void handle(const ConditionalStatement& stmt) {
        auto saved = current;
        for (auto& cond : stmt.conditions) {
            add(*cond.expr);
            if (cond.pattern)
                current = Dynamic;
        }
        visitDefault(stmt);
        current = saved;
    }

    void handle(const CaseStatement& stmt) {
        auto saved = current;
        add(stmt.expr);
        for (auto& item : stmt.items) {
            for (auto expr : item.expressions)
                add(*expr);
        }
        visitDefault(stmt);
        current = saved;
    }

    void add(const Expression& expr) {
        if (expr.bad() || context.tryEval(expr))
            return;

        // Not a constant. If all that it reads besides constants is analysis(), it is an
        // analysis_or_constant_expression.
        auto found = Constant;
        auto raise = [&](Dependence d) { found = std::max(found, d); };
        expr.visit(makeVisitor(
            [&](auto& visitor, const CallExpression& call) {
                if (!call.isSystemCall() ||
                    std::get<CallExpression::SystemCallInfo>(call.subroutine)
                            .subroutine->analogKind != AnalogBuiltinKind::Analysis) {
                    if (!context.tryEval(call))
                        raise(Dynamic);
                    return;
                }
                raise(Analysis);
                for (auto arg : call.arguments()) {
                    // Table 4-22: these have two values in a transient analysis.
                    auto text = arg->unwrapImplicitConversions().as_if<StringLiteral>();
                    if (text && (text->getValue() == "ic"sv || text->getValue() == "nodeset"sv ||
                                 text->getValue() == "static"sv)) {
                        analysisName = text->getValue();
                        raise(VaryingAnalysis);
                    }
                }
            },
            [&](auto&, const ValueExpressionBase& value) {
                if (!context.tryEval(value))
                    raise(Dynamic);
            },
            [&](auto&, const BranchAccessExpression&) { raise(Dynamic); }));

        current = std::max(current, found == Constant ? Dynamic : found);
    }
};

} // namespace

void IndirectContributionStatement::checkConditions(const Statement& body,
                                                    const ASTContext& context) {
    IndirectConditionVisitor visitor(context);
    body.visit(visitor);
}

Statement::EvalResult IndirectContributionStatement::evalImpl(EvalContext& context) const {
    context.addDiag(diag::ConstEvalTimedStmtNotConst, sourceRange);
    return EvalResult::Fail;
}

void IndirectContributionStatement::serializeTo(ASTSerializer& serializer) const {
    serializer.write("target", target);
    serializer.write("probe", probe);
    serializer.write("value", value);
}

} // namespace slang::ast
