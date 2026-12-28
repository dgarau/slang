// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT

#include "Test.h"

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/expressions/MiscExpressions.h"
#include "slang/ast/symbols/BlockSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/Type.h"
#include "slang/diagnostics/DiagnosticEngine.h"

TEST_CASE("Interface instantiation") {
    auto tree = SyntaxTree::fromText(R"(
interface I2CBus(
    input wire clk,
    input wire rst);

    logic scl_i;
    logic sda_i;
    logic scl_o;
    logic sda_o;

    modport master (input clk, rst, scl_i, sda_i,
                    output scl_o, sda_o);

endinterface

module Top;
    logic clk;
    logic rst;

    I2CBus bus(.*);
endmodule
)");

    Compilation compilation;
    evalModule(tree, compilation);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface param from const func") {
    auto tree1 = SyntaxTree::fromText(R"(
interface I #(parameter int foo = 1);
endinterface
)");
    auto tree2 = SyntaxTree::fromText(R"(
module M(I i);
    function int stuff;
        return i.foo;
    endfunction

    localparam int b = stuff();
endmodule

module top;
    I i();
    M m(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface port param") {
    auto tree = SyntaxTree::fromText(R"(
interface I #(parameter int i) ();
endinterface

module M(I iface, input logic [iface.i - 1 : 0] foo);
    localparam int j = $bits(foo);
endmodule

module test;
    I #(17) i();
    M m(i, 1);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto top = compilation.getRoot().topInstances[0];
    auto& j = top->body.find<InstanceSymbol>("m").body.find<ParameterSymbol>("j");
    CHECK(j.getValue().integer() == 17);
}

TEST_CASE("Generate dependent on iface port param") {
    auto tree = SyntaxTree::fromText(R"(
interface I #(parameter int i) ();
endinterface

module N;
endmodule

module M(I iface, input logic [iface.i - 1 : 0] foo);
    localparam int j = $bits(foo);
    if (j == 17) begin : asdf
        N n();
    end
endmodule

module test;

    I #(17) i();
    M m(i, 1);

endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& asdf = compilation.getRoot().lookupName<GenerateBlockSymbol>("test.m.asdf");
    CHECK(!asdf.isUninstantiated);
}

TEST_CASE("Nested interfaces") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

module m(I i);
endmodule

module n;
    interface I; endinterface

    I i();
    m m1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diagnostics = compilation.getAllDiagnostics();
    std::string result = "\n" + report(diagnostics);
    CHECK(result == R"(
source:12:10: error: cannot connect instance of interface 'n.I' to port of interface 'I'
    m m1(i);
         ^
source:5:12: note: declared here
module m(I i);
           ^
)");
}

TEST_CASE("Interface array port selection") {
    auto tree = SyntaxTree::fromText(R"(
interface Iface;
endinterface

module m (Iface i);
endmodule

module n (Iface arr[4]);
    for (genvar i = 0; i < 4; i++) begin
        m minst(.i(arr[i]));
    end
endmodule

module top;
    Iface arr[4] (.*);
    n ninst(.arr);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport port lookup location") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    logic a;
    modport m(input a, b);
    logic b;
endinterface
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UsedBeforeDeclared);
}

TEST_CASE("Modport subroutine import") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    function void foo(int i); endfunction
    function void bar(int a, logic b); endfunction
    task baz; endtask

    modport m(import foo, import function void bar(int, logic), task baz);
endinterface

module n(I.m a);
    initial begin
        a.foo(42);
        a.bar(1, 1);
        a.baz();
    end
endmodule

module m;
    I i();
    n n1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport subroutine errors") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    function void foo; endfunction
    logic bar;
    function void asdf(int i, real r); endfunction
    modport m(input foo, import bar, baz, function int asdf(real, int), task bar);
endinterface
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::ExpectedImportExport);
    CHECK(diags[1].code == diag::NotASubroutine);
    CHECK(diags[2].code == diag::IfaceImportExportTarget);
    CHECK(diags[3].code == diag::MethodReturnMismatch);
    CHECK(diags[4].code == diag::NotASubroutine);
    CHECK(diags[5].code == diag::Redefinition);
}

TEST_CASE("Modport subroutine export") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    extern function void foo(int i, real r);
    extern forkjoin task t3();

    modport m(export foo, function void bar(int, logic), task baz, export func);
    modport n(import function void func(int), import task t2);
    modport o(export t2);
endinterface

module n(I.m a);
    initial begin
        a.foo(42, 3.14);
        a.bar(1, 1);
        a.baz();
    end

    function void a.bar(int i, logic l); endfunction
    task a.baz; endtask
    function void a.func(int i); endfunction

    function void a.foo(int i, real r);
    endfunction
endmodule

module m;
    I i1();
    n n1(i1);

    I i2();
    n n2(i2.m);

    localparam int baz = 3;
    task i1.t2;
        static int i = baz;
    endtask

    task i2.t2;
        static int i = baz;
    endtask
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport export prototypes only need an implementation when connected") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    modport t(export task Read(input int x));
endinterface
module mem(I.t p); endmodule
module top;
    I i1();
    I i2();
    mem m(i1);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::MissingExportImpl);
}

TEST_CASE("Mismatched modport import prototypes don't cascade to access errors") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    modport u(import task D(input int a, input int b));
    modport v(import task D(input int x, input int y, input int z));
    task D(input int x, input int y); endtask
endinterface
module user1(I.u b); initial b.D(1, 2); endmodule
module user2(I.v b); initial b.D(1, 2, 3); endmodule
module top;
    I i();
    user1 u1(i.u);
    user2 u2(i.v);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(
        std::ranges::none_of(diags, [](auto& d) { return d.code == diag::InvalidModportAccess; }));
}

TEST_CASE("Modport export followed by a modport without exports") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    logic x;
    modport a(export task t());
    modport b(input x);
endinterface

module m(I.a i);
    task i.t(); endtask
endmodule

module top;
    I i();
    m m1(i.a);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Extern interface method bodies are checked") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    extern function int f();
endinterface

module m(I i);
    function int f(); return 1; endfunction

    function int i.f();
        return undefined_name;
    endfunction
endmodule

module top;
    I i();
    m m1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
}

TEST_CASE("modport direction checking") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    wire w;
    int j;
    modport m (ref w, inout j);
    modport n (output j);
    modport o (input j);
endinterface

module m (I i);
    always_comb i.j = 1;
endmodule

module n (I.o o);
    always_comb o.j = 1;
endmodule

module top;
    I i();
    m m1(i);
    n n1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::InvalidRefArg);
    CHECK(diags[1].code == diag::InOutVarPortConn);
    CHECK(diags[2].code == diag::InputPortAssign);
}

TEST_CASE("Invalid modport clocking block") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    int j;
    modport m (clocking j);
endinterface
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::NotAClockingBlock);
}

TEST_CASE("Explicit modport expressions") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    int j, l;
    wire w;
    modport m (input .k({j, l}), output .o({l, j}), inout .p(j),
               ref .q(w), .r(foo), .s());
endinterface

module n (I.m m);
    wire [63:0] i = m.k;
    assign m.o = unsigned'(i);
    int q = m.s;
endmodule

module top;
    I i();
    n n1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::InOutVarPortConn);
    CHECK(diags[1].code == diag::InvalidRefArg);
    CHECK(diags[2].code == diag::UndeclaredIdentifier);
    CHECK(diags[3].code == diag::EmptyModportPortRef);
}

TEST_CASE("Modport import subroutine consteval rules") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    function int foo(int i);
        return i;
    endfunction

    extern function int bar(int i);

    modport m(import foo, bar);
endinterface

module n (I.m m);
    localparam int j = m.foo(3);
    localparam int k = m.bar(4);

    function int m.bar(int i);
        return i;
    endfunction
endmodule

module top;
    I i();
    n n1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ConstEvalSubroutineNotConstant);

    auto& j = compilation.getRoot().lookupName<ParameterSymbol>("top.n1.j");
    CHECK(j.getValue().integer() == 3);
}

TEST_CASE("Uninstantiated virtual interface param regress GH #679") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

package P;
    class C #(type T = int);
        static function void add(string name, T t);
        endfunction
    endclass
endpackage

module M #(parameter int foo);
    I i();

    function void connect_if();
        P::C #(virtual I)::add ("intf", i);
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Selecting modport from modport-ed iface port") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    int i;
    modport m(input i);
    modport n(output i);
endinterface

module o #(q) (I i);
endmodule

module m #(q) (I.m i);
    assign i.n.i = 1;
    o #(q) o1(i.n);
endmodule

module n;
    I i();
    m #(3) m1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidModportAccess);
    CHECK(diags[1].code == diag::InvalidModportAccess);
}

TEST_CASE("Connecting explicit modport on array of ifaces") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    int i;
    modport m(input i);
    modport n(output i);
endinterface

module o #(q) (I i[3]);
    wire integer j = i[0].i;
endmodule

module m #(q) (I.m i[3]);
    wire integer j = i[0].i;
    o #(q) o1(i.n);
endmodule

module n #(q) (I i[3]);
    wire integer j = i[0].i;
    o #(q) o1(i.n);
endmodule

module p;
    I i [3] ();
    m #(3) m1(i.m);
    o #(3) o1(i.m);
    o #(3) o2(i.unknown);
    n #(3) n1(i.m);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::InvalidModportAccess);
    CHECK(diags[1].code == diag::InvalidModportAccess);
    CHECK(diags[2].code == diag::NotAModport);
}

TEST_CASE("Iface array explicit modport actually restricts lookup") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    int i;
    int j;
    modport m(input i);
endinterface

module m(I.m i[3]);
    int j = i[0].j;
endmodule

module n(I i[3]);
    wire integer j = i[0].j;
endmodule

module o(I.m i[4][3]);
    n n1(i[0]);
endmodule

module p;
    I i [4][3] ();
    m m1(i[0].m), m2(i[2]);
    n n1(i[1].m), n2(i[3]);
    o o1(i);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidModportAccess);
    CHECK(diags[1].code == diag::InvalidModportAccess);
}

TEST_CASE("Top-level module with interface ports") {
    auto tree = SyntaxTree::fromText(R"(
interface I #(parameter int q = 1);
    int i, j;
    modport m(input i);
endinterface

module m(I.m i);
    if (i.q == 1) begin : blk
        int j = i.j;
    end
endmodule

interface J #(parameter int r);
endinterface

module n(J j);
    if (j.r == 1) begin : blk
        int j = asdf;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidModportAccess);
    CHECK(diags[1].code == diag::ParamHasNoValue);
}

TEST_CASE("Interface-based typedef") {
    auto tree = SyntaxTree::fromText(R"(
interface intf_i;
    typedef int data_t;
endinterface

module sub(intf_i p);
    typedef p.data_t my_data_t;
    my_data_t data;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& type = compilation.getRoot().lookupName<VariableSymbol>("sub.data").getType();
    CHECK(type.name == "my_data_t");
    CHECK(type.getCanonicalType().name == "int");
}

TEST_CASE("Hierarchical interface port resolution error") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

module m(I i);
endmodule

module othertop;
    if (1) begin : foo
        I i[3]();
    end
endmodule

module top;
    m m1(othertop.foo.i[0]);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InvalidHierarchicalIfacePortConn);
}

TEST_CASE("Wildcard connection to generic interface port") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

module m(interface a);
endmodule

module top;
    I a();
    m m1(.*);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::WildcardPortGenericIface);
}

TEST_CASE("Top-level iface port array index regress") {
    auto tree = SyntaxTree::fromText(R"(
interface J;
    int foo;
endinterface

module m #(parameter int i = 2)(J j[i]);
    assign j[0].foo = 1;
endmodule

module n #(parameter int i = bar)(J j[i]);
    assign j[0].foo = 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
}

TEST_CASE("Iface array with different declared indices regress -- GH #1152") {
    auto tree = SyntaxTree::fromText(R"(
interface bus();
	logic a;
	logic b;
endinterface

module submodule(bus iface [3:2]);
	assign iface[2].a = iface[3].b;
endmodule

module top();
	bus iface[1:0]();
	submodule inst(iface);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Virtual interface declaration errors") {
    auto tree = SyntaxTree::fromText(R"(
localparam type requestType = byte;
localparam type responseType = int;

interface I;
    wire r;
    modport ii(input r);
endinterface

module testMod#(N=16);
  wire clk, rst;
  I i();

  allIfc#(N) allInst(clk, rst, i, i.ii);

  virtual allIfc#(N) allInst1;
  sliceIfc sliceInst();
  virtual sliceIfc sliceInst1;
endmodule:testMod

interface automatic allIfc#(N=1)(input clk, rst, I i, I.ii i1);
  var requestType Requests[N];
  var responseType Responses[N];

  function requestType requestRead(int index);
    return Requests[index];
  endfunction

  function void responseWrite(int index, responseType response);
    Responses[index] <= response;
  endfunction

  modport clientMp(output Requests, input Responses,
                   input clk, rst);
  modport serverMp(input Requests, output Responses,
                   import requestRead, responseWrite,
                   input clk, rst);
endinterface:allIfc

interface automatic sliceIfc#(I=0)();
  interface II();
      logic reset;
  endinterface

  II ii();
  wire reset = ii.reset;

  I i();
  allIfc allInst(.clk(0), .rst(0), .i(i), .i1(i.ii));

  var requestType request;
  var responseType response;

  assign allInst.Requests[I] = request;
  assign response = allInst.Responses[I];

  function void requestWrite(requestType req);
    request <= req;
  endfunction

  function responseType responseRead();
    return response;
  endfunction

  wire clk = testMod.clk;  // invalid
  wire rst = testMod.rst;  // invalid

  modport clientMp(output request, input response,
                   import requestWrite, responseRead,
                   input clk, rst);
endinterface:sliceIfc
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::VirtualIfaceIfacePort);
    CHECK(diags[1].code == diag::VirtualIfaceHierRef);
}

TEST_CASE("Virtual interface upward refs without a usable source range -- GH #2129") {
    auto tree = SyntaxTree::fromText(R"(
interface i ();
  bit a = r();
endinterface

class C;
  virtual i ii;
  task r();
  endtask
endclass

interface j ();
  logic a;
  assert property (@($global_clock) a);
endinterface

module m;
  logic clk;
  global clocking @(posedge clk); endclocking
  class D;
    virtual j jj;
  endclass
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
    CHECK(diags[1].code == diag::VirtualIfaceHierRef);
    CHECK(diags[2].code == diag::VirtualIfaceHierRef);
}

TEST_CASE("Virtual interface hierarchical refs -- GH #2168") {
    // The result shouldn't depend on whether the names would resolve
    // from the scope in which the virtual interface type is declared.
    auto check = [](std::string_view text) {
        auto tree = SyntaxTree::fromText(text);
        Compilation compilation;
        compilation.addSyntaxTree(tree);

        auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
        REQUIRE(diags.size() == 2);
        CHECK(diags[0].code == diag::VirtualIfaceHierRef);
        CHECK(diags[1].code == diag::VirtualIfaceHierRef);
    };

    check(R"(
module Child;
  function void f(); endfunction
endmodule

interface I1;
  function void g(); child_inst.f(); endfunction
endinterface

interface I2;
  function void g(); $root.m.child_inst.f(); endfunction
endinterface

module Wrap;
  I1 i1();
  I2 i2();
endmodule

module m;
  Child child_inst();
  Wrap w();
  virtual I1 v1 = w.i1;
  virtual I2 v2 = w.i2;
endmodule
)");

    check(R"(
module Child;
  function void f(); endfunction
endmodule

interface I1;
  function void g(); child_inst.f(); endfunction
endinterface

interface I2;
  function void g(); $root.m.child_inst.f(); endfunction
endinterface

module Wrap;
  I1 i1();
  I2 i2();
endmodule

class C;
  virtual I1 v1;
  virtual I2 v2;
endclass

module m;
  Child child_inst();
  Wrap w();
  initial begin
    automatic C c = new;
    c.v1 = w.i1;
    c.v2 = w.i2;
  end
endmodule
)");
}

TEST_CASE("Extern and export methods with instance caching") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    extern task foo;
    modport m(export foo);
    modport n(import task foo);
endinterface

module m(I.m i);
    task i.foo; endtask
endmodule

module n(I i);
    o o1(i);
endmodule

module o(I i);
    m m1(i);
endmodule

module top;
    I i1();
    n m1(i1), m2(i1);

    I i2();
    n m3(i2);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::DupInterfaceExternMethod);
}

TEST_CASE("Extern prototypes in interface generate blocks") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    if (1) begin : g
        extern task t();
        extern function int f(int a);
    end
endinterface

module m;
    if (1) begin : g
        extern task t();
    end
endmodule

module top;
    I i();
    m m1();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::NotAllowedInGenerate);
}

TEST_CASE("Instance caching with iface port side effects and downward names") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    logic l;
endinterface

module m(I i);
    assign i.l = 1;
endmodule

module o(I i);
    m m1(i);
    int a;
endmodule

module top;
    I i [3]();
    o o1(i[0]), o2(i[1]);

    assign o2.a = 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Self referential interface ports") {
    auto tree = SyntaxTree::fromText(R"(
interface I(I i);
endinterface

module m;
    I i(.i(m.i));
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Explicit modport expression issues") {
    auto tree = SyntaxTree::fromText(R"(
const int b = 1;

interface J(wire clk);
    clocking cb @(posedge clk);
    endclocking

    interface I(input int q);
        int a;
        modport m(input .i({a, q, b}));
        modport n(input b, clocking cb);

        struct { int i; } s;
        modport o(input .q(s.i));
    endinterface

    I i(3);
endinterface

module m;
    wire clk;
    J j(clk);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::ModportMemberParent);
    CHECK(diags[1].code == diag::ModportMemberParent);
    CHECK(diags[2].code == diag::ModportMemberParent);
}

// SVMake FRONT-r6b -- a modport expression naming a member of a NESTED interface instance
// (also through an element of an instance array, at any depth). PROVISIONAL: the LRM (25.5.4)
// does not say; Questa and Riviera-PRO accept (a probe, round 6: `b0 d0`, `be be`, `ac cdf0 de`),
// Xcelium (MODPXE) and VCS (SV-FNYI) report an implementation gap, not a rule. Upward, absolute,
// sibling and generate-block names stay errors (the S4 cases below).
static std::vector<DiagCode> modportExprCodes(const std::string& text) {
    auto tree = SyntaxTree::fromText(text);
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    std::vector<DiagCode> codes;
    for (auto& diag : compilation.getAllDiagnostics())
        codes.push_back(diag.code);
    return codes;
}

TEST_CASE("Modport expression naming a nested instance member: one level (S1)") {
    auto tree = SyntaxTree::fromText(R"(
interface leaf_if;
    logic [7:0] v;
endinterface

interface outer_if;
    leaf_if inner ();
    modport mp(output .w(inner.v), input .r(inner.v));
endinterface

module c(outer_if.mp p);
    assign p.w = p.r + 1;
endmodule

module top;
    outer_if o();
    c c1(.p(o));
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport expression naming a nested instance member: three and four levels (S2)") {
    auto tree = SyntaxTree::fromText(R"(
interface inner_if;
    logic [7:0] data;
endinterface
interface middle_if;
    inner_if inner ();
endinterface
interface outer_if;
    middle_if middle ();
    modport mp(output .deep_out(middle.inner.data), input .deep_in(middle.inner.data));
endinterface
interface l1_if; logic [7:0] val; endinterface
interface l2_if; l1_if l1 (); endinterface
interface l3_if; l2_if l2 (); endinterface
interface l4_if;
    l3_if l3 ();
    modport mp(output .w(l3.l2.l1.val), input .r(l3.l2.l1.val));
endinterface

module top;
    outer_if o();
    l4_if l4();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport expression naming a nested instance member: array elements (S3)") {
    auto tree = SyntaxTree::fromText(R"(
interface base_if;
    logic [7:0] wr;
    logic [7:0] rd;
endinterface
interface cont_if;
    base_if ch[2] ();
    base_if grid[2][3] ();
    modport mp(input .a_wr(ch[0].wr), output .a_rd(ch[0].rd),
               input .b_wr(ch[1].wr), output .b_rd(ch[1].rd),
               input .g_wr(grid[1][2].wr), output .g_rd(grid[1][2].rd));
endinterface

module top;
    cont_if c();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport expression naming a nested instance member: names that stay errors (S4)") {
    // (a) upward / absolute, (b) a sibling instance of the enclosing module, (c) [K-631a: now
    // accepted], (d) a generate block member INSIDE the nested
    // instance, (e) the nested instance's own interface port, (f) the interface's own name.
    const std::string common = R"(
interface leaf_if;
    logic [7:0] v;
endinterface
interface gen_if;
    if (1) begin : g
        logic [7:0] x;
    end
endinterface
interface port_if(leaf_if pif);
endinterface
)";
    auto only = [&](const std::string& body) {
        return modportExprCodes(common + body);
    };
    auto bad = [](const std::vector<DiagCode>& codes) {
        // The diagnostic is present (a module that is also instantiated is elaborated twice,
        // once as a top of its own, so one source error can be reported twice; unused-definition
        // style warnings are not the point).
        return std::find(codes.begin(), codes.end(), diag::ModportMemberParent) != codes.end();
    };

    CHECK(bad(only(R"(
module m;
    logic [7:0] outer_v;
    holder h();
endmodule
interface holder;
    modport mp(input .q(m.outer_v));
endinterface
module top; m mi(); endmodule
)")));

    CHECK(bad(only(R"(
module m;
    leaf_if sib ();
    holder h();
endmodule
interface holder;
    modport mp(input .q(m.sib.v));
endinterface
module top; m mi(); endmodule
)")));

    // (c) moved to K-631a (accepted): see "Modport expression naming a generate block member".

    CHECK(bad(only(R"(
interface holder;
    gen_if inner ();
    modport mp(input .q(inner.g.x));
endinterface
module top; holder h(); endmodule
)")));

    CHECK(bad(only(R"(
interface holder;
    leaf_if src ();
    port_if inner (src);
    modport mp(input .q(inner.pif.v));
endinterface
module top; holder h(); endmodule
)")));

    CHECK(bad(only(R"(
interface holder;
    leaf_if inner ();
    modport mp(input .q(holder.inner.v));
endinterface
module top; holder h(); endmodule
)")));
}

TEST_CASE("SVMake K-631a: modport expression naming a generate block member of the interface") {
    // 3-1 accepted by the tools (round-8 probe modport_expr_generate_r8): if-, for- and nested generate blocks.
    auto tree = SyntaxTree::fromText(R"(
interface gif;
    if (1) begin : g
        logic [7:0] gx;
        logic [7:0] gy;
        if (1) begin : h
            logic [7:0] hz;
        end
    end
    for (genvar i = 0; i < 2; i++) begin : gl
        logic [7:0] v;
    end
    modport mp(input .pg(g.gx), output .pw(g.gy), input .pl(gl[1].v), input .ph(g.h.hz),
               input .pc({g.gx, gl[0].v}));
endinterface
module cons(gif.mp p);
    logic [7:0] seen;
    assign p.pw = p.pg + 8'h11;
    always_comb seen = p.pl ^ p.ph ^ p.pc[7:0];
endmodule
module top;
    gif i();
    cons c(.p(i.mp));
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& top = compilation.getRoot().lookupName<InstanceSymbol>("top");
    auto& i = top.body.find<InstanceSymbol>("i");
    auto& mp = i.body.find<ModportSymbol>("mp");
    auto& pg = mp.find<ModportPortSymbol>("pg");
    REQUIRE(pg.explicitConnection);
    CHECK(pg.getType().toString() == "logic[7:0]");
    auto& hv = pg.explicitConnection->as<HierarchicalValueExpression>();
    CHECK(hv.symbol.name == "gx");
    CHECK(hv.symbol.getParentScope()->asSymbol().name == "g");
}

TEST_CASE("SVMake K-631a: generate block names that stay errors in a modport expression") {
    auto codes = [](const std::string& body) { return modportExprCodes(body); };
    auto has = [](const std::vector<DiagCode>& cs, DiagCode code) {
        return std::find(cs.begin(), cs.end(), code) != cs.end();
    };

    // A generate block that is not instantiated in THIS instance: the lookup into it fails silently (Lookup.cpp), so
    // the modport names it by ModportUninstantiatedBlock (closing review C1) -- a literal `if (0)`, and an `if (P)` in
    // the instance where P is 0 while another instance (P = 1) connects.
    auto c1 = codes(R"(
interface holder;
    if (0) begin : g
        logic [7:0] gv;
    end
    modport mp(input .q(g.gv));
endinterface
module top; holder h(); endmodule
)");
    CHECK(has(c1, diag::ModportUninstantiatedBlock));

    auto c1b = codes(R"(
interface gif #(parameter int P = 1);
    if (P) begin : g
        logic [7:0] gx;
    end
    modport mg(input .p(g.gx), output .w(g.gx));
endinterface
module cons(gif.mg m);
    logic [7:0] r;
    assign r = m.p;
endmodule
module top;
    gif #(0) i0();
    gif #(1) i1();
    cons c0(.m(i0.mg));
    cons c1(.m(i1.mg));
endmodule
)");
    CHECK(std::count(c1b.begin(), c1b.end(), diag::ModportUninstantiatedBlock) == 2);   // .p and .w of i0 only
    CHECK(!has(c1b, diag::ModportMemberParent));

    // At depth (re-check H1): an uninstantiated block INSIDE an instantiated one, and inside a for-generate element.
    auto c1c = codes(R"(
interface gif #(parameter int P = 1);
    if (P) begin : g
        logic [7:0] gx;
        if (P > 1) begin : h
            logic [7:0] hx;
        end
    end
    for (genvar k = 0; k < 2; k++) begin : gl
        if (k == 5) begin : z
            logic [7:0] zx;
        end
        logic [7:0] v;
    end
    modport mh(input .q(g.h.hx), input .r(gl[0].z.zx), input .ok(gl[1].v), input .ok2(g.gx));
endinterface
module cons(gif.mh m);
    logic [7:0] r;
    assign r = m.q ^ m.r ^ m.ok ^ m.ok2;
endmodule
module top;
    gif #(1) i1();
    cons c1(.m(i1.mh));
endmodule
)");
    CHECK(std::count(c1c.begin(), c1c.end(), diag::ModportUninstantiatedBlock) == 2);   // .q and .r; .ok/.ok2 connect
    CHECK(!has(c1c, diag::ModportMemberParent));

    // A generate block of ANOTHER scope (the enclosing module), reached upward.
    auto c2 = codes(R"(
module m;
    if (1) begin : g
        logic [7:0] gv;
    end
    holder h();
endmodule
interface holder;
    modport mp(input .q(m.g.gv));
endinterface
module top; m mi(); endmodule
)");
    CHECK(has(c2, diag::ModportMemberParent));

    // A nested instance inside a generate block (a mixed chain): not probed, stays an error.
    auto c3 = codes(R"(
interface leaf_if;
    logic [7:0] v;
endinterface
interface holder;
    if (1) begin : g
        leaf_if inner ();
    end
    modport mp(input .q(g.inner.v));
endinterface
module top; holder h(); endmodule
)");
    CHECK(has(c3, diag::ModportMemberParent));
}

TEST_CASE("Interface containing virtual interface infinite loop regress") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    virtual I O;
endinterface
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::VirtualInterfaceIfaceMember);
}

TEST_CASE("Interface localparam naming a virtual interface of itself") {
    auto tree = SyntaxTree::fromText(R"(
interface I #(parameter int W = 1);
    localparam type V = virtual I #(W);
endinterface

module m;
    I #(2) i();
    virtual I #(2) a = i, b = a;
    int c = a;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    CHECK("\n" + report(diags) == R"(
source:9:11: error: value of type 'virtual interface I#(W=2)' cannot be assigned to type 'int'
    int c = a;
          ^ ~
)");
}

TEST_CASE("Recursive virtual interface instances") {
    auto tree = SyntaxTree::fromText(R"(
interface I #(parameter type V = virtual I);
endinterface

interface J #(parameter int W = 1);
    class C;
        virtual J #(.W(W + 1)) v;
    endclass
endinterface

module m;
    I i();
    J j();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::RecursiveVirtualInterface);
    CHECK(diags[1].code == diag::RecursiveVirtualInterface);
}

TEST_CASE("Interface containing virtual interface items in generate blocks") {
    auto tree = SyntaxTree::fromText(R"(
interface A;
endinterface

interface B;
endinterface

interface C #(bit P);
    if (P) begin: PSET
        virtual A intf;
    end else begin: PUNSET
        virtual B intf;
    end
endinterface

module top;
    C #(1) c();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::VirtualInterfaceIfaceMember);
}

TEST_CASE("Virtual interface member access AST") {
    auto tree = SyntaxTree::fromText(R"(
interface Iface;
    logic data;
endinterface

module m;
    Iface if1(), if2();
    virtual Iface vif1 = if1, vif2 = if2;

    initial begin
        vif1.data = 1'b1;
        vif2.data = 1'b0;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    // Collect all MemberAccessExpression nodes for virtual interface member accesses.
    SmallVector<const MemberAccessExpression*> accesses;
    compilation.getRoot().visit(makeVisitor([&](auto&, const MemberAccessExpression& expr) {
        if (expr.value().type->isVirtualInterface())
            accesses.push_back(&expr);
    }));

    // There should be exactly two accesses (vif1.data and vif2.data).
    REQUIRE(accesses.size() == 2);
    auto& a0 = *accesses[0];
    auto& a1 = *accesses[1];

    // Both accesses refer to the same interface member symbol (logic data).
    CHECK(&a0.member == &a1.member);

    // But the handle expressions must point to different virtual interface variables.
    auto sym0 = a0.value().getSymbolReference();
    auto sym1 = a1.value().getSymbolReference();
    REQUIRE(sym0);
    REQUIRE(sym1);
    CHECK(sym0 != sym1);
    CHECK(sym0->name == "vif1");
    CHECK(sym1->name == "vif2");
}

TEST_CASE("Virtual interface consteval should fail") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    int bar;
endinterface

function int foo;
    virtual I i;
    return i.bar;
endfunction

parameter p = foo();
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ConstEvalVifType);
}

// A `$static_assert` written directly in a top-level module body can pin an interface-port
// parameter to a value/type; the override is applied to the auto-instantiated interface. The
// feature is gated on AllowTopLevelIfacePorts: without it the module can't be a top at all
// (diag::TopModuleIfacePort) and the override path never runs, so each case checks both. On the
// flag-on side we inspect the *elaborated* parameter of the connected interface to prove the
// assert actually drove the value.
TEST_CASE("Top-level iface port params from $static_assert") {
    auto compile = [](std::string_view source, bool allowIfacePorts) {
        CompilationOptions options;
        if (allowIfacePorts)
            options.flags |= CompilationFlags::AllowTopLevelIfacePorts;
        else
            options.flags &= ~CompilationFlags::AllowTopLevelIfacePorts;
        auto comp = std::make_unique<Compilation>(options);
        comp->addSyntaxTree(SyntaxTree::fromText(source));
        return comp;
    };
    auto diagCodes = [](Compilation& c) {
        std::vector<DiagCode> codes;
        for (auto& d : c.getAllDiagnostics().filter(DefaultIgnoreWarnings))
            codes.push_back(d.code);
        return codes;
    };
    // The interface instance or array connected to the named interface port of the (single) top.
    auto connectedIfaceSymbol = [](Compilation& c, std::string_view portName) -> const Symbol& {
        auto& tops = c.getRoot().topInstances;
        REQUIRE(tops.size() == 1);
        for (auto conn : tops[0]->getPortConnections()) {
            if (conn->port.kind == SymbolKind::InterfacePort && conn->port.name == portName) {
                auto sym = conn->getIfaceConn().first;
                REQUIRE(sym);
                return *sym;
            }
        }
        FAIL("no connected interface instance for port");
        SLANG_UNREACHABLE;
    };
    auto connectedIface = [&](Compilation& c, std::string_view portName) -> const InstanceSymbol& {
        auto& sym = connectedIfaceSymbol(c, portName);
        REQUIRE(sym.kind == SymbolKind::Instance);
        return sym.as<InstanceSymbol>();
    };
    auto paramValue = [&](Compilation& c, std::string_view port, std::string_view param) {
        auto& sym = connectedIface(c, port).body.find(param)->as<ParameterSymbol>();
        return *sym.getValue().integer().as<int>();
    };

    // Most cases share this interface; MY_PARAM defaults to 1, making `data` a single bit.
    auto withIface = [](std::string_view body) {
        return std::string(R"(
interface my_if #(parameter int MY_PARAM = 1);
    logic [MY_PARAM-1:0] data;
endinterface
module test_module()" + std::string(body));
    };

    SECTION("value param override past the default") {
        // MY_PARAM defaults to 1 but the assert forces it to 2, so `data[1]` is in range.
        auto src = withIface(R"(my_if my_if, output logic out);
    $static_assert(my_if.MY_PARAM == 2);
    assign out = my_if.data[1];
endmodule
)");
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 2);
        CHECK(diagCodes(*compile(src, false)) == std::vector{diag::TopModuleIfacePort});
    }

    SECTION("constant on the left") {
        auto src = withIface(R"(my_if my_if, output logic out);
    $static_assert(2 == my_if.MY_PARAM);
    assign out = my_if.data[1];
endmodule
)");
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 2);
    }

    SECTION("operand resolves in the containing module") {
        auto src = R"(
interface my_if #(parameter int MY_PARAM = 1);
    logic [MY_PARAM-1:0] data;
endinterface
module test_module #(parameter int REQUIRED = 2)(my_if my_if, output logic out);
    $static_assert(my_if.MY_PARAM == REQUIRED);
    assign out = my_if.data[1];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 2);
    }

    SECTION("operand resolves in a package") {
        auto src = R"(
package pkg;
    parameter int REQUIRED = 2;
endpackage
interface my_if #(parameter int MY_PARAM = 1);
    logic [MY_PARAM-1:0] data;
endinterface
module test_module(my_if my_if, output logic out);
    $static_assert(my_if.MY_PARAM == pkg::REQUIRED);
    assign out = my_if.data[1];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 2);
    }

    SECTION("one array element constrains the whole array") {
        auto src = R"(
interface my_if #(parameter int MY_PARAM = 1);
    logic [MY_PARAM-1:0] data;
endinterface
module test_module(my_if my_if[3:2], output logic [1:0] out);
    $static_assert(my_if[2].MY_PARAM == 2);
    assign out[0] = my_if[2].data[1];
    assign out[1] = my_if[3].data[1];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());

        auto& array = connectedIfaceSymbol(*c, "my_if").as<InstanceArraySymbol>();
        REQUIRE(array.elements.size() == 2);
        auto getValue = [](const Symbol& element) {
            auto& param = element.as<InstanceSymbol>().body.find("MY_PARAM")->as<ParameterSymbol>();
            return *param.getValue().integer().as<int>();
        };
        CHECK(getValue(*array.elements[0]) == 2);
        CHECK(getValue(*array.elements[1]) == 2);
    }

    SECTION("override still bounds-checks") {
        // With MY_PARAM forced to 2, `data` is 2 bits, so an access at index 2 is still oob.
        auto src = withIface(R"(my_if my_if, output logic out);
    $static_assert(my_if.MY_PARAM == 2);
    assign out = my_if.data[2];
endmodule
)");
        auto c = compile(src, true);
        CHECK(diagCodes(*c) == std::vector{diag::IndexOOB});
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 2);
    }

    SECTION("type param override") {
        // `$static_assert(type(port.T) == type(X))` overrides the type parameter with X. DT
        // defaults to `logic` (1 bit) but is forced to pkg::my_t (8 bits), so `data[7]` is ok.
        auto src = R"(
package pkg;
    typedef logic [7:0] my_t;
endpackage
interface my_if #(parameter type DT = logic);
    DT data;
endinterface
module test_module(my_if my_if, output logic out);
    $static_assert(type(my_if.DT) == type(pkg::my_t));
    assign out = my_if.data[7];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());
        auto& iface = connectedIface(*c, "my_if");
        CHECK(iface.body.find("DT")->as<TypeParameterSymbol>().targetType.getType().toString() ==
              "pkg::my_t");
        CHECK(iface.body.find("data")->as<VariableSymbol>().getType().getBitWidth() == 8);

        // Without the flag DT stays `logic`, so the assert itself also fails.
        CHECK(diagCodes(*compile(src, false)) ==
              std::vector{diag::TopModuleIfacePort, diag::StaticAssert});
    }

    SECTION("multiple constraints accumulate for one port") {
        auto src = R"(
interface my_if #(parameter int P = 1, Q = 1);
    logic [P+Q-1:0] data;
endinterface
module test_module(my_if my_if, output logic out);
    $static_assert(my_if.P == 2);
    $static_assert(my_if.Q == 3);
    assign out = my_if.data[4];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c).empty());
        CHECK(paramValue(*c, "my_if", "P") == 2);
        CHECK(paramValue(*c, "my_if", "Q") == 3);
    }

    SECTION("invalid type constraint propagates") {
        auto src = R"(
interface my_if #(parameter type DT = logic);
    DT data;
endinterface
module test_module(my_if my_if);
    $static_assert(type(my_if.DT) == type(missing_t));
endmodule
)";
        auto c = compile(src, true);
        auto& dt = connectedIface(*c, "my_if").body.find("DT")->as<TypeParameterSymbol>();
        CHECK(dt.targetType.getType().isError());

        auto codes = diagCodes(*c);
        CHECK(std::ranges::find(codes, diag::UndeclaredIdentifier) != codes.end());
    }

    SECTION("unrelated assert only affects its own port") {
        auto src = withIface(R"(my_if my_if, my_if other_if, output logic out);
    $static_assert(other_if.MY_PARAM == 2);
    assign out = my_if.data[1];
endmodule
)");
        auto c = compile(src, true);
        // my_if keeps its default of 1, leaving data[1] out of range.
        CHECK(diagCodes(*c) == std::vector{diag::IndexOOB});
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 1);
        CHECK(paramValue(*c, "other_if", "MY_PARAM") == 2);
    }

    SECTION("constraint cannot depend on another interface port") {
        auto src = withIface(R"(my_if my_if, my_if other_if, output logic out);
    $static_assert(other_if.MY_PARAM == 2);
    $static_assert(my_if.MY_PARAM == other_if.MY_PARAM);
    assign out = my_if.data[1] & other_if.data[1];
endmodule
)");
        auto c = compile(src, true);
        auto codes = diagCodes(*c);
        CHECK(std::ranges::count(codes, diag::StaticAssert) == 1);
        CHECK(std::ranges::count(codes, diag::IndexOOB) == 1);
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 1);
        CHECK(paramValue(*c, "other_if", "MY_PARAM") == 2);
    }

    SECTION("localparam is not overridden") {
        auto src = R"(
interface my_if #(localparam int MY_PARAM = 1);
    logic [MY_PARAM-1:0] data;
endinterface
module test_module(my_if my_if, output logic out);
    $static_assert(my_if.MY_PARAM == 2);
    assign out = my_if.data[1];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c) == std::vector{diag::StaticAssert, diag::IndexOOB});
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 1);
    }

    SECTION("non-const operand is skipped without spurious diagnostics") {
        // The operand `o.P` references a sibling instance's parameter, which isn't a constant we
        // can resolve when building the interface. The override is skipped (MY_PARAM stays 1, so
        // `data[1]` is oob), and we don't emit a spurious binding error: the only assert-related
        // diagnostic is the real $static_assert's own ConstEvalHierarchicalName.
        auto src = R"(
interface my_if #(parameter int MY_PARAM = 1);
    logic [MY_PARAM-1:0] data;
endinterface
module other #(parameter int P = 2);
endmodule
module test_module(my_if my_if, output logic out);
    other o();
    $static_assert(my_if.MY_PARAM == o.P);
    assign out = my_if.data[1];
endmodule
)";
        auto c = compile(src, true);
        CHECK(diagCodes(*c) == std::vector{diag::ConstEvalHierarchicalName, diag::IndexOOB});
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 1);
    }

    SECTION("assert in a generate block is ignored") {
        // Generate-block asserts are conditional on branch selection (unknown when the override
        // is applied), so they don't pin a param: MY_PARAM stays 1 and `data[1]` is oob.
        auto src = withIface(R"(my_if my_if, output logic out);
    if (1) begin : g
        $static_assert(my_if.MY_PARAM == 1);
    end
    assign out = my_if.data[1];
endmodule
)");
        auto c = compile(src, true);
        CHECK(diagCodes(*c) == std::vector{diag::IndexOOB});
        CHECK(paramValue(*c, "my_if", "MY_PARAM") == 1);
    }
}

TEST_CASE("Virtual interface instance access regress -- GH #1765") {
    auto tree = SyntaxTree::fromText(R"(
interface A;
endinterface

interface B;
    A a();
endinterface

class C;
    virtual A intf1;
    virtual B intf2;

    function set_intf(virtual B b);
        intf2 = b;
        intf1 = b.a;
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Arrayed interface port cache regress -- GH #1947") {
    // NoAck has no 'ack', so on_no_ack is in error. It is written second because that is
    // the instance a shared body would hide.
    auto tree = SyntaxTree::fromText(R"(
interface HasAck;
    logic req;
    logic ack;
endinterface

interface NoAck;
    logic req;
endinterface

module Reader (interface a[2]);
    initial $display("%b", a[0].ack);
endmodule

module top;
    HasAck has_ack [2] ();
    NoAck no_ack [2] ();

    Reader on_has_ack (.a(has_ack));
    Reader on_no_ack (.a(no_ack));
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::CouldNotResolveHierarchicalPath);
}

TEST_CASE("Modport expressions can use values of enums declared in the interface") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    typedef enum logic [1:0] { A, B } e_t;
    enum logic [1:0] { C, D } c;
    logic [3:0] b;
    modport m(input .x(b[B:0]), input .y(b[D:C]));
endinterface

module top;
    I i();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Member select on an expression of virtual interface type") {
    auto tree = SyntaxTree::fromText(R"(
interface sub_ifc;
    int x;
endinterface

interface ifc;
    int value = 5;
    sub_ifc sub();
    sub_ifc arr[2] ();
    sub_ifc arr2[2][3] ();
    function int f; return value; endfunction
    modport mp(input value);
endinterface

class Cfg;
    virtual ifc vif;
    function virtual ifc get(); return vif; endfunction
endclass

module m;
    ifc inst ();
    virtual ifc h = inst;
    Cfg c;

    function virtual ifc get();
        return inst;
    endfunction

    function virtual ifc.mp getmp();
        return inst;
    endfunction

    function Cfg get_cfg();
        return c;
    endfunction

    int i;
    virtual sub_ifc va[2] = h.arr;
    initial begin
        va = get().arr;
        i = get().arr[0].x;
        i = h.arr[1].x;
        get().arr[1].x = 4;
        i = get().arr2[1][2].x;
        i = get().value;
        i = get().f();
        get().value = 3;
        i = c.get().value;
        i = get_cfg().vif.value;
        i = (h).value;
        i = get().sub.x;
        i = getmp().value;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.empty());
}

TEST_CASE("Member select on an expression of virtual interface type -- errors") {
    auto tree = SyntaxTree::fromText(R"(
interface sub_ifc;
    int x;
endinterface

interface ifc;
    int value = 5;
    int other;
    sub_ifc arr2[2][3] ();
    modport mp(input value);
endinterface

module m;
    ifc inst ();

    function virtual ifc get();
        return inst;
    endfunction

    function virtual ifc.mp getmp();
        return inst;
    endfunction

    int i;
    initial begin
        i = get().foo;
        i = getmp().other;
        i = get().value();
        i = get().arr2[0][1].y;
        i = get().arr2[1].x;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::CouldNotResolveHierarchicalPath);
    CHECK(diags[1].code == diag::InvalidModportAccess);
    CHECK(diags[2].code == diag::ExpressionNotCallable);
    CHECK(diags[3].code == diag::CouldNotResolveHierarchicalPath);
    CHECK(diags[4].code == diag::InvalidMemberAccess);
}

TEST_CASE("Modport selected through a virtual interface value (SVMake FRONT-r6)") {
    auto tree = SyntaxTree::fromText(R"(
interface I(input logic clk);
    logic [7:0] data;
    clocking cb @(posedge clk);
        input data;
    endclocking
    modport mp(input data);
    modport other(output data);
    modport passive(clocking cb);
endinterface

class Ctx;
    virtual I vif;
endclass

module m;
    logic clk;
    I inst(clk);
    virtual I.mp sig_a, sig_b, sig_c, sig_d;
    virtual I.passive pm;
    logic [7:0] r;
    function automatic virtual I.mp pick(virtual I v);
        return v.mp;
    endfunction
    initial begin
        automatic Ctx c = new;
        automatic virtual I tmp = inst;
        c.vif = inst;
        sig_a = tmp;
        sig_b = inst.mp;
        sig_c = tmp.mp;
        sig_d = c.vif.mp;
        pm = tmp.passive;
        r = tmp.mp.data;
        r = c.vif.mp.data;
        r = pm.cb.data;
        sig_a = pick(tmp);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Modport select through a virtual interface value stays strict (FRONT-r6)") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    logic [7:0] data;
    modport mp(input data);
    modport other(output data);
endinterface

module m;
    I inst();
    virtual I tmp = inst;
    virtual I.mp narrowed = inst;
    virtual I.other oth;
    initial begin
        oth = tmp.mp;       // wrong modport: not assignable
        tmp.mp = tmp;       // not an lvalue
        oth = narrowed.mp;  // vif already has a modport: name not found
        oth = tmp.nope;     // unknown member
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    // One error per statement, by CODE; none may be silently accepted.
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::BadAssignment);
    CHECK(diags[1].code == diag::NotAValue);
    CHECK(diags[2].code == diag::InvalidModportAccess);
    CHECK(diags[3].code == diag::CouldNotResolveHierarchicalPath);
}

TEST_CASE("SVMake K-631b: a modport of a NESTED interface selected through a virtual interface") {
    // 4-0 accepted by the tools (round-8 probe modport_vif_nested_r8): `va.sub.rd` is the virtual interface
    // value `va.sub` narrowed to the modport, typed `virtual leaf.rd` (NOT `virtual top_if.rd`).
    auto tree = SyntaxTree::fromText(R"(
interface leaf #(parameter int W = 8);
    logic [W-1:0] v;
    modport rd(input v);
endinterface
interface mid_if;
    leaf sub();
endinterface
interface top_if;
    leaf sub();
    leaf sub2();
    mid_if mid();
    logic d;
    modport mp(input d);
endinterface

module m;
    top_if a();
    leaf solo();
    virtual top_if va = a;
    virtual leaf.rd lr = va.sub.rd;
    virtual leaf.rd l2;
    virtual leaf.rd l3;
    initial begin
        l2 = va.mid.sub.rd;
        l3 = solo.rd;
        l3 = va.sub2.rd;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& top = compilation.getRoot().lookupName<InstanceSymbol>("m");
    auto& lr = top.body.find<VariableSymbol>("lr");
    auto init = lr.getInitializer();
    REQUIRE(init);
    CHECK(init->type->toString() == "leaf#(W=8).rd");
    auto& conv = init->as<ConversionExpression>();
    auto& access = conv.operand().as<MemberAccessExpression>();
    CHECK(access.member.name == "sub");
    CHECK(access.value().type->isVirtualInterface());
}

TEST_CASE("SVMake K-631b: nested modport through a virtual interface -- what stays refused") {
    auto tree = SyntaxTree::fromText(R"(
interface leaf;
    logic [7:0] v;
    modport rd(input v);
    modport wr(output v);
endinterface
interface top_if;
    leaf sub();
    leaf arr[2]();
endinterface

module m;
    top_if a();
    virtual top_if va = a;
    virtual leaf.wr lw;
    virtual leaf.rd lr;
    initial begin
        lw = va.sub.rd;       // wrong modport: not assignable
        va.sub.rd = lr;       // not an lvalue
        lr = va.arr[1].rd;    // an instance-array element: not probed, refused
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::BadAssignment);
    CHECK(diags[1].code == diag::NotAValue);
    CHECK(diags[2].code == diag::NotAValue);
}

// SVMake K-818: the default instances slang creates for a top-level interface-port ARRAY
// (AllowTopLevelIfacePorts) carry their arrayPath like the elements of a declared instance array,
// so each element's hierarchical name has its index: `a[0].x` and `a[1].x`, never `a.x` twice.
TEST_CASE("SVMake K-818: default instances of a top-level interface port array are indexed") {
    auto tree = SyntaxTree::fromText(R"(
interface sub_if;
    logic s;
endinterface
interface pif;
    logic x;
    sub_if sub();
endinterface
module t(pif a[2], pif b[1:0][3:2], pif c);
    logic r1, r2, r3;
    assign r1 = a[1].x;
    assign r2 = b[1][2].sub.s;
    assign r3 = c.x;
endmodule
)");

    CompilationOptions options;
    options.flags |= CompilationFlags::AllowTopLevelIfacePorts;
    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& top = *compilation.getRoot().topInstances[0];
    auto conn = [&](std::string_view name) -> const Symbol& {
        for (auto c : top.getPortConnections()) {
            if (c->port.name == name)
                return *c->getIfaceConn().first;
        }
        FAIL("no connection");
        SLANG_UNREACHABLE;
    };
    auto memberPath = [](const Symbol& inst, std::string_view name) {
        return inst.as<InstanceSymbol>().body.find(name)->getHierarchicalPath();
    };

    auto& a = conn("a").as<InstanceArraySymbol>();
    REQUIRE(a.elements.size() == 2);
    for (uint32_t i = 0; i < 2; i++) {
        auto& elem = a.elements[i]->as<InstanceSymbol>();
        REQUIRE(elem.arrayPath.size() == 1);
        CHECK(elem.arrayPath[0] == i);
    }
    CHECK(memberPath(*a.elements[0], "x") == "a[0].x");
    CHECK(memberPath(*a.elements[1], "x") == "a[1].x");

    // b[1:0][3:2]: elements are stored lowest index first, and a path prints index + lower bound.
    auto& b = conn("b").as<InstanceArraySymbol>();
    REQUIRE(b.elements.size() == 2);
    auto& b1 = b.elements[1]->as<InstanceArraySymbol>();
    auto& b12 = b1.elements[0]->as<InstanceSymbol>();
    REQUIRE(b12.arrayPath.size() == 2);
    CHECK(b12.arrayPath[0] == 1);
    CHECK(b12.arrayPath[1] == 0);
    CHECK(memberPath(b12, "x") == "b[1][2].x");
    CHECK(memberPath(*b.elements[0]->as<InstanceArraySymbol>().elements[1], "x") == "b[0][3].x");
    auto& sub = b12.body.find("sub")->as<InstanceSymbol>();
    CHECK(sub.body.find("s")->getHierarchicalPath() == "b[1][2].sub.s");

    // A scalar port's default instance is unchanged: no arrayPath, named by the port.
    auto& c = conn("c").as<InstanceSymbol>();
    CHECK(c.arrayPath.empty());
    CHECK(memberPath(c, "x") == "c.x");

    // A reference through the port resolves to the element the index names.
    std::vector<std::string> resolved;
    for (auto& assign : top.body.membersOfType<ContinuousAssignSymbol>()) {
        auto& rhs = assign.getAssignment().as<AssignmentExpression>().right();
        resolved.push_back(rhs.getSymbolReference()->getHierarchicalPath());
    }
    REQUIRE(resolved.size() == 3);
    CHECK(resolved[0] == "a[1].x");
    CHECK(resolved[1] == "b[1][2].sub.s");
    CHECK(resolved[2] == "c.x");
}

// SVMake K-4389: the array of default instances made for a top-level interface-port array has the
// port's syntax, which the lookup of a bind target below one of its elements goes by.
TEST_CASE("SVMake K-4389: bind below an element of a top-level interface port array") {
    auto tree = SyntaxTree::fromText(R"(
interface leafi; parameter W = 1; endinterface
interface intf; leafi sub(); endinterface
module top(intf a[2]);
    bind a[0].sub leafi x();
endmodule
)");
    CompilationOptions options;
    options.flags |= CompilationFlags::AllowTopLevelIfacePorts;
    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    compilation.getAllDiagnostics();

    auto conn = compilation.getRoot().lookupName<InterfacePortSymbol>("top.a").getConnection();
    REQUIRE(conn.first);
    CHECK(conn.first->kind == SymbolKind::InstanceArray);
    CHECK(conn.first->getSyntax() != nullptr);
}

// 25.9: the parameters "shall match for an interface and virtual interface to be of the same
// type". The error shows the two types; the note says which parameter, and why a type that reads
// the same on both sides does not match (6.22.1).
TEST_CASE("SVMake K-3045: a note names the parameter that keeps a virtual interface from matching") {
    auto notesOf = [](std::string_view text) {
        auto tree = SyntaxTree::fromText(text);
        Compilation compilation;
        compilation.addSyntaxTree(tree);

        auto& diags = compilation.getAllDiagnostics();
        REQUIRE(diags.size() == 1);
        CHECK(diags[0].code == diag::BadAssignment);

        DiagnosticEngine engine(*compilation.getSourceManager());
        std::string result;
        for (auto& note : diags[0].notes)
            result += engine.formatMessage(note) + "\n";
        return result;
    };

    CHECK(notesOf(R"(
interface bus #(parameter type T = struct packed { logic a; }, parameter int W = 1);
    T s;
endinterface
module top;
    bus b();
    virtual bus vb;
    initial vb = b;
endmodule
)") == "parameter 'T' is a separate type in each instance of 'bus' (6.22.1); a type declared once, "
       "in a package, matches\n");

    // Only the first that differs, and no localparam that follows from it.
    CHECK(notesOf(R"(
interface bus #(parameter int A = 1, localparam int L = A * 2, parameter int B = 2,
                parameter type T = logic);
    T s;
endinterface
module top;
    bus #(1, 5, int) b();
    virtual bus #(1, 2) vb;
    initial vb = b;
endmodule
)") == "parameter 'B' is 5 in the value and 2 in the target type\n");

    CHECK(notesOf(R"(
interface bus #(parameter type T = logic);
    T s;
    modport mp(input s);
endinterface
module top;
    bus #(int) b();
    virtual bus.mp vb;
    initial vb = b.mp;
endmodule
)") == "parameter 'T' is 'int' in the value and 'logic' in the target type\n");

    // The parameters match (the modport does not), or there are none in common.
    CHECK(notesOf(R"(
interface bus #(parameter int W = 1);
    logic s;
    modport mp(input s);
    modport other(output s);
endinterface
module top;
    bus b();
    virtual bus.mp vb;
    initial vb = b.other;
endmodule
)") == "");

    CHECK(notesOf(R"(
interface bus #(parameter int W = 1); endinterface
interface wide #(parameter int W = 2); endinterface
module top;
    wide b();
    virtual bus vb;
    initial vb = b;
endmodule
)") == "");
}

// While a parameter is typed it has no name yet, and the note had nothing to print.
TEST_CASE("SVMake K-4978: a parameter without a name that differs gets no note") {
    auto check = [](std::string_view params, std::string_view value, size_t numNotes) {
        auto tree = SyntaxTree::fromText(fmt::format(R"(
interface hi #({});
    logic s;
endinterface
module t;
    hi #({}) c();
    virtual hi g;
    initial g = c;
endmodule
)",
                                                     params, value));
        Compilation compilation;
        compilation.addSyntaxTree(tree);

        size_t found = 0;
        for (auto& diag : compilation.getAllDiagnostics()) {
            if (diag.code == diag::BadAssignment) {
                found++;
                CHECK(diag.notes.size() == numNotes);
            }
        }
        CHECK(found == 1);
        CHECK(!tree->diagnostics().empty() == (numNotes == 0));
    };

    check("int =16", "4", 0);
    check("type =int", "real", 0);
    check("type =struct packed { logic a; }", "int", 0);
    check("int N=16", "4", 1);
    check("type T=int", "real", 1);
}
