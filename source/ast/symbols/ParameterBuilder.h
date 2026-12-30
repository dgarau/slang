//------------------------------------------------------------------------------
// ParameterBuilder.h
// Helper for constructing parameter symbols
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/util/SmallMap.h"

namespace slang::ast {

class ParameterSymbolBase;
class Scope;
struct ConfigRule;
struct HierarchyOverrideNode;

/// This is a helper type for turning parameter-related syntax nodes into actual
/// parameter symbols and applying values to them. The logic here is factored out
/// so that it can be shared by both module/interface definitions as well as
/// generic class definitions.
class ParameterBuilder {
public:
    using Decl = DefinitionSymbol::ParameterDecl;

    /// @a aliases are other names of the parameters (VAMS-2023 3.4.7).
    ParameterBuilder(const Scope& scope, std::string_view definitionName,
                     std::span<const Decl> parameterDecls,
                     std::span<const DefinitionSymbol::ParameterAlias> aliases = {});

    bool hasErrors() const { return anyErrors; }

    void setAssignments(const syntax::ParameterValueAssignmentSyntax& syntax, bool isFromConfig);

    /// Applies the parameter overrides of a configuration rule, which are evaluated
    /// in the given scope.
    void setConfigAssignments(const ConfigRule& rule, const Scope& confScope);

    void addAssignment(std::string_view name, const syntax::ExpressionSyntax& syntax) {
        assignments.emplace(name, Assignment{&syntax, false, name});
    }

    void setOverrides(const HierarchyOverrideNode* newVal) { overrideNode = newVal; }
    void setForceInvalidValues(bool set) { forceInvalidValues = set; }
    void setSuppressErrors(bool set) { suppressErrors = set; }
    void setInstanceContext(const ASTContext& context) { instanceContext = &context; }

    const HierarchyOverrideNode* getOverrides() const { return overrideNode; }

    const ParameterSymbolBase& createParam(const DefinitionSymbol::ParameterDecl& decl,
                                           Scope& newScope, SourceLocation instanceLoc);

    static void createDecls(const Scope& scope,
                            const syntax::ParameterDeclarationBaseSyntax& syntax, bool isLocal,
                            bool isPort,
                            std::span<const syntax::AttributeInstanceSyntax* const> attributes,
                            SmallVectorBase<Decl>& results);
    static void createDecls(const Scope& scope, const syntax::ParameterPortListSyntax& syntax,
                            SmallVectorBase<Decl>& results);

private:
    const Scope& scope;
    std::string_view definitionName;
    std::span<const Decl> parameterDecls;
    std::span<const DefinitionSymbol::ParameterAlias> aliases;

    struct Assignment {
        const syntax::ExpressionSyntax* expr = nullptr;
        bool isFromConfig = false;
        std::string_view usedName; // the parameter's own name or an alias of it
    };
    SmallMap<std::string_view, Assignment, 8> assignments;

    void assign(const Decl& param, std::string_view usedName, const syntax::ExpressionSyntax& expr,
                bool isFromConfig, SourceRange range);
    const ASTContext* instanceContext = nullptr;
    const HierarchyOverrideNode* overrideNode = nullptr;
    bool configResetsAll = false; // SVMake K-3315: a configuration's `use #()`
    const Scope* configScope = nullptr;
    bool forceInvalidValues = false;
    bool suppressErrors = false;
    bool anyErrors = false;
};

} // namespace slang::ast
