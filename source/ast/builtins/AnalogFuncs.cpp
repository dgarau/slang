//------------------------------------------------------------------------------
// AnalogFuncs.cpp
// SVMake VAMS P0.1: Verilog-AMS (Accellera VAMS-2023) built-in functions
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "Builtins.h"
#include <cmath>
#include <fmt/format.h>

#include "slang/ast/ASTContext.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/SystemSubroutine.h"
#include "slang/ast/expressions/AssignmentExpressions.h"
#include "slang/ast/expressions/LiteralExpressions.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/types/Type.h"
#include "slang/diagnostics/ExpressionsDiags.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/syntax/AllSyntax.h"

namespace slang::ast::builtins {

using namespace syntax;
using parsing::TokenKind;

// The analog operators (VAMS-2023 4.5) are legal only in an analog block, not in
// analog initial (whose statements are analog_function_statements).
static bool requireAnalogBlock(const ASTContext& context, std::string_view name,
                               SourceRange range) {
    if (!context.flags.has(ASTFlags::AnalogBlock)) {
        context.addDiag(diag::AnalogOperatorOutsideAnalog, range) << name;
        return false;
    }
    if (context.flags.has(ASTFlags::AnalogInitial)) {
        context.addDiag(diag::NotAllowedInAnalogInitial, range)
            << fmt::format("the analog operator '{}'", name);
        return false;
    }
    // 4.5.1: analog operators shall not be used inside event triggered statements.
    if (context.flags.has(ASTFlags::AnalogEvent)) {
        context.addDiag(diag::AnalogOperatorInEvent, range) << name;
        return false;
    }
    // 5.9: nor in a loop, except a genvar loop.
    if (context.flags.has(ASTFlags::AnalogLoop)) {
        context.addDiag(diag::NotAllowedInAnalogLoop, range)
            << fmt::format("the analog operator '{}'", name);
        return false;
    }
    return true;
}

class AnalogBuiltin : public SystemSubroutine {
protected:
    AnalogBuiltin(std::string_view name, AnalogBuiltinKind kind,
                  SubroutineKind subKind = SubroutineKind::Function) :
        SystemSubroutine(std::string(name), subKind) {
        analogKind = kind;
    }

    bool checkNumericArgs(const ASTContext& context, const Args& args) const {
        for (auto arg : args) {
            if (arg->kind == ExpressionKind::EmptyArgument)
                continue;
            if (!arg->type->isNumeric()) {
                badArg(context, *arg);
                return false;
            }
        }
        return true;
    }
};

// A built-in whose value exists only during a simulation: never a constant expression.
class AnalogRuntimeBuiltin : public AnalogBuiltin {
protected:
    using AnalogBuiltin::AnalogBuiltin;

    ConstantValue eval(EvalContext& context, const Args&, SourceRange range,
                       const CallExpression::SystemCallInfo&) const final {
        notConst(context, range);
        return nullptr;
    }

    static bool isString(const Expression& arg) {
        return arg.kind == ExpressionKind::StringLiteral || arg.type->isString();
    }

    // An assignment pattern of numbers, '{...}, as an array of reals: the number of values gives it
    // its type. Null if the syntax is no such pattern.
    static const Expression* bindRealPattern(const ASTContext& context,
                                             const ExpressionSyntax& syntax) {
        if (syntax.kind != SyntaxKind::AssignmentPatternExpression)
            return nullptr;

        constexpr size_t MaxVector = 1 << 20;
        auto& ape = syntax.as<AssignmentPatternExpressionSyntax>();
        size_t count = 0;
        if (ape.pattern->kind == SyntaxKind::SimpleAssignmentPattern) {
            count = ape.pattern->as<SimpleAssignmentPatternSyntax>().items.size();
        }
        else if (ape.pattern->kind == SyntaxKind::ReplicatedAssignmentPattern) {
            auto& rep = ape.pattern->as<ReplicatedAssignmentPatternSyntax>();
            if (auto times = context.evalInteger(*rep.countExpr); times && *times > 0)
                count = size_t(*times) * rep.items.size();
        }
        if (ape.type || count == 0 || count > MaxVector)
            return nullptr;

        auto& comp = context.getCompilation();
        auto& type = FixedSizeUnpackedArrayType::fromDim(
            comp, context, comp.getRealType(), ConstantRange(0, int32_t(count) - 1), syntax);
        return &Expression::bindArgument(type, ArgumentDirection::In, {}, syntax, context);
    }
};

// ln, log (base 10), exp, sqrt, min, max, abs, pow, floor, ceil, the trigonometric and
// hyperbolic functions, atan2, hypot, ln1p, expm1 (VAMS-2023 4.3.1, Table 4-14).
// Constant-evaluable, and legal anywhere in Verilog-AMS code.
class AnalogMathFunction : public AnalogBuiltin {
public:
    using F1 = double (*)(double);
    using F2 = double (*)(double, double);
    enum class IntForm { None, Abs, Min, Max };

    AnalogMathFunction(std::string_view name, F1 f1) :
        AnalogBuiltin(name, AnalogBuiltinKind::Math), f1(f1), arity(1) {}
    AnalogMathFunction(std::string_view name, F2 f2, IntForm intForm = IntForm::None) :
        AnalogBuiltin(name, AnalogBuiltinKind::Math), f2(f2), arity(2), intForm(intForm) {}
    AnalogMathFunction(std::string_view name, F1 f1, IntForm intForm) :
        AnalogBuiltin(name, AnalogBuiltinKind::Math), f1(f1), arity(1), intForm(intForm) {}

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, arity, arity) ||
            !checkNumericArgs(context, args)) {
            return comp.getErrorType();
        }

        // abs, min, max of integer arguments are integer (4.3.1).
        if (intForm != IntForm::None &&
            std::ranges::all_of(args, [](auto arg) { return arg->type->isIntegral(); })) {
            if (auto width = resultWidth(args); width > 32)
                return comp.getType(width, IntegralFlags::Signed);
            return comp.getIntegerType();
        }
        return comp.getRealType();
    }

    ConstantValue eval(EvalContext& context, const Args& args, SourceRange,
                       const CallExpression::SystemCallInfo&) const final {
        SmallVector<ConstantValue, 2> values;
        for (auto arg : args) {
            auto cv = arg->eval(context);
            if (!cv)
                return nullptr;
            values.push_back(std::move(cv));
        }

        if (intForm != IntForm::None &&
            std::ranges::all_of(args, [](auto arg) { return arg->type->isIntegral(); })) {
            SmallVector<int64_t, 2> ints;
            for (auto& v : values) {
                auto i = v.integer().as<int64_t>();
                if (!i)
                    return nullptr;
                ints.push_back(*i);
            }
            int64_t r = 0;
            switch (intForm) {
                case IntForm::Abs:
                    r = ints[0] < 0 ? -ints[0] : ints[0];
                    break;
                case IntForm::Min:
                    r = std::min(ints[0], ints[1]);
                    break;
                case IntForm::Max:
                    r = std::max(ints[0], ints[1]);
                    break;
                case IntForm::None:
                    break;
            }
            return SVInt(resultWidth(args), uint64_t(r), true);
        }

        double a = values[0].convertToReal().real();
        if (arity == 1)
            return real_t(f1(a));
        double b = values[1].convertToReal().real();
        return real_t(f2(a, b));
    }

private:
    // WIDE-2: an integer has at least 32 bits (VAMS-2023 2.6.1), and as many as a decimal number
    // above 2^31-1 among the arguments needs.
    static bitwidth_t resultWidth(const Args& args) {
        bitwidth_t width = 32;
        if (IntegerLiteral::findVamsWide(args)) {
            for (auto arg : args)
                width = std::max(width, arg->type->getBitWidth());
        }
        return width;
    }

    F1 f1 = nullptr;
    F2 f2 = nullptr;
    size_t arity;
    IntForm intForm = IntForm::None;
};

static double fmin2(double a, double b) {
    return std::fmin(a, b);
}
static double fmax2(double a, double b) {
    return std::fmax(a, b);
}
static double fabs1(double a) {
    return std::fabs(a);
}
static double ln1(double a) {
    return std::log(a);
}
static double log10_1(double a) {
    return std::log10(a);
}
static double exp1(double a) {
    return std::exp(a);
}
static double sqrt1(double a) {
    return std::sqrt(a);
}
static double floor1(double a) {
    return std::floor(a);
}
static double ceil1(double a) {
    return std::ceil(a);
}
static double ln1p1(double a) {
    return std::log1p(a);
}
static double expm1_1(double a) {
    return std::expm1(a);
}
static double pow2(double a, double b) {
    return std::pow(a, b);
}

// ddt, idt, transition, limexp (VAMS-2023 4.5.5, 4.5.6, 4.5.8, 4.5.13): real-valued analog
// operators with state; analog block only; never constant.
class AnalogOperatorFunction : public AnalogRuntimeBuiltin {
public:
    AnalogOperatorFunction(std::string_view name, AnalogBuiltinKind kind, size_t minArgs,
                           size_t maxArgs) :
        AnalogRuntimeBuiltin(name, kind), minArgs(minArgs), maxArgs(maxArgs) {}

    bool allowEmptyArgument(size_t index) const final { return index > 0; }

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, minArgs, maxArgs) ||
            !checkNumericArgs(context, args) || !requireAnalogBlock(context, name, range)) {
            return comp.getErrorType();
        }
        return comp.getRealType();
    }

private:
    size_t minArgs;
    size_t maxArgs;
};

// analysis("name" {, "name"}) (VAMS-2023 4.6.1): integer, string literal arguments.
class AnalysisFunction : public AnalogRuntimeBuiltin {
public:
    AnalysisFunction() : AnalogRuntimeBuiltin("analysis", AnalogBuiltinKind::Analysis) {}

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, 1, INT32_MAX))
            return comp.getErrorType();

        for (auto arg : args) {
            if (arg->kind != ExpressionKind::StringLiteral) {
                context.addDiag(diag::AnalysisArgNotString, arg->sourceRange);
                return comp.getErrorType();
            }
        }
        return comp.getIntegerType();
    }
};

// $abstime (VAMS-2023 9.10): absolute simulation time in seconds, a real.
class AbstimeFunction : public AnalogRuntimeBuiltin {
public:
    AbstimeFunction() : AnalogRuntimeBuiltin("$abstime", AnalogBuiltinKind::AbsTime) {}

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, 0, 0))
            return comp.getErrorType();
        return comp.getRealType();
    }
};

// $bound_step (VAMS-2023 9.17.2, Table 9-14): an analog kernel control task. It bounds the
// next time step by its argument; it returns no value and is legal only in analog context.
class BoundStepTask : public AnalogRuntimeBuiltin {
public:
    BoundStepTask() :
        AnalogRuntimeBuiltin("$bound_step", AnalogBuiltinKind::BoundStep, SubroutineKind::Task) {}

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!context.flags.has(ASTFlags::AnalogBlock)) {
            context.addDiag(diag::AnalogTaskInDigital, range) << name;
            return comp.getErrorType();
        }
        if (!checkArgCount(context, false, args, range, 1, 1) || !checkNumericArgs(context, args))
            return comp.getErrorType();
        return comp.getVoidType();
    }
};

// initial_step, final_step, cross, above, timer, absdelta (VAMS-2023 5.10): legal only as an
// event control, where SignalEventControl turns the call into an AnalogEventControl.
class AnalogEventFunction : public AnalogRuntimeBuiltin {
public:
    // The events that name analyses.
    AnalogEventFunction(std::string_view name, AnalogBuiltinKind kind) :
        AnalogRuntimeBuiltin(name, kind) {}

    // The monitored events; the arguments after the first @a minArgs can be left empty.
    AnalogEventFunction(std::string_view name, AnalogBuiltinKind kind, size_t minArgs,
                        size_t maxArgs) :
        AnalogRuntimeBuiltin(name, kind), minArgs(minArgs), maxArgs(maxArgs) {}

    bool allowEmptyArgument(size_t index) const final { return minArgs && index >= minArgs; }

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!context.flags.has(ASTFlags::EventExpression)) {
            context.addDiag(diag::AnalogEventNotInEventControl, range) << name;
            return comp.getErrorType();
        }

        if (minArgs) {
            if (!checkArgCount(context, false, args, range, minArgs, maxArgs) ||
                !checkNumericArgs(context, args)) {
                return comp.getErrorType();
            }
        }
        else {
            for (auto arg : args) {
                if (arg->kind != ExpressionKind::StringLiteral) {
                    context.addDiag(diag::AnalogEventArgNotString, arg->sourceRange) << name;
                    return comp.getErrorType();
                }
            }
        }
        return comp.getBitType();
    }

private:
    size_t minArgs = 0;
    size_t maxArgs = 0;
};

// The other analog operators (VAMS-2023 4.5) and the small-signal functions (4.6.4). The shape
// has one letter per argument:
//   n  an expression
//   c  a constant expression
//   v  a constant vector: an array parameter or an assignment pattern; can be left empty
//   e  as v, but a variable array or a pattern with elements that are not constant will do: 4.5.14
//      makes the value at the start of the analysis the constant value, and the simulator has that
//   t  a tolerance: an expression (4.5.14 again) or the name of a nature (4.5.11)
//   f  a constant vector or the name of a file
//   s  a string
// The arguments from the first optional one on can be left empty.
class AnalogShapeFunction : public AnalogRuntimeBuiltin {
public:
    AnalogShapeFunction(std::string_view name, AnalogBuiltinKind kind, std::string_view shape,
                        size_t minArgs) :
        AnalogRuntimeBuiltin(name, kind), shape(shape), minArgs(minArgs) {}

    bool allowEmptyArgument(size_t index) const final {
        return index < shape.size() && (index >= minArgs || isVector(shape[index]));
    }

    const Expression& bindArgument(size_t argIndex, const ASTContext& context,
                                   const ExpressionSyntax& syntax,
                                   const Args& previousArgs) const final {
        // A nature is in no scope; whatever a scope has under that name comes first.
        if (argIndex < shape.size() && shape[argIndex] == 't' &&
            syntax.kind == SyntaxKind::IdentifierName) {
            LookupResult result;
            Lookup::name(syntax.as<NameSyntax>(), context, LookupFlags::AllowDeclaredAfter, result);
            auto& comp = context.getCompilation();
            auto name = syntax.as<IdentifierNameSyntax>().identifier.valueText();
            if (auto nature = result.found ? nullptr : comp.getNature(name)) {
                return *comp.emplace<ArbitrarySymbolExpression>(
                    *context.scope, *nature, comp.getVoidType(), nullptr, syntax.sourceRange());
            }
        }

        if (argIndex < shape.size() && (isVector(shape[argIndex]) || shape[argIndex] == 'f')) {
            if (auto pattern = bindRealPattern(context, syntax))
                return *pattern;
        }
        return AnalogRuntimeBuiltin::bindArgument(argIndex, context, syntax, previousArgs);
    }

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, minArgs, shape.size()))
            return comp.getErrorType();

        for (size_t i = 0; i < args.size(); i++) {
            if (args[i]->kind != ExpressionKind::EmptyArgument &&
                !checkArg(context, *args[i], i, shape[i])) {
                return comp.getErrorType();
            }
        }

        if (!requireAnalogBlock(context, name, range))
            return comp.getErrorType();
        return comp.getRealType();
    }

private:
    static bool isVector(char what) { return what == 'v' || what == 'e'; }

    // A pattern, or a variable array or a part of one: the simulator looks for the values. What is
    // constant is still evaluated here, each element by itself, so that the expressions keep it.
    static bool valuesAtStart(const ASTContext& context, const Expression& arg) {
        std::span<const Expression* const> elements;
        if (auto simple = arg.as_if<SimpleAssignmentPatternExpression>())
            elements = simple->elements();
        else if (auto replicated = arg.as_if<ReplicatedAssignmentPatternExpression>())
            elements = replicated->elements();
        for (auto element : elements)
            context.tryEval(*element);
        if (!elements.empty())
            return true;

        auto symbol = arg.getSymbolReference();
        return symbol && VariableSymbol::isKind(symbol->kind);
    }

    bool checkArg(const ASTContext& context, const Expression& arg, size_t index,
                  char what) const {
        if (what == 's' || (what == 'f' && isString(arg))) {
            if (isString(arg))
                return true;
            context.addDiag(diag::AnalogArgNotString, arg.sourceRange) << index + 1 << name;
            return false;
        }

        if (isVector(what) || what == 'f') {
            auto& type = *arg.type;
            if (!type.isUnpackedArray() || !type.hasFixedRange() ||
                !type.getArrayElementType()->isNumeric()) {
                context.addDiag(diag::AnalogArgNotVector, arg.sourceRange) << index + 1 << name;
                return false;
            }
            return (what == 'e' && valuesAtStart(context, arg)) || bool(context.eval(arg));
        }

        if (what == 't' && arg.kind == ExpressionKind::ArbitrarySymbol)
            return true;

        if (!arg.type->isNumeric()) {
            badArg(context, arg);
            return false;
        }

        if (analogKind == AnalogBuiltinKind::Ddx && index == 1) {
            // 4.5.14: the derivative is taken with respect to the potential of a net or port, or
            // the flow through a branch.
            auto access = arg.as_if<BranchAccessExpression>();
            if (!access || (access->access == BranchAccessExpression::Access::Potential &&
                            (access->branch || access->negative || access->owner))) {
                context.addDiag(diag::DdxProbe, arg.sourceRange);
                return false;
            }
        }
        if (what == 't')
            context.tryEval(arg);
        return what != 'c' || bool(context.eval(arg));
    }

    std::string_view shape;
    size_t minArgs;
};

// $temperature, $vt, $simparam, $simparam$str (VAMS-2023 9.15): what the simulator knows about
// the environment. Legal in analog and in digital code.
class EnvironmentFunction : public AnalogRuntimeBuiltin {
public:
    EnvironmentFunction(std::string_view name, AnalogBuiltinKind kind, size_t minArgs,
                        size_t maxArgs) :
        AnalogRuntimeBuiltin(name, kind), minArgs(minArgs), maxArgs(maxArgs) {}

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, minArgs, maxArgs))
            return comp.getErrorType();

        const bool byName = analogKind == AnalogBuiltinKind::SimParam ||
                            analogKind == AnalogBuiltinKind::SimParamStr;
        for (size_t i = 0; i < args.size(); i++) {
            if (byName && i == 0) {
                if (!isString(*args[i])) {
                    context.addDiag(diag::AnalogArgNotString, args[i]->sourceRange) << 1 << name;
                    return comp.getErrorType();
                }
            }
            else if (isString(*args[i]) || !args[i]->type->isNumeric()) {
                return badArg(context, *args[i]);
            }
        }
        return analogKind == AnalogBuiltinKind::SimParamStr ? comp.getStringType()
                                                            : comp.getRealType();
    }

private:
    size_t minArgs;
    size_t maxArgs;
};

// $table_model(input {, input}, source [, control]) (VAMS-2023 9.21): interpolation in a table of
// samples. The source is the name of a file, or arrays: one per independent variable, then the
// values (or one array of two dimensions). Legal in analog and in digital code (Table 9-18).
class TableModelFunction : public AnalogRuntimeBuiltin {
public:
    TableModelFunction() : AnalogRuntimeBuiltin("$table_model", AnalogBuiltinKind::TableModel) {}

    const Expression& bindArgument(size_t argIndex, const ASTContext& context,
                                   const ExpressionSyntax& syntax,
                                   const Args& previousArgs) const final {
        if (auto pattern = bindRealPattern(context, syntax))
            return *pattern;
        return AnalogRuntimeBuiltin::bindArgument(argIndex, context, syntax, previousArgs);
    }

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, 2, INT32_MAX))
            return comp.getErrorType();

        // The inputs are the numbers before the first string or array.
        size_t inputs = 0;
        while (inputs < args.size() && !isText(*args[inputs]) &&
               !args[inputs]->type->isUnpackedArray()) {
            if (!args[inputs]->type->isNumeric())
                return badArg(context, *args[inputs]);
            inputs++;
        }
        if (inputs == 0) {
            context.addDiag(diag::TableModelNoInput, args[0]->sourceRange);
            return comp.getErrorType();
        }
        if (inputs == args.size()) {
            context.addDiag(diag::TableModelNoSource, range);
            return comp.getErrorType();
        }

        size_t next = inputs;
        if (isText(*args[next])) {
            if (!context.eval(*args[next]))
                return comp.getErrorType();
            next++;
        }
        else {
            while (next < args.size() && args[next]->type->isUnpackedArray())
                next++;
            if (!checkArrays(context, args.subspan(inputs, next - inputs), inputs))
                return comp.getErrorType();
        }

        if (next < args.size()) {
            if (!isText(*args[next])) {
                context.addDiag(diag::AnalogArgNotString, args[next]->sourceRange)
                    << next + 1 << name;
                return comp.getErrorType();
            }
            if (!context.eval(*args[next]))
                return comp.getErrorType();
            next++;
        }
        if (next < args.size()) {
            context.addDiag(diag::TooManyArguments, args[next]->sourceRange)
                << name << next << args.size();
            return comp.getErrorType();
        }
        return comp.getRealType();
    }

private:
    // A string, or a parameter without a type whose value is a string literal.
    static bool isText(const Expression& arg) { return isString(arg) || arg.isImplicitString(); }

    bool checkArrays(const ASTContext& context, const Args& arrays, size_t inputs) const {
        for (size_t i = 0; i < arrays.size(); i++) {
            auto type = arrays[i]->type.get();
            bool valid = type->hasFixedRange();
            type = type->getArrayElementType();
            if (arrays.size() == 1) {
                valid &= type->isUnpackedArray() && type->hasFixedRange();
                if (valid)
                    type = type->getArrayElementType();
            }
            if (!valid || !type->isNumeric()) {
                context.addDiag(diag::TableModelArray, arrays[i]->sourceRange)
                    << inputs + i + 1;
                return false;
            }
        }
        if (arrays.size() > 1 && arrays.size() <= inputs) {
            context.addDiag(diag::TableModelArrayCount, arrays[0]->sourceRange)
                << inputs << arrays.size();
            return false;
        }
        return true;
    }
};

// $limit(access [, string or analog function [, arguments]]) (VAMS-2023 9.17.3).
class LimitFunction : public AnalogRuntimeBuiltin {
public:
    LimitFunction() : AnalogRuntimeBuiltin("$limit", AnalogBuiltinKind::Limit) {}

    const Expression& bindArgument(size_t argIndex, const ASTContext& context,
                                   const ExpressionSyntax& syntax,
                                   const Args& previousArgs) const final {
        if (argIndex == 1 && NameSyntax::isKind(syntax.kind)) {
            LookupResult result;
            Lookup::name(syntax.as<NameSyntax>(), context, LookupFlags::AllowDeclaredAfter, result);
            if (result.found && result.found->kind == SymbolKind::Subroutine) {
                return ArbitrarySymbolExpression::fromSyntax(context.getCompilation(),
                                                             syntax.as<NameSyntax>(), context,
                                                             LookupFlags::AllowDeclaredAfter);
            }
        }
        return AnalogRuntimeBuiltin::bindArgument(argIndex, context, syntax, previousArgs);
    }

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!checkArgCount(context, false, args, range, 1, INT32_MAX))
            return comp.getErrorType();

        if (args[0]->kind != ExpressionKind::BranchAccess) {
            context.addDiag(diag::LimitProbe, args[0]->sourceRange);
            return comp.getErrorType();
        }

        if (args.size() > 1) {
            auto& how = *args[1];
            if (how.kind == ExpressionKind::ArbitrarySymbol) {
                auto& sub = how.as<ArbitrarySymbolExpression>().symbol->as<SubroutineSymbol>();
                if (!sub.isAnalog) {
                    context.addDiag(diag::LimitFunction, how.sourceRange);
                    return comp.getErrorType();
                }

                // The function gets the value now and the value returned before, then the
                // further arguments, and changes none of them.
                auto formals = sub.getArguments();
                if (formals.size() != args.size() || !std::ranges::all_of(formals, [](auto f) {
                        return f->direction == ArgumentDirection::In;
                    })) {
                    context.addDiag(diag::LimitFunctionFormals, how.sourceRange)
                        << sub.name << args.size();
                    return comp.getErrorType();
                }
            }
            else if (!isString(how)) {
                context.addDiag(diag::LimitFunction, how.sourceRange);
                return comp.getErrorType();
            }
            if (!checkNumericArgs(context, args.subspan(2)))
                return comp.getErrorType();
        }

        if (!requireAnalogBlock(context, name, range))
            return comp.getErrorType();
        return comp.getRealType();
    }
};

// $discontinuity [(degree)] (VAMS-2023 9.17.1): legal in analog blocks and in the analog
// functions they call ($limit's functions announce a limited value with degree -1).
class DiscontinuityTask : public AnalogRuntimeBuiltin {
public:
    DiscontinuityTask() :
        AnalogRuntimeBuiltin("$discontinuity", AnalogBuiltinKind::Discontinuity,
                             SubroutineKind::Task) {}

    const Type& checkArguments(const ASTContext& context, const Args& args, SourceRange range,
                               const Expression*) const final {
        auto& comp = context.getCompilation();
        if (!context.flags.has(ASTFlags::AnalogBlock) &&
            !context.flags.has(ASTFlags::AnalogFunction)) {
            context.addDiag(diag::AnalogTaskInDigital, range) << name;
            return comp.getErrorType();
        }
        if (!checkArgCount(context, false, args, range, 0, 1))
            return comp.getErrorType();

        if (!args.empty()) {
            if (!args[0]->type->isNumeric())
                return badArg(context, *args[0]);
            auto value = context.eval(*args[0]);
            if (!value)
                return comp.getErrorType();
            const double degree = value.convertToReal().real();
            if (!(degree >= -1) || std::trunc(degree) != degree) {
                context.addDiag(diag::DiscontinuityDegree, args[0]->sourceRange);
                return comp.getErrorType();
            }
        }
        return comp.getVoidType();
    }
};

void Builtins::registerAnalogFuncs() {
    using IF = AnalogMathFunction::IntForm;
    auto add = [this](TokenKind kind, std::shared_ptr<SystemSubroutine> sub) {
        analogBuiltins.emplace(kind, std::move(sub));
    };
    auto math1 = [&](TokenKind kind, std::string_view name, AnalogMathFunction::F1 f) {
        add(kind, std::make_shared<AnalogMathFunction>(name, f));
    };
    auto math2 = [&](TokenKind kind, std::string_view name, AnalogMathFunction::F2 f) {
        add(kind, std::make_shared<AnalogMathFunction>(name, f));
    };

    math1(TokenKind::LnKeyword, "ln", ln1);
    math1(TokenKind::LogKeyword, "log", log10_1);
    math1(TokenKind::ExpKeyword, "exp", exp1);
    math1(TokenKind::SqrtKeyword, "sqrt", sqrt1);
    math1(TokenKind::FloorKeyword, "floor", floor1);
    math1(TokenKind::CeilKeyword, "ceil", ceil1);
    math1(TokenKind::Ln1pKeyword, "ln1p", ln1p1);
    math1(TokenKind::Expm1Keyword, "expm1", expm1_1);
    math1(TokenKind::SinKeyword, "sin", static_cast<double (*)(double)>(std::sin));
    math1(TokenKind::CosKeyword, "cos", static_cast<double (*)(double)>(std::cos));
    math1(TokenKind::TanKeyword, "tan", static_cast<double (*)(double)>(std::tan));
    math1(TokenKind::AsinKeyword, "asin", static_cast<double (*)(double)>(std::asin));
    math1(TokenKind::AcosKeyword, "acos", static_cast<double (*)(double)>(std::acos));
    math1(TokenKind::AtanKeyword, "atan", static_cast<double (*)(double)>(std::atan));
    math1(TokenKind::SinhKeyword, "sinh", static_cast<double (*)(double)>(std::sinh));
    math1(TokenKind::CoshKeyword, "cosh", static_cast<double (*)(double)>(std::cosh));
    math1(TokenKind::TanhKeyword, "tanh", static_cast<double (*)(double)>(std::tanh));
    math1(TokenKind::AsinhKeyword, "asinh", static_cast<double (*)(double)>(std::asinh));
    math1(TokenKind::AcoshKeyword, "acosh", static_cast<double (*)(double)>(std::acosh));
    math1(TokenKind::AtanhKeyword, "atanh", static_cast<double (*)(double)>(std::atanh));
    math2(TokenKind::PowKeyword, "pow", pow2);
    math2(TokenKind::Atan2Keyword, "atan2", static_cast<double (*)(double, double)>(std::atan2));
    math2(TokenKind::HypotKeyword, "hypot", static_cast<double (*)(double, double)>(std::hypot));
    add(TokenKind::AbsKeyword, std::make_shared<AnalogMathFunction>("abs", fabs1, IF::Abs));
    add(TokenKind::MinKeyword, std::make_shared<AnalogMathFunction>("min", fmin2, IF::Min));
    add(TokenKind::MaxKeyword, std::make_shared<AnalogMathFunction>("max", fmax2, IF::Max));

    using AK = AnalogBuiltinKind;
    add(TokenKind::DdtKeyword, std::make_shared<AnalogOperatorFunction>("ddt", AK::Ddt, 1, 2));
    add(TokenKind::IdtKeyword, std::make_shared<AnalogOperatorFunction>("idt", AK::Idt, 1, 4));
    add(TokenKind::TransitionKeyword,
        std::make_shared<AnalogOperatorFunction>("transition", AK::Transition, 1, 5));
    add(TokenKind::LimExpKeyword,
        std::make_shared<AnalogOperatorFunction>("limexp", AK::LimExp, 1, 1));
    add(TokenKind::AnalysisKeyword, std::make_shared<AnalysisFunction>());
    add(TokenKind::InitialStepKeyword,
        std::make_shared<AnalogEventFunction>("initial_step", AK::InitialStep));
    add(TokenKind::FinalStepKeyword,
        std::make_shared<AnalogEventFunction>("final_step", AK::FinalStep));
    auto monitored = [&](TokenKind kind, std::string_view name, AK builtin, size_t min,
                         size_t max) {
        add(kind, std::make_shared<AnalogEventFunction>(name, builtin, min, max));
    };
    monitored(TokenKind::CrossKeyword, "cross", AK::Cross, 1, 5);
    monitored(TokenKind::AboveKeyword, "above", AK::Above, 1, 4);
    monitored(TokenKind::TimerKeyword, "timer", AK::Timer, 1, 4);
    monitored(TokenKind::AbsDeltaKeyword, "absdelta", AK::AbsDelta, 2, 5);

    auto shaped = [&](TokenKind kind, std::string_view name, AK builtin, std::string_view shape,
                      size_t min) {
        add(kind, std::make_shared<AnalogShapeFunction>(name, builtin, shape, min));
    };
    shaped(TokenKind::DdxKeyword, "ddx", AK::Ddx, "nn", 2);
    shaped(TokenKind::IdtModKeyword, "idtmod", AK::IdtMod, "nnnnn", 1);
    shaped(TokenKind::AbsDelayKeyword, "absdelay", AK::AbsDelay, "nnc", 2);
    shaped(TokenKind::SlewKeyword, "slew", AK::Slew, "nnn", 1);
    shaped(TokenKind::LastCrossingKeyword, "last_crossing", AK::LastCrossing, "nn", 1);
    shaped(TokenKind::LaplaceNdKeyword, "laplace_nd", AK::LaplaceNd, "neet", 3);
    shaped(TokenKind::LaplaceNpKeyword, "laplace_np", AK::LaplaceNp, "neet", 3);
    shaped(TokenKind::LaplaceZdKeyword, "laplace_zd", AK::LaplaceZd, "neet", 3);
    shaped(TokenKind::LaplaceZpKeyword, "laplace_zp", AK::LaplaceZp, "neet", 3);
    shaped(TokenKind::ZiNdKeyword, "zi_nd", AK::ZiNd, "nvvcnc", 4);
    shaped(TokenKind::ZiNpKeyword, "zi_np", AK::ZiNp, "nvvcnc", 4);
    shaped(TokenKind::ZiZdKeyword, "zi_zd", AK::ZiZd, "nvvcnc", 4);
    shaped(TokenKind::ZiZpKeyword, "zi_zp", AK::ZiZp, "nvvcnc", 4);
    shaped(TokenKind::AcStimKeyword, "ac_stim", AK::AcStim, "snn", 0);
    shaped(TokenKind::WhiteNoiseKeyword, "white_noise", AK::WhiteNoise, "ns", 1);
    shaped(TokenKind::FlickerNoiseKeyword, "flicker_noise", AK::FlickerNoise, "nns", 2);
    shaped(TokenKind::NoiseTableKeyword, "noise_table", AK::NoiseTable, "fs", 1);
    shaped(TokenKind::NoiseTableLogKeyword, "noise_table_log", AK::NoiseTableLog, "fs", 1);

    // The system function spellings of Table 4-14 that SystemVerilog doesn't have.
    auto spelled = [&](std::string_view name, auto... args) {
        vamsSystemFunctions.emplace(name, std::make_shared<AnalogMathFunction>(name, args...));
    };
    spelled("$ln1p", ln1p1);
    spelled("$expm1", expm1_1);
    spelled("$abs", fabs1, IF::Abs);
    spelled("$min", fmin2, IF::Min);
    spelled("$max", fmax2, IF::Max);

    vamsSystemFunctions.emplace("$abstime", std::make_shared<AbstimeFunction>());
    vamsSystemFunctions.emplace("$bound_step", std::make_shared<BoundStepTask>());
    vamsSystemFunctions.emplace("$limit", std::make_shared<LimitFunction>());
    vamsSystemFunctions.emplace("$discontinuity", std::make_shared<DiscontinuityTask>());

    auto environment = [&](std::string_view name, AK builtin, size_t min, size_t max) {
        vamsSystemFunctions.emplace(
            name, std::make_shared<EnvironmentFunction>(name, builtin, min, max));
    };
    environment("$temperature", AK::Temperature, 0, 0);
    environment("$vt", AK::ThermalVoltage, 0, 1);
    environment("$simparam", AK::SimParam, 1, 2);
    environment("$simparam$str", AK::SimParamStr, 1, 1);
    vamsSystemFunctions.emplace("$table_model", std::make_shared<TableModelFunction>());
}

} // namespace slang::ast::builtins
