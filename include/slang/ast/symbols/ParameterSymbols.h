//------------------------------------------------------------------------------
//! @file ParameterSymbols.h
//! @brief Contains parameter-related symbol definitions
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include "slang/ast/SemanticFacts.h"
#include "slang/ast/symbols/ValueSymbol.h"
#include "slang/syntax/SyntaxFwd.h"

namespace slang::ast {

class Compilation;

/// A base class for parameter symbols, both type and value.
class SLANG_EXPORT ParameterSymbolBase {
public:
    const Symbol& symbol;
    const syntax::SyntaxNode* defaultValSyntax = nullptr;

    bool isLocalParam() const { return isLocal; }
    bool isPortParam() const { return isPort; }
    bool isBodyParam() const { return !isPortParam(); }

    void checkDefaultExpression() const;

    static void fromLocalSyntax(const Scope& scope,
                                const syntax::ParameterDeclarationStatementSyntax& syntax,
                                SmallVectorBase<Symbol*>& results);

    /// Applies defparam overrides to the parameters declared directly within
    /// the given named block or subroutine [23.10.2]. This is done when the
    /// scope is elaborated, by which point it's part of the instance hierarchy.
    static void applyDefParams(const Scope& scope);

    static bool allMatching(std::ranges::range auto&& leftParams,
                            std::ranges::range auto&& rightParams);

protected:
    ParameterSymbolBase(const Symbol& symbol, bool isLocal, bool isPort) :
        symbol(symbol), isLocal(isLocal), isPort(isPort) {}

private:
    bool isLocal = false;
    bool isPort = false;
};

/// Represents a parameter value.
class SLANG_EXPORT ParameterSymbol final : public ValueSymbol, public ParameterSymbolBase {
public:
    ParameterSymbol(std::string_view name, SourceLocation loc, bool isLocal, bool isPort);

    static void fromSyntax(const Scope& scope, const syntax::ParameterDeclarationSyntax& syntax,
                           bool isLocal, bool isPort, SmallVectorBase<ParameterSymbol*>& results);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Parameter; }

    const ConstantValue& getValue(SourceRange referencingRange = {}) const;
    void setValue(Compilation& compilation, ConstantValue value, bool needsCoercion);

    /// Returns true if the value of the parameter is `$`. The initializer is evaluated
    /// only if its syntax could give that value, so merely naming a parameter in the body
    /// of a function doesn't need a value that may depend on that same function.
    bool isUnbounded(SourceRange referencingRange) const;

    /// Sets the value of this parameter from a pre-evaluated defparam override.
    /// If the parameter is declared without a type, its type is inferred from the
    /// value, as it would have been from an initializer expression [6.20.2].
    void setDefParamValue(Compilation& compilation, ConstantValue value, bool isImplicitString);

    bool isImplicitString(SourceRange referencingRange) const;
    bool isOverridden() const;

    /// SVMake VAMS FRONT-1: checks the value against the ranges of the declaration
    /// (VAMS-2023 3.4.2) and issues a diagnostic if they don't allow it.
    void checkValueRanges() const;

    bool isFromConfig() const { return isFromConf; }
    void setIsFromConfig(bool newIsFromConf) { isFromConf = newIsFromConf; }

    bool isFromCommandLine() const { return isFromCmdLine; }
    void setIsFromCommandLine(bool newIsFromCmdLine) { isFromCmdLine = newIsFromCmdLine; }

    bool isFromGenvar() const { return isFromGv; }
    void setIsFromGenvar(bool newIsFromGenvar) { isFromGv = newIsFromGenvar; }

    bool isEvaluating() const { return evaluating; }

    void serializeTo(ASTSerializer& serializer) const;

private:
    mutable const ConstantValue* value = nullptr;
    mutable bool fromStringLit = false;
    mutable bool needsCoercion = false;
    mutable bool evaluating = false;
    bool isFromConf = false;
    bool isFromCmdLine = false;
    bool isFromGv = false;
    bool isDefParamValue = false;
};

/// SVMake VAMS FRONT-1: another name for a parameter, usable only to override it
/// (VAMS-2023 3.4.7): `aliasparam alias = parameter;`.
class SLANG_EXPORT ParameterAliasSymbol final : public Symbol {
public:
    ParameterAliasSymbol(std::string_view name, SourceLocation loc) :
        Symbol(SymbolKind::ParameterAlias, name, loc) {}

    /// The parameter this is an alias of, or null if there is none.
    const ParameterSymbol* getTarget() const;

    /// Issues a diagnostic if the declaration doesn't name a parameter that can be overridden.
    void checkTarget() const;

    static ParameterAliasSymbol& fromSyntax(const Scope& scope,
                                            const syntax::ParameterAliasDeclarationSyntax& syntax);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::ParameterAlias; }

    void serializeTo(ASTSerializer& serializer) const;
};

/// Represents a type parameter.
class SLANG_EXPORT TypeParameterSymbol final : public Symbol, public ParameterSymbolBase {
public:
    DeclaredType targetType;
    ForwardTypeRestriction typeRestriction;

    /// Set on a parameter of an instance that only stands for a definition nothing instantiates:
    /// its type is invalid, and its default is still to be checked by checkUnusedDefault.
    bool isDefaultUnchecked = false;

    TypeParameterSymbol(const Scope& scope, std::string_view name, SourceLocation loc, bool isLocal,
                        bool isPort, ForwardTypeRestriction typeRestriction);

    static void fromSyntax(const Scope& scope, const syntax::TypeParameterDeclarationSyntax& syntax,
                           bool isLocal, bool isPort,
                           SmallVectorBase<TypeParameterSymbol*>& results);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::TypeParameter; }

    const Type& getTypeAlias() const { return *typeAlias; }
    void setTypeSyntax(const syntax::SyntaxNode& syntax);
    bool isOverridden() const;
    void checkTypeRestriction() const;
    void checkTypeRestriction(const Type& type, const syntax::SyntaxNode& typeSyntax) const;

    /// Resolves the default type of a parameter that has isDefaultUnchecked set, only to report
    /// what is wrong with it. The instance around the parameter must have its parent by then.
    void checkUnusedDefault() const;

    void serializeTo(ASTSerializer& serializer) const;

private:
    Type* typeAlias;
};

/// Represents a defparam directive.
class SLANG_EXPORT DefParamSymbol final : public Symbol {
public:
    explicit DefParamSymbol(SourceLocation loc) : Symbol(SymbolKind::DefParam, "", loc) {}

    const Symbol* getTarget() const;
    /// The last name of the target as the defparam gives it: the parameter's or an alias.
    std::string_view getUsedName() const;
    const Expression& getInitializer() const;
    const ConstantValue& getValue() const;

    static void fromSyntax(const Scope& scope, const syntax::DefParamSyntax& syntax,
                           SmallVectorBase<const DefParamSymbol*>& results);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::DefParam; }

    void serializeTo(ASTSerializer& serializer) const;

private:
    void resolve() const;

    mutable const Expression* initializer = nullptr;
    mutable const Symbol* target = nullptr;
};

/// Represents a specify parameter.
class SLANG_EXPORT SpecparamSymbol final : public ValueSymbol {
public:
    bool isPathPulse = false;

    SpecparamSymbol(std::string_view name, SourceLocation loc);

    const ConstantValue& getValue(SourceRange referencingRange = {}) const;

    const ConstantValue& getPulseRejectLimit() const;
    const ConstantValue& getPulseErrorLimit() const;

    const Symbol* getPathSource() const {
        if (!pathPulseResolved)
            resolvePathPulse();
        return pathSource;
    }

    const Symbol* getPathDest() const {
        if (!pathPulseResolved)
            resolvePathPulse();
        return pathDest;
    }

    bool isEvaluating() const { return evaluating; }

    static void fromSyntax(const Scope& scope, const syntax::SpecparamDeclarationSyntax& syntax,
                           SmallVectorBase<const SpecparamSymbol*>& results);

    static bool isKind(SymbolKind kind) { return kind == SymbolKind::Specparam; }

    void serializeTo(ASTSerializer& serializer) const;

private:
    void resolvePathPulse() const;
    const Symbol* resolvePathTerminal(std::string_view terminalName, const Scope& parent,
                                      SourceLocation loc, bool isSource) const;

    mutable const ConstantValue* value1 = nullptr;
    mutable const ConstantValue* value2 = nullptr;
    mutable const Symbol* pathSource = nullptr;
    mutable const Symbol* pathDest = nullptr;
    mutable bool evaluating = false;
    mutable bool pathPulseResolved = false;
};

bool ParameterSymbolBase::allMatching(std::ranges::range auto&& leftParams,
                                      std::ranges::range auto&& rightParams) {
    auto li = leftParams.begin();
    auto ri = rightParams.begin();
    for (; li != leftParams.end() && ri != rightParams.end(); li++, ri++) {

        auto& lp = **li;
        auto& rp = **ri;
        if (lp.kind != rp.kind)
            return false;

        if (lp.kind == SymbolKind::Parameter) {
            auto& lv = lp.template as<ParameterSymbol>().getValue();
            auto& rv = rp.template as<ParameterSymbol>().getValue();
            if (!lv.isIdentical(rv))
                return false;
        }
        else {
            auto& lt = lp.template as<TypeParameterSymbol>().targetType.getType();
            auto& rt = rp.template as<TypeParameterSymbol>().targetType.getType();
            if (!lt.isMatching(rt))
                return false;
        }
    }

    return li == leftParams.end() && ri == rightParams.end();
}

} // namespace slang::ast
