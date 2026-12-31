//------------------------------------------------------------------------------
// ParameterSymbols.cpp
// Contains parameter-related symbol definitions
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "slang/ast/symbols/ParameterSymbols.h"

#include "slang/ast/ASTSerializer.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/Expression.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/symbols/CheckerSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/PortSymbols.h"
#include "slang/ast/symbols/SpecifySymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/diagnostics/ConstEvalDiags.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/parsing/TokenKind.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxPrinter.h"
#include "slang/syntax/SyntaxVisitor.h"
#include "slang/util/ScopeGuard.h"

namespace slang::ast {

using namespace syntax;
using namespace parsing;

void ParameterSymbolBase::fromLocalSyntax(const Scope& scope,
                                          const ParameterDeclarationStatementSyntax& syntax,
                                          SmallVectorBase<Symbol*>& results) {
    // A parameter declared in a named block, task, or function can be
    // redefined by a defparam [23.10.2], so it's not a localparam.
    auto paramBase = syntax.parameter;
    auto scopeKind = scope.asSymbol().kind;
    const bool overridable = paramBase->keyword.kind == TokenKind::ParameterKeyword &&
                             (scopeKind == SymbolKind::StatementBlock ||
                              scopeKind == SymbolKind::Subroutine);

    if (paramBase->kind == SyntaxKind::ParameterDeclaration) {
        SmallVector<ParameterSymbol*> params;
        ParameterSymbol::fromSyntax(scope, paramBase->as<ParameterDeclarationSyntax>(),
                                    /* isLocal */ !overridable, /* isPort */ false, params);
        for (auto param : params) {
            param->setAttributes(scope, syntax.attributes);
            results.push_back(param);
        }
    }
    else {
        SmallVector<TypeParameterSymbol*> params;
        TypeParameterSymbol::fromSyntax(scope, paramBase->as<TypeParameterDeclarationSyntax>(),
                                        /* isLocal */ true, /* isPort */ false, params);
        for (auto param : params) {
            param->setAttributes(scope, syntax.attributes);
            results.push_back(param);
        }
    }

    if (syntax.parameter->keyword.kind != TokenKind::LocalParamKeyword && !overridable)
        scope.addDiag(diag::PreferLocalparam, syntax.parameter->keyword.range());
}

void ParameterSymbolBase::applyDefParams(const Scope& scope) {
    // Defparam overrides are recorded relative to the nearest enclosing generate
    // block or instance body. Members of classes and checkers aren't part of the
    // instance hierarchy and can't be targeted.
    auto curr = scope.asSymbol().getParentScope();
    while (curr) {
        auto kind = curr->asSymbol().kind;
        if (kind == SymbolKind::InstanceBody || kind == SymbolKind::GenerateBlock)
            break;

        if (kind == SymbolKind::ClassType || kind == SymbolKind::GenericClassDef ||
            kind == SymbolKind::CheckerInstanceBody) {
            return;
        }
        curr = curr->asSymbol().getParentScope();
    }

    if (!curr)
        return;

    auto node = HierarchyOverrideNode::find(*curr);
    if (!node || node->paramOverrides.empty())
        return;

    auto& comp = scope.getCompilation();
    for (auto& param : scope.membersOfType<ParameterSymbol>()) {
        auto syntax = param.getSyntax();
        if (param.isLocalParam() || !syntax)
            continue;

        if (auto it = node->paramOverrides.find(syntax);
            it != node->paramOverrides.end() && it->second.defparam) {
            const_cast<ParameterSymbol&>(param).setDefParamValue(comp, it->second.cv,
                                                                 it->second.isImplicitString);
        }
    }
}

void ParameterSymbolBase::checkDefaultExpression() const {
    // A visitor that finds all Name expressions and
    // performs a lookup to ensure that they resolve.
    struct Visitor : public SyntaxVisitor<Visitor> {
        explicit Visitor(const ASTContext& context) : context(context) {}

        void handle(const NameSyntax& syntax) {
            LookupResult result;
            Lookup::name(syntax, context, LookupFlags::ForceHierarchical, result);
            result.reportDiags(context);
            if (result.found)
                context.getCompilation().noteReference(*result.found);

            for (auto& selector : result.selectors) {
                if (auto elemSel = std::get_if<0>(&selector))
                    (*elemSel)->visit(*this);
            }
        }

        void handle(const AssignmentPatternItemSyntax& syntax) {
            // Avoid visiting the key which can name a struct member
            // and so should not be looked up.
            syntax.expr->visit(*this);
        }

        const ASTContext& context;
    };

    if (defaultValSyntax) {
        // We can't properly bind this default expression because it may
        // rely on other parameters that have been overridden in conflicting
        // ways, so the best we can do is resolve names and mark them used.
        auto scope = symbol.getParentScope();
        SLANG_ASSERT(scope);

        ASTContext context(*scope, LookupLocation::before(symbol));
        Visitor visitor(context);
        defaultValSyntax->visit(visitor);
    }
}

ParameterSymbol::ParameterSymbol(std::string_view name, SourceLocation loc, bool isLocal,
                                 bool isPort) :
    ValueSymbol(SymbolKind::Parameter, name, loc,
                DeclaredTypeFlags::InferImplicit | DeclaredTypeFlags::InitializerCantSeeParent |
                    DeclaredTypeFlags::AllowUnboundedLiteral),
    ParameterSymbolBase(*this, isLocal, isPort) {
}

void ParameterSymbol::fromSyntax(const Scope& scope, const ParameterDeclarationSyntax& syntax,
                                 bool isLocal, bool isPort,
                                 SmallVectorBase<ParameterSymbol*>& results) {
    for (auto decl : syntax.declarators) {
        auto loc = decl->name.location();
        auto param = scope.getCompilation().emplace<ParameterSymbol>(decl->name.valueText(), loc,
                                                                     isLocal, isPort);
        param->defaultValSyntax = decl;
        param->setDeclaredType(*syntax.type);
        param->setFromDeclarator(*decl);

        if (!decl->initializer) {
            if (!isPort)
                scope.addDiag(diag::BodyParamNoInitializer, loc);
            else if (isLocal)
                scope.addDiag(diag::LocalParamNoInitializer, loc);
        }

        results.push_back(param);
    }
}

// Checks whether the value of an expression could be `$`, going by its syntax alone. That
// value can only be written, named or selected; no operator or call has it as a result.
static bool couldBeUnbounded(const ExpressionSyntax& syntax) {
    switch (syntax.kind) {
        case SyntaxKind::ParenthesizedExpression:
            return couldBeUnbounded(*syntax.as<ParenthesizedExpressionSyntax>().expression);
        case SyntaxKind::ConditionalExpression: {
            auto& cond = syntax.as<ConditionalExpressionSyntax>();
            return couldBeUnbounded(*cond.left) || couldBeUnbounded(*cond.right);
        }
        case SyntaxKind::MinTypMaxExpression: {
            auto& mtm = syntax.as<MinTypMaxExpressionSyntax>();
            return couldBeUnbounded(*mtm.min) || couldBeUnbounded(*mtm.typ) ||
                   couldBeUnbounded(*mtm.max);
        }
        case SyntaxKind::InvocationExpression:
        case SyntaxKind::ArrayOrRandomizeMethodExpression:
        case SyntaxKind::CastExpression:
        case SyntaxKind::SignedCastExpression:
        case SyntaxKind::ConcatenationExpression:
        case SyntaxKind::MultipleConcatenationExpression:
            return false;
        default:
            return !BinaryExpressionSyntax::isKind(syntax.kind) &&
                   !PrefixUnaryExpressionSyntax::isKind(syntax.kind);
    }
}

bool ParameterSymbol::isUnbounded(SourceRange referencingRange) const {
    if (!value) {
        auto init = getDeclaredType()->getInitializerSyntax();
        if (init && !couldBeUnbounded(*init))
            return false;
    }
    return getValue(referencingRange).isUnbounded();
}

const ConstantValue& ParameterSymbol::getValue(SourceRange referencingRange) const {
    if (!value) {
        auto scope = getParentScope();
        SLANG_ASSERT(scope);

        ASTContext ctx(*scope, LookupLocation::max);
        if (isFromConf)
            ctx.flags |= ASTFlags::ConfigParam;

        // Reaching the value again while it is evaluated, or while its
        // initializer is bound, means the value depends on itself.
        if (evaluating || getDeclaredType()->isBindingInitializer()) {
            SLANG_ASSERT(referencingRange.start());

            auto& diag = ctx.addDiag(diag::ConstEvalParamCycle, location) << name;
            diag.addNote(diag::NoteReferencedHere, referencingRange);
            scope->getCompilation().addLaterClassMemberNotes(diag, *this);
            value = &ConstantValue::Invalid;
            return *value;
        }

        evaluating = true;
        auto guard = ScopeGuard([this] { evaluating = false; });

        // If no value has been explicitly set, try to set it
        // from our initializer.
        auto init = getInitializer();
        if (init) {
            value = scope->getCompilation().allocConstant(
                ctx.eval(*init, EvalFlags::AllowUnboundedPlaceholder));

            // If this parameter has an implicit type declared and it was assigned
            // a string literal, make a note so that this parameter gets treated
            // as an implicit string itself in further expressions.
            auto typeSyntax = getDeclaredType()->getTypeSyntax();
            if (typeSyntax && typeSyntax->kind == SyntaxKind::ImplicitType) {
                auto& its = typeSyntax->as<ImplicitTypeSyntax>();
                if (!its.signing && its.dimensions.empty())
                    fromStringLit = init->isImplicitString();
            }
        }
        else {
            value = &ConstantValue::Invalid;
        }
    }
    else if (needsCoercion) {
        auto scope = getParentScope();
        SLANG_ASSERT(scope);

        value = scope->getCompilation().allocConstant(getType().coerceValue(*value));
        needsCoercion = false;
    }

    return *value;
}

bool ParameterSymbol::isImplicitString(SourceRange referencingRange) const {
    if (!value) {
        getValue(referencingRange);
        SLANG_ASSERT(value);
    }
    return fromStringLit || value->bad();
}

bool ParameterSymbol::isOverridden() const {
    // A command-line value replaces the initializer but is still looked up where
    // the declaration stands, so it doesn't mark the initializer as overridden.
    return isFromCmdLine ||
           getDeclaredType()->getFlags().has(DeclaredTypeFlags::InitializerOverridden);
}

void ParameterSymbol::setValue(Compilation& compilation, ConstantValue newValue,
                               bool newNeedsCoercion) {
    value = compilation.allocConstant(std::move(newValue));
    needsCoercion = newNeedsCoercion;
}

void ParameterSymbol::setDefParamValue(Compilation& compilation, ConstantValue newValue,
                                       bool isImplicitString) {
    // A parameter without a declared type takes the type of its final value,
    // which includes defparam overrides [6.20.2] [23.10.1]. The defparam value
    // was bound with the same inference rules as a normal initializer, so
    // reconstruct the corresponding type from the value.
    auto& declType = *getDeclaredType();
    auto typeSyntax = declType.getTypeSyntax();
    if (typeSyntax && typeSyntax->kind == SyntaxKind::ImplicitType) {
        auto& its = typeSyntax->as<ImplicitTypeSyntax>();
        if (its.dimensions.empty()) {
            // If signing is given the value is always integral, otherwise
            // the signedness comes from the value as well as the width.
            const Type* newType = nullptr;
            if (newValue.isInteger()) {
                auto& sv = newValue.integer();
                bool isSigned = its.signing ? its.signing.kind == TokenKind::SignedKeyword
                                            : sv.isSigned();

                bitmask<IntegralFlags> flags = IntegralFlags::FourState;
                if (isSigned)
                    flags |= IntegralFlags::Signed;
                newType = &compilation.getType(sv.getBitWidth(), flags);
            }
            else if (!its.signing) {
                if (newValue.isReal())
                    newType = &compilation.getRealType();
                else if (newValue.isShortReal())
                    newType = &compilation.getShortRealType();
                else if (newValue.isString())
                    newType = &compilation.getStringType();
                else if (newValue.isUnbounded())
                    newType = &compilation.getUnboundedType();
            }

            if (newType) {
                // The default initializer no longer applies; like other overrides,
                // it will only have its names checked (see checkDefaultExpression).
                declType.clearInitializer();
                declType.addFlags(DeclaredTypeFlags::InitializerOverridden);
                declType.setType(*newType);
                fromStringLit = !its.signing && isImplicitString;
            }
        }
    }

    isDefParamValue = true;
    setValue(compilation, std::move(newValue), /* needsCoercion */ false);
}

void ParameterSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("value", getValue());
    serializer.write("isLocal", isLocalParam());
    serializer.write("isPort", isPortParam());
    serializer.write("isBody", isBodyParam());
}

// SVMake VAMS FRONT-1: value ranges of parameters (VAMS-2023 3.4.2).
namespace {

// A number to compare: exact for integers (a 64-bit integer has no exact real), else real.
struct RangeNumber {
    std::optional<SVInt> integer;
    double real = 0;

    static std::optional<RangeNumber> from(const ConstantValue& cv) {
        RangeNumber result;
        if (cv.isInteger()) {
            if (cv.integer().hasUnknown())
                return {};
            result.integer = cv.integer();
        }
        auto asReal = cv.convertToReal();
        if (!asReal.isReal())
            return {};
        result.real = asReal.real();
        return result;
    }

    // Unordered (NaN) compares as neither less nor equal.
    std::partial_ordering operator<=>(const RangeNumber& other) const {
        if (!integer || !other.integer)
            return real <=> other.real;

        // One more bit than the wider one holds both signed and unsigned values.
        auto width = std::max(integer->getBitWidth(), other.integer->getBitWidth()) + 1;
        auto widen = [&](const SVInt& value) {
            auto result = value.extend(width, value.isSigned());
            result.setSigned(true);
            return result;
        };
        auto l = widen(*integer), r = widen(*other.integer);
        if (exactlyEqual(l, r))
            return std::partial_ordering::equivalent;
        return (l < r) == logic_t(true) ? std::partial_ordering::less
                                        : std::partial_ordering::greater;
    }
};

// A `from` or `exclude` clause with its bounds evaluated.
struct ValueRangeClause {
    bool isExclude = false;
    bool openLeft = false;
    bool openRight = false;
    std::optional<RangeNumber> left, right;
    SmallVector<ConstantValue, 2> values; // a string list, or the one value of `exclude x`

    bool contains(const ConstantValue& cv) const {
        auto number = RangeNumber::from(cv);
        if (left && right) {
            if (!number)
                return false;
            auto l = *left <=> *number, r = *number <=> *right;
            return (openLeft ? l < 0 : l <= 0) && (openRight ? r < 0 : r <= 0);
        }

        for (auto& value : values) {
            if (value.isString() || cv.isString()) {
                auto a = value.convertToStr(), b = cv.convertToStr();
                if (a.isString() && b.isString() && a.str() == b.str())
                    return true;
            }
            else if (auto other = RangeNumber::from(value);
                     number && other && (*number <=> *other) == 0) {
                return true;
            }
        }
        return false;
    }
};

} // namespace

static std::string rangeText(const ParameterValueRangeListSyntax& syntax) {
    SyntaxPrinter printer;
    printer.setIncludeComments(false).setIncludeDirectives(false).setSquashNewlines(true);
    auto text = printer.print(syntax).str();
    text.erase(0, text.find_first_not_of(" \t\r\n"));

    // A list of ranges can be of any length.
    constexpr size_t MaxLength = 120;
    if (text.size() > MaxLength)
        text = text.substr(0, MaxLength) + "...";
    return text;
}

void ParameterSymbol::checkValueRanges() const {
    auto syntax = getSyntax();
    if (!syntax || syntax->kind != SyntaxKind::Declarator)
        return;

    auto ranges = syntax->as<DeclaratorSyntax>().valueRanges;
    auto scope = getParentScope();
    if (!ranges || !scope || scope->isUninstantiated())
        return;

    auto& cv = getValue();
    if (cv.bad())
        return;

    ASTContext context(*scope, LookupLocation::before(*this));
    bool anyErrors = false;
    auto evalExpr = [&](const ExpressionSyntax& expr) {
        auto result = context.eval(Expression::bind(expr, context));
        anyErrors |= result.bad();
        return result;
    };

    auto evalBound = [&](const ParameterRangeBoundSyntax& bound) -> std::optional<RangeNumber> {
        if (!bound.value) {
            auto inf = std::numeric_limits<double>::infinity();
            return RangeNumber{{}, bound.minus ? -inf : inf};
        }
        auto& expr = Expression::bind(*bound.value, context);
        auto value = context.eval(expr);
        anyErrors |= value.bad();
        const bool isString = value.isString() || expr.isImplicitString();
        auto result = isString ? std::nullopt : RangeNumber::from(value);
        if (!result && !value.bad()) {
            context.addDiag(diag::ParamRangeNotNumeric, bound.sourceRange());
            anyErrors = true;
        }
        return result;
    };

    SmallVector<ValueRangeClause> clauses;
    bool anyFrom = false;
    for (auto range : ranges->ranges) {
        auto& clause = clauses.emplace_back();
        clause.isExclude = range->keyword.kind == TokenKind::ExcludeKeyword;
        anyFrom |= !clause.isExclude;

        if (range->left && range->right) {
            clause.openLeft = range->open.kind == TokenKind::OpenParenthesis;
            clause.openRight = range->close.kind == TokenKind::CloseParenthesis;
            clause.left = evalBound(*range->left);
            clause.right = evalBound(*range->right);
            if (clause.left && clause.right && !((*clause.left <=> *clause.right) < 0)) {
                context.addDiag(diag::ParamRangeBadBounds, range->sourceRange())
                    << real_t(clause.left->real) << real_t(clause.right->real);
                anyErrors = true;
            }
        }
        else if (range->value) {
            if (range->value->kind == SyntaxKind::AssignmentPatternExpression) {
                auto& pattern = range->value->as<AssignmentPatternExpressionSyntax>();
                if (pattern.pattern->kind != SyntaxKind::SimpleAssignmentPattern) {
                    context.addDiag(diag::VamsNotSupported, pattern.sourceRange())
                        << "value range list with keys or replication"sv;
                    anyErrors = true;
                    continue;
                }
                for (auto item : pattern.pattern->as<SimpleAssignmentPatternSyntax>().items) {
                    auto& expr = Expression::bind(*item, context);
                    auto value = context.eval(expr);
                    anyErrors |= value.bad();
                    clause.values.push_back(expr.isImplicitString() ? value.convertToStr()
                                                                    : std::move(value));
                }
            }
            else {
                auto& expr = Expression::bind(*range->value, context);
                auto value = context.eval(expr);
                anyErrors |= value.bad();
                clause.values.push_back(expr.isImplicitString() ? value.convertToStr()
                                                                : std::move(value));
            }
        }
        else {
            anyErrors = true;
        }
    }
    if (anyErrors)
        return;

    // A value lies in one of the `from` ranges, if there are any, and in no `exclude` one.
    auto isAllowed = [&](const ConstantValue& value) {
        bool inFrom = !anyFrom;
        for (auto& clause : clauses) {
            if (clause.contains(value)) {
                if (clause.isExclude)
                    return false;
                inFrom = true;
            }
        }
        return inFrom;
    };

    // Each element of an array parameter is checked by itself.
    auto findBad = [&](auto& self, const ConstantValue& value) -> const ConstantValue* {
        if (value.isUnpacked()) {
            for (auto& elem : value.elements()) {
                if (auto bad = self(self, elem))
                    return bad;
            }
            return nullptr;
        }
        return isAllowed(value) ? nullptr : &value;
    };

    auto bad = findBad(findBad, cv);
    if (!bad)
        return;

    // A module that only is a top because nothing instantiates it, as the unused cells of a
    // library file are, doesn't stop the design with a default that nobody asked for.
    const bool isDefault = !isOverridden() && !isFromConf && !isDefParamValue;
    auto body = scope->getContainingInstance();
    auto text = fromStringLit ? bad->convertToStr().toString() : bad->toString();
    if (body && isDefault && scope->getCompilation().getOptions().topModules.empty() &&
        body->parentInstance && body->parentInstance->getParentScope() &&
        body->parentInstance->getParentScope()->asSymbol().kind == SymbolKind::Root) {
        context.addDiag(diag::ParamDefaultOutOfRange, location)
            << text << name << body->name << rangeText(*ranges);
        return;
    }

    auto path = body && body->parentInstance ? body->parentInstance->getHierarchicalPath()
                                             : std::string();
    auto& diag = context.addDiag(diag::ParamValueOutOfRange, location);
    diag << text << name << path << rangeText(*ranges);
    if (isDefault)
        diag.addNote(diag::NoteParamDefaultRange, location);
}

const ParameterSymbol* ParameterAliasSymbol::getTarget() const {
    auto syntax = getSyntax();
    auto scope = getParentScope();
    SLANG_ASSERT(syntax && scope);

    auto target = scope->find(syntax->as<ParameterAliasDeclarationSyntax>().target.valueText());
    if (!target || target->kind != SymbolKind::Parameter ||
        scope->asSymbol().kind != SymbolKind::InstanceBody) {
        return nullptr;
    }

    auto& param = target->as<ParameterSymbol>();
    return param.isLocalParam() ? nullptr : &param;
}

void ParameterAliasSymbol::checkTarget() const {
    auto scope = getParentScope();
    SLANG_ASSERT(scope);

    auto token = getSyntax()->as<ParameterAliasDeclarationSyntax>().target;
    if (scope->asSymbol().kind != SymbolKind::InstanceBody)
        scope->addDiag(diag::ParamAliasInGenerate, location);
    else if (token.kind == TokenKind::Identifier && !token.valueText().empty() && !getTarget())
        scope->addDiag(diag::ParamAliasTarget, token.range()) << name << token.valueText();
}

ParameterAliasSymbol& ParameterAliasSymbol::fromSyntax(
    const Scope& scope, const ParameterAliasDeclarationSyntax& syntax) {
    auto result = scope.getCompilation().emplace<ParameterAliasSymbol>(syntax.name.valueText(),
                                                                       syntax.name.location());
    result->setSyntax(syntax);
    result->setAttributes(scope, syntax.attributes);
    return *result;
}

void ParameterAliasSymbol::serializeTo(ASTSerializer& serializer) const {
    if (auto target = getTarget())
        serializer.writeLink("target", *target);
}

static bitmask<DeclaredTypeFlags> getTypeParamFlags(const Scope& scope) {
    // v1800-2023: Type parameter assignments are allowed to reference
    // incomplete forward class types now.
    if (scope.getCompilation().languageVersion() >= LanguageVersion::v1800_2023)
        return DeclaredTypeFlags::TypeParamValue | DeclaredTypeFlags::TypedefTarget;
    return DeclaredTypeFlags::TypeParamValue;
}

TypeParameterSymbol::TypeParameterSymbol(const Scope& scope, std::string_view name,
                                         SourceLocation loc, bool isLocal, bool isPort,
                                         ForwardTypeRestriction typeRestriction) :
    Symbol(SymbolKind::TypeParameter, name, loc), ParameterSymbolBase(*this, isLocal, isPort),
    targetType(*this, getTypeParamFlags(scope)), typeRestriction(typeRestriction) {

    auto alias = scope.getCompilation().emplace<TypeAliasType>(name, loc);
    alias->setParent(scope);
    alias->targetType.setLink(targetType);
    typeAlias = alias;
}

void TypeParameterSymbol::fromSyntax(const Scope& scope,
                                     const TypeParameterDeclarationSyntax& syntax, bool isLocal,
                                     bool isPort, SmallVectorBase<TypeParameterSymbol*>& results) {
    auto& comp = scope.getCompilation();
    auto typeRestriction = ForwardTypeRestriction::None;
    if (syntax.typeRestriction)
        typeRestriction = SemanticFacts::getTypeRestriction(*syntax.typeRestriction);

    for (auto decl : syntax.declarators) {
        auto name = decl->name.valueText();
        auto loc = decl->name.location();

        auto param = comp.emplace<TypeParameterSymbol>(scope, name, loc, isLocal, isPort,
                                                       typeRestriction);
        param->setSyntax(*decl);
        param->setTypeSyntax(*decl);

        if (!decl->assignment) {
            param->targetType.setType(comp.getErrorType());
            if (!isPort)
                scope.addDiag(diag::BodyParamNoInitializer, loc);
            else if (isLocal)
                scope.addDiag(diag::LocalParamNoInitializer, loc);
        }
        else {
            param->targetType.setTypeSyntax(*decl->assignment->type);
        }

        results.push_back(param);
    }
}

void TypeParameterSymbol::setTypeSyntax(const syntax::SyntaxNode& syntax) {
    typeAlias->setSyntax(syntax);
}

void TypeParameterSymbol::checkTypeRestriction() const {
    if (typeRestriction != ForwardTypeRestriction::None) {
        auto& type = targetType.getType();
        if (!type.isError()) {
            auto typeSyntax = targetType.getTypeSyntax();
            SLANG_ASSERT(typeSyntax);
            checkTypeRestriction(type, *typeSyntax);
        }
    }
}

void TypeParameterSymbol::checkTypeRestriction(const Type& type,
                                               const SyntaxNode& typeSyntax) const {
    if (typeRestriction != ForwardTypeRestriction::None) {
        if (!type.isError() && typeRestriction != SemanticFacts::getTypeRestriction(type)) {
            auto scope = getParentScope();
            SLANG_ASSERT(scope);

            auto& diag = scope->addDiag(diag::TypeRestrictionMismatch, typeSyntax.sourceRange());
            diag << SemanticFacts::getTypeRestrictionText(typeRestriction);
            diag << type;

            if (isOverridden())
                diag.addNote(diag::NoteDeclarationHere, location);
        }
    }
}

void TypeParameterSymbol::checkUnusedDefault() const {
    if (!isDefaultUnchecked || !defaultValSyntax)
        return;

    auto scope = getParentScope();
    SLANG_ASSERT(scope);

    // The parameter itself keeps its invalid type, so that nothing that depends on it is reported.
    ASTContext context(*scope, LookupLocation::before(*this));
    if (targetType.getFlags().has(DeclaredTypeFlags::TypeParamValue))
        context.flags |= ASTFlags::TypeParameterValue;

    auto& syntax = defaultValSyntax->as<DataTypeSyntax>();
    checkTypeRestriction(scope->getCompilation().getType(syntax, context), syntax);
}

bool TypeParameterSymbol::isOverridden() const {
    return getDeclaredType()->getFlags().has(DeclaredTypeFlags::TypeOverridden);
}

void TypeParameterSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("type", targetType.getType());
    serializer.write("isLocal", isLocalParam());
    serializer.write("isPort", isPortParam());
    serializer.write("isBody", isBodyParam());
}

void DefParamSymbol::fromSyntax(const Scope& scope, const DefParamSyntax& syntax,
                                SmallVectorBase<const DefParamSymbol*>& results) {
    auto& comp = scope.getCompilation();
    for (auto assignment : syntax.assignments) {
        auto sym = comp.emplace<DefParamSymbol>(assignment->getFirstToken().location());
        sym->setSyntax(*assignment);
        sym->setAttributes(scope, syntax.attributes);
        results.push_back(sym);
    }
}

const Symbol* DefParamSymbol::getTarget() const {
    if (!initializer)
        resolve();
    return target;
}

std::string_view DefParamSymbol::getUsedName() const {
    auto syntax = getSyntax();
    SLANG_ASSERT(syntax);
    return syntax->as<DefParamAssignmentSyntax>().name->getLastToken().valueText();
}

const Expression& DefParamSymbol::getInitializer() const {
    if (!initializer)
        resolve();
    return *initializer;
}

const ConstantValue& DefParamSymbol::getValue() const {
    auto v = getInitializer().getConstant();
    SLANG_ASSERT(v);
    return *v;
}

static const Symbol* checkDefparamHierarchy(const Symbol& target, const Scope& defparamScope) {
    // defparams are not allowed to extend upward through a generate block or instance
    // array and affect a param outside of that hierarchy. To check this, build the parent
    // chain for the target and then walk the defparam's parent chain and see if we pass one
    // of the disallowed nodes before we hit a common ancestor.
    SmallSet<const Scope*, 4> targetChain;
    auto scope = target.getParentScope();
    while (scope) {
        targetChain.emplace(scope);

        auto& sym = scope->asSymbol();
        if (sym.kind == SymbolKind::InstanceBody)
            scope = sym.as<InstanceBodySymbol>().parentInstance->getParentScope();
        else
            scope = sym.getParentScope();
    }

    bool isInsideBind = false;
    scope = &defparamScope;
    do {
        if (auto it = targetChain.find(scope); it != targetChain.end()) {
            // If the common ancestor is an instance array, the defparam and the
            // target are in different elements of the array, which is not allowed.
            if (scope->asSymbol().kind == SymbolKind::InstanceArray)
                return &scope->asSymbol();

            // If the defparam is inside a bind instantiation we need
            // to check whether our common ancestor also is.
            if (isInsideBind) {
                bitmask<InstanceFlags> instFlags;
                if (auto inst = (*it)->getContainingInstanceOrChecker()) {
                    if (inst->kind == SymbolKind::InstanceBody)
                        instFlags = inst->as<InstanceBodySymbol>().flags;
                    else
                        instFlags = inst->as<CheckerInstanceBodySymbol>().flags;
                }

                if (!instFlags.has(InstanceFlags::ParentFromBind))
                    return &scope->asSymbol();
            }

            return nullptr;
        }

        auto& sym = scope->asSymbol();
        if (sym.kind == SymbolKind::InstanceArray || sym.kind == SymbolKind::GenerateBlock)
            return &sym;

        if (sym.kind != SymbolKind::InstanceBody) {
            scope = sym.getParentScope();
            continue;
        }

        auto& body = sym.as<InstanceBodySymbol>();
        SLANG_ASSERT(body.parentInstance);
        scope = body.parentInstance->getParentScope();

        isInsideBind |= body.flags.has(InstanceFlags::ParentFromBind);

        // We are also disallowed from having defparams inside an instance that has interface
        // ports that connect to an array from extending outside that hierarchy.
        for (auto conn : body.parentInstance->getPortConnections()) {
            auto [connSym, modport] = conn->getIfaceConn();
            if (connSym &&
                (connSym->kind == SymbolKind::InstanceArray ||
                 (connSym->getParentScope() &&
                  connSym->getParentScope()->asSymbol().kind == SymbolKind::InstanceArray))) {
                return body.parentInstance;
            }
        }
    } while (scope);

    return nullptr;
}

void DefParamSymbol::resolve() const {
    auto syntax = getSyntax();
    auto scope = getParentScope();
    SLANG_ASSERT(syntax && scope);

    auto& comp = scope->getCompilation();
    auto& assignment = syntax->as<DefParamAssignmentSyntax>();

    ASTContext context(*scope, LookupLocation::before(*this));
    LookupResult result;
    Lookup::name(*assignment.name, context, LookupFlags::NoSelectors | LookupFlags::DefParamTarget,
                 result);
    result.reportDiags(context);

    target = result.found;

    // SVMake VAMS FRONT-1: an alias stands for its parameter (VAMS-2023 3.4.7).
    if (target && target->kind == SymbolKind::ParameterAlias) {
        if (auto param = target->as<ParameterAliasSymbol>().getTarget())
            target = param;
    }

    if (target && target->kind != SymbolKind::Parameter) {
        auto& diag = context.addDiag(diag::DefParamTarget, assignment.name->sourceRange());
        diag.addNote(diag::NoteDeclarationHere, target->location);
        target = nullptr;
    }

    auto makeInvalid = [&] {
        initializer = comp.emplace<InvalidExpression>(nullptr, comp.getErrorType());
        context.eval(*initializer);
        SLANG_ASSERT(initializer->getConstant());
    };

    if (!target) {
        makeInvalid();
        return;
    }

    auto& param = target->as<ParameterSymbol>();
    if (param.isLocalParam()) {
        context.addDiag(diag::DefParamLocal, assignment.name->sourceRange()) << param.name;
        target = nullptr;
        makeInvalid();
        return;
    }

    if (auto invalidParent = checkDefparamHierarchy(*target, *scope)) {
        auto& diag = context.addDiag(diag::DefparamBadHierarchy, assignment.name->sourceRange());
        diag.addNote(diag::NoteCommonAncestor, invalidParent->location);

        // Don't let this defparam participate in overriding the target's value.
        target = nullptr;
        makeInvalid();
        return;
    }

    // We need to know the parameter's type (or lack thereof) in order to
    // correctly bind a value for it.
    auto& exprSyntax = *assignment.setter->expr;
    auto equalsRange = assignment.setter->equals.range();
    auto declType = param.getDeclaredType();
    auto typeSyntax = declType->getTypeSyntax();

    if (typeSyntax && typeSyntax->kind == SyntaxKind::ImplicitType) {
        ASTContext typeContext(*param.getParentScope(), LookupLocation::before(param));
        auto [expr, type] = Expression::bindImplicitParam(*typeSyntax, exprSyntax, equalsRange,
                                                          context, typeContext,
                                                          ASTFlags::AllowUnboundedLiteral);
        initializer = expr;

        // The defparam value is evaluated separately and only the value is carried
        // over to the target instance, so the type of an untyped parameter has to be
        // reconstructable from that value. This isn't possible for things like
        // unpacked arrays or structs, so disallow them.
        auto& ct = type->getCanonicalType();
        if (!ct.isError() && !ct.isIntegral() && !ct.isFloating() && !ct.isString() &&
            !ct.isUnbounded()) {
            context.addDiag(diag::DefParamImplicitType, exprSyntax.sourceRange())
                << *type << param.name;
            makeInvalid();
            return;
        }
    }
    else {
        initializer = &Expression::bindRValue(declType->getType(), exprSyntax, equalsRange, context,
                                              ASTFlags::AllowUnboundedLiteral);
    }

    // Like other parameter values, a defparam is allowed to assign '$' [6.20.7].
    context.eval(*initializer, EvalFlags::AllowUnboundedPlaceholder);
    if (!initializer->getConstant())
        makeInvalid();
}

void DefParamSymbol::serializeTo(ASTSerializer& serializer) const {
    if (auto t = getTarget())
        serializer.writeLink("target", *t);
    serializer.write("value", getValue());
}

SpecparamSymbol::SpecparamSymbol(std::string_view name, SourceLocation loc) :
    ValueSymbol(SymbolKind::Specparam, name, loc,
                DeclaredTypeFlags::InferImplicit | DeclaredTypeFlags::InitializerCantSeeParent) {
}

const ConstantValue& SpecparamSymbol::getValue(SourceRange referencingRange) const {
    if (!value1) {
        auto scope = getParentScope();
        SLANG_ASSERT(scope);

        ASTContext ctx(*scope, LookupLocation::before(*this), ASTFlags::SpecparamInitializer);

        if (evaluating) {
            SLANG_ASSERT(referencingRange.start());

            auto& diag = ctx.addDiag(diag::ConstEvalParamCycle, location) << name;
            diag.addNote(diag::NoteReferencedHere, referencingRange);
            return ConstantValue::Invalid;
        }

        evaluating = true;
        auto guard = ScopeGuard([this] { evaluating = false; });

        // If no value has been explicitly set, try to set it
        // from our initializer.
        auto init = getInitializer();
        if (init) {
            auto& comp = scope->getCompilation();
            value1 = comp.allocConstant(ctx.eval(*init));

            // Specparams can also be a "PATHPULSE$" which has two values to bind.
            auto syntax = getSyntax();
            SLANG_ASSERT(syntax);

            auto& decl = syntax->as<SpecparamDeclaratorSyntax>();
            if (auto exprSyntax = decl.value2) {
                auto& expr2 = Expression::bindRValue(getType(), *exprSyntax, decl.equals.range(),
                                                     ctx);
                value2 = comp.allocConstant(ctx.eval(expr2));
            }
            else if (isPathPulse) {
                value2 = value1;
            }
            else {
                value2 = &ConstantValue::Invalid;
            }
        }
        else {
            value1 = &ConstantValue::Invalid;
            value2 = &ConstantValue::Invalid;
        }
    }
    return *value1;
}

const ConstantValue& SpecparamSymbol::getPulseRejectLimit() const {
    SLANG_ASSERT(isPathPulse);
    getValue();
    return *value1;
}

const ConstantValue& SpecparamSymbol::getPulseErrorLimit() const {
    SLANG_ASSERT(isPathPulse);
    getValue();
    return *value2;
}

void SpecparamSymbol::fromSyntax(const Scope& scope, const SpecparamDeclarationSyntax& syntax,
                                 SmallVectorBase<const SpecparamSymbol*>& results) {
    for (auto decl : syntax.declarators) {
        auto loc = decl->name.location();
        auto param = scope.getCompilation().emplace<SpecparamSymbol>(decl->name.valueText(), loc);
        param->setSyntax(*decl);
        param->setDeclaredType(*syntax.type);
        param->setInitializerSyntax(*decl->value1, decl->equals.location());
        param->setAttributes(scope, syntax.attributes);
        results.push_back(param);

        // Pulse control specparams are recognized by name; if only the reject
        // limit is given it applies to the error limit as well [30.7.1].
        if (decl->value2 || (decl->name.valueText().starts_with("PATHPULSE$"sv) &&
                             scope.asSymbol().kind == SymbolKind::SpecifyBlock)) {
            param->isPathPulse = true;
        }
    }
}

void SpecparamSymbol::serializeTo(ASTSerializer& serializer) const {
    serializer.write("isPathPulse", isPathPulse);
    if (isPathPulse) {
        serializer.write("rejectLimit", getPulseRejectLimit());
        serializer.write("errorLimit", getPulseErrorLimit());
        if (auto symbol = getPathSource())
            serializer.writeLink("pathSource", *symbol);
        if (auto symbol = getPathDest())
            serializer.writeLink("pathDest", *symbol);
    }
    else {
        serializer.write("value", getValue());
    }
}

void SpecparamSymbol::resolvePathPulse() const {
    pathPulseResolved = true;
    if (!isPathPulse)
        return;

    auto parent = getParentScope();
    SLANG_ASSERT(parent);

    auto prefix = "PATHPULSE$"sv;
    if (name.starts_with(prefix) && parent->asSymbol().kind == SymbolKind::SpecifyBlock) {
        auto path = name.substr(prefix.length());
        if (!path.empty()) {
            auto loc = location + prefix.length();
            auto nameError = [&] {
                parent->addDiag(diag::PathPulseInvalidPathName,
                                SourceRange{loc, loc + path.length()})
                    << path;
            };

            auto index = path.find('$');
            if (index == std::string_view::npos) {
                nameError();
                return;
            }

            auto source = path.substr(0, index);
            auto dest = path.substr(index + 1);
            if (source.empty() || dest.empty()) {
                nameError();
                return;
            }

            pathSource = resolvePathTerminal(source, *parent, loc,
                                             /* isSource */ true);
            pathDest = resolvePathTerminal(dest, *parent, loc + source.length(),
                                           /* isSource */ false);
        }
    }
}

const Symbol* SpecparamSymbol::resolvePathTerminal(std::string_view terminalName,
                                                   const Scope& parent, SourceLocation loc,
                                                   bool isSource) const {
    auto parentParent = parent.asSymbol().getParentScope();
    SLANG_ASSERT(parentParent);

    SourceRange sourceRange{loc, loc + terminalName.length()};
    auto symbol = Lookup::unqualifiedAt(*parentParent, terminalName,
                                        LookupLocation::after(parent.asSymbol()), sourceRange);
    if (!symbol)
        return nullptr;

    if (!symbol->isValue()) {
        auto code = isSource ? diag::InvalidSpecifySource : diag::InvalidSpecifyDest;
        auto& diag = parent.addDiag(code, sourceRange) << terminalName;
        diag.addNote(diag::NoteDeclarationHere, symbol->location);
        return nullptr;
    }

    auto dir = isSource ? SpecifyBlockSymbol::SpecifyTerminalDir::Input
                        : SpecifyBlockSymbol::SpecifyTerminalDir::Output;
    auto& value = symbol->as<ValueSymbol>();
    if (!SpecifyBlockSymbol::checkPathTerminal(value, value.getType(), *parentParent, dir,
                                               sourceRange)) {
        return nullptr;
    }

    return symbol;
}

} // namespace slang::ast
