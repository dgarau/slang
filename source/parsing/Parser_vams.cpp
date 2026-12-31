//------------------------------------------------------------------------------
// Parser_vams.cpp
// SVMake VAMS P0.1: Verilog-AMS (Accellera VAMS-2023) declarations
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include <fmt/format.h>

#include "slang/diagnostics/ParserDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/parsing/Parser.h"
#include "slang/parsing/Preprocessor.h"
#include "slang/syntax/SyntaxVisitor.h"

namespace slang::parsing {

using namespace syntax;

static bool isNatureAttributeName(TokenKind kind) {
    switch (kind) {
        case TokenKind::Identifier:
        case TokenKind::AbsTolKeyword:
        case TokenKind::AccessKeyword:
        case TokenKind::DdtNatureKeyword:
        case TokenKind::IdtNatureKeyword:
        case TokenKind::UnitsKeyword:
            return true;
        default:
            return false;
    }
}

// nature_attribute ::= nature_attribute_identifier = nature_attribute_expression ;
NatureAttributeSyntax* Parser::parseNatureAttribute() {
    if (!isNatureAttributeName(peek().kind)) {
        addDiag(diag::ExpectedNatureAttribute, peek().location());
        return nullptr;
    }

    auto name = consume();
    auto equals = expect(TokenKind::Equals);
    auto& value = parseExpression();
    auto semi = expect(TokenKind::Semicolon);
    return &factory.natureAttribute(name, equals, value, semi);
}

// nature_declaration ::= nature nature_identifier [ : parent_nature ] [ ; ]
//                        { nature_item } endnature
NatureDeclarationSyntax& Parser::parseNatureDeclaration(AttrList attributes) {
    auto keyword = consume();
    auto name = expect(TokenKind::Identifier);

    NatureParentClauseSyntax* parent = nullptr;
    if (peek(TokenKind::Colon)) {
        auto colon = consume();
        auto parentName = expect(TokenKind::Identifier);
        Token dot, potentialOrFlow;
        if (peek(TokenKind::Dot)) {
            dot = consume();
            if (peek(TokenKind::PotentialKeyword) || peek(TokenKind::FlowKeyword))
                potentialOrFlow = consume();
            else
                potentialOrFlow = expect(TokenKind::PotentialKeyword);
        }
        parent = &factory.natureParentClause(colon, parentName, dot, potentialOrFlow);
    }

    Token semi;
    if (peek(TokenKind::Semicolon))
        semi = consume();

    SmallVector<NatureAttributeSyntax*> items;
    while (!peek(TokenKind::EndNatureKeyword) && !peek(TokenKind::EndOfFile)) {
        auto current = peek();
        if (auto attr = parseNatureAttribute())
            items.push_back(attr);
        if (current == peek())
            skipToken({});
    }

    auto end = expect(TokenKind::EndNatureKeyword);
    return factory.natureDeclaration(attributes, keyword, name, parent, semi, {alloc, items},
                                     end);
}

// discipline_declaration ::= discipline discipline_identifier [ ; ]
//                            { discipline_item } enddiscipline

DisciplineDeclarationSyntax& Parser::parseDisciplineDeclaration(AttrList attributes) {
    auto keyword = consume();
    auto name = expect(TokenKind::Identifier);

    Token semi;
    if (peek(TokenKind::Semicolon))
        semi = consume();

    SmallVector<SyntaxNode*> items;
    while (!peek(TokenKind::EndDisciplineKeyword) && !peek(TokenKind::EndOfFile)) {
        auto current = peek();
        switch (peek().kind) {
            case TokenKind::PotentialKeyword:
            case TokenKind::FlowKeyword: {
                auto which = consume();
                if (peek(TokenKind::Dot)) {
                    // nature_attribute_override ::= potential_or_flow . nature_attribute
                    auto dot = consume();
                    if (auto attr = parseNatureAttribute())
                        items.push_back(&factory.disciplineAttributeOverride(which, dot, *attr));
                }
                else {
                    // nature_binding ::= potential_or_flow nature_identifier ;
                    auto nature = expect(TokenKind::Identifier);
                    auto s = expect(TokenKind::Semicolon);
                    items.push_back(&factory.disciplineNatureBinding(which, nature, s));
                }
                break;
            }
            case TokenKind::DomainKeyword: {
                // discipline_domain_binding ::= domain discrete_or_continuous ;
                auto domain = consume();
                Token value;
                if (peek(TokenKind::DiscreteKeyword) || peek(TokenKind::ContinuousKeyword))
                    value = consume();
                else
                    value = expect(TokenKind::ContinuousKeyword);
                auto s = expect(TokenKind::Semicolon);
                items.push_back(&factory.disciplineDomainBinding(domain, value, s));
                break;
            }
            default:
                addDiag(diag::ExpectedDisciplineItem, peek().location());
                break;
        }
        if (current == peek())
            skipToken({});
    }

    auto end = expect(TokenKind::EndDisciplineKeyword);
    return factory.disciplineDeclaration(attributes, keyword, name, semi,
                                         {alloc, items}, end);
}

// connect_insertion ::= connect connectmodule_identifier [ merged | split ]
//                       [ parameter_value_assignment ] [ connect_port_overrides ] ;
// connect_resolution ::= connect discipline { , discipline } resolveto discipline_or_exclude ;
//
// The text of VAMS-2023 7.4.1, 7.7.2 and 7.8.1 leaves the commas out, so they are optional here.
SyntaxNode& Parser::parseConnectRule() {
    auto isResolution = [&] {
        for (uint32_t i = 1;; i++) {
            switch (peek(i).kind) {
                case TokenKind::ResolveToKeyword:
                    return true;
                case TokenKind::Semicolon:
                case TokenKind::ConnectKeyword:
                case TokenKind::EndConnectRulesKeyword:
                case TokenKind::EndModuleKeyword:
                case TokenKind::EndOfFile:
                    return false;
                default:
                    break;
            }
        }
    }();

    auto keyword = consume();
    if (isResolution) {
        SmallVector<Token> disciplines;
        disciplines.push_back(expect(TokenKind::Identifier));
        while (true) {
            if (peek(TokenKind::Comma)) {
                disciplines.push_back(consume());
                disciplines.push_back(expect(TokenKind::Identifier));
            }
            else if (peek(TokenKind::Identifier)) {
                disciplines.push_back(consume());
            }
            else {
                break;
            }
        }

        auto resolveTo = expect(TokenKind::ResolveToKeyword);
        auto target = peek(TokenKind::ExcludeKeyword) ? consume() : expect(TokenKind::Identifier);
        auto semi = expect(TokenKind::Semicolon);
        return factory.connectResolution(keyword, {alloc, disciplines}, resolveTo, target, semi);
    }

    auto module = expect(TokenKind::Identifier);
    Token mode;
    if (peek(TokenKind::MergedKeyword) || peek(TokenKind::SplitKeyword))
        mode = consume();
    auto parameters = parseParameterValueAssignment();

    auto isPort = [&] {
        switch (peek().kind) {
            case TokenKind::InputKeyword:
            case TokenKind::OutputKeyword:
            case TokenKind::InOutKeyword:
            case TokenKind::Identifier:
                return true;
            default:
                return false;
        }
    };
    auto parsePort = [&]() -> ConnectPortSyntax& {
        Token direction;
        if (!peek(TokenKind::Identifier) && isPort())
            direction = consume();
        return factory.connectPort(direction, expect(TokenKind::Identifier));
    };

    ConnectPortSyntax* first = nullptr;
    ConnectPortSyntax* second = nullptr;
    Token comma;
    if (isPort()) {
        first = &parsePort();
        if (peek(TokenKind::Comma))
            comma = consume();
        second = &parsePort();
    }

    auto semi = expect(TokenKind::Semicolon);
    return factory.connectInsertion(keyword, module, mode, parameters, first, comma, second, semi);
}

// connectrules_declaration ::= connectrules connectrules_identifier ;
//                              { connectrules_item } endconnectrules
ConnectRulesDeclarationSyntax& Parser::parseConnectRulesDeclaration(AttrList attributes) {
    sawVamsSyntax = true;
    auto keyword = consume();
    auto name = expect(TokenKind::Identifier);
    auto semi = expect(TokenKind::Semicolon);

    // A block without an end stops at the next description.
    auto isEnd = [&] {
        switch (peek().kind) {
            case TokenKind::EndConnectRulesKeyword:
            case TokenKind::ModuleKeyword:
            case TokenKind::MacromoduleKeyword:
            case TokenKind::ConnectModuleKeyword:
            case TokenKind::ConnectRulesKeyword:
            case TokenKind::NatureKeyword:
            case TokenKind::DisciplineKeyword:
            case TokenKind::EndOfFile:
                return true;
            default:
                return false;
        }
    };

    SmallVector<SyntaxNode*> items;
    while (!isEnd()) {
        if (peek(TokenKind::ConnectKeyword))
            items.push_back(&parseConnectRule());
        else
            skipToken(diag::ExpectedConnectRule);
    }

    auto end = expect(TokenKind::EndConnectRulesKeyword);
    return factory.connectRulesDeclaration(attributes, keyword, name, semi, {alloc, items}, end);
}

// ground [ discipline_identifier ] [ range ] list_of_net_identifiers ;
GroundDeclarationSyntax& Parser::parseGroundDeclaration(AttrList attributes) {
    auto keyword = consume();
    sawVamsSyntax = true;

    Token discipline;
    if (peek(TokenKind::Identifier) &&
        (peek(1).kind == TokenKind::Identifier || peek(1).kind == TokenKind::OpenBracket)) {
        discipline = consume();
    }

    auto dims = parseDimensionList();

    Token semi;
    auto declarators = parseDeclarators(semi);
    return factory.groundDeclaration(attributes, keyword, discipline, dims, declarators, semi);
}

// Whether a member is `discipline_identifier [ range ] list_of_names ;` where a name of the list is
// a hierarchical one (VAMS-2023 3.10). `a b.c` starts nothing else, so valid text is not touched.
bool Parser::isHierarchicalDiscipline() {
    if (!peek(TokenKind::Identifier) || !getPP().isVamsSource())
        return false;

    uint32_t index = 1;
    if (!scanDimensionList(index))
        return false;

    while (true) {
        auto kind = peek(index++).kind;
        if (kind != TokenKind::Identifier && kind != TokenKind::RootSystemName)
            return false;
        if (!scanDimensionList(index))
            return false;

        auto next = peek(index++).kind;
        if (next == TokenKind::Dot)
            return peek(index).kind == TokenKind::Identifier;
        if (next != TokenKind::Comma)
            return false;
    }
}

HierarchicalDisciplineDeclarationSyntax& Parser::parseHierarchicalDiscipline(
    AttrList attributes) {
    auto discipline = consume();
    sawVamsSyntax = true;
    meta.hasHierarchicalDisciplines = true;

    auto dims = parseDimensionList();

    auto parseItem = [this]() -> SyntaxNode* {
        uint32_t index = 1;
        if (peek(TokenKind::RootSystemName) ||
            (scanDimensionList(index) && peek(index).kind == TokenKind::Dot)) {
            return &parseName();
        }
        return &parseDeclarator();
    };

    Token semi;
    SmallVector<TokenOrSyntax, 8> buffer;
    parseList<isPossibleExpressionOrComma, isSemicolon>(
        buffer, TokenKind::Semicolon, TokenKind::Comma, semi, RequireItems::True,
        diag::ExpectedIdentifier, parseItem);

    return factory.hierarchicalDisciplineDeclaration(attributes, discipline, dims,
                                                     {alloc, buffer}, semi);
}

// branch ( branch_terminal [ , branch_terminal ] ) list_of_branch_identifiers ;
BranchDeclarationSyntax& Parser::parseBranchDeclaration(AttrList attributes) {
    auto keyword = consume();
    sawVamsSyntax = true;

    Token openParen, closeParen;
    SeparatedSyntaxList<ExpressionSyntax> terminals;
    parseList<isPossibleBranchTerminal, isEndOfParenList>(
        TokenKind::OpenParenthesis, TokenKind::CloseParenthesis, TokenKind::Comma, openParen,
        terminals, closeParen, RequireItems::True, diag::ExpectedExpression,
        [this] { return &parseBranchTerminal(); });

    Token semi;
    auto declarators = parseDeclarators(semi);
    return factory.branchDeclaration(attributes, keyword, openParen, terminals, closeParen,
                                     declarators, semi);
}

// branch_terminal ::= net_expression | < port_identifier >
ExpressionSyntax& Parser::parseBranchTerminal() {
    if (!peek(TokenKind::LessThan))
        return parseExpression();

    sawVamsSyntax = true;
    auto lessThan = consume();
    auto& port = parseName();
    return factory.portBranchExpression(lessThan, port, expect(TokenKind::GreaterThan));
}

// hierarchical_unnamed_branch ::= hierarchical_inst_identifier . branch ( branch_terminal
//                                 [ , branch_terminal ] )
ExpressionSyntax& Parser::parseHierarchicalBranch(ExpressionSyntax& instance, Token dot) {
    auto keyword = consume();
    sawVamsSyntax = true;

    Token openParen, closeParen;
    SeparatedSyntaxList<ExpressionSyntax> terminals;
    parseList<isPossibleBranchTerminal, isEndOfParenList>(
        TokenKind::OpenParenthesis, TokenKind::CloseParenthesis, TokenKind::Comma, openParen,
        terminals, closeParen, RequireItems::True, diag::ExpectedExpression,
        [this] { return &parseBranchTerminal(); });
    return factory.hierarchicalBranchExpression(instance, dot, keyword, openParen, terminals,
                                                closeParen);
}

// value_range_expression ::= constant_expression | -inf | inf
ParameterRangeBoundSyntax& Parser::parseParameterRangeBound() {
    if (peek(TokenKind::InfKeyword))
        return factory.parameterRangeBound(Token(), consume(), nullptr);
    if (peek(TokenKind::Minus) && peek(1).kind == TokenKind::InfKeyword) {
        auto minus = consume();
        return factory.parameterRangeBound(minus, consume(), nullptr);
    }
    return factory.parameterRangeBound(Token(), Token(), &parseExpression());
}

// value_range ::= from|exclude (|[ bound : bound )|]
//               | from|exclude '{ string { , string } }
//               | exclude constant_expression
ParameterValueRangeSyntax& Parser::parseParameterValueRange() {
    auto keyword = consume();

    // `exclude (` opens a range or a parenthesised value; a colon at the first level that is no
    // part of a conditional expression makes it a range.
    bool isRange = peek(TokenKind::OpenBracket);
    if (peek(TokenKind::OpenParenthesis)) {
        int depth = 0, conditions = 0;
        for (uint32_t i = 0;; i++) {
            auto kind = peek(i).kind;
            if (kind == TokenKind::OpenParenthesis || kind == TokenKind::OpenBracket ||
                kind == TokenKind::OpenBrace || kind == TokenKind::ApostropheOpenBrace) {
                depth++;
            }
            else if (kind == TokenKind::CloseParenthesis || kind == TokenKind::CloseBracket ||
                     kind == TokenKind::CloseBrace) {
                if (--depth == 0)
                    break;
            }
            else if (kind == TokenKind::Question && depth == 1) {
                conditions++;
            }
            else if (kind == TokenKind::Colon && depth == 1 && conditions-- == 0) {
                isRange = true;
                break;
            }
            else if (kind == TokenKind::Semicolon || kind == TokenKind::EndOfFile) {
                break;
            }
        }
    }

    if (!isRange) {
        auto& value = parseExpression();
        if (keyword.kind == TokenKind::FromKeyword &&
            value.kind != SyntaxKind::AssignmentPatternExpression) {
            addDiag(diag::ExpectedToken, value.getFirstToken().location()) << "("sv;
        }
        return factory.parameterValueRange(keyword, Token(), nullptr, Token(), nullptr, Token(),
                                           &value);
    }

    auto open = consume();
    auto& left = parseParameterRangeBound();
    auto colon = expect(TokenKind::Colon);
    auto& right = parseParameterRangeBound();
    auto close = peek(TokenKind::CloseBracket) ? consume() : expect(TokenKind::CloseParenthesis);
    return factory.parameterValueRange(keyword, open, &left, colon, &right, close, nullptr);
}

ParameterValueRangeListSyntax* Parser::parseParameterValueRanges() {
    SmallVector<ParameterValueRangeSyntax*> ranges;
    while (peek(TokenKind::FromKeyword) || peek(TokenKind::ExcludeKeyword))
        ranges.push_back(&parseParameterValueRange());

    if (ranges.empty())
        return nullptr;

    sawVamsSyntax = true;
    return &factory.parameterValueRangeList({alloc, ranges});
}

// aliasparam_declaration ::= aliasparam parameter_identifier = parameter_identifier ;
ParameterAliasDeclarationSyntax& Parser::parseParameterAlias(AttrList attributes) {
    auto keyword = consume();
    sawVamsSyntax = true;

    auto name = expect(TokenKind::Identifier);
    auto equals = expect(TokenKind::Equals);

    Token target;
    if (peek(TokenKind::SystemIdentifier)) {
        // Aliases of the hierarchical system parameters (VAMS-2023 3.4.7, 9.18).
        target = consume();
        addDiag(diag::VamsNotSupported, target.location())
            << fmt::format("parameter alias of '{}'", target.valueText());
    }
    else {
        target = expect(TokenKind::Identifier);
    }

    auto semi = expect(TokenKind::Semicolon);
    return factory.parameterAliasDeclaration(attributes, keyword, name, equals, target, semi);
}

} // namespace slang::parsing

namespace slang::parsing {

using namespace syntax;

// analog_construct ::= analog analog_statement | analog initial analog_function_statement
AnalogBlockSyntax& Parser::parseAnalogBlock(AttrList attributes) {
    auto keyword = consume();
    sawVamsSyntax = true;
    Token initial;
    if (peek(TokenKind::InitialKeyword))
        initial = consume();
    auto& statement = parseStatement();
    return factory.analogBlock(attributes, keyword, initial, statement);
}

// analog_function_declaration ::= analog function [ analog_function_type ] identifier ;
//     analog_function_item_declaration { analog_function_item_declaration }
//     analog_function_statement endfunction
MemberSyntax& Parser::parseAnalogFunction(AttrList attributes, SyntaxKind parentKind) {
    auto analog = consume();
    sawVamsSyntax = true;

    auto& function = parseFunctionDeclaration({}, SyntaxKind::FunctionDeclaration,
                                              TokenKind::EndFunctionKeyword, parentKind);

    auto& proto = *function.prototype;
    auto notAllowed = [&](SourceRange range, std::string_view what) {
        addDiag(diag::AnalogFunctionSyntax, range) << what;
    };
    if (proto.portList)
        notAllowed(proto.portList->sourceRange(), "a list of formal arguments in parentheses"sv);
    if (proto.lifetime)
        notAllowed(proto.lifetime.range(), "a lifetime"sv);

    auto& type = *proto.returnType;
    switch (type.kind) {
        case SyntaxKind::IntegerType:
        case SyntaxKind::RealType:
        case SyntaxKind::StringType:
            break;
        case SyntaxKind::ImplicitType: {
            auto& implicit = type.as<ImplicitTypeSyntax>();
            if (implicit.signing || !implicit.dimensions.empty())
                addDiag(diag::AnalogFunctionType, type.sourceRange());
            break;
        }
        default:
            addDiag(diag::AnalogFunctionType, type.sourceRange());
            break;
    }

    // 4.7.1: no named blocks.
    struct BlockVisitor : public SyntaxVisitor<BlockVisitor> {
        SmallVector<Token> names;
        void handle(const BlockStatementSyntax& block) {
            if (block.blockName)
                names.push_back(block.blockName->name);
            else if (block.label)
                names.push_back(block.label->name);
            visitDefault(block);
        }
    };
    BlockVisitor visitor;
    for (auto item : function.items)
        item->visit(visitor);
    for (auto name : visitor.names)
        notAllowed(name.range(), fmt::format("the named block '{}'", name.valueText()));

    return factory.analogFunctionDeclaration(attributes, analog, function);
}

} // namespace slang::parsing
