// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT

#include "Test.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/ClassSymbols.h"
#include <fmt/format.h>

#include "slang/ast/symbols/ClassSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/types/Type.h"

SVInt testParameter(const std::string& text, uint32_t index = 0) {
    const auto& fullText = "module Top; " + text + " endmodule";
    auto tree = SyntaxTree::fromText(fullText);

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    const auto& module = *compilation.getRoot().topInstances[0];
    if (!tree->diagnostics().empty())
        WARN(report(tree->diagnostics()));

    const ParameterSymbol& param = module.body.memberAt<ParameterSymbol>(index);
    return param.getValue().integer();
}

TEST_CASE("Bind parameter") {
    CHECK(testParameter("parameter foo = 4;") == 4);
    CHECK(testParameter("parameter foo = 4 + 5;") == 9);
    CHECK(testParameter("parameter bar = 9, foo = bar + 1;", 1) == 10);
    CHECK(testParameter("parameter logic [3:0] foo = 4;") == 4);
    CHECK(testParameter("parameter logic [3:0] foo = 4'b100;") == 4);
}

TEST_CASE("Invalid param assign regress GH #420") {
    auto tree = SyntaxTree::fromText(R"(
typedef ctrl_reg_t;
parameter CTRL_RESET = $;
endpackage
module shadow # (
  RESVAL
endmodule;
shadow # (CTRL_RESET) (
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // Just check no assertion.
    compilation.getAllDiagnostics();
}

TEST_CASE("Unbounded parameters example") {
    auto tree = SyntaxTree::fromText(R"(
interface quiet_time_checker #(parameter int min_quiet = 0,
                               parameter int max_quiet = 0)
                              (input logic clk, reset_n, logic [1:0] en);
    generate
        if (!$isunbounded(max_quiet) && (max_quiet == 0)) begin
            property quiet_time;
                @(posedge clk) reset_n |-> ($countones(en) == 1);
            endproperty
            a1: assert property (quiet_time);
        end
        else begin
            property quiet_time;
                @(posedge clk)
                    (reset_n && ($past(en) != 0) && en == 0)
                    |->(en == 0)[*min_quiet:max_quiet]
                ##1 ($countones(en) == 1);
            endproperty
            a1: assert property (quiet_time);
        end
        if ((min_quiet == 0) && $isunbounded(max_quiet))
            $warning("Some warning");
    endgenerate
endinterface

interface width_checker #(parameter min_cks = 1, parameter max_cks = 1)
                         (input logic clk, reset_n, logic [1:0] expr);
    generate
        if ($isunbounded(max_cks)) begin
            property width;
                @(posedge clk)
                    (reset_n && $rose(expr)) |-> (expr[0] [*min_cks]);
            endproperty
            a2: assert property (width);
        end
        else begin
            property width;
                @(posedge clk)
                    (reset_n && $rose(expr)) |-> (expr[0][*min_cks:max_cks])
                        ##1 (!expr);
            endproperty
            a2: assert property (width);
        end
    endgenerate
endinterface

module m;
    logic [1:0] enables;
    quiet_time_checker #(0, 0) quiet_never (clk,1,enables);
    quiet_time_checker #(2, 4) quiet_in_window (clk,1,enables);
    quiet_time_checker #(0, $) quiet_any (clk,1,enables);

    width_checker #(3, $) max_width_unspecified (clk,1,enables);
    width_checker #(2, 4) width_specified (clk,1,enables);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags =
        compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings).filter({diag::ImplicitNet});
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::WarningTask);
}

TEST_CASE("Type parameters") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type foo_t = int, foo_t foo = 1) ();
    if (foo) begin
        localparam type asdf = shortint, basdf = logic;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Type parameters 2") {
    auto tree = SyntaxTree::fromText(R"(
package p;
localparam type x_t = logic[3:0];
localparam type y_t = logic[3:0];
endpackage
module m #(parameter type foo_t, foo_t foo = 1) ();
    if (foo) begin
        localparam type asdf = shortint, basdf = logic;
    end
endmodule

module top;
    m #(longint) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto sym = compilation.getRoot().lookupName("top.m1.foo_t");
    auto& typeAlias = sym->as<ast::TypeAliasType>();
    CHECK(typeAlias.targetType.getType().getSyntax() == nullptr);
    CHECK(typeAlias.targetType.getTypeSyntax() == nullptr);
    CHECK(typeAlias.targetType.getInitializerSyntax() == nullptr);
    CHECK(typeAlias.getFirstForwardDecl() == nullptr);

    sym = compilation.getRoot().lookupName("p::x_t");
    REQUIRE(sym);
    CHECK(sym->kind == SymbolKind::TypeAlias);
    CHECK(sym->getSyntax());

    sym = compilation.getRoot().lookupName("p::y_t");
    REQUIRE(sym);
    CHECK(sym->kind == SymbolKind::TypeAlias);
    CHECK(sym->getSyntax());

    REQUIRE(typeAlias.getSyntax() != nullptr);
    CHECK(typeAlias.getSyntax()->kind == SyntaxKind::TypeAssignment);
}

TEST_CASE("Type parameters 3") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type foo_t, foo_t foo = 1) ();
    if (foo) begin
        localparam type asdf = shortint, basdf = logic;
    end
endmodule

module top;
    typedef struct packed { logic l; } asdf;
    m #(.foo_t(asdf)) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Type parameters 4") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter int i = 0;
    localparam j = i;
    parameter type t = int;

    t t1 = 2;
endmodule

module top;
    m #(1, shortint) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Type parameters -- bad replacement") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type foo_t, foo_t foo = 1) ();
    if (foo) begin : blk
        parameter type asdf = shortint, basdf = logic;
    end
endmodule

module top;
    typedef struct { logic l; } asdf;
    m #(asdf) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadAssignment);
}

TEST_CASE("Type parameters unset -- ok") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type foo_t = int, foo_t foo = 1) ();
    if (foo) begin
        localparam type asdf = shortint, basdf = logic;
    end
endmodule

module top;
    m #(.foo_t()) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Type parameters unset -- bad") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type foo_t, foo_t foo = 1) ();
    if (foo) begin : blk
        parameter type asdf = shortint, basdf = logic;
    end
endmodule

module top;
    m #(.foo_t()) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ParamHasNoValue);
}

TEST_CASE("Type parameters default -- no error") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type foo_t = bit) ();
    foo_t f;
    initial f[0] = 1;
endmodule

module top;
    m #(.foo_t(logic[3:0])) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Implicit param with unpacked dimensions") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter foo[3] = '{1,2,3};
    parameter signed bar[2] = '{-1,2};
    parameter [31:0] baz[2] = '{1,2};
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::UnpackedArrayParamType);
    CHECK(diags[1].code == diag::ConstantConversion);
}

TEST_CASE("Implicit param types") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter [9:1] a = 9'b0;
    parameter b = '1;
    parameter c = 3.4;
    parameter signed d = 2'b01;
    parameter signed e = 3.4;
    parameter unsigned f = 3.4;
    parameter signed [3:5] g = 3.4;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::ConstantConversion);
    CHECK(diags[1].code == diag::ConstantConversion);
    CHECK(diags[2].code == diag::ConstantConversion);

    auto typeof = [&](auto name) {
        return compilation.getRoot().lookupName<ParameterSymbol>("m."s + name).getType().toString();
    };

    CHECK(typeof("a") == "logic[9:1]");
    CHECK(typeof("b") == "logic[0:0]");
    CHECK(typeof("c") == "real");
    CHECK(typeof("d") == "logic signed[1:0]");
    CHECK(typeof("e") == "logic signed[31:0]");
    CHECK(typeof("f") == "logic[31:0]");
    CHECK(typeof("g") == "logic signed[3:5]");
}

TEST_CASE("Param initialize self-reference") {
    auto tree = SyntaxTree::fromText(R"(
localparam int foo = foo;
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UsedBeforeDeclared);
}

TEST_CASE("Param reference in implicit dimension specification") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter foo = 1, parameter [foo-1:0] bar = '0)();
    localparam p = bar;
endmodule

module n;
    m #(.bar(1)) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Param sum with regression GH #432") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter logic [7:0] m1 [2] = '{ 5, 10 };
    parameter int y1 = m1.sum with(item);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto cv = compilation.getRoot().lookupName<ParameterSymbol>("m.y1").getValue();
    CHECK(cv.integer() == 15);
}

TEST_CASE("Parameter port wrong / implicit type regression GH #797") {
    auto tree = SyntaxTree::fromText(R"(
module dut #(
    parameter bit P1,
    parameter bit P2
);
endmodule

module top #(
   parameter bit [3:1]
       P1 = {3{1'b1}},
       P2 = {3{1'b1}}
);
    for (genvar p=1; p<4; p++) begin: gen_loop
        dut #(.P1 (P1[p]), .P2 (P2[p])) dut_i();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Parameter port with package scoped type regress") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    typedef int i;
endpackage

module m #(parameter int a, p::i b);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Parameter assignment missing paren compat") {
    auto tree = SyntaxTree::fromText(R"(
module a (i0, i1, o1);
    parameter B_SIZE = 8;
    input [B_SIZE-1:0] i0;
    input [B_SIZE-1:0] i1;
    output [B_SIZE-1:0] o1;

    assign o1[B_SIZE-1:0] = i0[B_SIZE-1:0] + i1[B_SIZE-1:0];
endmodule

module b(i0, i1, o1);
    input [65:0] i0;
    input [65:0] i1;
    output [65:0] o1;

    a #66 new_adder(.i0 (i0 ), .i1(i1 ), .o1(o1 ));
endmodule
)");
    CompilationOptions options;
    options.flags |= CompilationFlags::AllowBareValParamAssignment;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& bsize = compilation.getRoot().lookupName<ParameterSymbol>("b.new_adder.B_SIZE");
    CHECK(bsize.getValue().integer() == 66);

    // The module instantiated with the bare value form is not also a top-level
    // instance with default parameters (SVMake FRONT, D-061).
    REQUIRE(compilation.getRoot().topInstances.size() == 1);
    CHECK(compilation.getRoot().topInstances[0]->name == "b");
}

TEST_CASE("Bare value parameter assignment does not make the module a top") {
    auto tree = SyntaxTree::fromText(R"(
module t;
    parameter PAR = 3;
    m1 #PAR i1();
    mreal #1.2 mr();
endmodule

module m1;
    parameter P = 0;
endmodule

module mreal;
    parameter real REAL = 99.99;
endmodule
)");
    CompilationOptions options;
    options.flags |= CompilationFlags::AllowBareValParamAssignment;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    REQUIRE(compilation.getRoot().topInstances.size() == 1);
    CHECK(compilation.getRoot().topInstances[0]->name == "t");

    auto& p = compilation.getRoot().lookupName<ParameterSymbol>("t.i1.P");
    CHECK(p.getValue().integer() == 3);
    auto& r = compilation.getRoot().lookupName<ParameterSymbol>("t.mr.REAL");
    CHECK(r.getValue().real() == 1.2);
}

TEST_CASE("v1800-2023: type parameter with type restriction errors") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type enum foo, type class c)();
endmodule

class C;
endclass

module top;
    typedef struct { logic l; } asdf_t;
    m #(.foo(enum { A, B }), .c(C)) m1();
    m #(.foo(int), .c(asdf_t)) m2();
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::TypeRestrictionMismatch);
    CHECK(diags[1].code == diag::TypeRestrictionMismatch);
}

TEST_CASE("Unused param defaults are still checked for correctness") {
    auto tree = SyntaxTree::fromText(R"(
class C #(parameter int i = bar);
endclass

class D #(parameter int i = bar);
endclass

module top;
   m #(.T(int), .i(1), .j('{1, 2, 3}), .k(tagged A)) m1();
endmodule

module m;
    parameter type T = struct{int i = foo;};
    parameter T i = foo;
    parameter int j[] = {};
    parameter union tagged {void A; int B;} k = tagged B foo;
    C #(3) c = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
    CHECK(diags[2].code == diag::UndeclaredIdentifier);
    CHECK(diags[3].code == diag::UndeclaredIdentifier);
    CHECK(diags[4].code == diag::UndeclaredIdentifier);
}

TEST_CASE("Param defaults overridden from the command line or by defparam are still checked") {
    auto tree = SyntaxTree::fromText(R"(
module top #(parameter int P = foo);
    initial begin : nb
        parameter Q = bar;
    end
    defparam nb.Q = 1;
endmodule
)");

    CompilationOptions options;
    options.paramOverrides.push_back("P=1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
}

TEST_CASE("Inferred parameter type with range specification -- assignment-like context") {
    auto tree = SyntaxTree::fromText(R"(
localparam [1:0][7:0] VALUES_0 = '{1, 2};
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Top level params") {
    auto tree = SyntaxTree::fromText(R"(
module Top #(parameter int foo = 3) ();
endmodule

module NotTop #(parameter int foo) ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    const RootSymbol& root = compilation.getRoot();
    REQUIRE(root.topInstances.size() == 1);
    CHECK(root.topInstances[0]->name == "Top");
}

TEST_CASE("Module parameterization errors") {
    auto tree = SyntaxTree::fromText(R"(
module Top;
    Leaf l1();
    Leaf #(1, 2, 3, 4) l2();
    Leaf #(1, 2, 3, 4, 5) l3();
    Leaf #(.foo(3), .baz(9)) l4();
    Leaf #(.unset(10), .bla(7)) l5();
    Leaf #(.unset(10), .localp(7)) l6();
    Leaf #(.unset(10), .unset(7)) l7();
    Leaf #(.unset(10), 5) l8();
    Leaf #(.unset(10)) l9(); // no errors on this one
endmodule

module Leaf #(
    int foo = 4,
    int bar = 9,
    localparam int baz,
    parameter bizz = baz,
    parameter int unset
    )();

    parameter int localp;

endmodule
)");

    Compilation compilation;
    auto it = evalModule(tree, compilation).body.membersOfType<InstanceSymbol>().begin();
    CHECK(it->name == "l1");
    it++;
    CHECK(it->name == "l2");
    it++;
    CHECK(it->name == "l3");
    it++;
    CHECK(it->name == "l4");
    it++;
    CHECK(it->name == "l5");
    it++;
    CHECK(it->name == "l6");
    it++;
    CHECK(it->name == "l7");
    it++;
    CHECK(it->name == "l8");
    it++;
    CHECK(it->name == "l9");
    it++;

    auto& diags = compilation.getSemanticDiagnostics();
    REQUIRE(diags.size() == 10);
    CHECK(diags[0].code == diag::ParamHasNoValue);
    CHECK(diags[1].code == diag::TooManyParamAssignments);
    CHECK(diags[2].code == diag::AssignedToLocalPortParam);
    CHECK(diags[3].code == diag::ParamHasNoValue);
    CHECK(diags[4].code == diag::ParameterDoesNotExist);
    CHECK(diags[5].code == diag::AssignedToLocalBodyParam);
    CHECK(diags[6].code == diag::DuplicateParamAssignment);
    CHECK(diags[7].code == diag::MixingOrderedAndNamedParams);
    CHECK(diags[8].code == diag::LocalParamNoInitializer);
    CHECK(diags[9].code == diag::BodyParamNoInitializer);

    REQUIRE(diags[2].notes.size() == 1);
    REQUIRE(diags[5].notes.size() == 1);
    REQUIRE(diags[6].notes.size() == 1);
    CHECK(diags[2].notes[0].code == diag::NoteDeclarationHere);
    CHECK(diags[5].notes[0].code == diag::NoteDeclarationHere);
    CHECK(diags[6].notes[0].code == diag::NotePreviousUsage);
}

TEST_CASE("Recursive parameter / function") {
    auto tree = SyntaxTree::fromText(R"(
module M;
    localparam logic [bar()-1:0] foo = 1;

    function logic[$bits(foo)-1:0] bar;
        return 1;
    endfunction

    localparam int baz = fun();
    localparam int bax = baz;

    function logic[bax-1:0] fun;
        return 1;
    endfunction

    localparam int a = stuff();
    localparam int b = a;

    function int stuff;
        return b;
    endfunction

    localparam int z = stuff2();
    logic [3:0] y;

    function int stuff2;
        return int'(y);
    endfunction

endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::RecursiveDefinition);
    CHECK(diags[1].code == diag::ConstEvalParamCycle);
    CHECK(diags[2].code == diag::ConstEvalParamCycle);
    CHECK(diags[3].code == diag::ConstEvalIdUsedInCEBeforeDecl);
    CHECK(diags[4].code == diag::ConstEvalFunctionIdentifiersMustBeLocal);
}

TEST_CASE("Recursive parameter found while binding its initializer") {
    auto tree = SyntaxTree::fromText(R"(
localparam int cu = fcu();
function logic [cu-1:0] fcu; return 1; endfunction

package p;
    localparam int a = f1();
    function logic [a-1:0] f1; return 1; endfunction

    localparam int b = f2(0);
    function int f2(logic [b-1:0] x); return 1; endfunction

    localparam int c = f3();
    function int f3(int x = c); return x; endfunction

    localparam int d = $bits(f4());
    function logic [d-1:0] f4; return 1; endfunction

    localparam int h = f5();
    localparam int i = h;
    function logic [i-1:0] f5; return 1; endfunction

    typedef enum int { E = f6() } en;
    function logic [E:0] f6; return 1; endfunction

    typedef class C1;
    localparam int e = C1::K;
    class C1;
        localparam int K = e;
    endclass

    typedef class C2;
    localparam int g = $bits(C2::x);
    class C2;
        static logic [g-1:0] x;
    endclass
endpackage

class C;
    localparam int a = f();
    static function logic [a-1:0] f; return 1; endfunction

    typedef enum int { E = g() } e;
    static function logic [E:0] g; return 1; endfunction
endclass

interface I;
    localparam int a = f();
    function logic [a-1:0] f; return 1; endfunction
endinterface

module m;
    typedef enum int { E = f() } e;
    function logic [E:0] f; return 1; endfunction

    if (1) begin : gen
        localparam int a = g();
        function logic [a-1:0] g; return 1; endfunction
    end

endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 14);
    for (auto& d : diags)
        CHECK(d.code == diag::ConstEvalParamCycle);
}

TEST_CASE("Parameter ordering from const func") {
    auto tree = SyntaxTree::fromText(R"(
module M;
    localparam int a = 1;

    function int stuff;
        return a;
    endfunction

    localparam int b = stuff();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Parameter with type imported from package") {
    auto tree1 = SyntaxTree::fromText(R"(
module m #(parameter p::foo f = "SDF") ();
    if (f == "BAR") begin: block1
        l #(.f(f)) l1();
    end
    else begin: block2
        l #(.f(f)) l1();
    end
endmodule
)");
    auto tree2 = SyntaxTree::fromText(R"(
package p;
    typedef string foo;
endpackage
)");
    auto tree3 = SyntaxTree::fromText(R"(
module l #(p::foo f) ();
endmodule
)");
    auto tree4 = SyntaxTree::fromText(R"(
module top;
    m m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree4);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree3);
    compilation.addSyntaxTree(tree1);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Empty parameter assignments") {
    auto tree = SyntaxTree::fromText(R"(
module n;
endmodule

module m;
    n #(,) n1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::ExpectedExpression);
    CHECK(diags[1].code == diag::MisplacedTrailingSeparator);
    CHECK(diags[2].code == diag::TooManyParamAssignments);
}

TEST_CASE("Options to override top-level params") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    typedef enum { A = 8, B = 9 } et;
endpackage

module m #(parameter int foo, string bar, real baz, p::et e);
    localparam int j = foo + int'(bar == "asdf" ? baz : 0) + int'(e);
endmodule
)");

    CompilationOptions options;
    options.paramOverrides.push_back("foo=3");
    options.paramOverrides.push_back("bar=\"asdf\"");
    options.paramOverrides.push_back("baz=1.6");
    options.paramOverrides.push_back("e=p::B");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& j = compilation.getRoot().lookupName<ParameterSymbol>("m.j");
    CHECK(j.getValue().integer() == 14);
}

TEST_CASE("Options to override hierarchical params") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    typedef enum { A = 8, B = 9 } et;
endpackage

module n;
    m m1();
    m #(3, "asdf", 1.6, p::A) m2();
endmodule

module m #(parameter int foo, string bar, real baz, p::et e);
    localparam int j = foo + int'(bar == "asdf" ? baz : 0) + int'(e);
endmodule
)");

    CompilationOptions options;
    options.paramOverrides.push_back("n.m1.foo=3");
    options.paramOverrides.push_back("n.m1.bar=\"asdf\"");
    options.paramOverrides.push_back("n.m1.baz=1.6");
    options.paramOverrides.push_back("n.m1.e=p::B");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& j = compilation.getRoot().lookupName<ParameterSymbol>("n.m1.j");
    CHECK(j.getValue().integer() == 14);
}

TEST_CASE("A command-line override never reaches a localparam (6.20.4) (SVMake K-3314)") {
    // Two tops share the name P: ta's is a value parameter, tb's a localparam in its port list and
    // tc's a localparam in its body. `P=9` overrides ta's alone; the localparams keep their values.
    auto tree = SyntaxTree::fromText(R"(
module ta #(parameter int P = 1);
endmodule

module tb #(localparam int P = 2);
endmodule

module tc;
    localparam int P = 3;
endmodule
)");

    CompilationOptions options;
    options.paramOverrides.push_back("P=9");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto getParam = [&](std::string_view name) {
        return compilation.getRoot().lookupName<ParameterSymbol>(name).getValue().integer();
    };
    CHECK(getParam("ta.P") == 9);
    CHECK(getParam("tb.P") == 2);
    CHECK(getParam("tc.P") == 3);
}

TEST_CASE("Invalid param override option handling") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter int foo, string bar, real baz);
    localparam int j = foo + int'(bar == "asdf" ? baz : 0);
endmodule
)");

    CompilationOptions coptions;
    // No '=' at all -- should reject immediately.
    coptions.paramOverrides.push_back("foo");
    // Empty value -- should reject immediately.
    coptions.paramOverrides.push_back("bar=");
    // Hierarchical path to a non-existent parameter.
    coptions.paramOverrides.push_back("m.baz=\"asdf\"");

    Bag options;
    options.set(coptions);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::CouldNotResolveHierarchicalPath);
    CHECK(diags[1].code == diag::InvalidParamOverrideOpt);
    CHECK(diags[2].code == diag::InvalidParamOverrideOpt);
}

TEST_CASE("Param override with assignment pattern") {
    auto tree = SyntaxTree::fromText(R"(
typedef struct packed { int x; int y; } point_t;

module m #(parameter point_t pt = '{0, 0});
    localparam int sum = pt.x + pt.y;
endmodule
)");

    CompilationOptions options;
    options.paramOverrides.push_back("pt='{3, 4}");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& sum = compilation.getRoot().lookupName<ParameterSymbol>("m.sum");
    CHECK(sum.getValue().integer() == 7);
}

TEST_CASE("Param override with unpacked array concat") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter int arr[3] = '{0, 0, 0});
    localparam int total = arr[0] + arr[1] + arr[2];
endmodule
)");

    CompilationOptions options;
    options.paramOverrides.push_back("arr={1, 2, 3}");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& total = compilation.getRoot().lookupName<ParameterSymbol>("m.total");
    CHECK(total.getValue().integer() == 6);
}

TEST_CASE("Empty params for uninstantiated modules") {
    auto tree = SyntaxTree::fromText(R"(
module top;
endmodule

module other #(parameter int bar);
    logic [3:0] asdf;
    initial asdf[bar] = 1;
endmodule

module unused #(parameter int foo = -1);
    other #(-2) inst();

    logic [3:0] baz;
    initial baz[foo] = 1;
endmodule
)");

    CompilationOptions coptions;
    coptions.topModules.emplace("top"sv);

    Bag options;
    options.set(coptions);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("defparams") {
    auto tree = SyntaxTree::fromText(R"(
module top;
    m m1();
endmodule

module m;
    parameter a = 1;
    parameter b = 2;

    logic [b-1:0] foo;

    defparam m1.a = $bits(foo) + 2;
    defparam m1.b = 4;

    if (a == 6) begin : q
        n #(5) n1();
        defparam n1.foo = 12;
    end
    defparam q.n1.bar.n2.foo = 99;
endmodule

module n #(parameter int foo = 0);
    if (foo > 10) begin : bar
        localparam baz = 6;
        n #(baz) n2();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto param = [&](auto name) {
        return compilation.getRoot().lookupName<ParameterSymbol>(name).getValue().integer();
    };

    CHECK(param("top.m1.a") == 6);
    CHECK(param("top.m1.b") == 4);
    CHECK(param("top.m1.q.n1.foo") == 12);
    CHECK(param("top.m1.q.n1.bar.n2.foo") == 99);
    CHECK(param("top.m1.q.n1.bar.n2.bar.n2.foo") == 6);
}

TEST_CASE("defparam error cases") {
    auto tree = SyntaxTree::fromText(R"(
module top;
    m m1();
endmodule

module m;
    parameter a = 6;
    defparam q.foo = 1;

    if (a == 6) begin : q
        localparam foo = 0;
    end

    parameter b = 3;
    parameter c = 4;
    defparam b = c;
    defparam c = b;
endmodule
)");

    CompilationOptions options;
    options.maxDefParamSteps = 32;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::DefParamLocal);
    CHECK(diags[1].code == diag::DefParamCycle);
}

TEST_CASE("defparam conflicting resolution") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    m1 n();
endmodule

module m1;
    parameter p = 2;
    defparam m.n.p = 1;
    initial $display(m.n.p);
    generate
        if (p == 1) begin : m
            m2 n();
        end
    endgenerate
endmodule

module m2;
    parameter p = 3;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefParamTargetChange);
}

TEST_CASE("defparam target outside allowed hierarchy") {
    auto tree = SyntaxTree::fromText(R"(
module flop(input a, b, output c);
    parameter xyz = 0;
endmodule

module m(input [7:0] in, in1, output [7:0] out1);
    genvar i;
    generate
        for (i = 0; i < 8; i = i + 1) begin : somename
            flop my_flop(in[i], in1[i], out1[i]);
            if (i != 7)
                defparam somename[i+1].my_flop.xyz = i;
        end
    endgenerate
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefparamBadHierarchy);
}

TEST_CASE("defparam target outside bind hierarchy") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    defparam n1.p = 2;
endmodule

module n;
    parameter p = 1;
endmodule

module top;
    bind top m m1();
    n n1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefparamBadHierarchy);
}

TEST_CASE("defparam with instance array ports") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

module n(I i);
  defparam top.p = 1;
endmodule

module m;
  I i[4]();
  n n1(i[1]);
endmodule

module top;
  if (1) begin: foo
    I i();
  end
  m m1();
  parameter p = 2;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefparamBadHierarchy);
}

TEST_CASE("defparam targeting another element of the same instance array") {
    auto tree = SyntaxTree::fromText(R"(
module leaf; parameter Q = 0; endmodule

module elem1;
    leaf l();
    defparam top.arr1[1].l.Q = 6;
endmodule

module elem2;
    leaf l();
    defparam l.Q = 7;
endmodule

module elem3;
    leaf l();
    defparam top.arr3[0][1].l.Q = 8;
endmodule

module top;
    elem1 arr1[1:0] ();
    elem2 arr2[1:0] ();
    elem3 arr3[1:0][1:0] ();
    defparam arr1[0].l.Q = 5;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::DefparamBadHierarchy);
    CHECK(diags[1].code == diag::DefparamBadHierarchy);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<ParameterSymbol>("top.arr1[0].l.Q").getValue().integer() == 5);
    CHECK(root.lookupName<ParameterSymbol>("top.arr1[1].l.Q").getValue().integer() == 6);
    CHECK(root.lookupName<ParameterSymbol>("top.arr2[0].l.Q").getValue().integer() == 7);
    CHECK(root.lookupName<ParameterSymbol>("top.arr3[0][1].l.Q").getValue().integer() == 8);
}

TEST_CASE("defparam with cached target") {
    auto tree = SyntaxTree::fromText(R"(
module dut;
   parameter int foo = 1234;
endmodule

module main;
   dut dut0 ();
   dut #(.foo(12345)) dut1 ();

   defparam dut2.foo = 5678;
   dut dut2 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot().topInstances[0]->body;
    REQUIRE(std::ranges::distance(root.members()) == 4);

    auto checkChild = [&](int index, const std::string& name, int val) {
        auto& inst = root.memberAt<InstanceSymbol>(index);
        CHECK(inst.name == name);

        auto& param = inst.body.memberAt<ParameterSymbol>(0);
        CHECK(param.getValue().integer() == val);
    };

    checkChild(0, "dut0", 1234);
    checkChild(1, "dut1", 12345);
    checkChild(3, "dut2", 5678);
}

TEST_CASE("defparam in infinite recursion") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    m1 n();
endmodule

module m1;
    parameter p = 2;
    defparam p = 1;
    if (p == 1) begin : f
        m1 n();
    end
endmodule
)");

    CompilationOptions options;
    options.maxInstanceDepth = 8;
    options.maxDefParamSteps = 32;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::MaxInstanceDepthExceeded);
}

TEST_CASE("Multiple defparams for one target") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter p = 1;
endmodule

module n;
    defparam m1.p = 3;
endmodule

module top;
    m m1();
    n n1();
    defparam m1.p = 2;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DuplicateDefparam);

    // The last defparam in source text wins.
    auto& p = compilation.getRoot().lookupName<ParameterSymbol>("top.m1.p");
    CHECK(p.getValue().integer() == 2);
}

TEST_CASE("Multiple defparams for one target in the same module") {
    auto& text = R"(
module sub;
    parameter P = 0;
endmodule

module top;
    sub s();
    defparam s.P = 1;
    defparam s.P = 2;
endmodule
)";
    auto tree = SyntaxTree::fromText(text);

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DuplicateDefparam);
    // The warning is on the first (ignored) defparam.
    auto firstOffset = std::string_view(text).find("s.P = 1");
    CHECK(diags[0].location.offset() == firstOffset);

    auto& p = compilation.getRoot().lookupName<ParameterSymbol>("top.s.P");
    CHECK(p.getValue().integer() == 2);
}

TEST_CASE("Parameter override regression GH #459") {
    auto tree = SyntaxTree::fromText(R"(
module tb();
    dut #(.P1(1), .P2(1), .P3(1)) inst();
endmodule

module dut();
    reg data;
    function int getv();
        return 1;
    endfunction

    parameter P0 = $bits(data);
    parameter [P0:0] P1 = 0;
    parameter [getv():0] P2 = 0;
    parameter reg [$bits(data)-1:0] P3 = 0;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Implicit parameter typing in instances regress GH #635") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    localparam WIDE=32'h12345678;

    n #(.P(WIDE[31:16])) n1 ();
    n #(.P(WIDE[15:0]))  n2 ();
endmodule

module n #(parameter P=0) ();
    int i = P[15:0];
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& m = compilation.getRoot().lookupName<InstanceSymbol>("m");
    auto p = &m.body.lookupName<ParameterSymbol>("n1.P");
    CHECK(p->getValue().integer() == 0x1234);

    p = &m.body.lookupName<ParameterSymbol>("n2.P");
    CHECK(p->getValue().integer() == 0x5678);
}

TEST_CASE("Param overrides within generates, arrays") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter int foo = 0;
    if (foo == 12) begin : blk
        $info("Hello");
    end
endmodule

module top;
    m m1[8:1][2:5]();
    defparam m1[2][3].foo = 12;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("Hierarchical parameter lookup location regress") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    parameter int P = 6;
    function automatic int getP; return P; endfunction
endinterface

module m;
    I i();
    localparam int a = i.getP();
endmodule
)");

    // Calling i.getP() in a constant expression is hierarchical and needs the flag.
    CompilationOptions options;
    options.flags |= CompilationFlags::AllowHierarchicalConst;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Constant function calls by hierarchical or upward name") {
    auto tree = SyntaxTree::fromText(R"(
package pkg;
    function automatic int pf(int a); return a + 30; endfunction
endpackage

interface I;
    function automatic int ifn(int a); return a + 40; endfunction
endinterface

module top;
    function automatic int f(int a); return a + 10; endfunction
    child c();
    localparam int P1 = c.cf(1);

    I i();
    viaport v(i);
endmodule

module child;
    function automatic int cf(int a); return a + 20; endfunction
    localparam int P2 = top.f(1);
    localparam int P3 = f(2);
    localparam int P4 = pkg::pf(1);
    localparam int P5 = cf(1);
endmodule

module viaport(I i);
    localparam int P6 = i.ifn(1);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // The upward references also get -Wupward-name warnings.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::ConstEvalHierarchicalName);
    CHECK(diags[1].code == diag::UpwardHierarchicalName);
    CHECK(diags[2].code == diag::ConstEvalHierarchicalName);
    CHECK(diags[3].code == diag::UpwardHierarchicalName);
    CHECK(diags[4].code == diag::ConstEvalHierarchicalName);
}

TEST_CASE("Parameter type evaluation loop regress") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter I=3, W=I+1)
          (output [W-1:0] w);
    assign w = {W{1'b0}};
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    for (auto param : compilation.getRoot().topInstances[0]->body.getParameters())
        param->symbol.as<ParameterSymbol>().getValue();

    NO_COMPILATION_ERRORS;
}

TEST_CASE("Parameter default checking spurious error regress") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter foo = '{a: 1, b: 2}, p = 1, type t = logic, bar = t[p]);
endmodule

module top;
    m #(1, 1, int, int) m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Parameter default checking error regress -- GH #1009") {
    auto tree = SyntaxTree::fromText(R"(
package my_pkg;

typedef enum logic {
	CaseA
} unit_t;

typedef struct {
	unit_t val;
} struct_t;

endpackage

module param_top #(
	parameter my_pkg::struct_t Param = '{default: my_pkg::CaseA}
);
endmodule

module top;
param_top f(); // elaborates fine
param_top #(.Param('{my_pkg::CaseA})) g();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Hierarchical recursive parameter initialization") {
    auto tree = SyntaxTree::fromText(R"(
module M ();
	parameter P0  = M.P1 + 1;
	parameter P1  = M.P1 + 1;
	parameter P2  = M.P1 + 1;
	parameter P3  = M.P1 + 1;
	initial $display(P0, P1, P2, P3);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::RecursiveDefinition);
}

TEST_CASE("Defparam in loop regress -- GH #1081") {
    auto tree = SyntaxTree::fromText(R"(
module m1();
  parameter p = 0;
endmodule

module m2();
  genvar i;
  for (i = 0; i < 2; i = i + 1) begin : Loop1
    m1 m();
    defparam m.p = 1 + i;
  end
  for (i = 2; i < 4; i = i + 1) begin : Loop2
    m1 m();
    defparam Loop2[i].m.p = 1 + i;
  end
  for (i = 4; i < 6; i = i + 1) begin : Loop3
    m1 m();
    defparam m2.Loop3[i].m.p = 1 + i;
  end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    for (int i = 0; i < 6; i++) {
        auto name = i < 2 ? "Loop1"sv : i < 4 ? "Loop2"sv : "Loop3"sv;
        auto& p = compilation.getRoot().lookupName<ParameterSymbol>(
            fmt::format("m2.{}[{}].m.p", name, i));
        CHECK(p.getValue().integer() == i + 1);
    }
}

TEST_CASE("Struct and union types as type parameter values") {
    // A data_type, including a struct or union with its body, is a legal
    // param_expression [6.20.1]. The semicolons in the body shouldn't stop the
    // lookahead that decides whether this is an instantiation or declaration.
    auto tree = SyntaxTree::fromText(R"(
module m #(type TE = int) (); TE x; endmodule
class C #(type T = int); T v; endclass

module top;
    m #(struct {int a;}) u1();
    m #(.TE(union {int a; bit [31:0] b;})) u2();
    m #(struct packed {logic [3:0] a; logic b;}) u3();
    C #(struct {int a;}) c1;
    initial begin
        C #(struct {int a; real r;}) c2;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto typeOf = [&](std::string_view path) -> const Type& {
        return root.lookupName<VariableSymbol>(path).getType().getCanonicalType();
    };
    CHECK(typeOf("top.u1.x").kind == SymbolKind::UnpackedStructType);
    CHECK(typeOf("top.u2.x").kind == SymbolKind::UnpackedUnionType);
    CHECK(typeOf("top.u3.x").kind == SymbolKind::PackedStructType);
    CHECK(typeOf("top.u3.x").getBitWidth() == 5);

    auto& c1 = root.lookupName<VariableSymbol>("top.c1").getType().getCanonicalType();
    REQUIRE(c1.isClass());
    auto& v = c1.as<ClassType>().find("v")->as<ClassPropertySymbol>();
    CHECK(v.getType().getCanonicalType().kind == SymbolKind::UnpackedStructType);
}

TEST_CASE("Defparams targeting parameters in blocks and subroutines") {
    auto tree = SyntaxTree::fromText(R"(
module sub;
    initial begin : nb
        parameter BP = 1;
        logic [BP-1:0] x;
        localparam XW = $bits(x);
        begin : inner
            parameter IP = 1;
        end
    end
    task t;
        parameter TP = 1;
    endtask
    function int f;
        parameter logic [3:0] FP = 1;
        return FP;
    endfunction
    for (genvar i = 0; i < 2; i++) begin : ga
        task t2; parameter AP = 1; endtask
    end
    initial begin : nb2
        localparam LP = 1;
    end
endmodule

module top;
    sub s1(), s2();
    defparam s2.nb.BP = 5;
    defparam s2.nb.inner.IP = 6;
    defparam s2.t.TP = 7;
    defparam s2.f.FP = 8;
    defparam s2.ga[1].t2.AP = 9;
    defparam s2.nb2.LP = 10;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefParamLocal);

    auto& root = compilation.getRoot();
    auto val = [&](std::string_view path) {
        return root.lookupName<ParameterSymbol>(path).getValue().integer().as<int>();
    };
    CHECK(val("top.s1.nb.BP") == 1);
    CHECK(val("top.s2.nb.BP") == 5);
    CHECK(val("top.s1.nb.XW") == 1);
    CHECK(val("top.s2.nb.XW") == 5);
    CHECK(val("top.s2.nb.inner.IP") == 6);
    CHECK(val("top.s2.t.TP") == 7);
    CHECK(val("top.s2.f.FP") == 8);
    CHECK(val("top.s2.ga[0].t2.AP") == 1);
    CHECK(val("top.s2.ga[1].t2.AP") == 9);
}

TEST_CASE("Defparams with instance caching") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    n n1();
    n n2();

    defparam n2.o1.p = 2;
endmodule

module n;
    o o1();
endmodule

module o;
    parameter int p = 1;
    if (p == 2) begin : blk
        $info("Hello");
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("Defparams targeting interface used in port with instance caching") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    J j();
endinterface

interface J;
    parameter int p = 1;
endinterface

module m;
    I i1();
    I i2();

    n n1(i1);
    n n2(i2);

    defparam i2.j.p = 2;
endmodule

module n(I i);
    if (i.j.p == 2) begin : blk
        $info("Hello");
    end
endmodule
)");

    CompilationOptions options;
    options.flags |= CompilationFlags::AllowHierarchicalConst;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("Real parameters differing in sign of zero with instance caching") {
    // 0.0 and -0.0 compare equal but $atan2 tells them apart,
    // so each instance needs its own body.
    auto tree = SyntaxTree::fromText(R"(
typedef struct { int i; real r; } s_t;
typedef union { real r; longint i; } u_t;

function automatic u_t make_union(real r);
    u_t u;
    u.r = r;
    return u;
endfunction

module m;
    r #(0.0) r1();
    r #(-0.0) r2();

    sr #(0.0) sr1();
    sr #(-0.0) sr2();

    arr #('{1.0, 0.0}) arr1();
    arr #('{1.0, -0.0}) arr2();

    st #('{0, 0.0}) st1();
    st #('{0, -0.0}) st2();

    q #('{0.0}) q1();
    q #('{-0.0}) q2();

    aa #('{"k": 0.0}) aa1();
    aa #('{"k": -0.0}) aa2();

    aadef #('{default: 0.0}) aadef1();
    aadef #('{default: -0.0}) aadef2();

    un #(make_union(0.0)) un1();
    un #(make_union(-0.0)) un2();
endmodule

module r #(parameter real p = 1.0);
    if ($atan2(p, -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module sr #(parameter shortreal p = 1.0);
    if ($atan2(p, -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module arr #(parameter real p[2] = '{1.0, 1.0});
    if ($atan2(p[1], -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module st #(parameter s_t p = '{0, 1.0});
    if ($atan2(p.r, -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module q #(parameter real p[$] = '{1.0});
    if ($atan2(p[0], -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module aa #(parameter real p[string] = '{"k": 1.0});
    if ($atan2(p["k"], -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module aadef #(parameter real p[string] = '{default: 1.0});
    if ($atan2(p["missing"], -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule

module un #(parameter u_t p = make_union(1.0));
    if ($atan2(p.r, -1.0) < 0.0) begin : blk
        $info("Hello");
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 8);
    for (auto& d : diags)
        CHECK(d.code == diag::InfoTask);
}

TEST_CASE("Implicitly typed parameters of different sizes with instance caching") {
    // A parameter with no declared type takes the type of its value (6.20.2),
    // so the same number at two sizes makes two different parameters.
    auto tree = SyntaxTree::fromText(R"(
module m;
    n #(4'd1) n1();
    n #(8'd1) n2();
endmodule

module n #(parameter p = 1);
    if ($bits(p) == 8) begin : blk
        $info("Hello");
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("NaN parameters with instance caching") {
    // A NaN does not compare equal to itself, but two instances
    // given the same NaN can still share a body.
    auto tree = SyntaxTree::fromText(R"(
module m;
    n #($bitstoreal(64'h7ff8000000000000)) n1();
    n #($bitstoreal(64'h7ff8000000000000)) n2();
    n #($bitstoreal(64'h7ff8000000000001)) n3();
endmodule

module n #(parameter real p = 1.0);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<InstanceSymbol>("m.n1").getCanonicalBody() == nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.n2").getCanonicalBody() != nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.n3").getCanonicalBody() == nullptr);
}

TEST_CASE("Multiple type parameters in declaration list regress") {
    auto tree = SyntaxTree::fromText(R"(
bit failed = 1'b0;

`define check(expr, val) \
  if (expr != val) begin \
    failed = 1'b1; \
  end

module M1 #(
  parameter type T1
);
  T1 x;

  initial begin
    `check($bits(x), $bits(integer))
    `check($bits(T1), $bits(integer))
  end

endmodule

module M2 #(
  type T1
);
  T1 x;

  initial begin
    `check($bits(x), $bits(integer))
    `check($bits(T1), $bits(integer))
  end

endmodule

module M3 #(
  parameter type T1, T2
);
  T1 x;
  T2 y = 1.23;

  initial begin
    `check($bits(x), $bits(integer))
    `check($bits(T1), $bits(integer))
    `check(y, 1.23)
  end

endmodule

module M4 #(
  type T1, T2
);
  T1 x;
  T2 y = 1.23;

  initial begin
    `check($bits(x), $bits(integer))
    `check($bits(T1), $bits(integer))
    `check(y, 1.23)
  end

endmodule

module test;

  M1 #(
    .T1 (integer)
  ) i_m1 ();

  M2 #(
    .T1 (integer)
  ) i_m2 ();

  M3 #(
    .T1 (integer),
    .T2 (real)
  ) i_m3();

  M4 #(
    .T1 (integer),
    .T2 (real)
  ) i_m4 ();

  initial begin
    #1
    if (!failed) begin
      $display("PASSED");
    end
  end

endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Declared initializer eval regress -- GH #1472") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    function automatic int f6;
        int i6 = &f6();
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("defparam OOM regress") {
    auto tree = SyntaxTree::fromText(R"(
defparam;I d
interface I
I I I d(
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    compilation.getAllDiagnostics();
}

TEST_CASE("$info with defparam modified args") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    defparam n.p = '{1, 2};
endmodule

module n;
    parameter int p[2] = '{0, 0};

    $info("%p", p);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("defparam target must be a parameter") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    int x;
    defparam x = 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefParamTarget);
}

TEST_CASE("Body parameter missing initializer") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    localparam x;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BodyParamNoInitializer);
}

TEST_CASE("Local parameter port missing initializer") {
    auto tree = SyntaxTree::fromText(R"(
module m #(localparam int p) ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::LocalParamNoInitializer);
}

TEST_CASE("Invalid initializer for type parameter") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter type T = int) ();
endmodule

module top;
    m #(.T(1 + 1)) i();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadTypeParamExpr);
}

TEST_CASE("Type parameter missing initializer") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    parameter type T;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BodyParamNoInitializer);
}

TEST_CASE("Package value parameter missing initializer") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    localparam x;
endpackage
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BodyParamNoInitializer);
}

TEST_CASE("Package type parameter missing initializer") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    localparam type T;
endpackage
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BodyParamNoInitializer);
}

TEST_CASE("Param alias: global parameter") {
    auto tree = SyntaxTree::fromText(R"(
        parameter int p = 1;
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::PreferLocalparam);
}

TEST_CASE("Param alias: global localparam") {
    auto tree = SyntaxTree::fromText(R"(
        localparam int p = 1;
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.empty());
}

TEST_CASE("Param alias: package parameter") {
    auto tree = SyntaxTree::fromText(R"(
        package m;
            parameter int p = 1;
            parameter type tp = int;
        endpackage
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::PreferLocalparam);
    CHECK(diags[1].code == diag::PreferLocalparam);
}

TEST_CASE("Param alias: package localparam") {
    auto tree = SyntaxTree::fromText(R"(
        package m;
            localparam int p = 1;
            localparam type tp = int;
        endpackage
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.empty());
}

TEST_CASE("Param alias: generate parameter") {
    auto tree = SyntaxTree::fromText(R"(
        module m;
            if (1) begin : generated
                parameter int p = 1;
                parameter type tp = int;
            end
        endmodule
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::PreferLocalparam);
    CHECK(diags[1].code == diag::PreferLocalparam);
}

TEST_CASE("Param alias: generate localparam") {
    auto tree = SyntaxTree::fromText(R"(
        module m;
            if (1) begin : generated
                localparam int p = 1;
                localparam type tp = int;
            end
        endmodule
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.empty());
}

TEST_CASE("Param alias: module parameter") {
    auto tree = SyntaxTree::fromText(R"(
        module m;
            parameter int p = 1;
            parameter type tp = int;
        endmodule
    )");

    // This situation is fine.
    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.empty());
}

TEST_CASE("Param alias: module localparam") {
    auto tree = SyntaxTree::fromText(R"(
        module m;
            localparam int p = 1;
            localparam type tp = int;
        endmodule
    )");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.empty());
}

TEST_CASE("Implicit param type inferred from unbased unsized literal") {
    auto tree = SyntaxTree::fromText(R"(
module sub #(P = 0, parameter signed Q = 0) ();
  if (P > 2) $error("Unexpected value for P: %d", P);
  if ($bits(P) != 1) $error("Unexpected width for P");
  if ($bits(Q) != 1 || Q != -1) $error("Unexpected value for Q");
endmodule

module top;
  sub #('1, '1) u_sub ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Defparam inside instance array elements") {
    auto tree = SyntaxTree::fromText(R"(
module leaf #(parameter W = 1);
  if (W != 8) $error("Unexpected value for W: %0d", W);
endmodule

module mid;
  leaf l ();
  defparam l.W = 8;
endmodule

module top;
  mid m [1:0] ();
  mid n [1:0][2:0] ();
  mid s ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Instance caching with types declared in parameter defaults") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    n n1();
    n n2();
    n #(2) n3();
    o o1();
    o o2();
    o #(2) o3();
endmodule

module n #(parameter int N = 1, type T = enum logic [N:0] { A } [1:0]);
    T t;
endmodule

module o #(parameter int N = 1, type T = struct { enum { B = N } y; });
    T t;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<InstanceSymbol>("m.n1").getCanonicalBody() == nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.n2").getCanonicalBody() != nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.n3").getCanonicalBody() == nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.o1").getCanonicalBody() == nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.o2").getCanonicalBody() != nullptr);
    CHECK(root.lookupName<InstanceSymbol>("m.o3").getCanonicalBody() == nullptr);
}

TEST_CASE("defparam on implicitly typed parameter infers type from value -- GH #2105") {
    auto tree = SyntaxTree::fromText(R"(
module child;
    parameter mode = "short";
    parameter r = 1;
    parameter s = 4'sd3;
    parameter [3:0] fixed = 1;
    parameter signed sgn = 1;
    parameter unsigned usgn = -1;

    if ($bits(mode) != 104) $error("mode is %0d bits", $bits(mode));
    if (mode != "a_longer_mode") $error("bad mode");
endmodule

module top;
    child by_defparam ();
    defparam by_defparam.mode = "a_longer_mode";
    defparam by_defparam.r = 2.5;
    defparam by_defparam.s = 64'd5;
    defparam by_defparam.fixed = 4'd9;
    defparam by_defparam.sgn = 16'sd5;
    defparam by_defparam.usgn = 6'd5;
    child #(.mode("a_longer_mode")) by_override ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto& mode = root.lookupName<ParameterSymbol>("top.by_defparam.mode");
    CHECK(mode.getType().toString() == "logic[103:0]");
    CHECK(mode.isImplicitString({}));
    CHECK(mode.getValue().integer() ==
          root.lookupName<ParameterSymbol>("top.by_override.mode").getValue().integer());

    auto& r = root.lookupName<ParameterSymbol>("top.by_defparam.r");
    CHECK(r.getType().toString() == "real");
    CHECK(r.getValue().real() == 2.5);

    auto& s = root.lookupName<ParameterSymbol>("top.by_defparam.s");
    CHECK(s.getType().toString() == "logic[63:0]");
    CHECK(s.getValue().integer() == 5);

    auto& fixed = root.lookupName<ParameterSymbol>("top.by_defparam.fixed");
    CHECK(fixed.getType().toString() == "logic[3:0]");
    CHECK(fixed.getValue().integer() == 9);

    auto& sgn = root.lookupName<ParameterSymbol>("top.by_defparam.sgn");
    CHECK(sgn.getType().toString() == "logic signed[15:0]");
    CHECK(sgn.getValue().integer() == 5);

    auto& usgn = root.lookupName<ParameterSymbol>("top.by_defparam.usgn");
    CHECK(usgn.getType().toString() == "logic[5:0]");
    CHECK(usgn.getValue().integer() == 5);
}

TEST_CASE("defparam on implicitly typed parameter with unsupported value type") {
    auto tree = SyntaxTree::fromText(R"(
module child;
    parameter p = 1;
    parameter q = 1;
    parameter int r = 1;
    localparam int x = p;
endmodule

module top;
    typedef struct { int a; } s_t;
    localparam int arr [2] = '{1, 2};
    localparam s_t s = '{a: 1};

    child c1 ();
    defparam c1.p = arr;
    defparam c1.q = s;
    defparam c1.r = 3;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::DefParamImplicitType);
    CHECK(diags[1].code == diag::DefParamImplicitType);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<ParameterSymbol>("top.c1.p").getValue().bad());
    CHECK(root.lookupName<ParameterSymbol>("top.c1.q").getValue().bad());
    CHECK(root.lookupName<ParameterSymbol>("top.c1.r").getValue().integer() == 3);
}

TEST_CASE("defparam with NaN value") {
    auto tree = SyntaxTree::fromText(R"(
module leaf;
    parameter real p = 1.0;
    parameter q = 1;
endmodule

module top;
    leaf a ();
    defparam a.p = $sqrt(-1.0);
    defparam a.q = $sqrt(-1.0);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(std::isnan(root.lookupName<ParameterSymbol>("top.a.p").getValue().real()));
    CHECK(std::isnan(root.lookupName<ParameterSymbol>("top.a.q").getValue().real()));
}

TEST_CASE("defparam with unbounded value") {
    auto tree = SyntaxTree::fromText(R"(
module leaf;
    parameter p = 1;
    parameter int q = 1;
    if (!$isunbounded(p)) $error("p not unbounded");
    if (!$isunbounded(q)) $error("q not unbounded");

    logic clk, a, b;
    assert property (@(posedge clk) a |-> ##[1:p] b);
    assert property (@(posedge clk) a |-> ##[1:q] b);
endmodule

module top;
    leaf l ();
    defparam l.p = $;
    defparam l.q = $;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<ParameterSymbol>("top.l.p").getType().isUnbounded());
    CHECK(root.lookupName<ParameterSymbol>("top.l.q").getValue().isUnbounded());
}

TEST_CASE("Parameters in generate regions can be overridden") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    generate
        parameter P = 1;
        localparam L = 3;
    endgenerate
    parameter Q = 5;
endmodule

module n;
    generate parameter P = 1; endgenerate
endmodule

module o #(parameter X = 1);
    generate parameter P = 1; endgenerate
endmodule

module top;
    m #(2, 6) u();
    n v();
    defparam v.P = 7;
    o #(.X(2), .P(3)) w();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::AssignedToLocalBodyParam);

    auto getParam = [&](std::string_view name) {
        return compilation.getRoot().lookupName<ParameterSymbol>(name).getValue().integer();
    };
    CHECK(getParam("top.u.P") == 2);
    CHECK(getParam("top.u.Q") == 6);
    CHECK(getParam("top.u.L") == 3);
    CHECK(getParam("top.v.P") == 7);
    CHECK(getParam("top.w.P") == 1);
}

TEST_CASE("Overriding explicit and implicit body localparams") {
    auto tree = SyntaxTree::fromText(R"(
module a; localparam q = 1; endmodule
module b #(p = 1); parameter q = 2; endmodule
module top;
    a #(.q(2)) u1();
    b #(.q(3)) u2();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::AssignedToLocalPortParam);
    CHECK(diags[1].code == diag::AssignedToLocalBodyParam);
}

TEST_CASE("Instances differing only in an implicit parameter's width are not cached together") {
    // The value of an implicitly typed parameter does not, on its own, decide whether two instances
    // can share an elaborated body. ConstantValue's hash bottoms out in SVInt::hash(), which hashes
    // the raw data words and not the bit width, and its equality goes through exactlyEqual(), which
    // width-extends before comparing -- so `2'b10` and `3'b010` hash alike and compare equal while
    // giving the module a differently sized parameter. Sharing a body across that difference means
    // one instance is elaborated with the other's widths.
    auto tree = SyntaxTree::fromText(R"(
module socket #(parameter ADDR = 0) ();
endmodule

module top;
    socket #(3'b010) s0 ();
    socket #(2'b10)  s1 ();
    socket #(3'b010) s2 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto& s0 = root.lookupName<InstanceSymbol>("top.s0");
    auto& s1 = root.lookupName<InstanceSymbol>("top.s1");
    auto& s2 = root.lookupName<InstanceSymbol>("top.s2");

    CHECK(s0.body.getParameters()[0]->symbol.as<ParameterSymbol>().getType().getBitWidth() == 3);
    CHECK(s1.body.getParameters()[0]->symbol.as<ParameterSymbol>().getType().getBitWidth() == 2);

    // s1 differs from s0 in width alone and must not be deduplicated onto it...
    CHECK(s1.getCanonicalBody() == nullptr);

    // ...while s2, which matches s0 exactly, still is -- the fix must not disable caching, only
    // narrow it.
    REQUIRE(s2.getCanonicalBody() != nullptr);
    CHECK(s2.getCanonicalBody() == &s0.body);
}

// SVMake K-2445 / K-2470 / K-2471 / K-2474: a type's default member values (7.2.2) take part in
// every key that can pair two different types -- the instance cache (a type parameter, a value
// parameter's type), the virtual interface cache, and the class specialization key -- because a
// body or a specialization can read them at elaboration (13.4.3). Each instance's own declaration
// is a unique type (6.22, 23.10), and two specializations are the same only for matching
// arguments (8.25).
namespace {

int paramValue(const RootSymbol& root, std::string_view path) {
    return root.lookupName<ParameterSymbol>(path).getValue().integer().as<int>().value();
}

bool isShared(const RootSymbol& root, std::string_view path) {
    return root.lookupName<InstanceSymbol>(path).getCanonicalBody() != nullptr;
}

} // namespace

TEST_CASE("SVMake K-2445: copies whose member defaults differ are not cached together") {
    auto tree = SyntaxTree::fromText(R"(
module show #(type T = int) ();
    function automatic int dflt(); T t; return t.x; endfunction
    localparam int D = dflt();
    int arr [D];
endmodule
module wrap #(int TAG = 0, int U = 0) ();
    typedef struct { int x = TAG + 5; } s_t;
    show #(.T(s_t)) u ();
endmodule
module top;
    wrap #(.TAG(0)) w0 ();
    wrap #(.TAG(1)) w1 ();
    wrap #(.TAG(0), .U(1)) w2 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(paramValue(root, "top.w0.u.D") == 5);
    CHECK(paramValue(root, "top.w1.u.D") == 6);
    CHECK(paramValue(root, "top.w2.u.D") == 5);
    CHECK(!isShared(root, "top.w1.u"));
    CHECK(root.lookupName<VariableSymbol>("top.w1.u.arr").getType().getFixedRange().width() == 6);

    // Copies whose defaults are equal still share (w2's s_t is a copy with x = 5, like w0's).
    CHECK(isShared(root, "top.w2.u"));
}

TEST_CASE("SVMake K-2445: a value parameter's type with differing member defaults") {
    auto tree = SyntaxTree::fromText(R"(
module show #(parameter P = 0) ();
    function automatic int dflt(); var type(P) t; return t.x; endfunction
    localparam int D = dflt();
endmodule
module wrap #(int TAG = 0) ();
    typedef struct { int x = TAG + 5; } s_t;
    localparam s_t V = '{x: 1};
    show #(.P(V)) u ();
endmodule
module top;
    wrap #(.TAG(0)) w0 ();
    wrap #(.TAG(1)) w1 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(paramValue(root, "top.w0.u.D") == 5);
    CHECK(paramValue(root, "top.w1.u.D") == 6);
    CHECK(!isShared(root, "top.w1.u"));
}

TEST_CASE("SVMake K-2471: identical structs from two packages whose member defaults differ") {
    auto tree = SyntaxTree::fromText(R"(
package pa; typedef struct { int x = 5; } s_t; endpackage
package pb; typedef struct { int x = 6; } s_t; endpackage
package pc; typedef struct { int x = 2 + 3; } s_t; endpackage
package pd; typedef struct { int x = 0; } s_t; endpackage
package pe; typedef struct { int x; } s_t; endpackage
module show #(type T = int) ();
    function automatic int dflt(); T t; return t.x; endfunction
    localparam int D = dflt();
endmodule
module top;
    show #(.T(pa::s_t)) a ();
    show #(.T(pb::s_t)) b ();
    show #(.T(pc::s_t)) c ();
    show #(.T(pd::s_t)) d ();
    show #(.T(pe::s_t)) e ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(paramValue(root, "top.a.D") == 5);
    CHECK(paramValue(root, "top.b.D") == 6);
    CHECK(paramValue(root, "top.c.D") == 5);
    CHECK(!isShared(root, "top.b"));

    // Two declarations are two types, however alike (K-4396).
    CHECK(!isShared(root, "top.c"));

    // An absent default against a present one does not share, even when both read 0.
    CHECK(paramValue(root, "top.d.D") == 0);
    CHECK(paramValue(root, "top.e.D") == 0);
    CHECK(!isShared(root, "top.e"));
}

TEST_CASE("SVMake K-2445: member defaults reached through a field, an element and an index") {
    auto tree = SyntaxTree::fromText(R"(
module nest #(type T = int) ();
    function automatic int dflt(); T t; return t.in.x; endfunction
    localparam int D = dflt();
endmodule
module elem #(type T = int) ();
    function automatic int dflt(); T t; return t[1].x; endfunction
    localparam int D = dflt();
endmodule
module idx #(type T = int) ();
    T t;
endmodule
module wrap #(int TAG = 0) ();
    typedef struct { int x = TAG + 5; } s_t;
    typedef struct { s_t in; } n_t;
    typedef s_t a_t [2];
    typedef int i_t [s_t];
    nest #(.T(n_t)) n ();
    elem #(.T(a_t)) e ();
    idx #(.T(i_t)) i ();
endmodule
module top;
    wrap #(.TAG(0)) w0 ();
    wrap #(.TAG(1)) w1 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(paramValue(root, "top.w0.n.D") == 5);
    CHECK(paramValue(root, "top.w1.n.D") == 6);
    CHECK(paramValue(root, "top.w0.e.D") == 5);
    CHECK(paramValue(root, "top.w1.e.D") == 6);
    CHECK(!isShared(root, "top.w1.n"));
    CHECK(!isShared(root, "top.w1.e"));
    CHECK(!isShared(root, "top.w1.i"));
}

TEST_CASE("SVMake K-2470: class specializations over copies whose member defaults differ") {
    auto tree = SyntaxTree::fromText(R"(
class C #(type T = int);
    static function int d(); T t; return t.x; endfunction
    localparam int D = d();
endclass
class V #(parameter P = 0);
    static function int d(); var type(P) t; return t.x; endfunction
    localparam int D = d();
endclass
module wrap #(int TAG = 0) ();
    typedef struct { int x = TAG + 5; } s_t;
    localparam s_t S = '{x: 1};
    localparam int R = C#(s_t)::D;
    localparam int Q = V#(S)::D;
endmodule
module top;
    wrap #(.TAG(0)) w0 ();
    wrap #(.TAG(1)) w1 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(paramValue(root, "top.w0.R") == 5);
    CHECK(paramValue(root, "top.w1.R") == 6);
    CHECK(paramValue(root, "top.w0.Q") == 5);
    CHECK(paramValue(root, "top.w1.Q") == 6);
}

TEST_CASE("SVMake K-2470: a member default that creates a specialization of the class being keyed") {
    // The defaults are evaluated when the key is built, outside the specialization map: this
    // initializer creates C#(int, TAG) while C#(s_t) is being looked up.
    auto tree = SyntaxTree::fromText(R"(
class C #(type T = int, int N = 0);
    localparam int K = N;
    static T t;
endclass
module wrap #(int TAG = 0) ();
    typedef struct { int x = C#(int, TAG)::K + 5; } s_t;
    typedef C#(s_t) c_t;
    localparam int R = C#(int, TAG)::K;
endmodule
module top;
    for (genvar i = 0; i < 3; i++) begin : g
        wrap #(.TAG(i)) w ();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto spec = [&](std::string_view path) {
        auto& body = root.lookupName<InstanceSymbol>(path).body;
        return &body.find("c_t")->as<TypeAliasType>().targetType.getType().getCanonicalType();
    };
    CHECK(paramValue(root, "top.g[2].w.R") == 2);
    CHECK(spec("top.g[0].w") != spec("top.g[1].w"));
    CHECK(spec("top.g[1].w") != spec("top.g[2].w"));
    CHECK(spec("top.g[0].w") != spec("top.g[2].w"));
}

TEST_CASE("SVMake K-2474: a virtual interface over copies whose member defaults differ") {
    auto tree = SyntaxTree::fromText(R"(
interface bus #(type T = int) ();
    function automatic int dflt(); T t; return t.x; endfunction
    localparam int D = dflt();
    T v;
endinterface
module wrap #(int TAG = 0) ();
    typedef struct { int x = TAG + 5; } s_t;
    bus #(.T(s_t)) b ();
    virtual bus #(.T(s_t)) vb;
    initial vb = b;
endmodule
module top;
    wrap #(.TAG(0)) w0 ();
    wrap #(.TAG(1)) w1 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(paramValue(root, "top.w0.b.D") == 5);
    CHECK(paramValue(root, "top.w1.b.D") == 6);
}

TEST_CASE("SVMake K-2471: member defaults that do not evaluate never make two types interchangeable") {
    auto tree = SyntaxTree::fromText(R"(
package pa; int v; typedef struct { int x = v; } s_t; endpackage
package pb; int v; typedef struct { int x = v; } s_t; endpackage
module show #(type T = int) ();
    T t;
endmodule
module top;
    show #(.T(pa::s_t)) a ();
    show #(.T(pb::s_t)) b ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(!compilation.getAllDiagnostics().empty());

    auto& root = compilation.getRoot();
    CHECK(!isShared(root, "top.b"));
}

TEST_CASE("SVMake K-2470: class value parameters whose types do not match are two specializations") {
    // Equal values of two separately declared structs of one layout: 8.25 (b) asks for matching
    // value types too, so C#(pa::V) and C#(pb::V) are two specializations, while two arguments of
    // one type are one.
    auto tree = SyntaxTree::fromText(R"(
package pa; typedef struct { int x; } s_t; localparam s_t V = '{x: 1}; endpackage
package pb; typedef struct { int x; } s_t; localparam s_t V = '{x: 1}; endpackage
class C #(parameter P = 0);
    localparam string S = $typename(type(P));
endclass
module top;
    typedef C#(pa::V) a_t;
    typedef C#(pb::V) b_t;
    typedef C#(pb::V) c_t;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("top").body;
    auto spec = [&](std::string_view name) {
        return &body.find(name)->as<TypeAliasType>().targetType.getType().getCanonicalType();
    };
    CHECK(spec("a_t") != spec("b_t"));
    CHECK(spec("b_t") == spec("c_t"));
}

TEST_CASE("SVMake K-2470: a typedef'd value type and the type it names are one specialization") {
    // 6.22.1: a typedef matches the type it names, and two fixed arrays of one range and element
    // type match, so 8.25 (b) gives one specialization; the value types must not split the hash.
    auto tree = SyntaxTree::fromText(R"(
class C #(parameter P = 0);
endclass
module top;
    typedef int arr_t [2];
    localparam arr_t A = '{1, 2};
    localparam int B [2] = '{1, 2};
    typedef int q_t [$];
    localparam q_t Q = '{1};
    localparam int Q2 [$] = '{1};
    typedef C#(A) a_t;
    typedef C#(B) b_t;
    typedef C#(Q) q1_t;
    typedef C#(Q2) q2_t;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("top").body;
    auto spec = [&](std::string_view name) {
        return &body.find(name)->as<TypeAliasType>().targetType.getType().getCanonicalType();
    };
    CHECK(spec("a_t") == spec("b_t"));
    CHECK(spec("q1_t") == spec("q2_t"));
}

TEST_CASE("SVMake K-2471: a default that does not evaluate still lets a key equal itself") {
    // Two mentions of one type are one specialization and one cached body, even when a member
    // default is in error: Invalid matches Invalid from the same field.
    auto tree = SyntaxTree::fromText(R"(
class C #(type T = int);
endclass
module show #(type T = int) ();
    T t;
endmodule
module top;
    int v;
    typedef struct { int x = v; } s_t;
    typedef C#(s_t) a_t;
    typedef C#(s_t) b_t;
    show #(.T(s_t)) u0 ();
    show #(.T(s_t)) u1 ();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(!compilation.getAllDiagnostics().empty());

    auto& root = compilation.getRoot();
    auto& body = root.lookupName<InstanceSymbol>("top").body;
    auto spec = [&](std::string_view name) {
        return &body.find(name)->as<TypeAliasType>().targetType.getType().getCanonicalType();
    };
    CHECK(spec("a_t") == spec("b_t"));
    CHECK(isShared(root, "top.u1"));
}

// SVMake K-2473: 6.22 "each instance with a user-defined type declared inside the instance creates
// a unique type"; 8.25 a): specializations are shared only between matching type arguments. So
// copies of one local typedef in two instances give two specializations, and the bodies that use
// them are not shared through the instance cache (probe round 58 CL0-CL6, decision item 463).
namespace {
const Type* specOf(const RootSymbol& root, std::string_view path, std::string_view alias = "c_t") {
    auto sym = root.lookupName(path);
    REQUIRE(sym);
    const Scope* scope = sym->kind == SymbolKind::Instance
                             ? static_cast<const Scope*>(&sym->as<InstanceSymbol>().body)
                             : static_cast<const Scope*>(&sym->as<GenerateBlockSymbol>());
    auto found = scope->find(alias);
    REQUIRE(found);
    return &found->as<TypeAliasType>().targetType.getType().getCanonicalType();
}
} // namespace

TEST_CASE("SVMake K-2473: copies declared in different instances specialize apart") {
    auto tree = SyntaxTree::fromText(R"(
package pc; class C #(type T = int); static int n; endclass endpackage
package p0; typedef struct { int x; } s_t; endpackage
package p1; typedef struct { int x; } s_t; endpackage
package p2; typedef struct { int x; } s_t; endpackage
package q1; typedef int i_t; endpackage
package q2; typedef int i_t; endpackage
module w #(int K = 1);
  typedef struct { int x; } s_t;
  typedef s_t arr_t [2];
  typedef pc::C#(s_t) c_t;
  typedef pc::C#(arr_t) a_t;
  typedef pc::C#(p0::s_t) shared_t;
endmodule
module t;
  w #(1) w1();
  w #(10) w2();
  typedef struct { int x; } a3_t;
  typedef struct { int x; } b3_t;
  typedef p1::s_t r_t;
  typedef pc::C#(p1::s_t) cl2a; typedef pc::C#(p2::s_t) cl2b;
  typedef pc::C#(a3_t) cl3a; typedef pc::C#(b3_t) cl3b;
  typedef pc::C#(r_t) cl4a; typedef pc::C#(p1::s_t) cl4b;
  typedef pc::C#(q1::i_t) cl5a; typedef pc::C#(q2::i_t) cl5b;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(specOf(root, "t.w1") != specOf(root, "t.w2"));                         // CL1P
    CHECK(specOf(root, "t.w1", "a_t") != specOf(root, "t.w2", "a_t"));           // b_arr
    CHECK(specOf(root, "t.w1", "shared_t") == specOf(root, "t.w2", "shared_t")); // CL0
    CHECK(specOf(root, "t", "cl2a") != specOf(root, "t", "cl2b"));               // CL2
    CHECK(specOf(root, "t", "cl3a") != specOf(root, "t", "cl3b"));               // CL3
    CHECK(specOf(root, "t", "cl4a") == specOf(root, "t", "cl4b"));               // CL4
    CHECK(specOf(root, "t", "cl5a") == specOf(root, "t", "cl5b"));               // CL5
}

TEST_CASE("SVMake K-2473: copies made by two class specializations still compare their defaults") {
    // ClassType roots stay interchangeable (upstream 2da78106b); K-2470's member-default list is
    // then what keeps K#(0)::s_t and K#(1)::s_t apart (their defaults are 0 and 1).
    auto tree = SyntaxTree::fromText(R"(
package pc; class C #(type T = int); static int n; endclass endpackage
class K #(int N = 0); typedef struct { int x = N; } s_t; endclass
module t;
  typedef pc::C#(K#(0)::s_t) k0_t;
  typedef pc::C#(K#(1)::s_t) k1_t;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(specOf(root, "t", "k0_t") != specOf(root, "t", "k1_t"));
}

TEST_CASE("SVMake K-2473: generate-local copies in one instance specialize apart") {
    auto tree = SyntaxTree::fromText(R"(
package pc; class C #(type T = int); static int n; endclass endpackage
module t;
  for (genvar g = 0; g < 2; g++) begin : gb
    typedef struct { int x; } s_t;
    typedef pc::C#(s_t) c_t;
  end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    CHECK(specOf(root, "t.gb[0]") != specOf(root, "t.gb[1]"));
}

TEST_CASE("SVMake K-2473: a body using an instance-scoped specialization is not shared") {
    auto tree = SyntaxTree::fromText(R"(
package pc; class C #(type T = int); static int n; endclass endpackage
module w;
  typedef struct { int x; } s_t;
  initial pc::C#(s_t)::n += 1;
endmodule
module show #(type T = int);
  initial pc::C#(T)::n += 1;
endmodule
module wrap #(int TAG = 0);
  typedef struct { int x; } s_t;
  show #(.T(s_t)) u();
endmodule
module plain;
  typedef struct { int x; } s_t;
  s_t v;
endmodule
module late;
  typedef struct { int x; } s_t;
  class K #(int N = 1);
    static function void bump(); pc::C#(s_t)::n += 1; endfunction
  endclass
  initial K#(1)::bump();
endmodule
module t;
  w w1(); w w2();                       // CL1
  wrap #(1) x1(); wrap #(2) x2();       // b_nest
  plain p1(); plain p2();               // control: no class use, still shared
  late l1(); late l2();                 // LM: the use is first bound in finalize()
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto canonical = [&](std::string_view path) {
        return root.lookupName<InstanceSymbol>(path).getCanonicalBody();
    };
    CHECK(canonical("t.w2") == nullptr);
    CHECK(canonical("t.x2.u") == nullptr);
    CHECK(canonical("t.p2") != nullptr);
    CHECK(canonical("t.l2") == nullptr); // late mark

    // Control: a late mark of another kind (an import method met while visiting a virtual
    // interface example declared in the body) keeps upstream's behaviour: still shared.
    auto tree2 = SyntaxTree::fromText(R"(
interface bus_if; logic [7:0] r;
  modport provider (output r, export function logic [7:0] peek ());
  modport consumer (input r, import function logic [7:0] peek ()); endinterface
module drv (bus_if.provider port); logic [7:0] acc = 0; function logic [7:0] port.peek (); return acc; endfunction endmodule
module cons (bus_if.consumer p, bus_if.consumer g, output logic [7:0] pk, output logic [7:0] vk);
  virtual bus_if.consumer vc = g;
  always_comb begin pk = p.peek(); vk = vc.peek(); end
endmodule
module top2;
  bus_if b1 (), b2 ();
  drv d1 (.port(b1.provider));
  drv d2 (.port(b2.provider));
  logic [7:0] k1, v1, k2, v2;
  cons c1 (.p(b1.consumer), .g(b2.consumer), .pk(k1), .vk(v1));
  cons c2 (.p(b2.consumer), .g(b1.consumer), .pk(k2), .vk(v2));
endmodule
)");
    Compilation compilation2;
    compilation2.addSyntaxTree(tree2);
    {
        auto diags2 = compilation2.getAllDiagnostics().filter(DefaultIgnoreWarnings);
        if (!diags2.empty())
            FAIL_CHECK(report(diags2));
    }
    CHECK(compilation2.getRoot().lookupName<InstanceSymbol>("top2.c2").getCanonicalBody() != nullptr);
    auto [bodies, ancestors] = compilation.getClassKeyUncacheableCounts();
    CHECK(bodies >= 3);
    (void)ancestors;
}

TEST_CASE("SVMake K-2475: the virtual interface cache keeps copies from other elaborations apart") {
    auto tree = SyntaxTree::fromText(R"(
package pa; typedef struct { int x; } s_t; endpackage
package pb; typedef struct { int x; } s_t; endpackage
interface bus #(type T = int); T v; endinterface
interface own #(int N = 1, type T = struct { logic [N-1:0] x; }); T v; endinterface
module wrap #(int TAG = 0);
  typedef struct { int x; } s_t;
  bus #(.T(s_t)) b();
  virtual bus #(.T(s_t)) vb;
  virtual own vo;
  initial vb = b;
endmodule
module t;
  wrap #(1) w0(); wrap #(2) w1();
  bus #(.T(pa::s_t)) ba(); bus #(.T(pb::s_t)) bb();
  virtual bus #(.T(pa::s_t)) va; virtual bus #(.T(pb::s_t)) vb;
  initial begin va = ba; vb = bb; end
  initial w0.vo = w1.vo;  // two `virtual own` of an own-default interface are one type
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("SVMake K-2476: specialization paths name instance-scoped arguments apart") {
    auto tree = SyntaxTree::fromText(R"(
package pc; class C #(type T = int); static int n; endclass endpackage
class K #(int N = 0); typedef struct { int x = N; } s_t; endclass
module w;
  typedef struct { int x; } s_t;
  typedef pc::C#(s_t) c_t;
endmodule
module t;
  w w1(); w w2();
  for (genvar g = 0; g < 2; g++) begin : gb
    typedef struct { int x; } s_t;
    typedef pc::C#(s_t) c_t;
  end
  typedef pc::C#(K#(0)::s_t) k0_t;
  typedef pc::C#(K#(1)::s_t) k1_t;
  typedef pc::C#(int) i_t;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto path = [&](const Type* spec) {
        return spec->as<ClassType>().find("n")->getHierarchicalPath();
    };
    auto w1 = path(specOf(root, "t.w1")), w2 = path(specOf(root, "t.w2"));
    auto g0 = path(specOf(root, "t.gb[0]")), g1 = path(specOf(root, "t.gb[1]"));
    auto k0 = path(specOf(root, "t", "k0_t")), k1 = path(specOf(root, "t", "k1_t"));
    INFO(w1 << " / " << w2 << " / " << g0 << " / " << g1 << " / " << k0 << " / " << k1);
    CHECK(w1 != w2);
    CHECK(g0 != g1);
    CHECK(k0 != k1);
    CHECK(path(specOf(root, "t", "i_t")) == "pc::C#(int)::n");

    // A class declared inside an instance, as an argument (SVMake K-2476, census).
    auto tree2 = SyntaxTree::fromText(R"(
package pc; class C #(type T = int); static int n; endclass endpackage
module w;
  class K; endclass
  typedef pc::C#(K) c_t;
endmodule
module t; w w1(); w w2(); endmodule
)");
    Compilation compilation2;
    compilation2.addSyntaxTree(tree2);
    auto& root2 = compilation2.getRoot();
    auto p1 = path(specOf(root2, "t.w1")), p2 = path(specOf(root2, "t.w2"));
    INFO(p1 << " / " << p2);
    CHECK(p1 != p2);
}

// Elaborates the design and checks the value of the parameter P at each path.
static void checkDefparams(std::string_view text,
                           std::initializer_list<std::pair<std::string_view, int>> expected) {
    CAPTURE(text);
    Compilation compilation;
    compilation.addSyntaxTree(SyntaxTree::fromText(text));
    NO_COMPILATION_ERRORS;

    for (auto& [path, value] : expected) {
        CAPTURE(path);
        auto sym = compilation.getRoot().lookupName(std::string(path) + ".P");
        REQUIRE(sym);
        CHECK(sym->as<ParameterSymbol>().getValue().integer() == value);
    }
}

TEST_CASE("Defparams that a defparam adds or removes (23.10.1, 23.10.4.1) (SVMake K-4780)") {
    const std::string cells = R"(
module leaf #(parameter P = 1); endmodule
module leaf2 #(parameter P = 1); endmodule
module sub; leaf l(); defparam l.P = 5; endmodule
module sub2; leaf2 l(); defparam l.P = 6; endmodule
)";

    // The length of an instance array depends on a defparam, and its elements have their own.
    checkDefparams(cells + R"(
module mid #(parameter N = 1); sub s[N-1:0](); endmodule
module top; mid a(); defparam a.N = 3; endmodule
)",
                   {{"top.a.s[0].l", 5}, {"top.a.s[1].l", 5}, {"top.a.s[2].l", 5}});
    checkDefparams(cells + R"(
module mid #(parameter N = 3); sub s[N-1:0](); endmodule
module top; mid a(); defparam a.N = 1; endmodule
)",
                   {{"top.a.s[0].l", 5}});

    // As many are added as removed.
    checkDefparams(cells + R"(
module mid #(parameter N = 1, M = 2); sub s[N-1:0](); sub2 t[M-1:0](); endmodule
module top; mid a(); defparam a.N = 2; defparam a.M = 1; endmodule
)",
                   {{"top.a.s[0].l", 5}, {"top.a.s[1].l", 5}, {"top.a.t[0].l", 6}});

    // More of them with each step.
    checkDefparams(cells + R"(
module c2 #(parameter N = 1); sub u[N-1:0](); endmodule
module c1 #(parameter N = 1); c2 u[N-1:0](); defparam u[0].N = N; endmodule
module top; c1 a(); defparam a.N = 2; endmodule
)",
                   {{"top.a.u[0].u[0].l", 5}, {"top.a.u[0].u[1].l", 5}, {"top.a.u[1].u[0].l", 5}});

    // The blocks that go away must not hide those of the next levels.
    for (auto count : {"2", "3", "4"}) {
        checkDefparams(cells + R"(
module empty; endmodule
module none; empty e(); if (0) defparam e.X = 1; endmodule
module deep; if (1) begin : h leaf l(); defparam l.P = 9; end endmodule
module mid #(parameter N = )" + count +
                           R"(); none s[N-1:0](); endmodule
module top;
    mid a();
    defparam a.N = 1;
    if (1) begin : g deep w(); end
endmodule
)",
                       {{"top.g.w.h.l", 9}});
    }

    // They never settle.
    CompilationOptions options;
    options.maxDefParamSteps = 32;
    Compilation compilation(options);
    compilation.addSyntaxTree(SyntaxTree::fromText(cells + R"(
module mid #(parameter N = 1); sub s[N-1:0](); defparam N = 3 - N; endmodule
module top; mid a(); endmodule
)"));
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DefParamCycle);
}

TEST_CASE("As many defparams, with the same text and value, in other instances (23.10.1) "
          "(SVMake K-4780)") {
    // Each size moves one instance from s2 to s1, in hh and one level above in h.
    checkDefparams(R"(
module leaf #(parameter P = 1); endmodule
module hh; leaf l(); defparam l.P = 7; endmodule
module w2 #(parameter A = 1); hh s1[A-1:0](); hh s2[2-A:0](); endmodule
module h; w2 k(); defparam k.A = 2; endmodule
module w #(parameter A = 1); h s1[A-1:0](); h s2[2-A:0](); endmodule
module top; w a(); defparam a.A = 2; endmodule
)",
                   {{"top.a.s1[0].k.s1[0].l", 7},
                    {"top.a.s1[0].k.s1[1].l", 7},
                    {"top.a.s1[0].k.s2[0].l", 7},
                    {"top.a.s1[1].k.s1[0].l", 7},
                    {"top.a.s1[1].k.s1[1].l", 7},
                    {"top.a.s1[1].k.s2[0].l", 7},
                    {"top.a.s2[0].k.s1[0].l", 7},
                    {"top.a.s2[0].k.s1[1].l", 7},
                    {"top.a.s2[0].k.s2[0].l", 7}});

    // A defparam taken for settled in an instance that is gone lets the number of
    // blocks fall from one level to the next, which an assertion forbids.
    checkDefparams(R"(
module none; endmodule
module nn; none e(); if (0) defparam e.X = 1; endmodule
module arr #(parameter N = 9); nn s[N-1:0](); endmodule
module hh; arr l(); defparam l.N = 1; endmodule
module w2 #(parameter A = 1); hh s1[A-1:0](); hh s2[2-A:0](); endmodule
module h; w2 k(); defparam k.A = 2; endmodule
module w #(parameter A = 1); h s1[A-1:0](); h s2[2-A:0](); endmodule
module leaf #(parameter P = 1); endmodule
module deep; if (1) begin : h leaf l(); defparam l.P = 9; end endmodule
module top;
    w a();
    defparam a.A = 2;
    if (1) begin : g deep d(); end
endmodule
)",
                   {{"top.g.d.h.l", 9}});
}

TEST_CASE("Defparams and binds that come in with a bind below a generate block (23.11) "
          "(SVMake K-4780)") {
    const std::string top = R"(
module m #(parameter P = 1); endmodule
module top;
    if (1) begin : gc
        hi c();
    end
    bind top.gc.c.q mb b2();
endmodule
)";

    // Both the target and what is bound to it have a defparam.
    checkDefparams(top + R"(
module mb; m q(); defparam q.P = 27; endmodule
module hi; mb q(); bind top.gc.c.q mb x(); endmodule
)",
                   {{"top.gc.c.q.q", 27}, {"top.gc.c.q.b2.q", 27}, {"top.gc.c.q.x.q", 27}});

    // Only the second bind brings one.
    checkDefparams(top + R"(
module mb; m q(); endmodule
module mid; m q(); endmodule
module mx; m q(); defparam q.P = 9; endmodule
module hi; mid q(); bind top.gc.c.q mx x(); endmodule
)",
                   {{"top.gc.c.q.q", 1}, {"top.gc.c.q.b2.q", 1}, {"top.gc.c.q.x.q", 9}});

    // The second bind brings a third.
    checkDefparams(top + R"(
module mb; m q(); endmodule
module mid; m q(); endmodule
module mx; m q(); bind top.gc.c.q m #(.P(3)) z(); endmodule
module hi; mid q(); bind top.gc.c.q mx x(); endmodule
)",
                   {{"top.gc.c.q.b2.q", 1}, {"top.gc.c.q.x.q", 1}, {"top.gc.c.q.z", 3}});
}
