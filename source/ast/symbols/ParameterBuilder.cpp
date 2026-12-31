//------------------------------------------------------------------------------
// ParameterBuilder.cpp
// Helper for constructing parameter symbols
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "ParameterBuilder.h"

#include "slang/ast/ASTContext.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/Scope.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/syntax/AllSyntax.h"

namespace slang::ast {

using namespace syntax;

ParameterBuilder::ParameterBuilder(const Scope& scope, std::string_view definitionName,
                                   std::span<const Decl> parameterDecls,
                                   std::span<const DefinitionSymbol::ParameterAlias> aliases) :
    scope(scope), definitionName(definitionName), parameterDecls(parameterDecls), aliases(aliases) {
}

// SVMake VAMS FRONT-1: a parameter can't be overridden by its name and an alias, or by two aliases,
// "regardless of how the override is done" (VAMS-2023 3.4.7). The same name twice is no error here.
void ParameterBuilder::assign(const Decl& param, std::string_view usedName,
                              const ExpressionSyntax& expr, bool isFromConfig, SourceRange range) {
    auto [it, inserted] = assignments.emplace(param.name, Assignment{&expr, isFromConfig, usedName});
    if (!inserted) {
        if (it->second.expr && it->second.usedName != usedName) {
            scope.addDiag(diag::ParamAliasConflict, range)
                << param.name << it->second.usedName << usedName;
        }
        it->second = Assignment{&expr, isFromConfig, usedName};
    }
}

void ParameterBuilder::setAssignments(const ParameterValueAssignmentSyntax& syntax,
                                      bool isFromConfig) {
    // Special case for config param assignments: if the assignment
    // syntax list is empty, we set all params back to their defaults.
    // SVMake K-3315: that reset is the configuration's own assignment of every parameter, so it
    // takes precedence over a defparam or a command-line override as a named one does (33.4.3).
    if (isFromConfig && syntax.parameters.empty()) {
        configResetsAll = true;
        assignments.clear();
        return;
    }

    // Build up data structures to easily index the parameter assignments. We need to handle
    // both ordered assignment as well as named assignment, though a specific instance can only
    // use one method or the other.
    bool hasParamAssignments = false;
    bool orderedAssignments = true;
    SmallVector<const OrderedParamAssignmentSyntax*> orderedParams;
    SmallMap<std::string_view, std::pair<const NamedParamAssignmentSyntax*, bool>, 8> namedParams;

    for (auto paramBase : syntax.parameters) {
        bool isOrdered = paramBase->kind == SyntaxKind::OrderedParamAssignment;
        if (!hasParamAssignments) {
            hasParamAssignments = true;
            orderedAssignments = isOrdered;
        }
        else if (isOrdered != orderedAssignments) {
            scope.addDiag(diag::MixingOrderedAndNamedParams, paramBase->getFirstToken().location());
            break;
        }

        if (isOrdered)
            orderedParams.push_back(&paramBase->as<OrderedParamAssignmentSyntax>());
        else {
            auto& nas = paramBase->as<NamedParamAssignmentSyntax>();
            auto name = nas.name.valueText();
            if (!name.empty()) {
                auto pair = namedParams.emplace(name, std::make_pair(&nas, false));
                if (!pair.second) {
                    auto& diag = scope.addDiag(diag::DuplicateParamAssignment, nas.name.location());
                    diag << name;
                    diag.addNote(diag::NotePreviousUsage,
                                 pair.first->second.first->name.location());
                }
            }
        }
    }

    // For each parameter assignment we have, match it up to a real parameter
    if (orderedAssignments) {
        uint32_t orderedIndex = 0;
        for (auto& param : parameterDecls) {
            if (orderedIndex >= orderedParams.size())
                break;

            if (param.isLocalParam)
                continue;

            auto& expr = *orderedParams[orderedIndex++]->expr;
            assign(param, param.name, expr, isFromConfig, expr.sourceRange());
        }

        // Make sure there aren't extra param assignments for non-existent params.
        if (orderedIndex < orderedParams.size()) {
            auto loc = orderedParams[orderedIndex]->getFirstToken().location();
            auto& diag = scope.addDiag(diag::TooManyParamAssignments, loc);
            diag << definitionName;
            diag << orderedParams.size();
            diag << orderedIndex;
        }
    }
    else {
        // Otherwise handle named assignments.
        for (auto& param : parameterDecls) {
            SmallVector<std::string_view, 2> names;
            names.push_back(param.name);
            for (auto& alias : aliases) {
                if (alias.target == param.name && alias.name != param.name)
                    names.push_back(alias.name);
            }

            for (auto usedName : names) {
                auto it = namedParams.find(usedName);
                if (it == namedParams.end())
                    continue;

                auto arg = it->second.first;
                it->second.second = true;
                if (param.isLocalParam) {
                    // Can't assign to localparams, so this is an error. If the
                    // parameter was declared with 'parameter' it's only local
                    // because of the parameter port list, so explain that.
                    bool implicitlyLocal = false;
                    if (!param.isPortParam && param.hasSyntax) {
                        auto keyword = param.isTypeParam ? param.typeSyntax->keyword
                                                         : param.valueSyntax->keyword;
                        implicitlyLocal = keyword.kind == parsing::TokenKind::ParameterKeyword;
                    }

                    DiagCode code = implicitlyLocal ? diag::AssignedToLocalBodyParam
                                                    : diag::AssignedToLocalPortParam;

                    auto& diag = scope.addDiag(code, arg->name.location());
                    diag.addNote(diag::NoteDeclarationHere, param.location);
                    continue;
                }

                // SVMake VAMS FRONT-1: `.r()` without a value keeps what there is.
                if (arg->expr)
                    assign(param, usedName, *arg->expr, isFromConfig, arg->sourceRange());
                else if (usedName == param.name || !assignments.contains(param.name))
                    assignments[param.name] = Assignment{nullptr, isFromConfig, usedName};
            }
        }

        for (auto& pair : namedParams) {
            // We marked all the args that we used, so anything left over is a param assignment
            // for a non-existent parameter.
            auto [argSyntax, used] = pair.second;
            if (!used) {
                auto& diag = scope.addDiag(diag::ParameterDoesNotExist, argSyntax->name.location());
                diag << argSyntax->name.valueText();
                diag << definitionName;
            }
        }
    }
}

void ParameterBuilder::setConfigAssignments(const ConfigRule& rule, const Scope& confScope) {
    if (!rule.paramOverrides)
        return;

    // The list that yields goes first, so that the others replace it by name; what none of them
    // names is left as it is (33.4.3) (SVMake K-3753, K-3754).
    configScope = &confScope;
    for (auto it = rule.cellParamOverrides.rbegin(); it != rule.cellParamOverrides.rend(); ++it)
        setAssignments(**it, /* isFromConfig */ true);
    setAssignments(*rule.paramOverrides, /* isFromConfig */ true);
}

const ParameterSymbolBase& ParameterBuilder::createParam(
    const DefinitionSymbol::ParameterDecl& decl, Scope& newScope, SourceLocation instanceLoc) {

    auto reportError = [&](auto& param) {
        anyErrors = true;
        if (!suppressErrors && !param.name.empty()) {
            auto& diag = scope.addDiag(diag::ParamHasNoValue, instanceLoc);
            diag << definitionName;
            diag << param.name;
        }
    };

    auto& comp = scope.getCompilation();
    const ExpressionSyntax* newInitializer = nullptr;
    bool isFromConfig = false;
    if (auto it = assignments.find(decl.name); it != assignments.end()) {
        newInitializer = it->second.expr;
        isFromConfig = it->second.isFromConfig;
    }
    else if (configResetsAll && !decl.isLocalParam)
        isFromConfig = true; // SVMake K-3315: `use #()` set it back to its default

    if (decl.isTypeParam) {
        auto typeRestriction = ForwardTypeRestriction::None;
        if (decl.hasSyntax && decl.typeSyntax && decl.typeSyntax->typeRestriction)
            typeRestriction = SemanticFacts::getTypeRestriction(*decl.typeSyntax->typeRestriction);

        auto param = comp.emplace<TypeParameterSymbol>(newScope, decl.name, decl.location,
                                                       decl.isLocalParam, decl.isPortParam,
                                                       typeRestriction);
        param->setAttributes(scope, decl.attributes);

        if (decl.hasSyntax) {
            if (decl.typeDecl) {
                newScope.addEnumMembers(*decl.typeDecl);
                param->setTypeSyntax(*decl.typeDecl);
                if (decl.typeDecl->assignment)
                    param->defaultValSyntax = decl.typeDecl->assignment->type;
            }
        }

        auto& tt = param->targetType;
        if (newInitializer) {
            // If this is a NameSyntax, the parser didn't know we were assigning to
            // a type parameter, so fix it up into a NamedTypeSyntax to get a type from it.
            tt.addFlags(DeclaredTypeFlags::TypeOverridden);
            if (NameSyntax::isKind(newInitializer->kind)) {
                auto nameSyntax = deepClone(newInitializer->as<NameSyntax>(), comp);
                auto namedType = comp.emplace<NamedTypeSyntax>(*nameSyntax);

                tt.setTypeSyntax(*namedType);
            }
            else if (!DataTypeSyntax::isKind(newInitializer->kind)) {
                tt.setType(comp.getErrorType());
                scope.addDiag(diag::BadTypeParamExpr, newInitializer->getFirstToken().location())
                    << param->name;
            }
            else {
                tt.setTypeSyntax(newInitializer->as<DataTypeSyntax>());
            }
        }
        else if (!decl.hasSyntax) {
            if (decl.givenType)
                tt.setType(*decl.givenType);
            else
                tt.setType(comp.getErrorType());
        }
        else {
            SLANG_ASSERT(decl.typeDecl);
            param->setSyntax(*decl.typeDecl);
            if (decl.typeDecl->assignment)
                tt.setTypeSyntax(*decl.typeDecl->assignment->type);
            else
                tt.setType(comp.getErrorType());
        }

        newScope.addMember(*param);

        if (!param->isLocalParam()) {
            if (forceInvalidValues) {
                // [6.20.3] The default of a type parameter has to be a data type. Resolve it
                // once so that a bad default (a variable, say) is reported even when nothing
                // ever specializes the class, then go on to make the parameter invalid.
                if (!newInitializer && decl.hasSyntax && decl.typeDecl &&
                    decl.typeDecl->assignment && tt.getTypeSyntax()) {
                    // The body of an instance has no parent yet, and both a lookup and a virtual
                    // interface type need one, so its defaults are checked when it is visited
                    // (SVMake K-6080, K-6087).
                    if (newScope.asSymbol().kind == SymbolKind::InstanceBody)
                        param->isDefaultUnchecked = true;
                    else
                        tt.forceResolveAt(ASTContext(newScope, LookupLocation::before(*param)));
                }
                tt.setType(comp.getErrorType());
            }
            else if (newInitializer) {
                if (isFromConfig) {
                    SLANG_ASSERT(configScope);
                    tt.forceResolveAt(
                        ASTContext(*configScope, LookupLocation::max, ASTFlags::ConfigParam));
                }
                else if (instanceContext) {
                    tt.forceResolveAt(*instanceContext);
                }
            }
            else if (param->isPortParam() && !tt.getTypeSyntax() &&
                     (decl.hasSyntax || !decl.givenType)) {
                reportError(*param);
            }
        }

        return *param;
    }
    else {
        auto param = comp.emplace<ParameterSymbol>(decl.name, decl.location, decl.isLocalParam,
                                                   decl.isPortParam);
        param->setAttributes(scope, decl.attributes);

        if (decl.hasSyntax) {
            param->defaultValSyntax = decl.valueDecl;
            newScope.addEnumMembers(*decl.valueDecl);
            if (decl.valueDecl == *decl.valueSyntax->declarators.begin())
                newScope.addEnumMembers(*decl.valueSyntax->type);
        }

        auto& declType = *param->getDeclaredType();
        if (newInitializer)
            declType.addFlags(DeclaredTypeFlags::InitializerOverridden);

        if (!decl.hasSyntax) {
            SLANG_ASSERT(decl.givenType);
            param->setType(*decl.givenType);
            if (decl.givenInitializer)
                param->setInitializer(*decl.givenInitializer);
        }
        else {
            SLANG_ASSERT(decl.valueSyntax);
            SLANG_ASSERT(decl.valueDecl);

            param->setDeclaredType(*decl.valueSyntax->type);
            param->setFromDeclarator(*decl.valueDecl);
        }

        if (newInitializer) {
            param->setInitializerSyntax(*newInitializer,
                                        newInitializer->getFirstToken().location());
        }

        newScope.addMember(*param);

        // If there is an override node, see if this parameter is in it.
        // Note that we ignore the override node if this is from a configuration,
        // as the LRM says config overrides take precedence over defparams.
        if (auto paramSyntax = param->getSyntax(); overrideNode && paramSyntax && !isFromConfig) {
            if (auto it = overrideNode->paramOverrides.find(paramSyntax);
                it != overrideNode->paramOverrides.end()) {
                if (auto assigned = assignments.find(decl.name);
                    assigned != assignments.end() && assigned->second.expr &&
                    !it->second.usedName.empty() &&
                    assigned->second.usedName != it->second.usedName) {
                    auto range = it->second.defparam ? it->second.defparam->sourceRange()
                                                     : assigned->second.expr->sourceRange();
                    scope.addDiag(diag::ParamAliasConflict, range)
                        << decl.name << assigned->second.usedName << it->second.usedName;
                }

                // If there is an expression tree here use that as the initializer syntax.
                // Otherwise we expect the value to override is already evaluated.
                if (!it->second.expr) {
                    if (it->second.defparam)
                        param->setDefParamValue(comp, it->second.cv, it->second.isImplicitString);
                    else
                        param->setValue(comp, it->second.cv, /* needsCoercion */ true);
                    return *param;
                }

                // Only a command-line override comes as an expression tree.
                param->setIsFromCommandLine(true);

                // Fall through to the logic below that will evaluate the initializer.
                newInitializer = it->second.expr;
                param->setInitializerSyntax(*newInitializer,
                                            newInitializer->getFirstToken().location());
            }
        }

        if (!param->isLocalParam()) {
            if (forceInvalidValues) {
                param->setValue(comp, nullptr, /* needsCoercion */ false);
            }
            else if (newInitializer) {
                if (isFromConfig) {
                    SLANG_ASSERT(configScope);
                    param->setIsFromConfig(true);
                    declType.resolveAt(
                        ASTContext(*configScope, LookupLocation::max, ASTFlags::ConfigParam));
                }
                else if (instanceContext) {
                    declType.resolveAt(*instanceContext);
                }
            }
            else if (param->isPortParam() && !declType.getInitializerSyntax()) {
                reportError(*param);
            }
        }

        return *param;
    }
}

void ParameterBuilder::createDecls(const Scope& scope, const ParameterDeclarationBaseSyntax& syntax,
                                   bool isLocal, bool isPort,
                                   std::span<const AttributeInstanceSyntax* const> attributes,
                                   SmallVectorBase<Decl>& results) {
    if (syntax.kind == SyntaxKind::ParameterDeclaration) {
        auto& paramSyntax = syntax.as<ParameterDeclarationSyntax>();
        for (auto decl : paramSyntax.declarators)
            results.emplace_back(scope, paramSyntax, *decl, isLocal, isPort, attributes);
    }
    else {
        auto& paramSyntax = syntax.as<TypeParameterDeclarationSyntax>();
        for (auto decl : paramSyntax.declarators)
            results.emplace_back(scope, paramSyntax, *decl, isLocal, isPort, attributes);
    }
}

void ParameterBuilder::createDecls(const Scope& scope, const ParameterPortListSyntax& syntax,
                                   SmallVectorBase<Decl>& results) {
    bool lastLocal = false;
    for (auto declaration : syntax.declarations) {
        // It's legal to leave off the parameter keyword in the parameter port list.
        // If you do so, we "inherit" the parameter or localparam keyword from the
        // previous entry.
        if (declaration->keyword) {
            lastLocal = declaration->keyword.kind == parsing::TokenKind::LocalParamKeyword;
        }

        createDecls(scope, *declaration, lastLocal, /* isPort */ true, {}, results);
    }
}

} // namespace slang::ast
