// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT

#include "Test.h"
#include <functional>
#include <set>

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/Expression.h"
#include "slang/ast/symbols/ClassSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/SubroutineSymbols.h"
#include "slang/syntax/AllSyntax.h"

static constexpr const char* PacketClass = R"(
class Packet;
    bit [3:0] command;
    bit [40:0] address;
    bit [4:0] master_id;
    integer time_requested;
    integer time_issued;
    integer status;
    typedef enum { ERR_OVERFLOW = 10, ERR_UNDERFLOW = 1123} PCKT_TYPE;
    const integer buffer_size = 100;
    parameter int bar = 99;

    function new();
        command = 4'd0;
        address = 41'b0;
        master_id = 5'bx;
    endfunction : new

    task clean();
        command = 0; address = 0; master_id = 5'bx;
    endtask

    task issue_request( integer status );
        this.status = status;
    endtask

    function integer current_status();
        current_status = status;
    endfunction
endclass : Packet
)";

TEST_CASE("Basic class") {
    auto tree = SyntaxTree::fromText(PacketClass);

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class handle expression types") {
    Compilation compilation;

    auto& scope = compilation.createScriptScope();
    auto declare = [&](const std::string& source) {
        auto tree = SyntaxTree::fromText(source);
        scope.getCompilation().addSyntaxTree(tree);
        scope.addMembers(tree->root());
    };

    auto typeof = [&](const std::string& source) {
        auto tree = SyntaxTree::fromText(source);
        ASTContext context(scope, LookupLocation::max);
        return Expression::bind(tree->root().as<ExpressionSyntax>(), context).type->toString();
    };

    declare(PacketClass + "\nPacket p;"s);
    CHECK(typeof("p") == "Packet");
    CHECK(typeof("p == p") == "bit");
    CHECK(typeof("p !== p") == "bit");
    CHECK(typeof("(p = null)") == "Packet");
    CHECK(typeof("(p = p)") == "Packet");
    CHECK(typeof("1 ? p : p") == "Packet");
    CHECK(typeof("p.buffer_size") == "integer");
    CHECK(typeof("p.current_status()") == "integer");
    CHECK(typeof("p.clean") == "void");
    CHECK(typeof("p.ERR_OVERFLOW") ==
          "enum{ERR_OVERFLOW=32'sd10,ERR_UNDERFLOW=32'sd1123}Packet::PCKT_TYPE");
    CHECK(typeof("p.bar") == "int");

    declare(R"(
class A; endclass
class B extends A; endclass
class C extends B; endclass

class P extends A; endclass
class Q extends P; endclass
class R extends B; endclass

A ca;
B cb;
C cc;
P cp;
Q cq;
R cr;
)");
    CHECK(typeof("1 ? ca : cb") == "A");
    CHECK(typeof("1 ? cp : cb") == "A");
    CHECK(typeof("1 ? cq : cb") == "A");
    CHECK(typeof("1 ? cr : cb") == "B");

    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class qualifier error checking") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    const static const int i = 4;
    protected local int j;
    const randc int l = 6;

    virtual pure function logic foo1;
    local extern function logic foo2;
    pure function logic foo3;
    pure local function logic foo4;
    virtual static function foo5; endfunction

    pure virtual int m;
    static automatic int n;
    static var static int o;

    const function foo5; endfunction
    static task static foo6; endtask

    static parameter int x = 4;
    import p::*;

    // This should be fine
    pure virtual protected function logic func1;

    // Invalid qualifiers for constructors
    static function new(); endfunction
    virtual function new(); endfunction

    // Qualifiers on out-of-block decl
    static function foo::bar(); endfunction

    // Scoped name for prototype.
    extern function logic foo::baz();

    protected parameter int z = 4;

    pure virtual function new();
endclass

static function C::bar();
endfunction
)");

    auto& diags = tree->diagnostics();
    REQUIRE(diags.size() == 22);
    CHECK(diags[0].code == diag::DuplicateQualifier);
    CHECK(diags[1].code == diag::QualifierConflict);
    CHECK(diags[2].code == diag::QualifierConflict);
    CHECK(diags[3].code == diag::QualifierNotFirst);
    CHECK(diags[4].code == diag::QualifierNotFirst);
    CHECK(diags[5].code == diag::PureRequiresVirtual);
    CHECK(diags[6].code == diag::PureRequiresVirtual);
    CHECK(diags[7].code == diag::QualifierConflict);
    CHECK(diags[8].code == diag::InvalidPropertyQualifier);
    CHECK(diags[9].code == diag::QualifierConflict);
    CHECK(diags[10].code == diag::DuplicateQualifier);
    CHECK(diags[11].code == diag::InvalidMethodQualifier);
    CHECK(diags[12].code == diag::MethodStaticLifetime);
    CHECK(diags[13].code == diag::InvalidQualifierForMember);
    CHECK(diags[14].code == diag::PackageImportInClass);
    CHECK(diags[15].code == diag::InvalidQualifierForConstructor);
    CHECK(diags[16].code == diag::InvalidQualifierForConstructor);
    CHECK(diags[17].code == diag::QualifiersOnOutOfBlock);
    CHECK(diags[18].code == diag::SubroutinePrototypeScoped);
    CHECK(diags[19].code == diag::InvalidQualifierForMember);
    CHECK(diags[20].code == diag::InvalidQualifierForConstructor);
    CHECK(diags[21].code == diag::QualifiersOnOutOfBlock);
}

TEST_CASE("Out of order pure / extern qualifiers can be downgraded") {
    auto tree = SyntaxTree::fromText(R"(
virtual class C;
    protected pure virtual function void run();
    protected extern function void foo();
endclass

function void C::foo();
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::QualifierNotFirst);
    CHECK(diags[1].code == diag::QualifierNotFirst);

    auto& C = compilation.getRoot().compilationUnits[0]->lookupName<ClassType>("C");
    auto& run = C.find<SubroutineSymbol>("run");
    CHECK(run.flags.has(MethodFlags::Pure));
    CHECK(run.visibility == Visibility::Protected);
}

TEST_CASE("Invalid rand qualifiers on methods don't crash") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    randc task t(); endtask
    rand function void f(); endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidMethodQualifier);
    CHECK(diags[1].code == diag::InvalidMethodQualifier);
}

TEST_CASE("Class typedefs") {
    auto tree = SyntaxTree::fromText(R"(
typedef class C;
module m;
    C c;
    initial c.baz = 1;
endmodule

class C;
    int baz;

    local typedef foo;
    protected typedef bar;

    typedef int foo;        // error, visibility must match
    protected typedef int bar;
endclass

class D;
endclass

typedef class D;
typedef class D;
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ForwardTypedefVisibility);
}

TEST_CASE("Class instances") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int foo = 4;
    function void frob(int i);
        foo += i;
    endfunction
endclass

module m;
    initial begin
        automatic C c = new;
        c.foo = 5;
        c.frob(3);
        c = new;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Classes disallowed in constant contexts") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int foo = 4;
    function int frob(int i);
        return i + foo;
    endfunction

    parameter int p = 4;
    enum { ASDF = 5 } asdf;
endclass

module m;
    localparam C c1 = null;
    localparam int i = c1.foo;
    localparam int j = c1.frob(3);
    localparam int k = c1.p;
    localparam int l = c1.ASDF;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 3);
    for (int i = 0; i < 3; i++) {
        CHECK(diags[i].code == diag::ConstEvalClassType);
    }
}

TEST_CASE("Class constructor calls") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    function new(int i, real j); endfunction
endclass

class D;
endclass

module m;
    C c1 = new (3, 4.2);
    C c2 = new;
    D d1 = new (1);

    D d2 = D::new;
    C c3 = C::new(3, 0.42);

    typedef int I;

    D d3 = E::new();
    C c4 = c1::new();
    C c5 = I::new();

    int i = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::TooFewArguments);
    CHECK(diags[1].code == diag::TooManyArguments);
    CHECK(diags[2].code == diag::UndeclaredIdentifier);
    CHECK(diags[3].code == diag::NotAClass);
    CHECK(diags[4].code == diag::NotAClass);
    CHECK(diags[5].code == diag::NewClassTarget);
}

TEST_CASE("Copy class expressions") {
    auto tree = SyntaxTree::fromText(R"(
class C;
endclass

module m;
    C c1 = new;
    C c2 = new c1;
    C c3 = new 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::CopyClassTarget);
}

TEST_CASE("Generic class names") {
    auto tree = SyntaxTree::fromText(R"(
class C #(int p = 1);
    function void foo();
        int k = C::p;
    endfunction
endclass

class D #(int q = 2, int r);
    int asdf;
    function void bar();
        D::asdf = r;
    endfunction
endclass

class E #(int s);
    int asdf = foo;
endclass

class F #(int t);
    int asdf = foo;

    function void baz();
        this.asdf = 1;
    endfunction
endclass

module m;
    C c1 = new;  // default specialization
    C #(4) c2 = new;

    D d1 = new; // error, no default

    typedef int Int;
    Int #(4) i1; // error, not a class

    localparam int p1 = C::p; // error
    localparam int p2 = C#()::p;
    localparam int p3 = D#(.r(5))::r;

    E #(5) e1;
    E #(6) e2;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& m = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    CHECK(m.find<ParameterSymbol>("p2").getValue().integer() == 1);
    CHECK(m.find<ParameterSymbol>("p3").getValue().integer() == 5);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
    CHECK(diags[2].code == diag::NoDefaultSpecialization);
    CHECK(diags[3].code == diag::NotAGenericClass);
    CHECK(diags[4].code == diag::GenericClassScopeResolution);
}

TEST_CASE("Empty parameter assignment for non-generic class can be downgraded") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    typedef int T;
endclass

typedef int I;

module m;
    C #() c1;
    C #()::T t;
    C #(1) c2;
    I #() i;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& m = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    CHECK(m.find<VariableSymbol>("c1").getType().toString() == "C");
    CHECK(m.find<VariableSymbol>("t").getType().getCanonicalType().toString() == "int");

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::EmptyClassParamAssignment);
    CHECK(diags[1].code == diag::EmptyClassParamAssignment);
    CHECK(diags[2].code == diag::NotAGenericClass);
    CHECK(diags[3].code == diag::NotAGenericClass);
}

TEST_CASE("Generic class scope resolution without parameters can be downgraded") {
    auto tree = SyntaxTree::fromText(R"(
class helper #(type T = int, int P = 3);
    static function int run();
        return P;
    endfunction
endclass

class D #(int r);
    localparam int q = r;
endclass

module top;
    localparam int p1 = helper::run();
    localparam int p2 = helper::P;
    localparam int p3 = D::q;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& m = compilation.getRoot().lookupName<InstanceSymbol>("top").body;
    CHECK(m.find<ParameterSymbol>("p1").getValue().integer() == 3);
    CHECK(m.find<ParameterSymbol>("p2").getValue().integer() == 3);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::GenericClassScopeResolution);
    CHECK(diags[1].code == diag::GenericClassScopeResolution);
    CHECK(diags[2].code == diag::NoDefaultSpecialization);
}

TEST_CASE("Generic class typedefs") {
    auto tree = SyntaxTree::fromText(R"(
typedef class C;
module m;
    typedef C TC;
    localparam type TD = C;

    TC c1 = new;
    TD d1 = new;

    localparam int p1 = TC::p;
    localparam int p2 = TD::p;
endmodule

class C #(int p = 1);
endclass

class D #(int p = 1);
endclass

typedef class D;
typedef class D;
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Nested classes") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    static int asdf;
    static function void bar;
    endfunction

    class N;
        localparam int foo = 4;
        static int baz = asdf + 1;

        function void func;
            if (1) begin : block
                bar();
            end
        endfunction
    endclass
endclass

localparam int j = C::N::foo;

module m;
    C::N n = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Static class lookups") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int asdf;
    function void bar;
    endfunction

    static int foo = asdf;
    static function void baz;
        if (1) begin : block
            bar();
        end
    endfunction

    class N;
        static int baz = asdf + 1;
        function void func;
            if (1) begin : block
                bar();
            end
        endfunction
    endclass
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::NonStaticClassProperty);
    CHECK(diags[1].code == diag::NonStaticClassMethod);
    CHECK(diags[2].code == diag::NestedNonStaticClassProperty);
    CHECK(diags[3].code == diag::NestedNonStaticClassMethod);
}

TEST_CASE("Out-of-block declarations") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int i;
    static int j;
    extern function int foo(int bar, int baz = 1);
endclass

class D;
    extern static function real foo;
endclass

localparam int k = 5;

function int C::foo(int bar, int baz = 1);
    i = j + k + bar + baz;
endfunction

function real D::foo;
endfunction

class G #(type T);
    extern function T foo;
endclass

function G::T G::foo;
    return 0;
endfunction

class H #(int p);
    extern function int foo;
endclass

function int H::foo;
endfunction

module m;
    G #(real) g1;
    G #(int) g2 = new();

    int i = g2.foo();
    real r = D::foo();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Out-of-block error cases") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    extern function int f1(int bar, int baz);
    extern function int f2(int bar, int baz);
    extern function int f3(int bar, int baz);
    extern function int f4(int bar, int baz);
    extern function int f5(int bar);
    extern function int f6(int bar = 1 + 1);
    extern function int f7(int bar = 1 + 1 + 2);
    extern function int f8(output logic bar);
    extern function int f9(logic bar);
endclass

function real C::f1;
endfunction

function int C::f2;
endfunction

function int C::f3(int bar, int boz);
endfunction

function int C::f4(int bar, real baz);
endfunction

function int C::f5(int bar = 1);
endfunction

function int C::f6(int bar = 2);
endfunction

function int C::f7(int bar = 1 + 1 + 3);
endfunction

typedef int T;
class D;
    extern function void f(T x);
    typedef real T;
endclass
function void D::f(T x);
endfunction

function int E::f;
endfunction

class E;
    extern function int f;
endclass

class F;
    localparam type T = real;
    extern function T f;
endclass

function T F::f;
endfunction

function int asdf::foo;
endfunction

function int T::foo;
endfunction

function int F::baz;
endfunction

function int C::f8(logic bar);
endfunction

task C::f9(logic bar);
endtask
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 15);
    CHECK(diags[0].code == diag::MethodReturnMismatch);
    CHECK(diags[1].code == diag::MethodKindMismatch);
    CHECK(diags[2].code == diag::MethodArgCountMismatch);
    CHECK(diags[3].code == diag::MethodArgNameMismatch);
    CHECK(diags[4].code == diag::MethodArgTypeMismatch);
    CHECK(diags[5].code == diag::MethodArgNoDefault);
    CHECK(diags[6].code == diag::MethodArgDefaultMismatch);
    CHECK(diags[7].code == diag::MethodArgDefaultMismatch);
    CHECK(diags[8].code == diag::MethodArgTypeMismatch);
    CHECK(diags[9].code == diag::MemberDefinitionBeforeClass);
    CHECK(diags[10].code == diag::MethodReturnTypeScoped);
    CHECK(diags[11].code == diag::UndeclaredIdentifier);
    CHECK(diags[12].code == diag::NotAClass);
    CHECK(diags[13].code == diag::NoDeclInClass);
    CHECK(diags[14].code == diag::MethodArgDirectionMismatch);
}

TEST_CASE("Out-of-block default values that need conversion to the argument type") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int x;
    extern function void f1(byte bar = 1);
    extern function void f2(int bar = $bits(x));
    extern function void f3(real bar = 1);
    extern function void f4(byte bar = 1);
endclass

function void C::f1(byte bar = 2);
endfunction

function void C::f2(int bar = 32);
endfunction

function void C::f3(real bar = 1);
endfunction

function void C::f4(byte bar = 1);
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::MethodArgDefaultMismatch);
    CHECK(diags[1].code == diag::MethodArgDefaultMismatch);
}

TEST_CASE("Out-of-block default value") {
    auto tree = SyntaxTree::fromText(R"(
localparam int k = 1;
class C;
    extern function int f1(int bar = k);
    localparam int k = 2;
endclass

function int C::f1(int bar);
    return bar;
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& C = compilation.getRoot().compilationUnits[0]->lookupName<ClassType>("C");
    auto& f1 = C.find<SubroutineSymbol>("f1");
    auto init = f1.getArguments()[0]->getDefaultValue();
    REQUIRE(init);

    EvalContext ctx(ASTContext(compilation.getRoot(), LookupLocation::max));
    CHECK(init->eval(ctx).integer() == 1);
}

TEST_CASE("Extern constructor prototype with defaulted super args") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class B;
    int a;
    function new(int a = 1);
        this.a = a;
    endfunction
endclass

class C extends B;
    int b;
    extern function new(int b, default);
endclass

function C::new(int b, default);
    this.b = b;
endfunction

module top;
    C c;
    initial c = new(2, 3);
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& c = compilation.getRoot().compilationUnits[0]->find("C")->as<ClassType>();
    auto ctor = c.getConstructor();
    REQUIRE(ctor);
    CHECK(ctor->getArguments().size() == 2);

    auto protos = c.membersOfType<MethodPrototypeSymbol>();
    REQUIRE(protos.begin() != protos.end());
    CHECK(protos.begin()->getArguments().size() == 2);
}

TEST_CASE("Defaulted super arg name clash is reported at the derived arg") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class Base;
    function new(int name); endfunction
endclass
class N1 extends Base;
    function new(int name, default); endfunction
endclass

module m;
    N1 n = new(1, 2);
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::Redefinition);

    auto& sm = *compilation.getSourceManager();
    CHECK(sm.getLineNumber(diags[0].location) == 6);
    REQUIRE(diags[0].notes.size() == 1);
    CHECK(sm.getLineNumber(diags[0].notes[0].location) == 3);
}

TEST_CASE("This handle in extern method default arg") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    int a = 1;
    extern function void disp(int x = this.a);
endclass

function void A::disp(int x = this.a);
    $display("x = %0d", x);
endfunction

module test;
    initial begin
        automatic A a = new();
        a.disp();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("This handle errors") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int asdf;
    static function f;
        this.asdf = 1;
    endfunction

    function int g;
        this = new;
    endfunction
endclass

module m;
    initial this.foo = 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::InvalidThisHandle);
    CHECK(diags[1].code == diag::AssignmentToConstVar);
    CHECK(diags[2].code == diag::InvalidThisHandle);
}

TEST_CASE("Super handle errors") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    function new(int i); endfunction
endclass

class B extends A;
    function int g;
        super = new;
        return super.foo;
    endfunction

    function new;
        super.new(4);
    endfunction
endclass

class C;
    function void g;
        super.bar = 1;
        this.super.new();
    endfunction
endclass

module m;
    initial super.foo = 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::ExpectedToken);
    CHECK(diags[1].code == diag::UnknownClassMember);
    CHECK(diags[2].code == diag::SuperNoBase);
    CHECK(diags[3].code == diag::SuperNoBase);
    CHECK(diags[4].code == diag::InvalidSuperNew);
    CHECK(diags[5].code == diag::SuperOutsideClass);
}

TEST_CASE("super.new error checking") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    function new(int i); endfunction
endclass

class B extends A;
endclass

class C extends A(5); // ok
endclass

class D extends A(5);
    function new;
        super.new(5);
    endfunction
endclass

class E extends C(5);
endclass

class F extends A;
    function new;
        int i = 4;
        super.new(i);
        i++;
    endfunction
endclass

class G extends C();
    function new(int i = 4);
    endfunction
endclass

class H extends G;
endclass

module m;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::BaseConstructorNotCalled);
    CHECK(diags[1].code == diag::BaseConstructorDuplicate);
    CHECK(diags[2].code == diag::TooManyArguments);
}

TEST_CASE("Inheritance") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    integer i = 1;
    integer j = 2;
    function integer f();
        f = i;
    endfunction
endclass

class B extends A;
    integer i = 2;
    function void f();
        i = j;
        super.i = super.j;
        j = super.f();
        j = this.super.f();
    endfunction
endclass

class C extends B;
    function void g();
        f();
        i = j + C::j + A::f();
    endfunction
endclass

module m;
    A a = new;
    A b1 = B::new;
    B b2 = new;
    C c = new;
    integer i = b1.f();
    initial begin
        b2.f();
        a = b2;
        c.i = c.j;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Access visibility") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    local int i;
    protected int j;
    local function void bar; endfunction

    class P;
        static int pub;
    endclass
    protected typedef P PT;
endclass

class B extends A;
    static local function void frob; endfunction
    extern function logic foo;

    class N;
        function baz(B b);
            b.i = 1;
            b.j = 2;
            frob();
            bor(); // should not typo correct to an inaccessible function
        endfunction
    endclass
endclass

function B::foo;
    i = 1;
    j = 2;
    bar();
endfunction

module m;
    B b;
    initial b.bar();
    initial b.j = 2;

    int x = A::P::pub; // ok
    int y = A::PT::pub; // local typedef
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 7);
    CHECK(diags[0].code == diag::LocalMemberAccess);
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
    CHECK(diags[2].code == diag::LocalMemberAccess);
    CHECK(diags[3].code == diag::LocalMemberAccess);
    CHECK(diags[4].code == diag::LocalMemberAccess);
    CHECK(diags[5].code == diag::ProtectedMemberAccess);
    CHECK(diags[6].code == diag::ProtectedMemberAccess);
}

TEST_CASE("Local member access through a scoped name reported once") {
    auto tree = SyntaxTree::fromText(R"(
class Base;
    static local int sl;
    local typedef int T;
endclass
module m;
    int x;
    initial x = Base::sl;
    Base::T t;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::LocalMemberAccess);
    CHECK(diags[1].code == diag::LocalMemberAccess);
}

TEST_CASE("Process objects cannot be created with new") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    process p = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::NewProcessClass);
}

TEST_CASE("Constructor access visibility") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    local function new;
    endfunction

    class P;
        function bar;
            A a = new;
        endfunction
    endclass
endclass

class B extends A;
    function new;
    endfunction
endclass

class C extends A;
endclass

class D extends A;
    function new;
        super.new();
    endfunction
endclass

class E extends A();
endclass

class F;
    protected function new;
    endfunction
endclass

module m;
    A a = A::new;
    F f = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::InvalidConstructorAccess);
    CHECK(diags[1].code == diag::InvalidConstructorAccess);
    CHECK(diags[2].code == diag::InvalidConstructorAccess);
    CHECK(diags[3].code == diag::InvalidConstructorAccess);
    CHECK(diags[4].code == diag::InvalidConstructorAccess);
    CHECK(diags[5].code == diag::InvalidConstructorAccess);
}

TEST_CASE("Constant class properties") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    static const int i; // initializer required
    const int j = 1; // ok
    const int k; // ok

    function new;
        j = 2; // bad
        k = 2; // ok
    endfunction

    function void bar;
        k = 3; //bad
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::StaticConstNoInitializer);
    CHECK(diags[1].code == diag::AssignmentToConstVar);
    CHECK(diags[2].code == diag::AssignmentToConstVar);
}

TEST_CASE("Virtual method checking") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    virtual function int foo(int a, int b = 1); endfunction
    virtual function void bar(int a); endfunction
endclass

class B extends A;
endclass

class C extends B;
    function real foo(int a, int b); endfunction
endclass

class D extends B;
    function int foo(int b, int c); endfunction
endclass

class E extends B;
    function int foo(int a, int b, int c); endfunction
endclass

class F extends B;
    function int foo(int a, int b); endfunction
endclass

class G extends A;
    function void bar(int a = 1); endfunction
endclass

class H extends A;
    function void bar(real a); endfunction
endclass

class I extends A;
    function void bar(output int a); endfunction
endclass

class J extends A;
    task bar(int a); endtask
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 8);
    CHECK(diags[0].code == diag::VirtualReturnMismatch);
    CHECK(diags[1].code == diag::VirtualArgNameMismatch);
    CHECK(diags[2].code == diag::VirtualArgCountMismatch);
    CHECK(diags[3].code == diag::VirtualArgNoDerivedDefault);
    CHECK(diags[4].code == diag::VirtualArgNoParentDefault);
    CHECK(diags[5].code == diag::VirtualArgTypeMismatch);
    CHECK(diags[6].code == diag::VirtualArgDirectionMismatch);
    CHECK(diags[7].code == diag::VirtualKindMismatch);
}

TEST_CASE("Virtual method with derived return type") {
    auto tree = SyntaxTree::fromText(R"(
typedef int T;

class C;
    virtual function C some_method(int a); endfunction
endclass

class D extends C;
    virtual function D some_method(T a); endfunction
endclass

class E #(type Y = logic) extends C;
    virtual function D some_method(Y a); endfunction
endclass

module m;
    E #() v1;
    E #(int) v2;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::VirtualArgTypeMismatch);
}

TEST_CASE("Virtual class errors") {
    auto tree = SyntaxTree::fromText(R"(
virtual class C;
endclass

module m;
    C c1;
    C c2 = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::NewVirtualClass);
}

TEST_CASE("Pure virtual methods") {
    auto tree = SyntaxTree::fromText(R"(
virtual class C;
    pure virtual function int foo(int a, real b = 1.1);
endclass

module m;
    C c1;
    initial begin
        automatic int i = c1.foo(3);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Pure virtual method errors") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    pure virtual function int foo();
endclass

virtual class C;
    pure virtual function int foo(int a, real b = 1.1);
endclass

function int C::foo(int a, real b = 1.1);
endfunction

virtual class D extends C;
endclass

class E extends D;
    function int foo(int a, real b = 1.1); endfunction
endclass

class F extends D;
endclass

module m;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::PureInAbstract);
    CHECK(diags[1].code == diag::BodyForPure);
    CHECK(diags[2].code == diag::InheritFromAbstract);
}

TEST_CASE("Pure virtual method calls through super or a superclass scope") {
    auto tree = SyntaxTree::fromText(R"(
virtual class Base;
    pure virtual function int f();
    pure virtual task t();
    function int own; return Base::f(); endfunction
endclass

virtual class Mid extends Base;
    function int viaSuper; return super.f(); endfunction
    function int viaScope; return Base::f(); endfunction
    function int viaThisSuper; return this.super.f(); endfunction
    task viaSuperTask; super.t(); endtask
    function int ownInherited; return Mid::f(); endfunction
    function int unqualified; return f(); endfunction
    function int viaThis; return this.f(); endfunction
endclass

class Leaf extends Mid;
    virtual function int f; return Base::f(); endfunction
    virtual task t; endtask
endclass

class Body;
    virtual function int g; return 1; endfunction
endclass

virtual class Restated extends Body;
    pure virtual function int g;
endclass

class Restating extends Restated;
    virtual function int g; return Restated::g() + Body::g(); endfunction
endclass

virtual class G #(int P = 1);
    pure virtual function int f();
    function int own; return G::f(); endfunction
endclass

class Spec extends G #(2);
    virtual function int f; return G#(2)::f(); endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    std::string result = "\n" + report(diags);
    CHECK(result == R"(
source:9:35: warning: cannot call pure virtual method 'f' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    function int viaSuper; return super.f(); endfunction
                                  ^~~~~~~~~
source:10:35: warning: cannot call pure virtual method 'f' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    function int viaScope; return Base::f(); endfunction
                                  ^~~~~~~~~
source:11:39: warning: cannot call pure virtual method 'f' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    function int viaThisSuper; return this.super.f(); endfunction
                                      ^~~~~~~~~~~~~~
source:12:24: warning: cannot call pure virtual method 't' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    task viaSuperTask; super.t(); endtask
                       ^~~~~~~~~
source:19:36: warning: cannot call pure virtual method 'f' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    virtual function int f; return Base::f(); endfunction
                                   ^~~~~~~~~
source:32:36: warning: cannot call pure virtual method 'g' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    virtual function int g; return Restated::g() + Body::g(); endfunction
                                   ^~~~~~~~~~~~~
source:41:36: warning: cannot call pure virtual method 'f' through 'super' or a class scope [-Wqualified-pure-virtual-call]
    virtual function int f; return G#(2)::f(); endfunction
                                   ^~~~~~~~~~
)");
}

TEST_CASE("Polymorphism example") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    virtual function void foo(); endfunction
endclass

class B extends A;
    function void foo(); endfunction
endclass

class C extends A;
    function void foo(); endfunction
endclass

module m;
    initial begin
        automatic A a[10];
        automatic B b = new;
        automatic C c = new;
        a[0] = b;
        a[1] = c;
        a[0].foo();
        a[1].foo();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Uninstantiated generic class error") {
    auto tree = SyntaxTree::fromText(R"(
class A;
endclass

class B #(type DT=int) extends A;
  localparam Max_int = {$bits(DT) - 1{1'b1}};
  localparam Min_int = {$bits(int) - $bits(DT){1'b1}};
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Protected member access") {
    auto tree = SyntaxTree::fromText(R"(
module top();
    class A;
        local int a_loc = 21;
        protected int a_prot = 22;
        int a = 23;
    endclass

    class B extends A;
        local int b_loc = 31;
        protected int b_prot = 32;
        int b = 33;
        function void fun();
            $display(b_prot);
        endfunction
    endclass

    B b;
    initial begin
        b = new;
        $display(b.b);
        b.fun();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface class qualifier error checking") {
    auto tree = SyntaxTree::fromText(R"(
interface class C;
    const int i = 4;
    class D; endclass
    interface class E; endclass

    local typedef int int_t;
    pure virtual protected function logic foo;

    function int bar(); endfunction
endclass
)");

    auto& diags = tree->diagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::NotAllowedInIfaceClass);
    CHECK(diags[1].code == diag::NotAllowedInIfaceClass);
    CHECK(diags[2].code == diag::NestedIface);
    CHECK(diags[3].code == diag::InvalidQualifierForIfaceMember);
    CHECK(diags[4].code == diag::InvalidQualifierForIfaceMember);
    CHECK(diags[5].code == diag::IfaceMethodPure);
}

TEST_CASE("Interface class basics") {
    auto tree = SyntaxTree::fromText(R"(
interface class I;
    pure virtual function void foo;
endclass

class A implements I;
    virtual function void foo; endfunction
endclass

module m;
    initial begin
        automatic A a = new;
        automatic I i = a;
        i.foo();
    end
endmodule

interface class PutImp#(type PUT_T = logic);
    pure virtual function void put(PUT_T a);
endclass

interface class GetImp#(type GET_T = logic);
    pure virtual function GET_T get();
endclass

class Fifo#(type T = logic) implements PutImp#(T), GetImp#(T);
    T myFifo [$:DEPTH-1];
    virtual function void put(T a);
        myFifo.push_back(a);
    endfunction
    virtual function T get();
        get = myFifo.pop_front();
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface class compatibility through abstract base class") {
    auto tree = SyntaxTree::fromText(R"(
interface class FullInterface;
    pure virtual function bit funcA();
    pure virtual function bit funcB();
endclass

virtual class PartialImpl implements FullInterface;
    virtual function bit funcA();
        return 1;
    endfunction
    pure virtual function bit funcB();
endclass

class CompleteImpl extends PartialImpl;
    virtual function bit funcB();
        return 1;
    endfunction
endclass

module test;
    FullInterface fi;
    CompleteImpl ci;
    initial begin
        ci = new();
        fi = ci;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface class errors") {
    auto tree = SyntaxTree::fromText(R"(
interface class I;
endclass

class A extends I;
endclass

class B implements A;
endclass

interface class J extends A;
endclass

module m;
    initial begin
        automatic I i = new;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::ExtendIfaceFromClass);
    CHECK(diags[1].code == diag::ImplementNonIface);
    CHECK(diags[2].code == diag::ExtendClassFromIface);
    CHECK(diags[3].code == diag::NewInterfaceClass);
}

TEST_CASE("Interface class name conflicts") {
    auto tree = SyntaxTree::fromText(R"(
interface class ABase;
    pure virtual function bit foo;
endclass

interface class A extends ABase;
    parameter type T1 = int;
    pure virtual function bit foo;
endclass

interface class B extends A;
    parameter int P1 = 1;
    pure virtual function bit foo;
endclass

interface class C;
    parameter type T1 = logic;
    parameter int P2 = 1;
    pure virtual function bit foo;
    pure virtual function logic bar;
endclass

interface class D extends A;
    parameter int P1 = 2;
    parameter int P2 = 1;
    pure virtual function logic foo;
endclass

interface class E extends B;
    pure virtual function logic bar;
    pure virtual function logic baz;
endclass

interface class F extends B;
    pure virtual function bit foo;
endclass

interface class G extends A, B, C, D, E, F;
    parameter int P2 = 3;
    pure virtual function logic bar;

    parameter int baz = 1;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::VirtualReturnMismatch);
    CHECK(diags[1].code == diag::IfaceNameConflict);
    CHECK(diags[2].code == diag::IfaceNameConflict);
    CHECK(diags[3].code == diag::IfaceNameConflict);
    CHECK(diags[4].code == diag::IfaceMethodHidden);
}

TEST_CASE("Interface class name conflict with inherited enum value") {
    auto tree = SyntaxTree::fromText(R"(
interface class IntfBase #(type T = int);
    typedef enum { A } e_t;
    pure virtual function enum { B } f();
endclass

interface class IntfExt1 extends IntfBase#(bit);
endclass

interface class IntfExt2 extends IntfBase#(logic);
endclass

interface class IntfFinal extends IntfExt1, IntfExt2;
    typedef int T;
    typedef int e_t;
    pure virtual function int f();
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::IfaceNameConflict);
    CHECK(std::get<std::string>(diags[0].args[2]) == "IntfBase");
    CHECK(diags[1].code == diag::IfaceNameConflict);
    CHECK(std::get<std::string>(diags[1].args[2]) == "IntfBase");
    CHECK(diags[2].code == diag::VirtualReturnMismatch);
}

TEST_CASE("Interface class redeclaring pre_randomize") {
    auto tree = SyntaxTree::fromText(R"(
interface class A;
    pure virtual function void pre_randomize();
endclass

interface class B extends A;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // Only the bad override is reported, not a follow-on error in B
    // against its built-in method.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InvalidRandomizeOverride);
    CHECK(diags[0].location.valid());
}

TEST_CASE("Interface class diamond with generics") {
    auto tree = SyntaxTree::fromText(R"(
interface class IntfBase #(type T = int);
    pure virtual function bit funcBase();
endclass

interface class IntfExt1 extends IntfBase#(bit);
    pure virtual function bit funcExt1();
endclass

interface class IntfExt2 extends IntfBase#(logic);
    pure virtual function bit funcExt2();
endclass

interface class IntfFinal extends IntfExt1, IntfExt2;
    typedef bit T; // Override the conflicting identifier name
    pure virtual function bit funcBase();
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface class partial implementation") {
    auto tree = SyntaxTree::fromText(R"(
interface class IntfClass;
    pure virtual function bit funcA();
    pure virtual function bit funcB();
endclass

virtual class ClassA implements IntfClass;
    virtual function bit funcA();
        return (1);
    endfunction
    pure virtual function bit funcB();
endclass

class ClassB extends ClassA;
    virtual function bit funcB();
        return (1);
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface class impl errors") {
    auto tree = SyntaxTree::fromText(R"(
interface class A;
    pure virtual function void foo;
endclass

interface class B extends A;
endclass

class C implements B;
    function void foo; endfunction
endclass

class D implements B;
    virtual function void foo(int i); endfunction
endclass

virtual class E implements B;
    pure virtual function void foo;
endclass

class F;
    virtual function void foo; endfunction
endclass

class G extends F implements B;
endclass

class H implements B;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::IfaceMethodNotVirtual);
    CHECK(diags[1].code == diag::VirtualArgCountMismatch);
    CHECK(diags[2].code == diag::IfaceMethodNoImpl);
}

TEST_CASE("Interface class forward decl") {
    auto tree = SyntaxTree::fromText(R"(
typedef A;
typedef interface class A;
typedef interface class B;
typedef interface class C;

module m;
    A a;
    B b;
    C c;
endmodule

interface class A;
endclass

interface class B #(parameter int i = 4);
endclass

typedef B#(4) C;
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Interface class type usage restrictions") {
    auto tree = SyntaxTree::fromText(R"(
interface class PutImp;
endclass

class Fifo1 #(type T = PutImp) implements T;
endclass

virtual class Fifo2 #(type T = PutImp) implements T;
endclass

interface class Fifo3 #(type T = PutImp) extends T;
endclass

typedef interface class IntfD;
class ClassB implements IntfD #(bit);
    virtual function bit[1:0] funcD();
    endfunction
endclass : ClassB

interface class IntfD #(type T1 = logic);
    typedef T1[1:0] T2;
    pure virtual function T2 funcD();
endclass : IntfD
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::IfaceExtendTypeParam);
    CHECK(diags[1].code == diag::IfaceExtendTypeParam);
    CHECK(diags[2].code == diag::IfaceExtendTypeParam);
    CHECK(diags[3].code == diag::IfaceExtendIncomplete);
}

TEST_CASE("Class resolution -- incomplete typedef") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    typedef C;
    C::T x; // illegal
    typedef C::T c_t; // legal
    c_t y;
    class C;
        typedef int T;
    endclass
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ScopeIncompleteTypedef);
}

TEST_CASE("bitstreams of classes") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    logic [22:0] i;
    struct { logic l; byte b; } j;
endclass

interface class B;
endclass

class C;
    int foo[];
endclass

class D;
    event e;
endclass

localparam int ab = $bits(A);
localparam int bb = $bits(B);
localparam int cb = $bits(C);

module m;
    A a;
    B b;
    C c;
    D d;
    logic signed [ab:1] bits;

    initial begin
        bits = int'(a);
        bits = int'(b);
        bits = int'(c);
        bits = int'(d);
        d = D'(bits);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& a = compilation.getRoot().compilationUnits[0]->find<ParameterSymbol>("ab");
    CHECK(a.getValue().integer() == 32);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::BitsNotBitstream);
    CHECK(diags[1].code == diag::QueryOnDynamicType);
    CHECK(diags[2].code == diag::BadConversion);
    CHECK(diags[3].code == diag::BadConversion);
    CHECK(diags[4].code == diag::BadConversion);
}

TEST_CASE("Class lookup from package") {
    auto tree = SyntaxTree::fromText(R"(
package Package;
    interface class Bar #(parameter A, B); endclass
endpackage

class Foo implements Package::Bar#(1, 2); endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Specialization within specialization") {
    auto tree = SyntaxTree::fromText(R"(
class D #(parameter type T);
    T t = 1;
endclass

class C #(parameter type T);
    T t = 1;
    typedef logic bad_t[3];
    function void foo;
        C #(real) c2;
        D #(bad_t) d1;
    endfunction
endclass

module m;
    C #(int) c1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadAssignment);
}

TEST_CASE("Inherit with out-of-band constructor") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    extern function new(int i);
endclass

class B extends A;
    function new;
    endfunction
endclass

function A::new(int i);
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BaseConstructorNotCalled);
}

TEST_CASE("Virtualness from out-of-band override") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    extern virtual function void foo;
endclass

class B extends A;
    extern function void foo;
endclass

class C extends B;
    function void foo(int i); endfunction
endclass

class D extends B;
    extern function void foo(int i);
endclass

function void A::foo; endfunction
function void B::foo; endfunction
function void D::foo(int i); endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::VirtualArgCountMismatch);
    CHECK(diags[1].code == diag::VirtualArgCountMismatch);
}

TEST_CASE("Specialization inside block scope -- regression") {
    auto tree = SyntaxTree::fromText(R"(
class A #(parameter int i);
    static function int bar; return i; endfunction
endclass

class B;
    localparam int i = 1;
    static function int foo;
        return A #(i)::bar();
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Method arg with default that refers to other arg") {
    auto tree = SyntaxTree::fromText(R"(
class A #(parameter int i);
    function void foo(int a, int b = a + 1);
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Return within constructor") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    function new;
        return;
    endfunction
endclass

class B;
    extern function new;
endclass

function B::new;
    return;
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Rand qualifiers") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int a;
    randc int b[3];
    randc A c;
    rand real r;

    struct { rand int i; randc logic j; } asdf;
endclass

module m;
    struct packed { rand int i; } a;
    union { rand int i; } b;
    struct { rand real i; } c;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::InvalidRandType);
    CHECK(diags[1].code == diag::InvalidRandType);
    CHECK(diags[2].code == diag::RandOnPackedMember);
    CHECK(diags[3].code == diag::RandOnUnionMember);
    CHECK(diags[4].code == diag::InvalidRandType);
}

TEST_CASE("Built-in class methods") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    constraint c { 1; }
    function void foo;
        c.constraint_mode(1);
    endfunction

    rand int i;
    struct { rand int i; } asdf[3];
endclass

class B;
    virtual function int randomize(); endfunction
    function int pre_randomize(); endfunction
    extern function void post_randomize(int i);
endclass

function void B::post_randomize(int i); endfunction

module m;
    A a = new;
    int i;
    string s;
    initial begin
        i = a.randomize();
        a.pre_randomize();
        a.post_randomize();
        s = a.get_randstate();
        a.set_randstate(s);
        a.srandom(1);
        a.rand_mode(1);
        a.constraint_mode(0);
        i = a.c.constraint_mode();
        a.asdf[0].i.rand_mode(1);

        // Errors
        i = a.constraint_mode(1);
        a.c.constraint_mode();
        i = a.c.constraint_mode(1);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::InvalidMethodOverride);
    CHECK(diags[1].code == diag::InvalidRandomizeOverride);
    CHECK(diags[2].code == diag::InvalidRandomizeOverride);
    CHECK(diags[3].code == diag::BadAssignment);
    CHECK(diags[4].code == diag::UnusedResult);
    CHECK(diags[5].code == diag::BadAssignment);
}

TEST_CASE("Built-in class methods of std package classes") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class Pool extends semaphore;
    function new; super.new(1); endfunction
    function void pre_randomize; super.pre_randomize(); endfunction
    function void post_randomize; super.post_randomize(); endfunction
    function void reseed; super.srandom(3); endfunction
endclass

class Box extends mailbox #(int);
    function void post_randomize; super.post_randomize(); endfunction
endclass

class A;
endclass

class Ref extends weak_reference #(A);
    function new(A a); super.new(a); endfunction
    function void post_randomize; super.post_randomize(); endfunction
endclass

module m;
    semaphore s = new;
    mailbox #(int) mb = new;
    mailbox #(int) mb2;
    mailbox #(string) ms;
    A a = new;
    weak_reference #(A) w = new(a);
    process p;
    int i;
    string st;

    initial begin
        i = s.randomize();
        i = s.randomize() with { 1; };
        s.pre_randomize();
        s.post_randomize();
        s.srandom(1);
        s.set_randstate(s.get_randstate());
        s.rand_mode(0);
        s.constraint_mode(0);

        i = mb.randomize();
        mb.post_randomize();
        st = mb.get_randstate();

        i = w.randomize();
        w.srandom(2);

        p = process::self();
        i = p.randomize();
        p.post_randomize();
        p.srandom(1);
        p.set_randstate(p.get_randstate());
    end
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    // Each class, and each specialization of mailbox, has one of each method.
    auto countNamed = [](const ClassType& type, std::string_view name) {
        return std::ranges::count_if(type.membersOfType<SubroutineSymbol>(),
                                     [&](auto& sub) { return sub.name == name; });
    };

    auto& stdPkg = compilation.getStdPackage();
    for (auto className : {"process"sv, "semaphore"sv}) {
        auto& type = stdPkg.find<ClassType>(className);
        for (auto method : {"randomize"sv, "post_randomize"sv, "srandom"sv, "set_randstate"sv})
            CHECK(countNamed(type, method) == 1);
    }

    auto& m = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    auto classOf = [&](std::string_view name) -> const ClassType& {
        return m.find<VariableSymbol>(name).getType().getCanonicalType().as<ClassType>();
    };
    CHECK(&classOf("mb") == &classOf("mb2"));
    for (auto var : {"mb"sv, "ms"sv}) {
        for (auto method : {"randomize"sv, "post_randomize"sv, "srandom"sv, "rand_mode"sv})
            CHECK(countNamed(classOf(var), method) == 1);
    }
}

TEST_CASE("Built-in class methods of interface classes") {
    auto tree = SyntaxTree::fromText(R"(
interface class I;
endclass

class C implements I;
    rand bit [3:0] v;
    constraint c { v < 8; }
endclass

module m;
    C c = new;
    I h = c;
    int i;

    initial begin
        i = h.randomize();
        h.pre_randomize();
        h.post_randomize();
        h.srandom(1);

        // Errors
        h.rand_mode(0);
        h.constraint_mode(0);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::UnknownMember);
    CHECK(diags[1].code == diag::UnknownMember);
}

TEST_CASE("Constraint items") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    int i;
    rand A a;
    constraint c {
        i == 1;
        i inside {-4, 5, [3:8]};
        i >= 0 && i < 9;

        i == 'x;
        i == 3'bx;
        real'(i) == 3.1;
        3.1 == real'(i);
        a == null;
        i === 3;
    }
endclass

class B;
    rand integer x, y, z;
    constraint c1 {x inside {3, 5, [9:15], [24:32], [y:2*y], z};}

    rand integer a, b, c;
    constraint c2 {a inside {b, c};}

    integer fives[4] = '{ 5, 10, 15, 20 };
    rand integer v;
    constraint c3 { v inside {fives}; }

    constraint c4 { (a == 0) -> (b == 1); }
    constraint c5 { (a == 0) -> { b == 1; b + c == 3; } }
endclass

class C;
    rand bit [7:0] A[] ;
    constraint c1 { A.size == 5; }
    constraint c2 { A.sum() with (int'(item)) < 1000; }

    enum { big, little } mode;
    int len;
    constraint c3 {
        if (mode != big)
            if (mode == little)
                len < 10;
            else // the else applies to preceding if
                len > 100;
    }

    rand int x;
    randc int y;
    int z;
    constraint c4 {
        x dist { [100:102] :/ 1, 200 := 2, 300 := 5 };
        z + y dist { 1, 2, 3:=100 };
    }

    rand byte a[5];
    rand byte b;
    rand byte excluded;
    constraint c5 {
        unique {b, a[2:3], excluded};
        unique {a[0] + b, y, z};
        unique {a[0], x};
    }

    rand bit [7:0] arr[] ;
    constraint c6 { arr.size == 5; }
    constraint c7 { arr.sum() with (int'(item)) < 1000; }

    task t; endtask
    function void f(ref int x); endfunction

    constraint c8 { t(); f(x); }

    constraint c9 {
        disable soft x; soft x dist {5, 8};
        disable soft z;
        solve a, b, x before excluded, A;
        solve 3 before y;
        x -> { solve a before b; }
    }
endclass

class D;
    int A [2][3][4];
    bit [3:0][2:1] B [5:1][4];
    constraint c1 {
        foreach (A[i, j, k]) A[i][j][k] inside {2,4,8,16};
        foreach (B[q, r, , s]) 32'(B[q][r]) inside {1,2,3};
    }

    randc int b;
    constraint c2 {
        soft b > 4;
    }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 20);
    CHECK(diags[0].code == diag::UnknownConstraintLiteral);
    CHECK(diags[1].code == diag::UnknownConstraintLiteral);
    CHECK(diags[2].code == diag::InvalidConstraintExpr);
    CHECK(diags[3].code == diag::NonIntegralConstraintLiteral);
    CHECK(diags[4].code == diag::ExprNotConstraint);
    CHECK(diags[5].code == diag::RandNeededInDist);
    CHECK(diags[6].code == diag::RandCInDist);
    CHECK(diags[7].code == diag::InvalidUniquenessExpr);
    CHECK(diags[8].code == diag::RandCInUnique);
    CHECK(diags[9].code == diag::InequivalentUniquenessTypes);
    CHECK(diags[10].code == diag::TaskInConstraint);
    CHECK(diags[11].code == diag::OutRefFuncConstraint);
    CHECK(diags[12].code == diag::BadDisableSoft);
    CHECK(diags[13].code == diag::BadSolveBeforeType);
    CHECK(diags[14].code == diag::BadSolveBeforeType);
    CHECK(diags[15].code == diag::BadSolveBefore);
    CHECK(diags[16].code == diag::RandCInSolveBefore);
    CHECK(diags[17].code == diag::SolveBeforeDisallowed);
    CHECK(diags[18].code == diag::BadSolveBeforeType);
    CHECK(diags[19].code == diag::RandCInSoft);
}

TEST_CASE("State variables in uniqueness constraints") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    localparam int P = 1;
    rand int a;
    int s1 = 5;
    int arr[2];
    byte b;
    constraint c1 { unique {a, s1, arr}; }
    constraint c2 { unique {a, P}; }
    constraint c3 { unique {a, b}; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidUniquenessExpr);
    CHECK(diags[1].code == diag::InequivalentUniquenessTypes);
}

TEST_CASE("Range items in uniqueness constraints") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand int a, b;
    constraint c { unique {a, [b:b], [a:b]}; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidUniquenessExpr);
    CHECK(diags[1].code == diag::InvalidUniquenessExpr);
}

TEST_CASE("Constraint qualifiers") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand constraint c1 { 1; }
    pure constraint c2 { 1; }

    static constraint c3 { 1; }
    constraint c4 { 1; }

    static function foo;
        c4.constraint_mode(1);
    endfunction

    rand int a;
    static constraint c5 { a > 1; }
endclass

module m;
    initial begin
        A::c3.constraint_mode(1);
        A::c4.constraint_mode(1);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::InvalidConstraintQualifier);
    CHECK(diags[1].code == diag::UnexpectedConstraintBlock);
    CHECK(diags[2].code == diag::NonStaticClassProperty);
    CHECK(diags[3].code == diag::NonStaticClassProperty);
}

TEST_CASE("Class constraint block name errors") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    constraint A::B;
    constraint new { 1; }
    constraint A.B { 1; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::ExpectedIdentifier);
    CHECK(diags[1].code == diag::NoConstraintBody);
    CHECK(diags[2].code == diag::ExpectedConstraintName);
    CHECK(diags[3].code == diag::ExpectedConstraintName);
    CHECK(diags[4].code == diag::NoDeclInClass);
}

TEST_CASE("Class constraint block out-of-band definitions") {
    auto tree = SyntaxTree::fromText(R"(
constraint A::g { 1; }

class A;
    rand int foo;
    constraint c;
    extern static constraint d;
    constraint e;                   // no impl is just a warning
    extern constraint f;            // no impl is an error
    constraint g;
    pure constraint h;
    static constraint i;
endclass

int bar;

constraint A::c { foo < bar; }
static constraint A::d { 1; }
pure constraint A::d { 1; }
constraint A::i { 1; }

virtual class B;
    pure constraint a;
    pure static constraint b;
endclass

constraint B::a { 1; }

class C extends B;
    rand int x;
    static int y;
    constraint a { this.x > y; }
    static constraint b { this.x > y; }
endclass

class D extends B;
    constraint b { 1; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 11);
    CHECK(diags[0].code == diag::MemberDefinitionBeforeClass);
    CHECK(diags[1].code == diag::NoConstraintBody);
    CHECK(diags[2].code == diag::MemberImplNotFound);
    CHECK(diags[3].code == diag::PureConstraintInAbstract);
    CHECK(diags[4].code == diag::ConstraintQualOutOfBlock);
    CHECK(diags[5].code == diag::Redefinition);
    CHECK(diags[6].code == diag::MismatchStaticConstraint);
    CHECK(diags[7].code == diag::BodyForPureConstraint);
    CHECK(diags[8].code == diag::InvalidThisHandle);
    CHECK(diags[9].code == diag::InheritFromAbstractConstraint);
    CHECK(diags[10].code == diag::MismatchStaticConstraint);
}

TEST_CASE("Randomize 'with' clauses") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    int i;
    class Base;
        typedef int IntT;
        int bar;
        function int baz; return 1; endfunction
    endclass
    class A extends Base;
        rand int j;
        int l[5];
        function int foo; return 1; endfunction
    endclass
endpackage

module m;
    int k, l;
    p::A a;
    initial begin
        a = new;
        k = a.randomize with (j, q, foo) { j < foo() + k; };
        k = a.randomize with { j + local::l < 10; };
        k = a.randomize with (j) { j + l < 10; };
        k = a.randomize with { bar + baz(); };
    end
endmodule

int baz;

class B;
    p::A a;
    int k;
    union { int i; int j; } u;
    function void foo;
        k = a.randomize with { k + this.l < $bits(super.IntT) + $bits(this.super.IntT); };
        k = a.randomize with { k + local::this.l < 10; };
        k = a.randomize with (a.l, 1+k) { 1; };
        k = local::k; // LocalNotAllowed
        k = a.randomize (l, j);
        k = a.randomize (l, j) with (l) { l[0] > 1; };
        k = randomize (k) with { this.k < 10; };
        k = randomize (baz);
        k = randomize (k[0]);
        k = randomize (null);
        k = std::randomize(a, k) with { k < a.j; };
        k = std::randomize(a.j, u) with { k < a.j; }; // NonstandardScopeRandomize, InvalidRandType
        k = std::randomize(u) with { k < a.j; }; // InvalidRandType
        k = std::randomize() with (a, b) { k < a.j; }; // NameListWithScopeRandomize
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 11);
    CHECK(diags[0].code == diag::BadBinaryExpression);
    CHECK(diags[1].code == diag::UnknownMember);
    CHECK(diags[2].code == diag::ExpectedIdentifier);
    CHECK(diags[3].code == diag::ExpectedIdentifier);
    CHECK(diags[4].code == diag::LocalNotAllowed);
    CHECK(diags[5].code == diag::ExpectedClassPropertyName);
    CHECK(diags[6].code == diag::ExpectedClassPropertyName);
    CHECK(diags[7].code == diag::NonstandardScopeRandomize);
    CHECK(diags[8].code == diag::InvalidRandType);
    CHECK(diags[9].code == diag::InvalidRandType);
    CHECK(diags[10].code == diag::NameListWithScopeRandomize);
}

TEST_CASE("Scope randomize rand variables") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    int a, b;
    initial begin
        b = randomize(a) with {
            a dist { 1 :/ 1, [2:9] :/ 9};
            a inside {[1:9]};
        };
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Local members in generic classes of same type") {
    auto tree = SyntaxTree::fromText(R"(
class A #(type T = int);
    typedef A#(T) this_type;
    local T bar;

    function void foo;
        this_type tt;
        tt.bar = 1;
    endfunction
endclass

module m;
    A#(int) a1;
    A#(real) a2;
    initial begin
        a1.foo();
        a2.foo();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Speculative lookup does not default instantiate generic class") {
    auto tree = SyntaxTree::fromText(R"(
class A #(type T = event);
    local T bar = 1;
endclass

module m;
    initial begin
        A#(int) a;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Virtual interface as class member") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

class C;
    virtual I i;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Non-blocking assign to class properties") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int f;
    function foo; f <= 2; endfunction
endclass

module m;
    initial begin
        automatic C c = new;
        c.f <= 3;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class with randsequence") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int x;
    function foo;
        randsequence( main )
            main : first second third;
            first : { x = x + 10; };
            second : { if (x != 0) break; } fourth;
            third : { x = x + 10; };
            fourth : { x = x + 15; };
        endsequence
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Bit-slice of rand variable in dist constraint GH #437") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand bit [63:0] value;
    constraint value_c {
        value[63] dist {0 :/ 70, 1 :/ 30};
        value[0] == 1'b0;
        value[15:8] inside {
            8'h0,
            8'hF
        };
    }
    function new();
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class overriding inherited enumerand") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    typedef enum { FOO, BAR } e1;
endclass

class B extends A;
    typedef enum { BAR, BAZ } e2;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Extern method default arg protected member") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    protected static int unsigned _val = 100;
    extern virtual function void set_val(int unsigned new_val = _val);
    virtual function void set_val2(int unsigned new_val = _val);
    endfunction
endclass
function void C::set_val(int unsigned new_val = _val);
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Virtual interface property with qualifiers") {
    auto tree = SyntaxTree::fromText(R"(
interface intf();
endinterface
class A;
    protected virtual intf _my_intf;
    function new();
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Extern task default val regress GH #475") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    extern task f(bit[7:0] i[$]='{});
endclass

task C::f(bit[7:0] i[$]='{});
endtask
)");

    // Just test no crash.
    Compilation compilation;
    compilation.addSyntaxTree(tree);
}

TEST_CASE("Select expressions in constraints can be more permissive with types") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int min;
    rand int max;
    int name;
endclass

class C;
    int t[string];
    rand A arr[$];
    constraint tags_c {
        foreach (arr[i]) {
            arr[i].name == t["G1"] -> arr[i].min == 0 && arr[i].max == 1000;
        }
    }
    function new();
        t["G1"] = 1;
    endfunction
endclass

class D;
    string s[$];
    function void f();
        int i;
        int j = std::randomize(i) with {
            i < s.size();
        };
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("rand_mode as a function") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand int i;
    function void f();
        rand_mode(0);
        this.rand_mode(0);
        i.rand_mode(0);
    endfunction
endclass
module top;
    C c;
    function void make();
        c = new();
        c.rand_mode(0);
    endfunction
    initial begin
        make();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Out-of-block class method with static lifetime") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    extern task t1();
    extern task t2();
endclass
task automatic C::t1();
endtask
task static C::t2();
endtask
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::MethodStaticLifetime);
}

TEST_CASE("Base class constructor checking order of inheritance") {
    auto tree = SyntaxTree::fromText(R"(
typedef class A;

class B extends A;
endclass

class Top;
    int i;
endclass

class A extends Top;
    function new();
        B b;
        b.i = 1;
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Uninstantiated generic class inheritance regress GH #485") {
    auto tree = SyntaxTree::fromText(R"(
class base;
    int n;
    function void f();
        n = 0;
    endfunction
endclass

class child #(type SUPER_CLASS=base) extends SUPER_CLASS;
    function void f();
        super.f();
        n = 3;
    endfunction
endclass

module top;
endmodule

class child2 #(type SUPER_CLASS=base) extends SUPER_CLASS;
    function new();
        super.new();
    endfunction
endclass

virtual class ovm_object;
endclass

class child3 #(type SUPER_CLASS=base) extends SUPER_CLASS;
    function ovm_object create(string name="");
        child3#(SUPER_CLASS) obj = new();
        if (name != "") begin
            obj.set_name(name);
        end
        return obj;
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Empty constraint set regression GH #494") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int mode;
    rand int b;
    constraint c {
        if (mode == 0) {
            b > 2;
        } else {
            // TODO
        }
    }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class parameter defaults regression") {
    auto tree = SyntaxTree::fromText(R"(
class C #(type T1=int, T2=T1, parameter T1 foo = 1, parameter int bar = foo);
endclass

module m;
    C c = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class inheritance circular dependency") {
    auto tree = SyntaxTree::fromText(R"(
typedef class C;

class A extends C;
endclass

class B extends A;
endclass

class C extends B;
endclass

module m;
    C c1 = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ClassInheritanceCycle);
}

TEST_CASE("Duplicate out of block definitions") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    extern function int b();
endclass

function int A::b();
endfunction

function real A::b();
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::Redefinition);
}

TEST_CASE("Reversed dist range treated as empty") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand bit [4:0] a;
    constraint a_c {
        a dist { 16 :/ 1, [15:1] :/ 1};
    }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ReversedValueRange);
}

TEST_CASE("Access to static class data member with incomplete forward typedef") {
    auto tree = SyntaxTree::fromText(R"(
typedef class S;
typedef class A;

class C;
    function f();
        A a = new();
        S::a["test"] = a;
    endfunction
endclass

class S;
    static A a[string];
endclass

class A;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Constraint in module regress") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    constraint C {}
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ConstraintNotInClass);
}

TEST_CASE("Dist weight split operators") {
    auto tree = SyntaxTree::fromText(R"(
class c;
  rand int val;
  constraint cst_sum {
    val dist {1 :    = 10, 4 :   / 20};
  }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::SplitDistWeightOp);
    CHECK(diags[1].code == diag::SplitDistWeightOp);
}

TEST_CASE("Compilation error limit skips post-elab checks") {
    auto tree = SyntaxTree::fromText(R"(
class test_class#(PARA=1);
    function new();
    endfunction:new
    extern function void extern_f();
endclass

function void test_class::extern_f();
endfunction:extern_f

module top;
    initial begin
        // total 20 errors, and all of them are "use of undeclared identifier 'a'"
        a = 1; a = 1; a = 1; a = 1; a = 1;
        a = 1; a = 1; a = 1; a = 1; a = 1;
        a = 1; a = 1; a = 1; a = 1; a = 1;
        a = 1; a = 1; a = 1; a = 1; a = 1;
    end
endmodule
)");

    CompilationOptions options;
    options.errorLimit = 5;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 20);
    for (int i = 0; i < 20; i++)
        CHECK(diags[i].code == diag::UndeclaredIdentifier);
}

TEST_CASE("Class with cycles crashes") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    A a;
    int b;
endclass

module m;
    A a = new;
    A b[2];
    int i = int'(a);
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadConversion);
}

TEST_CASE("Class bistream restrictions") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    local int i;

    function void foo;
        C c = this;
        int j = int'(c);
        int k = {<<{c}};
        int l = $countones(c);
    endfunction
endclass

module m;
    C c;
    int j = int'(c);
    int k = {<<{c}};
    int l = $countones(c);
    int n = $isunknown(c);
    int o = $countbits(c, 0);
    initial begin
        c = C'(o);
        {<<{o}} = c;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 7);
    CHECK(diags[0].code == diag::ClassPrivateMembersBitstream);
    CHECK(diags[1].code == diag::ClassPrivateMembersBitstream);
    CHECK(diags[2].code == diag::ClassPrivateMembersBitstream);
    CHECK(diags[3].code == diag::ClassPrivateMembersBitstream);
    CHECK(diags[4].code == diag::ClassPrivateMembersBitstream);
    CHECK(diags[5].code == diag::ClassPrivateMembersBitstream);
    CHECK(diags[6].code == diag::ClassPrivateMembersBitstream);
}

TEST_CASE("Streaming unpack into class handles") {
    auto tree = SyntaxTree::fromText(R"(
class Q; int a; endclass
class R;
    int h;
    Q q;
endclass
class P;
    int h;
    int aa[int];
endclass

module m;
    R r = new;
    P p = new;
    longint x;
    initial begin
        {>>{r}} = 64'h1;
        x = {>>{r}};
        {>>{p}} = 64'h1;
        r = R'(64'h1);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::BadStreamExprType);
    CHECK(diags[1].code == diag::BadConversion);
}

TEST_CASE("Class bitstream of this with inaccessible base class members") {
    auto tree = SyntaxTree::fromText(R"(
class B;
    local int a;
endclass

class D extends B;
    int b;

    function void foo(D other);
        longint i = longint'(this);
        longint j = {>>{this}};
        int k = $countones(this);
        longint l = longint'(other);
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ClassPrivateMembersBitstream);
}

TEST_CASE("Using this keyword in class property intializer") {
    auto tree = SyntaxTree::fromText(R"(
typedef class B;
class A;
    B b;
    function new(B b);
        this.b = b;
    endfunction
endclass

class B;
    A a1 = new(this);
    static A a2 = new(this);
endclass

class C extends B;
    A a1 = super.a1;
    static A a2 = super.a1;
    static A a3 = super.a2;
endclass

module test;
    B b = new();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::InvalidThisHandle);
    CHECK(diags[1].code == diag::InvalidSuperHandle);
    CHECK(diags[2].code == diag::InvalidSuperHandle);
}

TEST_CASE("Super handle and class randomize used from static contexts") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    static int blah;
endclass

class B extends A;
    static int i = randomize;

    static function void foo;
        int i = super.blah;
        int j = randomize;
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::NonStaticClassMethod);
    CHECK(diags[1].code == diag::InvalidSuperHandle);
    CHECK(diags[2].code == diag::NonStaticClassMethod);
}

TEST_CASE("Type of this handle works") {
    auto tree = SyntaxTree::fromText(R"(
class registry #(type T=int);
    static function type(this) get();
        var static type(this) m_inst;
        if (m_inst == null)
            m_inst = new();
        return m_inst;
    endfunction
endclass

class my_int_registry extends registry #();
    function type(this) other();
    endfunction
endclass
)");

    CompilationOptions options;
    options.languageVersion = LanguageVersion::v1800_2023;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Invalid generic class handle lookup regress") {
    auto tree = SyntaxTree::fromText(R"(
class G#(t)function-G#
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // Just observe no crash.
    compilation.getAllDiagnostics();
}

TEST_CASE("Invalid recursive generic class specialization") {
    auto tree = SyntaxTree::fromText(R"(
class G#(G #(null) o); endclass
class H#(type a = H); endclass

module m;
    H h;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::RecursiveClassSpecialization);
    CHECK(diags[1].code == diag::RecursiveClassSpecialization);
}

TEST_CASE("Recursive generic class specialization via property") {
    // A property whose type is the class itself with a decrementing parameter
    // and no base case recurses when computing the bitstream width.
    auto tree = SyntaxTree::fromText(R"(
class Tree #(int DEPTH = 3);
    Tree #(DEPTH-1) child;
endclass

module top;
    Tree #(2) t;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::RecursiveClassSpecialization);
}

TEST_CASE("Extend from final class") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class :final A;
endclass

class B extends A;
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ExtendFromFinal);
}

TEST_CASE("Derived class default argument list") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class Base;
    string name;
    local int m_id;
    function new(string name, output int id);
        this.name = name;
        id = m_id++;
    endfunction : new
endclass : Base

// Class A does not add any additional arguments before the default keyword
class A extends Base;
    function new(default);
        // Compiler automatically calls super.new(default)
    endfunction : new
endclass : A

// Class B adds additional arguments before the default keyword
class B extends Base;
    int size;
    function new(int size, default);
        super.new(default); // Optional explicit use of super.new
        this.size = size;
    endfunction : new
endclass : B

// Class C adds additional arguments after the default keyword
class C extends B;
    bit enable;
    function new(default, bit enable);
        super.new(default); // Optional explicit use of super.new
        this.enable = enable; // enable is an input by default
    endfunction : new
endclass : C

module m;
    int id = 0;
    A a = new("Hello", id);
    B b = new(3, "World", id);
    C c = new(4, "!", id, 1);
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Extends clause defaulted argument list") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class Base;
    string name;
    local int m_id;
    function new(string name, output int id);
        this.name = name;
        id = m_id++;
    endfunction : new
endclass : Base

// Class A does not require an explicit constructor;
// the implicit new() method has the argument list of Base::new.
class A extends Base(default);
endclass : A

// Class B still requires an explicit constructor,
// as additional arguments are provided.
class B extends Base(default);
    int size;
    function new(int size, default);
        // Implicit call to super.new(default) from Base(default)
        this.size = size;
    endfunction : new
endclass : B

module m;
    int id = 0;
    A a = new("Hello", id);
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Derived class default argument list errors") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class Base;
    string name;
    local int m_id;
    function new(string name, output int id);
        this.name = name;
        id = m_id++;
    endfunction : new
endclass : Base

class A extends Base;
    function new(default, int i, default);
    endfunction
endclass

class B;
    function new(default);
    endfunction
endclass

class BadBase1;
    local int j;

    function new(int i = 1 + j);
    endfunction
endclass

class C extends BadBase1;
    function new(default);
    endfunction
endclass

class BadBase2;
    local function int bar; return 1; endfunction

    function new(int i = 1 + bar());
    endfunction
endclass

class D extends BadBase2;
    function new(default);
    endfunction
endclass

class E extends Base;
    function new(int i);
        super.new(default);
    endfunction
endclass

class F extends Base(default);
    function new;
    endfunction
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::MultipleDefaultConstructorArg);
    CHECK(diags[1].code == diag::SuperNoBase);
    CHECK(diags[2].code == diag::DefaultSuperArgLocalReference);
    CHECK(diags[3].code == diag::DefaultSuperArgLocalReference);
    CHECK(diags[4].code == diag::InvalidSuperNewDefault);
    CHECK(diags[5].code == diag::InvalidExtendsDefault);
}

TEST_CASE("Class property named 'new'") {
    auto tree = SyntaxTree::fromText(R"(
class A;
  int \new ;
endclass

module m;
  A a = new;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("v1800-2023: class method override specifiers") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
virtual class base;
    function void f1(); endfunction             // non-virtual
    virtual function void f2(); endfunction     // virtual
    pure virtual function void f3();            // pure virtual
endclass : base

virtual class A extends base;
    function :initial void f1(); endfunction
    // OK: base::f1 is not a virtual method

    virtual function :extends :final void f2(); endfunction
    // OK: f2 shall not be overridden in subclasses of A

    function :final void f4(); endfunction
    // OK: f4 shall not be overridden in subclasses of A

    virtual function :extends void f5(); endfunction
    // NOT OK: f5 is not a virtual override
endclass : A

virtual class B extends A;
    virtual function :initial void f1(); endfunction
    // OK: A::f1 is not a virtual method

    virtual function void f2(); endfunction
    // NOT OK: f2 is specified final in A

    function void f4(); endfunction
    // NOT OK: A::f4 is specified final
endclass : B

class C extends base;
    function :initial void f2(); endfunction
    // NOT OK: f2 is a virtual override from base::f2

    function :initial void f3(); endfunction
    // NOT OK: f3 is a virtual override from pure virtual base::f3

    extern function :initial void f5();
    // OK: f5 is not a virtual override

    function :extends void f1(); endfunction
    // NOT OK: base::f1 is not virtual
endclass : C

function void C::f5(); endfunction
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::OverridingExtends);
    CHECK(diags[1].code == diag::OverridingFinal);
    CHECK(diags[2].code == diag::OverridingFinal);
    CHECK(diags[3].code == diag::OverridingInitial);
    CHECK(diags[4].code == diag::OverridingInitial);
    CHECK(diags[5].code == diag::OverridingExtends);
}

TEST_CASE("v1800-2023: class constraint override specifiers") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    constraint :initial a {}
    constraint :final b {}
    constraint d {}
endclass

class B extends A;
    constraint :extends a {}
    constraint :extends b {}
    constraint :extends c {}
    constraint :initial d {}
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::OverridingFinal);
    CHECK(diags[1].code == diag::OverridingExtends);
    CHECK(diags[2].code == diag::OverridingInitial);
}

TEST_CASE("v1800-2023: Interface class can be declared inside a class") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
  interface class B;
  endclass
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("v1800-2023: Constraints with reals") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class real_constraint_c;
    const int ZSTATE = -100;
    const real VALUE_LOW = 0.70;
    const real VALUE_MIN = 1.43;
    const real VALUE_NOM = 3.30;
    const real VALUE_MAX = 3.65;

    rand real a;
    rand real b;
    string s;

    constraint a_constraint {
        a dist { ZSTATE := 5,
                 [VALUE_LOW:VALUE_MIN] :/ 1,
                 [VALUE_NOM +%- 1.0] :/ 13, // equivalent to 3.3 +/- 0.033
                 [VALUE_MIN:VALUE_MAX] :/ 1
        };
    }

    constraint b_constraint {
        (a inside {[VALUE_LOW:VALUE_MIN]}) -> b == real'(ZSTATE);
        b dist { ZSTATE := 1,
                 [VALUE_MIN:VALUE_MAX] :/ 20,
                 default :/ 1,
                 default : = 1,
                 default
        };
        s dist { "Hello" := 1 };
        solve a before b;
    }
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 9);
    CHECK(diags[0].code == diag::CaseTypeMismatch);
    CHECK(diags[1].code == diag::IntFloatConv);
    CHECK(diags[2].code == diag::CaseTypeMismatch);
    CHECK(diags[3].code == diag::IntFloatConv);
    CHECK(diags[4].code == diag::MultipleDefaultDistWeight);
    CHECK(diags[5].code == diag::ExpectedToken);
    CHECK(diags[6].code == diag::SplitDistWeightOp);
    CHECK(diags[7].code == diag::ExpectedToken);
    CHECK(diags[8].code == diag::BadSetMembershipType);
}

TEST_CASE("Dist range with real values requires a weight") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand real a, b;
    constraint c {
        a dist { [a:b], [a:b] := 1};
    }
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::DistRealRangeWeight);
    CHECK(diags[1].code == diag::DistRealRangeWeight);
}

TEST_CASE("v1800-2023: Uniqueness allows real") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand real a, b;
    event c;
    constraint C {
        unique { a, b, c };
    }
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadUniquenessType);
}

TEST_CASE("v1800-2023: solve-before with reals, array sizes") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    function void foo; endfunction

    rand real a;
    rand int b[];
    constraint C {
        solve a before b.size(), b.size, foo();
    }
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadSolveBefore);
}

TEST_CASE("Solve-before targets must be integral or real") {
    auto tree = SyntaxTree::fromText(R"(
class Item;
    rand int v;
endclass

class A;
    typedef struct { rand int a; } s_t;
    typedef struct packed { bit [3:0] a; } p_t;
    typedef enum { X, Y } e_t;
    rand int lo;
    rand int arr[2];
    rand int q[$];
    rand s_t s;
    rand p_t p;
    rand e_t e;
    rand Item h;
    constraint C1 { solve lo before arr, q, s, h; }
    constraint C2 { solve lo before arr[0], arr[1], q.size(), s.a, h.v, p, e; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    for (auto& diag : diags)
        CHECK(diag.code == diag::BadSolveBeforeType);
}

TEST_CASE("v1800-2023: disable soft with array sizes") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int b[];
    constraint C {
        disable soft b.size;
        disable soft b.size();
    }
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("v1800-2023: extern constraint blocks must match specifiers") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    extern constraint :initial a;
    extern constraint :final b;
endclass

constraint A::a {}
constraint :final A::b {}
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::MismatchConstraintSpecifiers);
}

TEST_CASE("Constraint comparisons can be any type as long as no rand vars") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    string a, b;
    rand int c;
    constraint C {
        if (a == b) c > 1;
        a;
    }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InvalidConstraintExpr);
}

TEST_CASE("Spurious inheritance from generic param error -- GH #1058") {
    auto tree = SyntaxTree::fromText(R"(
interface class some_intf;
    pure virtual function void fn1();

    pure virtual function bit fn2();
endclass

virtual class adapter;
    function new(string name="");
    endfunction

    virtual function bit fn2();
        return 1'b1;
    endfunction

    virtual function string get_name();
        return "example";
    endfunction
endclass

virtual class used_class#(
    type extends_class = adapter
)
extends extends_class
implements some_intf;

    function new(string name="");
        super.new(name);
    endfunction

    extern virtual function void fn1();
endclass


function void used_class::fn1();
    bit the_var;
    if(get_name() == "string") begin
        the_var = 1'b1;
    end
endfunction

module top;

endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class randomize can't access protected members") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    protected int a;
    rand bit b;
endclass

class T;
    function f();
        C c = new();
        int i = c.randomize() with {
            if (a == 3) {
                b == 1'b1;
            }
        };
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ProtectedMemberAccess);
}

TEST_CASE("Virtual method qualifier mismatch") {
    auto tree = SyntaxTree::fromText(R"(
class C1;
    virtual protected function void f();
    endfunction
endclass

class C2 extends C1;
    virtual function void f();
    endfunction
endclass

module top;
    C2 c;
    initial begin
        c = new();
        c.f();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::VirtualVisibilityMismatch);
}

TEST_CASE("Generic class size computation stack overflow regress") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
    class G #(type l);
        G #(int) g2;
    endclass
endinterface
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    compilation.getAllDiagnostics();
}

TEST_CASE("Class prototypes allow missing arg names -- GH #1273") {
    auto tree = SyntaxTree::fromText(R"(
class RegisterFile;
    extern function void SetN(logic);
endclass

function void RegisterFile::SetN(logic l);
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Dist constraints on struct members count as rand") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    typedef struct {
        logic a;
        logic b;
        logic c;
    } s_t;

    rand s_t s;

    constraint c {
        s.a dist {
            0 :/ 90,
            1 :/ 10
        };
    }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Dist ranges with $") {
    auto tree = SyntaxTree::fromText(R"(
class c;
    rand logic [15:0] a;

    constraint a_c {
        a dist {
            [1:9]    :/ 8,
            [10:100] :/ 8,
            [101:$]  :/ 1
        };
    }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Inherited members incorrect used before decl error -- GH #1513") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    typedef enum {
        X,
        Y
    } e_t;
endclass

class B extends A;
    e_t e;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Generic class crash regress") {
    auto tree = SyntaxTree::fromText(R"(
class G#(G#(,)b,b
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    compilation.getAllDiagnostics();
}

TEST_CASE("Class cycles with arrays regress -- GH #1639") {
    auto tree = SyntaxTree::fromText(R"(
class uvm_domain;
  uvm_domain m_domains[string];
  function uvm_domain get_common_domain();
    uvm_domain domain;
    return m_domains[domain];
  endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    compilation.getAllDiagnostics();
}

TEST_CASE("std::randomize with element select") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    int segment_size[2];
    int traffic_type[2];

    function automatic void test;
        int idx = 1;

        // Randomize with element select and dist constraint
        void'(std::randomize(traffic_type[idx]) with {
            traffic_type[idx] dist {
                0 :/ 1,
                1 :/ 10,
                2 :/ 2
            };
        });

        // Randomize with element select and inside constraint
        void'(std::randomize(segment_size[0]) with {
            segment_size[0] inside {[10:10000]};
        });

        // Randomize with element select, variable index
        void'(std::randomize(segment_size[idx]) with {
            segment_size[idx] inside {[1:100]};
        });
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::NonstandardScopeRandomize);
    CHECK(diags[1].code == diag::NonstandardScopeRandomize);
    CHECK(diags[2].code == diag::NonstandardScopeRandomize);
}

TEST_CASE("std::randomize with member access") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    struct { int x; } s;
    struct { int arr[2]; } s2;

    function automatic void test;
        // Struct member access - non-standard but allowed
        void'(std::randomize(s.x));

        // Element select on struct member - non-standard but allowed
        void'(std::randomize(s2.arr[0]));
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::NonstandardScopeRandomize);
    CHECK(diags[1].code == diag::NonstandardScopeRandomize);
}

TEST_CASE("std::randomize with function return value") {
    auto tree = SyntaxTree::fromText(R"(
module m;
    function automatic int test;
        int a = 1;
        // Randomize the function's return value along with a local variable
        void'(std::randomize(test, a) with {
            test inside {[0:100]};
            a inside {[0:50]};
        });
        return test;
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("std::randomize with hierarchical reference error") {
    auto tree = SyntaxTree::fromText(R"(
module top;
    int x;
endmodule

module m;
    function automatic void test;
        // Hierarchical reference not allowed - not in current scope
        void'(std::randomize($root.top.x));
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ExpectedVariableName);
}

TEST_CASE("Re-entrant getBaseConstructorCall during forceElaborate regress") {
    // Reproducer for assertion failure in getBaseConstructorCall when:
    // 1. A class inside a package extends a parameterized class with a virtual
    //    interface type parameter
    // 2. That virtual interface imports from the package and uses a re-exported type
    // 3. This triggers forceElaborate on the package during handleExtends
    // 4. forceElaborate visits the GenericClassDefSymbol and its specializations
    // 5. getBaseConstructorCall is called before handleExtends completes
    auto tree = SyntaxTree::fromText(R"(
package inner_pkg;
  typedef int some_t;
endpackage

package main_pkg;
  import inner_pkg::*;
  export inner_pkg::*;

  class Base #(type T);
    some_t t;
  endclass

  class Config extends Base #(virtual Ifc);
  endclass
endpackage

interface Ifc import main_pkg::*; #(parameter some_t p = 1);
  $static_assert($bits(Config) == 32);
endinterface
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Randomize constraint variable shadow warning") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    rand int y;
endclass

class B;
    function void f();
        A a;
        int y = 5;
        // y refers to A::y here, not the local y -- should warn
        void'(a.randomize() with { x == y; });
        // Using local:: is explicit -- no warning
        void'(a.randomize() with { x == local::y; });
        // x is only in A, no local x -- no warning
        void'(a.randomize() with { x < 10; });
    endfunction
endclass

module m;
    int x;
    A a;
    initial begin
        // x refers to A::x since classScope.find("x") succeeds; local x also exists -- warn
        void'(a.randomize() with { x < 10; });
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::RandomizeConstraintShadow);
    CHECK(diags[1].code == diag::RandomizeConstraintShadow);
}

TEST_CASE("Randomize constraint variable shadow warning -- no false positives") {
    // No warning when name only exists in class, when using local::, or
    // when the 'with(varlist)' restriction excludes the name.
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    rand int y;
endclass

class B;
    function void f();
        A a;
        // y is only in A -- no local y, no warning
        void'(a.randomize() with { y < 10; });
    endfunction

    function void g();
        A a;
        int y = 5;
        // 'with(x)' restricts the constraint to x only; y is not resolved in class scope
        void'(a.randomize() with (x) { x < y; });
        void'(a.randomize() with { x < this.y; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Randomize constraint shadow of inherited property -- GH #2027") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand bit x;
    static bit s;
endclass

class B extends A;
endclass

class C extends A;
    B b;

    task t();
        bit rc;
        // x refers to b.x, but this.x also exists -- warn
        rc = b.randomize() with { x == local::x; };

        // Randomizing ourselves, or a static property -- no warning
        rc = this.randomize() with { x == 1; };
        rc = randomize() with { x == 1; };
        rc = b.randomize() with { s == 1; };
    endtask
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::RandomizeConstraintShadow);
}

TEST_CASE("Randomize arguments can name inherited properties") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    static int s;
endclass

class P #(type T);
    rand T p;
endclass

class B extends A;
    rand int y;
    function void f();
        void'(randomize(x, y, s));
        void'(this.randomize(x));
    endfunction
endclass

class G extends P #(int);
    function void f(G g);
        void'(randomize(p));
        void'(g.randomize(p));
    endfunction
endclass

class C extends A;
    int z;
    function void f(B b, C c);
        void'(b.randomize(x, y, s));
        void'(c.randomize(x, z));
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Randomize arguments must be simple names of target properties") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
endclass

class B extends A;
    rand int y;
endclass

class C extends A;
    int z;
    function void f(B b, C c, A a);
        void'(b.randomize(local::x));
        void'(c.randomize(local::z));
        void'(b.randomize(this.x));
        void'(b.randomize(z));
        void'(a.randomize(z));
        void'(b.randomize((x)));
        void'(this.randomize((x)));
        void'(this.randomize(local::x));
        void'(this.randomize(this.x));
        void'(randomize(super.x));
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 10);
    for (auto& diag : diags)
        CHECK(diag.code == diag::ExpectedClassPropertyName);
}

TEST_CASE("Randomize shadow warning doesn't apply to arguments") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    rand int y;
endclass

class B;
    int x;
    function void f(A a);
        int y;
        void'(a.randomize(x, y));
        void'(a.randomize(x) with { y < 1; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // Only the 'y' in the constraint block should warn.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::RandomizeConstraintShadow);
}

TEST_CASE("Randomize 'with' members are accessed via the handle -- GH #2027") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    static int s;
    function int lim(); return 3; endfunction
endclass

class C;
    A arr[2];
    function void f();
        int rc;
        rc = arr[0].randomize() with { x < lim(); this.x > 0; s == 1; };
        rc = arr[1].randomize() with { this.nope == 1; };
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UnknownClassMember);

    auto& C = compilation.getRoot().compilationUnits[0]->lookupName<ClassType>("C");
    auto& f = C.find<SubroutineSymbol>("f");
    auto& stmt = f.getBody().as<StatementList>().list[1]->as<ExpressionStatement>();
    auto& call = stmt.expr.as<AssignmentExpression>()
                     .right()
                     .unwrapImplicitConversions()
                     .as<CallExpression>();
    CHECK(call.arguments()[0]->kind == ExpressionKind::ElementSelect);

    auto& sysInfo = std::get<CallExpression::SystemCallInfo>(call.subroutine);
    auto& randInfo = std::get<CallExpression::RandomizeCallInfo>(sysInfo.extraInfo);
    REQUIRE(randInfo.thisVar);
    CHECK(&randInfo.thisVar->getType() == call.arguments()[0]->type);

    auto& constraints = randInfo.inlineConstraints->as<ConstraintList>().list;
    REQUIRE(constraints.size() == 3);

    auto getOperands = [&](size_t i) {
        auto& binary = constraints[i]->as<ExpressionConstraint>().expr.as<BinaryExpression>();
        return std::pair{&binary.left().unwrapImplicitConversions(),
                         &binary.right().unwrapImplicitConversions()};
    };

    // x, this.x, and the lim() method are all accessed via the call's 'this'
    // variable (which refers to arr[0]) rather than re-evaluating arr[0].
    auto isThisVar = [&](const Expression* expr) {
        return expr && expr->kind == ExpressionKind::NamedValue &&
               &expr->as<NamedValueExpression>().symbol == randInfo.thisVar;
    };

    auto [x, lim] = getOperands(0);
    CHECK(isThisVar(&x->as<MemberAccessExpression>().value()));
    CHECK(isThisVar(lim->as<CallExpression>().thisClass()));
    CHECK(isThisVar(&getOperands(1).first->as<MemberAccessExpression>().value()));

    // Static members are referenced directly.
    CHECK(getOperands(2).first->kind == ExpressionKind::NamedValue);
}

TEST_CASE("Missing extern pre_randomize doesn't crash") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    extern function void pre_randomize();
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::MemberImplNotFound);
}

TEST_CASE("super in randomize-with on array element doesn't crash -- GH #1862") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand bit [7:0] val;
endclass
module t;
    C od[2];
    initial begin
        automatic int i = 0;
        od[0] = new();
        od[1] = new();
        assert(od[i].randomize() with {
            super.x;
        });
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::SuperNoBase);
}

TEST_CASE("Generic class specializations are not assignment compatible") {
    auto tree = SyntaxTree::fromText(R"(
class C #(int i);
endclass

module m;
    C #(1) c1;
    C #(2) c2;
    initial begin
        c1 = c2;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadAssignment);
}

TEST_CASE("Generic class specializations with parameters that only compare equal") {
    // Two value parameters are the same when their types match and their values are
    // the same [8.25]. An implicitly typed parameter takes its type from its value.
    auto tree = SyntaxTree::fromText(R"(
class C #(parameter p = 1);
    static function int f();
        return $bits(p);
    endfunction
endclass

class R #(parameter real p = 1.0);
    static function real f();
        return $atan2(p, -1.0);
    endfunction
endclass

module m;
    localparam int i1 = C #(4'd1)::f();
    localparam int i2 = C #(8'd1)::f();
    localparam real r1 = R #(0.0)::f();
    localparam real r2 = R #(-0.0)::f();

    C #(4'd1) c1;
    C #(8'd1) c2;
    C #(4'd1) c3;
    initial begin
        c1 = c2;
        c1 = c3;
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<ParameterSymbol>("m.i1").getValue().integer() == 4);
    CHECK(root.lookupName<ParameterSymbol>("m.i2").getValue().integer() == 8);
    CHECK(root.lookupName<ParameterSymbol>("m.r1").getValue().real() > 0.0);
    CHECK(root.lookupName<ParameterSymbol>("m.r2").getValue().real() < 0.0);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadAssignment);
}

TEST_CASE("Generic class uninstantiated body -- no diagnostic for same-class assignments") {
    auto tree = SyntaxTree::fromText(R"(
class Base; endclass
class Callback #(type T = Base);
  T obj;
endclass
class Handler #(type T = Base);
  function void store(Callback #(T) cb);
    Callback #(Base) b;
    b = cb;
  endfunction
  function bit compare_callback(Callback #(T) cb);
    Callback #(Base) b;
    return (b == cb);
  endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Parameterized class base upcast with unbound generic params") {
    auto tree = SyntaxTree::fromText(R"(
module top;
    class cb_base #(type T = int);
    endclass

    class ev_cls #(type T = int);
        typedef cb_base#(T) cb_type;

        function void add_callback(cb_type cb);
        endfunction

        function void add_direct(cb_base#(T) cb);
        endfunction
    endclass

    class veto_cb extends cb_base#(int);
    endclass

    initial begin
        ev_cls#(int) ev;
        veto_cb cb;
        ev = new;
        cb = new;
        ev.add_callback(cb);
        ev.add_direct(cb);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Generic class concrete specialization with different types is an error") {
    // Both class handles are concrete specializations with T fully resolved
    // to different types, so the assignment is incompatible.
    auto tree = SyntaxTree::fromText(R"(
class Base; endclass
class Derived extends Base; endclass
class Callback #(type T = Base);
  T obj;
endclass
module m;
  Callback #(Derived) cd;
  Callback #(Base) cb;
  initial cb = cd;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadAssignment);
}

TEST_CASE("Complex base classes with generic param regress -- GH #1666") {
    auto tree = SyntaxTree::fromText(R"(
package P;
    class txn;
    endclass

    virtual class uvm_port_base #(type IF) extends IF;
        typedef uvm_port_base #(IF) this_type;

        virtual function void connect(this_type provider);
        endfunction
    endclass

    virtual class uvm_tlm_if_base #(type T1=int, type T2=int);
    endclass

    class uvm_analysis_imp #(type T=int, type IMP=int) extends uvm_port_base #(uvm_tlm_if_base #(T,T));
        local IMP m_imp;
    endclass

    class uvm_analysis_export #(type T=int) extends uvm_port_base #(uvm_tlm_if_base #(T,T));
    endclass

    class uvm_tlm_analysis_fifo #(type T = int);
        uvm_analysis_imp #(T, uvm_tlm_analysis_fifo #(T)) analysis_export;
    endclass

    class uvm_sequencer #(type REQ, type RSP = REQ);
        uvm_analysis_export #(RSP) rsp_export;
    endclass

    class my_sequencer extends uvm_sequencer#(P::txn);
        uvm_tlm_analysis_fifo #(P::txn) fifo;

        function void connect_phase();
            rsp_export.connect(fifo.analysis_export);
        endfunction
    endclass
endpackage
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Package import inside class") {
    auto tree = SyntaxTree::fromText(R"(
package p1;
  bit b;
endpackage

package p2;
  class c;
    import p1::*;
    int i;
    function void f;
      i = b ? 1 : 0;
    endfunction
  endclass
endpackage
)");

    // Package imports in classes are non-standard but allowed with a warning.
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::PackageImportInClass);
}

TEST_CASE("randc variable not allowed in dist constraint") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    randc bit [1:0] x;
    constraint c { x dist {1 := 1}; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::RandCInDist);
    CHECK(diags[1].code == diag::RandNeededInDist);
}

TEST_CASE("string type not valid in constraint expression") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    string s;
    constraint c { s == "x"; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::StringConstraintExpr);
}

TEST_CASE("v1800-2023: non-integral subexpressions without random variables in constraints") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class D; endclass
class C;
    rand int x;
    rand string rs;
    string s = "a";
    D d;
    constraint c1 { if (s == "a") x == 1; else x == 2; }
    constraint c2 { (d == null) -> x == 3; }
    constraint c3 { if (rs == "a") x == 1; }
    constraint c4 { s; }
endclass
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::InvalidRandType);
    CHECK(diags[1].code == diag::InvalidConstraintExpr);
    CHECK(diags[2].code == diag::InvalidConstraintExpr);
}

TEST_CASE("randomize with clause missing constraint block") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand int x;
endclass

module m;
    C c = new;
    int r;
    initial r = c.randomize() with;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::MissingConstraintBlock);
}

TEST_CASE("Invalid class specifiers on constraints and methods") {
    auto tree = SyntaxTree::fromText(R"(
class A;
endclass

class C extends A;
    constraint :1 c;
    constraint :foo d { }
    virtual function :1 void f(); endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(!diags.empty());
    for (auto& diag : diags)
        CHECK(diag.isError());
}

TEST_CASE("Bare super handles are errors") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
endclass

class B extends A;
endclass

class C extends A;
    function void f(B b);
        if (super < 1) begin end
        if (super == null) begin end
        if (this.super < 1) begin end
        void'(b.randomize() with { super < 1; });
        void'(b.randomize() with { this.super < 1; });
        void'(b.randomize() with { local::super < 1; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::ExpectedToken);
    CHECK(diags[1].code == diag::ExpectedToken);
    CHECK(diags[2].code == diag::SuperWithoutMember);
    CHECK(diags[3].code == diag::ExpectedToken);
    CHECK(diags[4].code == diag::SuperWithoutMember);
    CHECK(diags[5].code == diag::SuperWithoutMember);
}

TEST_CASE("Equality with failed super lookups doesn't crash") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
endclass

class B extends A;
endclass

class C;
    function void f(B b);
        // Valid; 'super' binds to the base class of B.
        void'(b.randomize() with { super.x == 1; });

        if (super.y == 1) begin end
    endfunction
endclass

class D extends A;
    function void f();
        if (super.nope != 1) begin end
    endfunction
endclass

module m;
    int z;
    initial if (super.y === 1) z = 1;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::SuperNoBase);
    CHECK(diags[1].code == diag::UnknownClassMember);
    CHECK(diags[2].code == diag::SuperOutsideClass);
}

TEST_CASE("Randomize constraint names are not bound as interface instances") {
    auto tree = SyntaxTree::fromText(R"(
interface I;
endinterface

class A;
    rand int i;
endclass

module m;
    I i();
    A a;
    int r;
    initial r = a.randomize() with { i == 1; };
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Randomize arguments are random variables in inline constraints") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    int v;
    function void f();
        void'(randomize(v, x) with { solve v before x; });
    endfunction
endclass

class B;
    function void f(A a);
        void'(a.randomize(v, x) with { solve v before x; });
        void'(a.randomize(v) with { disable soft v; });
        void'(a.randomize(v, x) with { unique {v, x}; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Randomize object handle is not a random variable") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
endclass

class B;
    A a;
    function void f();
        void'(a.randomize(x) with { solve local::a before x; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::BadSolveBefore);
}

TEST_CASE("rand_mode and constraint_mode forms") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    rand int arr[4];
    rand bit [7:0] pv;
    rand struct { rand int a; } s;
    constraint c { x > 0; }
endclass

module m;
    A a;
    int r;
    initial begin
        void'(a.x.rand_mode());
        void'(a.c.constraint_mode());
        r = a.arr[1].rand_mode();
        r = a.s.a.rand_mode();
        if (r != 0) a.x.rand_mode(1);
        a.arr.rand_mode(0);
        a.s.rand_mode(0);

        r = a.arr.rand_mode();
        r = a.s.rand_mode();
        r = a.x.rand_mode(1);
        a.pv[1].rand_mode(0);
        a.pv[3:0].rand_mode(0);
        r = a.pv[1].rand_mode();
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::RandModeNotSingular);
    CHECK(diags[1].code == diag::RandModeNotSingular);
    CHECK(diags[2].code == diag::BadAssignment);
    CHECK(diags[3].code == diag::InvalidMemberAccess);
    CHECK(diags[4].code == diag::InvalidMemberAccess);
    CHECK(diags[5].code == diag::InvalidMemberAccess);
}

TEST_CASE("Randomize dotted names bind to the class if the first name is found there") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    int v;
    typedef struct { int m; } T;
    function int g();
        return 1;
    endfunction
endclass

class B;
    function void f(A a);
        struct { int f; } u;
        struct { int f; } v;
        struct { int f; } T;
        struct { int f; } g;

        // Not in the class, so found in the local scope.
        void'(a.randomize() with { x < u.f; });

        // These are all errors, even though the local variables would work.
        void'(a.randomize() with { x < v.f; });
        void'(a.randomize() with { x < T.f; });
        void'(a.randomize() with { x < g.f; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::RandomizeConstraintShadow);
    CHECK(diags[1].code == diag::InvalidMemberAccess);
    CHECK(diags[2].code == diag::DotOnType);
    CHECK(diags[3].code == diag::CouldNotResolveHierarchicalPath);
}

TEST_CASE("Randomize with empty identifier list") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    rand int y;
endclass

class B;
    function void f(A a);
        int x;
        void'(a.randomize() with () { x < 1; });
        void'(a.randomize() with () { y < 1; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // x binds to the local without a shadow warning, y isn't found at all.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
}

TEST_CASE("Randomize arguments must be assignable and valid for rand") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    const int k = 1;
    string str;
    event ev;
    A o;
endclass

class B;
    function void f(A a);
        void'(a.randomize(k));
        void'(a.randomize(str));
        void'(a.randomize(ev));
        void'(a.randomize(o));
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::AssignmentToConstVar);
    CHECK(diags[1].code == diag::InvalidRandType);
    CHECK(diags[2].code == diag::InvalidRandType);
}

TEST_CASE("this in super.randomize constraints binds to the base class") {
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
endclass

class C extends A;
    int d;
    function void f();
        void'(super.randomize() with { this.x < 1; });
        void'(super.randomize() with { this.d < 1; });
        void'(this.randomize() with { this.d < 1; this.x < 1; });
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UnknownClassMember);
}

TEST_CASE("rand_mode on aggregates and rand object handles") {
    auto tree = SyntaxTree::fromText(R"(
typedef struct {
    rand int a;
    rand int ua[3];
} S;

class A;
    rand int x;
    rand int mda[2][3];
    rand S s;
    rand S sa[3];
    rand A ro;
    rand A ha[2];
    A h;

    function void objectForm();
        h.rand_mode(0);
    endfunction

    function void variableForm();
        ro.rand_mode(0);
    endfunction
endclass

module m;
    A a;
    int r;
    initial begin
        // Omitting the index or member affects all of the elements.
        a.mda.rand_mode(0);
        a.mda[1].rand_mode(0);
        a.s.rand_mode(0);
        a.sa.rand_mode(0);
        a.sa[1].rand_mode(0);
        a.s.ua.rand_mode(0);

        // Individual elements and members can be selected.
        a.mda[1][2].rand_mode(0);
        a.sa[1].a.rand_mode(0);
        a.sa[1].ua[2].rand_mode(0);
        r = a.mda[1][2].rand_mode();
        r = a.sa[1].ua[2].rand_mode();

        // Object handles can be queried, since they're singular.
        a.ha.rand_mode(0);
        a.ha[1].rand_mode(0);
        r = a.ro.rand_mode();
        r = a.ha[1].rand_mode();
        a.ro.x.rand_mode(0);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& a = compilation.getRoot().compilationUnits[0]->lookupName<ClassType>("A");
    auto isVariableForm = [&](std::string_view name) {
        auto& sub = a.find(name)->as<SubroutineSymbol>();
        return sub.getBody().as<ExpressionStatement>().expr.as<CallExpression>().isSystemCall();
    };

    // Applies to the rand handle variable itself, which is a system method call,
    // vs the built-in class method that affects all of the object's variables.
    CHECK(isVariableForm("variableForm"));
    CHECK(!isVariableForm("objectForm"));
}

TEST_CASE("Class specializations with types declared in parameter defaults") {
    auto tree = SyntaxTree::fromText(R"(
class foo #(int N = 4, type T = struct packed { logic [N-1:0] x; },
            type U = struct packed { T y; } [1:0], type V = struct { int z; });
    static T t;
    static U u;
    static V v;
endclass

module m;
    foo f;
    foo #() g;
    foo #(4) h;
    foo #(5) i;
    initial begin
        $static_assert(type(f) == type(g));
        $static_assert(type(f) == type(h));
        $static_assert(type(f.t) == type(g.t));
        $static_assert(type(f.u) == type(h.u));
        $static_assert(type(f.v) == type(g.v));
        $static_assert(type(f) != type(i));
        $static_assert($bits(i.t) == 5);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class specializations with inline enums declared in parameter defaults") {
    auto tree = SyntaxTree::fromText(R"(
class foo #(int N = 2, type T = enum logic [N-1:0] { A, B }, type U = enum { C = N } [1:0]);
    static T t;
    static U u;
endclass

module m;
    foo f;
    foo #() g;
    foo #(2) h;
    foo #(3) i;
    initial begin
        $static_assert(type(f) == type(g));
        $static_assert(type(f) == type(h));
        $static_assert(type(f.t) == type(g.t));
        $static_assert(type(f.u) == type(h.u));
        $static_assert(type(f) != type(i));
        $static_assert($bits(i.t) == 3);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class specializations on types declared per elaboration are distinct") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    class Box #(type T = int);
        static int count;
    endclass

    class Outer #(type U = int);
        typedef struct { int a; } s;
        static Box #(s) b;
    endclass

    class D #(type U = int, type T = struct { U x; });
        static int count;
    endclass
endpackage

module M;
    typedef struct { int a; } own_t;
    p::Box #(own_t) b;
    p::D #(own_t) d;

    class C #(type T = struct { own_t x; });
        static int count;
    endclass
    C c;
endmodule

module top;
    M m1();
    M m2();
    p::Outer #(int) o1;
    p::Outer #(real) o2;
    initial begin
        m1.b = m2.b;
        m1.d = m2.d;
        m1.c = m2.c;
        o1.b = o2.b;
        $static_assert(type(o1.b) != type(o2.b));
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    for (auto& diag : diags)
        CHECK(diag.code == diag::BadAssignment);
}

TEST_CASE("Class parameters with inline enum declarations") {
    auto tree = SyntaxTree::fromText(R"(
class base;
    int base_val;
    function void pre_randomize(); endfunction
endclass

class foo #(type T = enum { A, B }, parameter enum { C, D } p = D, int q = p,
            type U = enum { E = q }) extends base;
    T t;
    U u;
    int r = base_val;
    function void post_randomize(); endfunction
endclass

class bar #(type T = enum { F }, int pre_randomize = F);
endclass

class baz #(localparam type T = enum { G }, type U = enum { H }) extends base;
    T t = G;
    U u = H;
endclass

class qux #(int n = 2, type T = enum { I[n] });
endclass

module top;
    foo f1;
    foo #(.T(int)) f2;
    bar b;
    baz c;
    qux d;
    function automatic int get();
        return f1.r + f1.q;
    endfunction
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidRandomizeOverride);
    CHECK(diags[1].code == diag::EnumRangeLiteral);
}

TEST_CASE("Non-public pre/post randomize overrides") {
    auto tree = SyntaxTree::fromText(R"(
class item;
    protected function void pre_randomize();
    endfunction

    extern local function void post_randomize();
endclass

function void item::post_randomize();
endfunction

class bad;
    protected function int pre_randomize();
    endfunction
endclass

module top;
    item transaction;
    initial begin
        transaction = new;
        void'(transaction.randomize());
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::NonPublicRandomizeOverride);
    CHECK(diags[1].code == diag::NonPublicRandomizeOverride);
    CHECK(diags[2].code == diag::InvalidRandomizeOverride);
}

TEST_CASE("Undeclared names in classes derived from an invalid base") {
    auto tree = SyntaxTree::fromText(R"(
class A extends Nope;
endclass

class B extends A;
    function void f();
        int x = foo;
        int z = super.baz;
        int w = A::qux;
        A a;
        x = a.quux;
    endfunction
endclass

class C;
    function void g();
        int y = bar;
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
    CHECK(std::get<std::string>(diags[0].args[0]) == "Nope");
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
    CHECK(std::get<std::string>(diags[1].args[0]) == "bar");
}

TEST_CASE("Inline enums in parameter declarations with multiple declarators") {
    auto tree = SyntaxTree::fromText(R"(
module m #(type T = enum { A }, U = enum { B }, parameter enum { C } v = C, w = C);
    parameter enum { D } x = D, y = D;
    localparam enum { E } z = E, q = E;
    T t = A;
    U u = B;
endmodule

class c #(type T = enum { A }, U = enum { B }, parameter enum { C } v = C, w = C);
    localparam enum { E } z = E, q = E;
    T t = A;
    U u = B;
endclass

module top;
    m m1();
    c c1;
    c #(.U(int)) c2;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Inline enums can refer to prior declarators in the same parameter declaration") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    localparam type T = int, U = enum { P1 = $bits(T) };
    parameter int a = 1, b = $bits(enum { P2 = a });
endpackage

localparam type T1 = int, U1 = enum { Q1 = $bits(T1) };

class c #(type T = int, U = enum { B = $bits(T) }, int a = 2, b = $bits(enum { D = a }),
          enum { E1, E2 } e = E2, f = E1);
    localparam type V = byte, W = enum { G = $bits(V) };
endclass

module m #(type T = int, U = enum { B = $bits(T) }, parameter enum { E1, E2 } e = E2, f = E1);
    parameter type V = byte, W = enum { G = $bits(V) };
    localparam int c = 7, d = $bits(enum { H = c });

    function automatic int func();
        localparam type X = int, Y = enum { F1 = $bits(X) };
        return F1;
    endfunction

    initial begin
        localparam type X = int, Y = enum { S1 = $bits(X) };
    end

    if (1) begin : g
        localparam type X = int, Y = enum { G1 = $bits(X) };
    end

    if (int'(B) != $bits(T)) $error("B");
    if (int'(G) != 8) $error("G");
    if (int'(H) != 7) $error("H");
    if (int'(e) != 1 || int'(f) != 0) $error("e and f");
endmodule

interface i;
    localparam type T = int, U = enum { I1 = $bits(T) };
endinterface

checker ck;
    localparam type T = int, U = enum { K1 = $bits(T) };
endchecker

module top;
    m m1();
    m #(.T(longint)) m2();
    i i1();
    ck ck1();

    if (int'(c#()::B) != 32) $error("c B");
    if (int'(c#(.T(longint))::B) != 64) $error("c B override");
    if (int'(c#(.a(3))::D) != 3) $error("c D");
    if (int'(c#()::G) != 8) $error("c G");
    if (int'(c#()::e) != 1 || int'(c#()::f) != 0) $error("c e and f");
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Inline enums can't refer to later declarators in a parameter declaration") {
    auto tree = SyntaxTree::fromText(R"(
module m1 #(type U = enum { A = $bits(T) }, T = int);
endmodule

module m2;
    localparam type U = enum { B = $bits(T) }, T = int;
endmodule

class c #(type U = enum { C = $bits(T) }, T = int);
endclass

module m3 #(type T = enum { D }, U = enum { D });
endmodule

module top;
    m1 a();
    m2 b();
    c c1;
    m3 d();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
    CHECK(diags[2].code == diag::UndeclaredIdentifier);
    CHECK(diags[3].code == diag::Redefinition);
}

TEST_CASE("Enum value initializers can refer to this in methods") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int x;
    function void f();
        enum { A = $bits(this.x) } e;
        begin
            enum { B = $bits(this.x) + int'(A) } e2;
        end
    endfunction

    static function void g();
        enum { D = $bits(this.x) } e;
    endfunction
endclass

module m;
    enum { E = $bits(this) } e;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidThisHandle);
    CHECK(diags[1].code == diag::InvalidThisHandle);
}

TEST_CASE("Generic class specializations created while visiting specializations") {
    std::string source = "class C #(int N = 0); function void f();\n";
    for (int n = 2; n < 30; ++n)
        source += "C#(" + std::to_string(n) + ") v" + std::to_string(n) + ";\n";
    source += "endfunction endclass\nC#(0) a; C#(1) b;\n";

    auto tree = SyntaxTree::fromText(source);
    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& unit = *compilation.getRoot().compilationUnits.front();
    unit.find<VariableSymbol>("a").getType();
    unit.find<VariableSymbol>("b").getType();

    auto& generic = unit.find<GenericClassDefSymbol>("C");
    CHECK(generic.numSpecializations() == 2);

    NO_COMPILATION_ERRORS;
    CHECK(generic.numSpecializations() == 30);
}

TEST_CASE("Never-specialized generic classes that contain nested generic classes") {
    // Forcing an invalid specialization of each never-specialized generic class during the final
    // diagnostic pass reaches its nested generic class, which appends to the list of generic
    // classes that is being iterated.
    std::string source;
    for (int n = 0; n < 40; ++n) {
        auto s = std::to_string(n);
        source += "class G" + s + " #(type T = int);\n";
        source += "class Inner" + s + " #(type U = int); endclass\n";
        source += "endclass\n";
    }

    auto tree = SyntaxTree::fromText(source);
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Misplaced new expressions -- GH #2099") {
    auto tree = SyntaxTree::fromText(R"(
class C; endclass
typedef int da_t[];

function automatic C make(); return new; endfunction
function automatic da_t make_array(); return new[3]; endfunction
function automatic void with_default(C c = new); endfunction

module top;
    C c, e;
    C q[$];
    int d[];
    bit b;
    function automatic void take(C c); endfunction
    initial begin
        c <= new;
        d <= new[4];
        c = b ? new : null;
        c = (new);
        q = '{new};
        e = (c = new);
        take(new);
        q = '{new, new};
        e <= new c;
    end
endmodule

class D;
    C c1 = new;
    covergroup cg; endgroup
    function new;
        static C c2 = new;
        int arr[] = new[3];
        cg = new;
        c1 = new;
        c1 = C::new;
        c1 = new c1;
        arr = new[4](arr);
        for (C c3 = new; c3 != null; c3 = null) begin end
    endfunction
endclass

class E extends D;
    function new;
        super.new();
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 13);
    for (auto& diag : diags)
        CHECK(diag.code == diag::MisplacedNew);
}

TEST_CASE("Non-static members accessed via class scope from unrelated classes") {
    auto tree = SyntaxTree::fromText(R"(
interface class I;
    pure virtual function int f();
endclass

interface class J extends I;
endclass

class Other;
    int x;
    function int g(); return 1; endfunction
endclass

class Base;
    int y;
    virtual function int f(); return 1; endfunction
endclass

class C extends Base implements J;
    virtual function int f(); return I::f(); endfunction
    function int h(); return Other::g(); endfunction
    function int k(); return Other::x; endfunction
    function int l(); return Base::f() + Base::y; endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::NonStaticClassMethodNotDerived);
    CHECK(diags[1].code == diag::NonStaticClassMethodNotDerived);
    CHECK(diags[2].code == diag::NonStaticClassPropertyNotDerived);

    std::string result = "\n" + report(diags);
    CHECK(result == R"(
source:20:38: error: call to non-static member function 'f' without object handle from class 'C', which does not derive from 'I'
    virtual function int f(); return I::f(); endfunction
                                     ^~~~~~
source:21:30: error: call to non-static member function 'g' without object handle from class 'C', which does not derive from 'Other'
    function int h(); return Other::g(); endfunction
                             ^~~~~~~~~~
source:22:30: error: invalid use of non-static class property 'x' from class 'C', which does not derive from 'Other'
    function int k(); return Other::x; endfunction
                             ^~~~~~~~
)");
}

TEST_CASE("Call expressions record class scope qualifiers") {
    auto tree = SyntaxTree::fromText(R"(
class Base;
    static Base inst;
    virtual function void f(); endfunction
    static function void sf(); endfunction
endclass

class G #(int P = 1);
    virtual function void f(); endfunction
endclass

class Mid extends Base;
    function void a(); f(); endfunction
    function void b(); Mid::f(); endfunction
    function void c(); super.f(); endfunction
    function void d(); Base::f(); endfunction
    function void e(); this.f(); endfunction
    function void g(); this.super.f(); endfunction
    function void h(); Base::sf(); endfunction
    function void i(); Base::inst.f(); endfunction
    function void j(); void'(super.randomize()); endfunction
endclass

class M2 extends G #(2);
    function void a(); G#(2)::f(); endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& unit = *compilation.getRoot().compilationUnits[0];
    auto& base = unit.lookupName<ClassType>("Base");
    auto& mid = unit.lookupName<ClassType>("Mid");
    auto& m2 = unit.lookupName<ClassType>("M2");

    auto getCall = [](const ClassType& ct, std::string_view name) -> const CallExpression& {
        auto& sub = ct.find(name)->as<SubroutineSymbol>();
        auto expr = &sub.getBody().as<ExpressionStatement>().expr;
        if (expr->kind == ExpressionKind::Conversion)
            expr = &expr->as<ConversionExpression>().operand();
        return expr->as<CallExpression>();
    };

    CHECK(getCall(mid, "a").classQualifier == nullptr);
    CHECK(getCall(mid, "b").classQualifier == &mid);
    CHECK(getCall(mid, "c").classQualifier == &base);
    CHECK(getCall(mid, "d").classQualifier == &base);
    CHECK(getCall(mid, "e").classQualifier == nullptr);
    CHECK(getCall(mid, "g").classQualifier == &base);
    CHECK(getCall(mid, "h").classQualifier == &base);
    CHECK(getCall(mid, "j").classQualifier == &base);

    auto& viaHandle = getCall(mid, "i");
    CHECK(viaHandle.classQualifier == nullptr);
    CHECK(viaHandle.thisClass() != nullptr);

    auto& genericCall = getCall(m2, "a");
    REQUIRE(genericCall.classQualifier);
    CHECK(genericCall.classQualifier == m2.getBaseClass());
}

TEST_CASE("Method with extends specifier and missing name regress") {
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
module m;
class base; virtual function void f2(); endfunction endclass
class A extends base; virtual function :extends void); endfunction endclass
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::ExpectedIdentifier);
    CHECK(diags[1].code == diag::EmptyStatement);
}

TEST_CASE("Non-static member access from classes with missing names regress") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    int asdf;
    function void bar; endfunction
endclass

class extends C;
    static function void baz; bar(); endfunction
    static int z = asdf;
endclass

class D;
    int x;
    function void foo; endfunction

    class
        static int y = x + 1;
        function void func; foo(); endfunction
    endclass
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 6);
    CHECK(diags[0].code == diag::ExpectedIdentifier);
    CHECK(diags[1].code == diag::NonStaticClassMethod);
    CHECK(diags[2].code == diag::NonStaticClassProperty);
    CHECK(diags[3].code == diag::ExpectedIdentifier);
    CHECK(diags[4].code == diag::NonStaticClassProperty);
    CHECK(diags[5].code == diag::NonStaticClassMethod);
}

TEST_CASE("Interface class methods implemented with derived class return types") {
    auto tree = SyntaxTree::fromText(R"(
class R; endclass
class R2 extends R; endclass
class Other; endclass

interface class A;
    pure virtual function R f();
    pure virtual function R g();
endclass

interface class B extends A;
    pure virtual function R2 f();
endclass

class X implements B;
    virtual function R2 f();
        return null;
    endfunction
    virtual function Other g();
        return null;
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::VirtualReturnMismatch);
}

TEST_CASE("Instance constants can only be assigned by their own class constructor") {
    // An instance constant can only be assigned in the constructor of the class
    // that declares it, on the object being constructed [8.19].
    auto tree = SyntaxTree::fromText(R"(
class A;
    const int ic;
    const int jc;
    const int kc;
    extern function new(bit b = 0);
endclass

function A::new(bit b = 0);
    ic = 1;
    this.jc = 2;
    if (b) begin kc = 3; end
endfunction

class P #(int N = 1);
    const int ic;
    function new(); ic = N; endfunction
endclass

class B extends A;
    const int bc;
    function new();
        super.new();
        bc = ic;
        ic = 5;
        super.jc = 6;
    endfunction
endclass

class C;
    const int ic;
    function new(C other, A a);
        ic = 1;
        other.ic = 2;
        a.kc = 3;
    endfunction
endclass

module top;
    P #(3) p;
    B b;
    C c;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 4);
    for (auto& d : diags)
        CHECK(d.code == diag::AssignmentToConstVar);
}

TEST_CASE("Instance constant assigned more than once in a constructor") {
    // An instance constant can only be assigned once in its constructor [8.19].
    // Assignments on separate branches count too.
    auto tree = SyntaxTree::fromText(R"(
class A;
    const int ic;
    const int jc;
    const int kc;
    const int lc;
    int v;
    function new(bit b = 0);
        ic = 1;
        ic = 2;
        if (b) jc = 1;
        else jc = 2;
        kc = 1;
        this.kc = 2;
        lc = 1;
        v = 1;
        v = 2;
    endfunction
endclass

module top;
    A a;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    for (auto& d : diags)
        CHECK(d.code == diag::ConstVarReassign);
}

TEST_CASE("Automatic class property") {
    // A class body isn't a procedural context, so automatic isn't allowed [A.2.1.3].
    auto tree = SyntaxTree::fromText(R"(
class C;
    automatic int h;
    var int v;
    static int s;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::AutomaticClassProperty);
}

TEST_CASE("const ref and ref static are distinct argument directions") {
    // Overrides and out-of-block definitions must match the qualifiers of a
    // ref argument, since const ref and ref static are distinct directions [8.20, 8.24].
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class B;
    virtual function void f1(ref static int a); endfunction
    virtual function void f2(const ref int a); endfunction
    virtual function void f3(const ref int a, b); endfunction
    virtual function void f4(ref int a); endfunction
endclass

class D extends B;
    virtual function void f1(ref int a); endfunction
    virtual function void f2(ref int a); endfunction
    virtual function void f3(const ref int a, b); endfunction
    virtual function void f4(ref int a); endfunction
endclass

interface class I;
    pure virtual function void g(const ref int a);
endclass

class C implements I;
    virtual function void g(ref int a); endfunction
    extern function void h1(const ref int x);
    extern function void h2(ref static int x);
    extern function void h3(const ref int x);
endclass

function void C::h1(ref int x); endfunction
function void C::h2(ref int x); endfunction
function void C::h3(const ref int x); endfunction
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::VirtualArgDirectionMismatch);
    CHECK(diags[1].code == diag::VirtualArgDirectionMismatch);
    CHECK(diags[2].code == diag::VirtualArgDirectionMismatch);
    CHECK(diags[3].code == diag::MethodArgDirectionMismatch);
    CHECK(diags[4].code == diag::MethodArgDirectionMismatch);
}

TEST_CASE("Static method with the name of a base virtual or final method") {
    // A static method can't be virtual, so it can't override a virtual method,
    // which must remain virtual, or a final one [8.20].
    auto options = optionsFor(LanguageVersion::v1800_2023);
    auto tree = SyntaxTree::fromText(R"(
class A;
    function void n(); endfunction
    static function void s(); endfunction
    virtual function void v(); endfunction
    function :final void g(); endfunction
    virtual task t(); endtask
endclass

class B extends A;
    static function void n(); endfunction
    static function void s(); endfunction
    static function void v(); endfunction
    static function void g(); endfunction
endclass

class C extends A;
    extern static task t();
endclass

task C::t(); endtask
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::StaticOverridesVirtual);
    CHECK(diags[1].code == diag::OverridingFinal);
    CHECK(diags[2].code == diag::StaticOverridesVirtual);
}

TEST_CASE("Selecting a type through a type parameter or interface-based typedef") {
    // A type can be selected with :: through a type parameter or interface-based
    // typedef only in a typedef, type operator, or type parameter assignment [8.23].
    // Use the default language version to check that the type operator is allowed.
    Bag options;
    auto tree = SyntaxTree::fromText(R"(
class K;
    typedef int it;
    static int sv;
    static function int sf(); return 1; endfunction
endclass

class P #(type X = int); endclass

class Q #(type T = K);
    T::it bad1;
    int a = T::sv;
    int b = T::sf();
    P #(T::it) p;
    typedef T::it it2;
    var type(T::it) v;
    localparam type LT = T::it;
endclass

interface I;
    class CC; typedef int t; endclass
    typedef CC ct;
endinterface

module m(I i);
    typedef i.ct ict;
    typedef ict ict2;
    ict::t bad2;
    ict2::t bad3;
    typedef ict::t t2;
endmodule

module top;
    I i();
    m mm(i);
    Q q;
endmodule
)",
                                     options);

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    for (auto& d : diags)
        CHECK(d.code == diag::ScopeRestrictedPrefix);
}

TEST_CASE("Interface class that extends itself") {
    // An interface class has to be declared before it is extended [8.26.4].
    auto tree = SyntaxTree::fromText(R"(
interface class A;
    pure virtual function void a();
endclass

interface class X extends X;
    pure virtual function void f();
endclass

interface class Y #(int N = 1) extends Y, A;
    pure virtual function void g();
endclass

interface class Z extends A;
endclass

module top;
    X x;
    Y y;
    Z z;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::ClassInheritanceCycle);
    CHECK(diags[1].code == diag::ClassInheritanceCycle);
}

TEST_CASE("Interface class method default values must be constant") {
    // Default values of interface class methods must be constant expressions [8.26.8].
    // Ordinary class methods have no such restriction.
    auto tree = SyntaxTree::fromText(R"(
int g;
function automatic int nonconst(); return g; endfunction

typedef enum { RED, GREEN } color_e;

interface class A #(int P = 2, type T = int);
    pure virtual function void h1(int a = g);
    pure virtual function void h2(int a = nonconst());
    pure virtual function void h3(int a, int b = a);
    pure virtual function void ok1(int a = P * 2, int b = $bits(T));
    pure virtual function void ok2(color_e c = GREEN, string s = "x");
endclass

class C implements A;
    virtual function void h1(int a = g); endfunction
    virtual function void h2(int a = nonconst()); endfunction
    virtual function void h3(int a, int b = a); endfunction
    virtual function void ok1(int a = 4, int b = 32); endfunction
    virtual function void ok2(color_e c = GREEN, string s = "x"); endfunction
endclass

module top;
    C c;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::IfaceMethodDefaultNotConst);
    CHECK(diags[1].code == diag::IfaceMethodDefaultNotConst);
    CHECK(diags[2].code == diag::IfaceMethodDefaultNotConst);
}

TEST_CASE("Associative array size is not a random variable") {
    // Only the size of a dynamic array or queue can appear in solve...before and
    // disable soft; the size of an associative array is not randomizable [18.4].
    auto tree = SyntaxTree::fromText(R"(
typedef int aa_t[string];
class C;
    rand int aa[int];
    rand aa_t ab;
    rand int da[];
    rand int q[$];
    rand int x;
    constraint c1 { solve aa.size before x; }
    constraint c2 { disable soft ab.size; }
    constraint c3 { solve da.size, q.size before x; disable soft da.size; disable soft q.size; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::BadSolveBefore);
    CHECK(diags[1].code == diag::BadDisableSoft);
}

TEST_CASE("Duplicate loop variables in a foreach constraint") {
    // The loop variables share the scope of the foreach constraint [18.5.7.1].
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand int A[2][3];
    rand int B[2][3][4];
    rand int D[3];
    rand int x;
    constraint c1 { foreach (A[i,i]) x > i; }
    constraint c2 { foreach (B[i,,i]) x > i; }
    constraint c3 { foreach (A[i,j]) x > i + j; }
    constraint c4 { foreach (A[i]) { foreach (D[i]) x > i; } }
endclass

module top;
    C c;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::Redefinition);
    CHECK(diags[1].code == diag::Redefinition);
}

TEST_CASE("Uninstantiated generic class self-reference matches itself -- GH #2162") {
    auto tree = SyntaxTree::fromText(R"(
class container #(type T = int, int N = 4);
  typedef struct { T value; logic [N-1:0] v; } record_t;
  record_t records[$];

  function void copy_from(container#(T, N) other);
    records = other.records;
  endfunction
endclass

module top;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Uninstantiated generic class nominal types match other specializations") {
    auto tree = SyntaxTree::fromText(R"(
class D #(type U = int);
  U u;
endclass

class C #(int N = 4, type T = int);
  typedef struct { int a; } s_t;
  typedef struct { T value; logic [N-1:0] v; } srec_t;
  typedef union { T value; int v; } urec_t;
  typedef struct { D#(T) d; } drec_t;
  typedef struct { urec_t u; } nest_t;
  typedef enum { A, B = N } e_t;
  class Inner; endclass

  s_t s;
  srec_t srecs[$];
  urec_t urecs[$];
  drec_t drecs;
  nest_t n;
  e_t e;
  Inner in;

  function void f(C#() o, C#(N) o2);
    s = o.s;
    srecs = o.srecs;
    srecs = o2.srecs;
    urecs = o.urecs;
    drecs = o.drecs;
    n = o.n;
    e = o.e;
    in = o.in;
  endfunction
endclass

module top;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Nominal types from distinct instantiated specializations still mismatch") {
    auto tree = SyntaxTree::fromText(R"(
class C #(type T = int);
  typedef struct { int a; } s_t;
  typedef enum { A, B } e_t;
  s_t s;
  e_t e;
  function void f(C#(real) o);
    s = o.s;
    e = o.e;
  endfunction
endclass

module top;
  C#(int) c;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::NoImplicitConversion);
    CHECK(diags[1].code == diag::NoImplicitConversion);
}

TEST_CASE("super.new inside begin-end blocks") {
    auto tree = SyntaxTree::fromText(R"(
class base;
    function new(string name);
    endfunction
endclass

class A extends base;
    function new(string name);
        begin
            super.new(name);
        end
    endfunction
endclass

class B extends base;
    function new(string name);
        int i;
        begin : blk
            int j;
            begin
                super.new(name);
                j = 1;
            end
        end
    endfunction
endclass

class C extends base;
    function new(string name);
        blah();
        begin
            super.new(name);
        end
    endfunction

    function void blah();
    endfunction
endclass

class D extends base;
    function new(string name);
        fork
            super.new(name);
        join_none
    endfunction
endclass

module top;
    A a = new("a");
    B b = new("b");
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    std::string str = "\n" + report(diags);
    CHECK(str == R"(
source:20:13: warning: unnamed 'begin'/'end' block has no effect here [-Wunnecessary-block]
            begin
            ^~~~~
source:31:9: warning: unnamed 'begin'/'end' block has no effect here [-Wunnecessary-block]
        begin
        ^~~~~
source:32:19: error: super class constructor can only be called from the first statement in a derived class's constructor
            super.new(name);
            ~~~~~~^~~
source:43:19: error: super class constructor can only be called from the first statement in a derived class's constructor
            super.new(name);
            ~~~~~~^~~
)");
}

TEST_CASE("Class specializations with matching integral type arguments are the same") {
    auto tree = SyntaxTree::fromText(R"(
class box #(type T = int unsigned);
  typedef enum { empty, full } state_t;
endclass

module top;
  typedef bit [31:0] word_t;
  typedef logic [31:0] lword_t;
  box#(int unsigned)::state_t a;
  box#(word_t)::state_t b;
  box#(bit signed [31:0])::state_t c;
  box#(int)::state_t d;
  box#(lword_t)::state_t e;
  initial begin
    a = b;
    c = d;
    a = e;
  end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::NoImplicitConversion);
}

TEST_CASE("Uninstantiated generic class with type parameter base members") {
    auto tree = SyntaxTree::fromText(R"(
class base;
  function void configure();
  endfunction

  function string describe();
    return "base";
  endfunction
endclass

class debug #(type T = base) extends T;
endclass

class component #(type T = base) extends debug#(T);
  function void run();
    super.configure();
    $display(describe());
  endfunction
endclass

class other;
endclass

class user;
  function void run();
    component#(other) c;
    c.configure();
  endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // Only the concrete misuse should be reported, not the
    // uninstantiated version of the generic class.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::UnknownClassMember);
    CHECK(diags[1].code == diag::UndeclaredIdentifier);
    CHECK(diags[2].code == diag::UnknownMember);
}

TEST_CASE("Packed struct members and selects are random variables in constraints") {
    // A rand packed struct or union is a single integral random variable [18.4], so
    // members of it can be named anywhere a select of it can.
    auto tree = SyntaxTree::fromText(R"(
class C;
    typedef struct packed { bit [3:0] hi; bit [3:0] lo; } w_t;
    typedef union packed { bit [31:0] raw; } d_t;
    typedef struct packed { int first; bit [3:0][1:0] ids; } p_t;
    typedef struct { rand w_t p; } u_t;
    rand w_t word;
    rand d_t data;
    rand p_t pd;
    rand u_t u;
    randc w_t rc;
    rand int x;
    constraint c1 { solve word[7:4] before x; solve word.hi before x; }
    constraint c2 { soft word.lo == 1; disable soft word.lo; }
    constraint c3 { unique {data.raw[31:16], data.raw[15:0]}; }
    constraint c4 { solve pd.first before x; unique {pd.ids[0], pd.ids[1]}; }
    constraint c5 { solve u.p.hi before x; disable soft u.p.lo; }
    constraint c6 { soft rc.lo == 1; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::RandCInSoft);
}

TEST_CASE("Non-rand unpacked struct members in constraints") {
    // Members of an unpacked struct are only random if they are declared rand [18.4].
    auto tree = SyntaxTree::fromText(R"(
class C;
    typedef struct { int first; int second; bit [3:0][1:0] ids; rand int r; } data_t;
    rand data_t data;
    constraint c1 { solve data.first before data.r; }
    constraint c2 { disable soft data.second; disable soft data.r; }

    // Uniqueness items can be state variables, so no warning here.
    constraint c3 { unique {data.ids[0], data.ids[1]}; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::NonRandStructMember);
    CHECK(diags[1].code == diag::NonRandStructMember);
}

TEST_CASE("Uniqueness constraint item types come from the item expression") {
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand bit [31:0] a;
    rand bit [3:0] b;
    rand int arr[4];
    rand int q[$];
    constraint c1 { unique {a[3:0], b, a[7:4]}; }
    constraint c2 { unique {arr, arr[1], q[2], q}; }
    constraint c3 { unique {a[3:0], a[7:0]}; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InequivalentUniquenessTypes);
}

TEST_CASE("this handle in the type of a class property is not a constant") {
    auto tree = SyntaxTree::fromText(R"(
class B0 #(int P = 3);
endclass

class C #(int Q = 1);
endclass

class B1 extends B0#(5);
    bit [this.P-1:0] v;
    C#(this.P) h;
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::ConstEvalClassType);
    CHECK(diags[1].code == diag::ConstEvalClassType);
}

TEST_CASE("generic class specializations iterate in creation order (SVMake K-483)") {
    // The specialization map is hashed on keys holding pointers, so walking it directly gave a different order from
    // run to run -- and every ASTVisitor walk of a GenericClassDef visits its specializations in that order. A design
    // tool that numbers what it visits needs the order the specializations were made in.
    auto tree = SyntaxTree::fromText(R"(
package p;
class C;
endclass
class D;
endclass
class Fifo #(type T = int, int N = 0);
    T v;
endclass
endpackage
module top;
    p::Fifo #(p::C, 3) a;
    p::Fifo #(p::D, 1) b;
    p::Fifo #(int, 7) c;
    p::Fifo #(p::C, 2) d;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto* package = compilation.getPackage("p");
    REQUIRE(package != nullptr);
    auto* fifoSym = package->find("Fifo");
    REQUIRE(fifoSym != nullptr);
    REQUIRE(fifoSym->kind == SymbolKind::GenericClassDef);
    auto& fifo = fifoSym->as<GenericClassDefSymbol>();
    std::vector<std::string> order;
    for (auto specPtr : fifo.specializations()) {
        auto& spec = *specPtr;
        REQUIRE(spec.getCanonicalType().kind == SymbolKind::ClassType);
        auto& cls = spec.getCanonicalType().as<ClassType>();
        std::string text;
        for (auto& member : cls.members()) {
            if (member.kind == SymbolKind::Parameter)
                text += member.as<ParameterSymbol>().getValue().toString();
            else if (member.kind == SymbolKind::TypeParameter)
                text += member.as<TypeParameterSymbol>().targetType.getType().toString() + ",";
        }
        order.push_back(text);
    }
    REQUIRE(order.size() == 4);
    CHECK(order[0] == "p::C,3");
    CHECK(order[1] == "p::D,1");
    CHECK(order[2] == "int,7");
    CHECK(order[3] == "p::C,2");
}

// Who asked for each specialization of a generic class is remembered (SVMake K-1635): `spec_pkg`
// stands for a package the tool leaves out of the design.
static std::set<std::string> requestedSpecializations(
    const Scope& scope, std::string_view generic, function_ref<bool(const Symbol&)> isLive) {
    std::set<std::string> result;
    auto sym = scope.find(generic);
    REQUIRE(sym != nullptr);
    REQUIRE(sym->kind == SymbolKind::GenericClassDef);
    for (auto type : sym->as<GenericClassDefSymbol>().specializations()) {
        auto& cls = type->getCanonicalType().as<ClassType>();
        CHECK(!cls.isExcludedFromDesign());
        if (cls.isRequestedBy(isLive)) {
            auto& param = cls.genericParameters[0]->as<TypeParameterSymbol>();
            result.insert(param.targetType.getType().getCanonicalType().toString());
        }
    }
    return result;
}

TEST_CASE("SVMake K-1635: every scope that asks for a specialization is remembered") {
    const std::string ref = R"(
package ref_pkg;
  class H #(type T = int); endclass
  class G #(type T = int); localparam int W = $bits(T); H#(T) h; endclass
  class D #(type T = bit); endclass
  class E #(type T = bit); endclass
  class P #(type T = int, type Q = H#(T)); Q q; endclass
endpackage
)";
    const std::string spec = R"(
package spec_pkg;
  typedef ref_pkg::G#(byte) gb_t;
  typedef ref_pkg::G#(shortint) gs_t;
  ref_pkg::D d;
  ref_pkg::E e;
  typedef ref_pkg::P#(real) p_t;
  typedef ref_pkg::G#(time) gt_t;
endpackage
package live_pkg;
  typedef ref_pkg::G#(time) gt_t;
endpackage
)";
    const std::string top = R"(
module top;
  ref_pkg::G#(int) gi;
  ref_pkg::G#(shortint) gs;
  ref_pkg::D d;
  ref_pkg::P#(real) p;
  logic [ref_pkg::G#(longint)::W-1:0] w;
  if (0) begin : g ref_pkg::G#(byte) dead; ref_pkg::E dead_e; end
endmodule
)";

    // Both orders of asking: the package's text is elaborated first, then the module's; and the reverse.
    for (bool packageFirst : {true, false}) {
        auto tree = SyntaxTree::fromText(ref + spec + top);
        Compilation compilation;
        compilation.addSyntaxTree(tree);

        auto specPkg = compilation.getPackage("spec_pkg");
        auto refPkg = compilation.getPackage("ref_pkg");
        auto livePkg = compilation.getPackage("live_pkg");
        REQUIRE(specPkg != nullptr);
        REQUIRE(refPkg != nullptr);
        REQUIRE(livePkg != nullptr);

        auto elaboratePackage = [&] {
            for (auto name : {"gb_t", "gs_t", "p_t", "gt_t"})
                specPkg->find(name)->as<Type>().getCanonicalType();
            for (auto name : {"d", "e"})
                specPkg->find(name)->as<VariableSymbol>().getType();
        };
        auto elaborateTop = [&] {
            livePkg->find("gt_t")->as<Type>().getCanonicalType();
            auto& body = compilation.getRoot().topInstances[0]->body;
            for (auto name : {"gi", "gs", "d", "p", "w"})
                body.find(name)->as<VariableSymbol>().getType();
            auto& dead = body.find("g")->as<GenerateBlockSymbol>();
            for (auto name : {"dead", "dead_e"})
                dead.find(name)->as<VariableSymbol>().getType();
        };
        if (packageFirst) {
            elaboratePackage();
            elaborateTop();
            auto& g = refPkg->find("G")->as<GenericClassDefSymbol>();
            auto first = g.specializations()[0]->as<ClassType>().genericParameters[0];
            CHECK(first->as<TypeParameterSymbol>().targetType.getType().toString() == "byte");
        }
        else {
            elaborateTop();
            elaboratePackage();
        }
        NO_COMPILATION_ERRORS;

        // A specialization is live when it is itself asked for by something live.
        std::function<bool(const Symbol&)> live = [&](const Symbol& asker) {
            if (asker.kind == SymbolKind::ClassType)
                return asker.as<ClassType>().isRequestedBy(live);
            return &asker != specPkg;
        };
        using Names = std::set<std::string>;
        CHECK(requestedSpecializations(*refPkg, "G", live) ==
              Names{"int", "shortint", "longint", "time"});
        CHECK(requestedSpecializations(*refPkg, "H", live) ==
              Names{"int", "shortint", "longint", "time", "real"});
        CHECK(requestedSpecializations(*refPkg, "D", live) == Names{"bit"});
        CHECK(requestedSpecializations(*refPkg, "E", live) == Names{});
        CHECK(requestedSpecializations(*refPkg, "P", live) == Names{"real"});

        auto all = [](const Symbol&) { return true; };
        CHECK(requestedSpecializations(*refPkg, "G", all) ==
              Names{"int", "shortint", "longint", "time", "byte"});

        // Nothing is live: only what the design itself asked for is left. Every asker named is one
        // that the generic class lists, not a copy made to look a specialization up.
        auto none = [](const Symbol& asker) {
            if (asker.kind == SymbolKind::ClassType) {
                auto listed = asker.as<ClassType>().genericClass->specializations();
                CHECK(std::ranges::find(listed, &asker.as<Type>()) != listed.end());
            }
            return false;
        };
        CHECK(requestedSpecializations(*refPkg, "G", none) ==
              Names{"int", "shortint", "longint"});
        CHECK(requestedSpecializations(*refPkg, "H", none) == Names{});
    }
}

TEST_CASE("SVMake K-1635: a specialization nobody is known to have asked for counts as requested") {
    Compilation compilation;
    ClassType cls(compilation, "c", SourceLocation::NoLocation);
    CHECK(cls.isRequestedBy([](const Symbol&) { return false; }));
}

TEST_CASE("SVMake K-4812: a request by a class in code that is not elaborated is no request by the design") {
    const std::string pkg = R"(
package p;
  class R #(type T = int, int I = 0); static int s = I; endclass
  class Q #(type T = int) extends R#(T, 10); R#(T, 20) m; class N; typedef R#(T, 30) id; endclass endclass
  class C; endclass
endpackage
interface vi #(type T = int); class L; typedef p::R#(T, 40) id; endclass endinterface
)";
    const std::string dead[] = {
        "class D; typedef p::R#(byte, 1) id; endclass",
        "class D; p::R#(byte, 1) m; endclass",
        "class D extends p::R#(byte, 1); endclass",
        "class D; function int f(); return p::R#(byte, 1)::s; endfunction endclass",
        "class D; extern function int f(); endclass "
        "function int D::f(); return p::R#(byte, 1)::s; endfunction",
        "class D; class E; typedef p::R#(byte, 1) id; endclass endclass",
        "class D; typedef p::R#(p::C, 1) id; endclass",
        "class D; typedef p::R#(D, 1) id; endclass",
        "class D; typedef p::Q#(byte) id; endclass",
        "class D; p::Q#(byte)::N m; endclass",
        "p::Q#(byte)::N x; class D; typedef p::R#(byte, 1) id; endclass"};

    // The numbers I of the specializations of R that the design asks for.
    auto live = [](Compilation& compilation) {
        std::function<bool(const Symbol&)> isLive = [&](const Symbol& asker) {
            return asker.kind != SymbolKind::ClassType || asker.as<ClassType>().isRequestedBy(isLive);
        };
        std::multiset<int> result;
        auto& generic = compilation.getPackage("p")->find("R")->as<GenericClassDefSymbol>();
        for (auto type : generic.specializations()) {
            auto& cls = type->as<ClassType>();
            if (cls.isRequestedBy(isLive))
                result.insert(*cls.genericParameters[1]->as<ParameterSymbol>().getValue().integer().as<int>());
        }
        return result;
    };

    for (auto& text : dead) {
        for (int form = 0; form < 4; form++) {
            for (bool first : {true, false}) {
                std::string outside = form == 0   ? "if (0) begin : g " + text + " end "
                                      : form == 1 ? "if (1) begin : h if (0) begin : g " + text + " end end "
                                      : form == 2 ? "module u; " + text + " endmodule"
                                                  : "interface u; " + text + " endinterface";
                std::string mention = "class K; typedef p::R#(shortint, 2) id; endclass ";
                std::string source = pkg;
                if (form < 2)
                    source += "module t; " + (first ? outside + mention : mention + outside) + " endmodule\n";
                else if (first)
                    source += outside + "\nmodule t; " + mention + " endmodule\n";
                else
                    source += "module t; " + mention + " endmodule\n" + outside + "\n";

                CompilationOptions options;
                options.topModules.emplace("t");
                Compilation compilation(options);
                compilation.addSyntaxTree(SyntaxTree::fromText(source));
                NO_COMPILATION_ERRORS;
                CAPTURE(source);
                CHECK(live(compilation) == std::multiset<int>{2});

                // The same text in the design is a request by the design.
                Compilation taken;
                taken.addSyntaxTree(SyntaxTree::fromText(pkg + "module t; " + mention + text + " endmodule\n"));
                auto& diags = taken.getAllDiagnostics();
                CHECK(diags.empty());
                CHECK(live(taken).size() > 1);
            }
        }
    }

    // Both ask: the design or a package wins, whoever is first. The body of an interface that a virtual interface
    // type makes asks for nothing, whoever names the type (SVMake K-4835).
    for (auto& [text, expected] :
         {std::pair<std::string, std::multiset<int>>{
              "if (0) begin : g class D; typedef p::R#(byte, 1) id; endclass end "
              "class K; typedef p::R#(byte, 1) id; endclass", {1}},
          {"class K; typedef p::R#(byte, 1) id; endclass "
           "if (0) begin : g class D; typedef p::R#(byte, 1) id; endclass end", {1}},
          {"endmodule package q; typedef p::R#(byte, 1) id; endpackage module t2; "
           "if (0) begin : g class D; typedef p::R#(byte, 1) id; endclass end", {1}},
          {"if (0) begin : g class D; virtual vi#(bit) v; endclass end virtual vi#(bit) w;", {}}}) {
        Compilation compilation;
        compilation.addSyntaxTree(SyntaxTree::fromText(pkg + "module t; " + text + " endmodule\n"));
        NO_COMPILATION_ERRORS;
        CAPTURE(text);
        CHECK(live(compilation) == expected);
    }
}

TEST_CASE("SVMake K-4835: the body of a virtual interface type names no class for the design; an access does") {
    // The numbers I of the specializations of R that the design asks for.
    auto live = [](Compilation& compilation) {
        std::function<bool(const Symbol&)> isLive = [&](const Symbol& asker) {
            return asker.kind != SymbolKind::ClassType || asker.as<ClassType>().isRequestedBy(isLive);
        };
        std::multiset<int> result;
        auto& generic = compilation.getPackage("p")->find("R")->as<GenericClassDefSymbol>();
        for (auto type : generic.specializations()) {
            auto& cls = type->as<ClassType>();
            if (cls.isRequestedBy(isLive))
                result.insert(*cls.genericParameters[1]->as<ParameterSymbol>().getValue().integer().as<int>());
        }
        return result;
    };

    const std::string decls = R"(
package p;
  class R #(type T = int, int I = 0); static int s = I; class N; endclass endclass
  class C #(type T = int); endclass
endpackage
interface ii #(type T = int); int i; endinterface
interface ni #(type T = int); p::R#(T, 8) a; endinterface
interface vi #(type T = int);
  p::R#(T, 1) a;
  p::R#(T, 2) b[$];
  struct { int x; p::R#(T, 3) f[2]; } c;
  int d[p::R#(T, 4)];
  p::C#(p::C#(p::R#(T, 5))) e;
  function p::R#(T, 6) g(); return null; endfunction
  function virtual ii#(p::R#(T, 7)) h(); return null; endfunction
  ni#(T) n();
  p::R#(T, 9)::N o;
  int i;
endinterface

checker ck; int x = p::R#(bit, 14)::s; endchecker
interface mi #(type T = int); class M; p::R#(T, 13) m; endclass endinterface
interface ki #(type T = int);
  class K; p::R#(T, 11) m; endclass
  class L; p::R#(T, 12) m; endclass
  class G #(type U = int); p::R#(U, 15) m; endclass
  if (0) begin : z class D; typedef G#(byte) id; endclass end
  mi#(T) n();
  ck c();
  K k;
  K q[$];
  int i;
endinterface
)";
    const std::multiset<int> allOfV{1, 2, 3, 4, 5, 6, 7, 8, 9};
    const std::multiset<int> allOfK{11, 12, 13, 14};

    for (auto& [text, expected] : std::vector<std::pair<std::string, std::multiset<int>>>{
             // The type alone, and the type beside an instance.
             {"virtual vi#(bit) w;", {}},
             {"virtual ki#(bit) w;", {}},
             {"class X; virtual vi#(bit) w; endclass X x;", {}},
             {"p::C#(virtual vi#(bit)) x;", {}},
             {"if (0) begin : g class D; virtual vi#(bit) v; endclass end", {}},
             {"vi#(bit) u();", allOfV},
             {"virtual vi#(bit) w; vi#(bit) u();", allOfV},
             {"vi#(bit) u(); virtual vi#(bit) w;", allOfV},
             {"virtual vi#(bit) w; vi#(byte) u();", allOfV},
             {"virtual ki#(bit) w; ki#(bit) u();", allOfK},
             {"ki#(bit) u(); virtual ki#(bit) w;", allOfK},
             {"virtual vi#(bit) w; ni#(bit) u();", {8}},
             {"ni#(bit) u(); virtual vi#(bit) w;", {8}},
             // Every way in which a type holds a class.
             {"virtual vi#(bit) w; initial w.a = null;", {1}},
             {"virtual vi#(bit) w; initial w.b.delete();", {2}},
             {"virtual vi#(bit) w; initial w.c.x = 1;", {3}},
             {"virtual vi#(bit) w; initial w.d.delete();", {4}},
             {"virtual vi#(bit) w; initial w.e = null;", {5}},
             {"virtual vi#(bit) w; initial void'(w.g());", {6}},
             {"virtual vi#(bit) w; initial void'(w.h());", {7}},
             {"virtual vi#(bit) w; initial w.n.a = null;", {8}},
             {"virtual vi#(bit) w; initial w.o = null;", {9}},
             {"virtual vi#(bit) w; initial w.i = 1;", {}},
             {"virtual vi#(bit) w; typedef type(w.a) rt; int y = rt::s;", {1}},
             {"class X; virtual vi#(bit) w; endclass X x; initial x.w.a = null;", {1}},
             // Who does it.
             {"virtual vi#(bit) w; if (0) begin : g initial w.a = null; end", {}},
             {"virtual vi#(bit) w; if (0) begin : g class D; function void f(); w.a = null; endfunction endclass end", {}},
             {"virtual vi#(bit) w; class G#(type U = int); function void f(); w.a = null; endfunction endclass "
              "if (0) begin : g class D; typedef G#(bit) id; endclass end", {}},
             {"virtual vi#(bit) w; class G#(type U = int); function void f(); w.a = null; endfunction endclass "
              "class D; typedef G#(bit) id; endclass", {1}},
             // A class of the interface brings what the body names, those of a nested instance and a checker too.
             // G#(byte) asks for what it names as itself, and only a block that isn't elaborated names G#(byte).
             {"virtual ki#(bit) w; initial w.k = null;", allOfK},
             {"virtual ki#(bit) w; initial w.q.delete();", allOfK},
             {"virtual ki#(bit) w; initial w.i = 1;", {}},
             {"virtual ki#(bit) w; if (0) begin : g initial w.k = null; end", {}},
             {"virtual ki#(bit) w; class G#(type U = int); function void f(); w.k = null; endfunction endclass "
              "if (0) begin : g class D; typedef G#(bit) id; endclass end", {}},
         }) {
        CompilationOptions options;
        options.topModules.emplace("t");
        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(decls + "module t; " + text + " endmodule\n"));
        NO_COMPILATION_ERRORS;
        CAPTURE(text);
        CHECK(live(compilation) == expected);
    }

    // The access comes after everything that the body names is known.
    for (auto& [name, expr, expected] : std::vector<std::tuple<std::string, std::string, std::multiset<int>>>{
             {"vi", "w.a", {1}}, {"vi", "w.i", {}}, {"ki", "w.k", allOfK}, {"ki", "w.i", {}}}) {
        CompilationOptions options;
        options.topModules.emplace("t");
        Compilation compilation(options);
        compilation.addSyntaxTree(
            SyntaxTree::fromText(decls + "module t; virtual " + name + "#(bit) w; endmodule\n"));
        NO_COMPILATION_ERRORS;
        CHECK(live(compilation).empty());

        auto tree = SyntaxTree::fromText(expr);
        ASTContext context(compilation.getRoot().topInstances[0]->body, LookupLocation::max);
        CHECK(!Expression::bind(tree->root().as<ExpressionSyntax>(), context).bad());
        CAPTURE(expr);
        CHECK(live(compilation) == expected);
    }
}

TEST_CASE("SVMake K-4812: an excluded specialization is visited by no one, and a late request takes it back") {
    auto tree = SyntaxTree::fromText(R"(
package p;
  class R #(int I = 0); static int s = I; endclass
endpackage
module t;
  if (0) begin : g class D; typedef p::R#(1) id; endclass end
  if (1) begin : h class E; typedef p::R#(2) id; endclass end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& generic = compilation.getPackage("p")->find("R")->as<GenericClassDefSymbol>();
    auto specs = generic.specializations();
    REQUIRE(specs.size() == 2);
    auto isOut = [](const Type* type) { return type->as<ClassType>().isRequestedOutside(); };
    REQUIRE(isOut(specs[0]) != isOut(specs[1]));
    auto& out = (isOut(specs[0]) ? specs[0] : specs[1])->as<ClassType>();
    CHECK(!out.isRequestedBy([](const Symbol&) { return true; }));

    auto visited = [&] {
        int count = 0;
        compilation.getRoot().visit(makeVisitor([&](auto& v, const ClassPropertySymbol& p) {
            count += p.name == "s";
            v.visitDefault(p);
        }));
        return count;
    };
    CHECK(visited() == 2);
    out.excludeFromDesign();
    CHECK(visited() == 1);
    CHECK(out.toString() == "p::R#(1)");

    // Outside code asks again: nothing changes. The design does: it is taken back.
    auto& body = compilation.getRoot().topInstances[0]->body;
    ASTContext inside(body.find("h")->as<GenerateBlockSymbol>(), LookupLocation::max);
    ASTContext outside(body.find("g")->as<GenerateBlockSymbol>().find("D")->as<ClassType>(), LookupLocation::max);
    auto name = SyntaxTree::fromText("p::R#(1) x;");
    auto& syntax = *name->root().as<DataDeclarationSyntax>().type;
    compilation.getType(syntax, outside);
    CHECK(out.isExcludedFromDesign());
    CHECK(!out.isRequestedLate());
    CHECK(&compilation.getType(syntax, inside).getCanonicalType() == &out);
    CHECK(!out.isExcludedFromDesign());
    CHECK(out.isRequestedLate());
    CHECK(visited() == 2);
}

TEST_CASE("SVMake K-4897: a name behind an excluded class or package is found by code that is bound late") {
    // `go` is a method of a specialization that only an untaken block names, so nobody binds its body
    // before the exclusion. It reaches R#(1) through a typedef of a dead class, or names a package
    // that was left out.
    for (std::string_view use : {
             "return T::rt::f();",
             "return T::rt::s;",
             "return T::rt::N;",
             "T::rt::tt v; v = 4; return v;",
             "return q::f();",
             "return q::s;",
             "return q::N;",
             "q::tt v; v = 4; return v;",
             "return q::rt::f();"}) {
        CAPTURE(use);

        auto tree = SyntaxTree::fromText(fmt::format(R"(
package p;
  class R #(int I = 0);
    static int s = I; parameter int N = 3; typedef int tt;
    static function int f(); return s; endfunction
  endclass
endpackage
package q;
  int s; parameter int N = 3; typedef int tt; typedef p::R#(1) rt;
  function automatic int f(); return s; endfunction
endpackage
class drv #(type T = int);
  static function int go(); {} endfunction
endclass
module t;
  if (0) begin : g
    class D; typedef p::R#(1) rt; endclass
    int x = drv#(D)::go();
  end
endmodule
)", use));
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        NO_COMPILATION_ERRORS;

        auto specs = compilation.getPackage("p")->find("R")->as<GenericClassDefSymbol>().specializations();
        REQUIRE(specs.size() == 1);
        auto& klass = specs[0]->as<ClassType>();
        auto package = compilation.getPackage("q");
        klass.excludeFromDesign();
        package->excludeFromDesign();

        auto& block = compilation.getRoot().topInstances[0]->body.find("g")->as<GenerateBlockSymbol>();
        auto init = block.find("x")->as<VariableSymbol>().getInitializer();
        REQUIRE(init);
        REQUIRE(init->kind == ExpressionKind::Call);
        auto& body = std::get<const SubroutineSymbol*>(init->as<CallExpression>().subroutine)->getBody();
        CHECK(!body.bad());
        int returned = 0;
        body.visit(makeVisitor([&](auto&, const ReturnStatement& r) {
            returned += r.expr && !r.expr->bad() && r.expr->type->isIntegral();
        }));
        CHECK(returned == 1);

        // It was no request, and a walk still passes both by.
        CHECK(klass.isExcludedFromDesign());
        CHECK(package->isExcludedFromDesign());
        int walked = 0;
        compilation.getRoot().visit(makeVisitor(
            [&](auto& v, const ClassPropertySymbol& s) { walked++; v.visitDefault(s); },
            [&](auto& v, const TypeAliasType& s) { walked += s.getParentScope() == package; v.visitDefault(s); }));
        CHECK(walked == 0);
    }
}

TEST_CASE("SVMake K-4897: what is excluded from the design still answers for itself") {
    auto tree = SyntaxTree::fromText(R"(
package p;
  class R #(int I = 0); static int s = I; endclass
endpackage
package q; int v; endpackage
module t;
  if (0) begin : g class D; typedef p::R#(1) rt; endclass end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& type = *compilation.getPackage("p")->find("R")->as<GenericClassDefSymbol>().specializations()[0];
    auto& klass = type.as<ClassType>();
    auto package = compilation.getPackage("q");
    klass.excludeFromDesign();
    package->excludeFromDesign();

    const Symbol& symbol = klass;
    CHECK(symbol.isScope());
    REQUIRE(symbol.as_if<Scope>() == &klass);
    CHECK(symbol.as<Scope>().find("s"));
    CHECK(type.getDefaultValue().isNullHandle());
    CHECK(static_cast<const Symbol*>(package)->as_if<Scope>() == package);
}

TEST_CASE("Randomize with () restricts every name to the caller's scope (18.7)") {
    // An empty `with ()` list is a list: no name is looked up in the class
    // being randomized. SVMake RAND-j0 / D-075.
    auto tree = SyntaxTree::fromText(R"(
class A;
    rand int x;
    rand int y;
endclass

class B;
    int x;
    function void f();
        A a;
        void'(a.randomize() with () { x < 5; });   // B::x, legal
    endfunction

    function void g();
        A a;
        void'(a.randomize() with () { y < 5; });   // A::y is not visible
    endfunction

    function void h();
        A a;
        void'(a.randomize() with (y) { y < 5; });  // unchanged: A::y
        void'(a.randomize() with { y < 5; });      // unchanged: unrestricted
    endfunction
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UndeclaredIdentifier);
}

TEST_CASE("Mutually recursive class specializations are diagnosed, not unbounded") {
    // [8.25]: ClsA#(N) holds a ClsB#(N + 1), which holds a ClsA#(N + 2), and so on, so the
    // chain of specializations has no end. It used to overflow the stack.
    auto tree = SyntaxTree::fromText(R"(
typedef class ClsB;
class ClsA #(parameter PARAM = 12);
    ClsB #(PARAM + 1) b;
endclass
class ClsB #(parameter PARAM = 12);
    ClsA #(PARAM + 1) a;
endclass
module t;
    ClsA #(.PARAM(15)) c;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() >= 1);
    CHECK(diags[0].code == diag::RecursiveClassSpecialization);
}

TEST_CASE("Constraint operands must be integral or real, including the index of a select") {
    // [18.3]: "A constraint may be any expression containing operands of integral or real
    // types only." A class handle, a struct or an unpacked array cannot index in a constraint.
    auto tree = SyntaxTree::fromText(R"(
class keyClass;
    int id;
endclass

typedef struct { int a; int b; } UnpackedIndexType;
typedef logic [2:0] IndexArrayType[3];

class AssocArrayString;
    rand int string_arr[string];
    string s;
    constraint c { string_arr["a_very_long_string"] == 65; string_arr[s] == 66; }
endclass

class AssocArrayInt;
    rand int arr[int];
    rand int x;
    constraint c { arr[3] == 65; arr[x] == 66; foreach (arr[i]) arr[i] > 0; }
endclass

class AssocArrayClass;
    rand bit [31:0] data[keyClass];
    keyClass cl;
    constraint c1 { data[cl] > 0; }
endclass

class AssocArrayUnpackedStruct;
    rand bit [31:0] data[UnpackedIndexType];
    constraint c2 { foreach (data[i]) data[i] < 100; }
endclass

class AssocArrayArrayIndex;
    rand bit [31:0] data[IndexArrayType];
    constraint c3 { foreach (data[i]) data[i] > 0; }
endclass
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 3);
    CHECK(diags[0].code == diag::InvalidConstraintExpr);
    CHECK(diags[1].code == diag::InvalidConstraintExpr);
    CHECK(diags[2].code == diag::InvalidConstraintExpr);
}

TEST_CASE("Mutually recursive class specializations that reach a fixed point are fine") {
    auto tree = SyntaxTree::fromText(R"(
typedef class ClsB;
class ClsA #(parameter PARAM = 12);
    ClsB #(PARAM) b;
endclass
class ClsB #(parameter PARAM = 12);
    ClsA #(PARAM) a;
endclass
module t;
    ClsA #(.PARAM(15)) c;
    ClsB #(.PARAM(3)) d;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Out-of-block definitions of methods and constraints of a nested class") {
    // [8.24], A.1.9: class_scope ::= class_type ::, and a class_type may name a nested class.
    auto tree = SyntaxTree::fromText(R"(
class Cls;
    int value;
    extern function int f(int in);
    class SubCls;
        int value;
        rand int r;
        extern function int f(int in);
        extern static function int get_10();
        extern task t(int in);
        extern constraint c;
    endclass
endclass

class Other;
    class SubCls;
        extern function int f(int in);
    endclass
endclass

localparam int K = 3;

function int Cls::f(int in);
    return in + 1;
endfunction

function int Cls::SubCls::f(int in);
    return in + 10 + K;
endfunction

function int Cls::SubCls::get_10();
    return 10;
endfunction

task Cls::SubCls::t(int in);
    value = in;
endtask

constraint Cls::SubCls::c { r < 5; }

function int Other::SubCls::f(int in);
    return in + 100;
endfunction

module m;
    initial begin
        automatic Cls c = new;
        automatic Cls::SubCls s = new;
        automatic Other::SubCls o = new;
        $display(c.f(1), s.f(1), o.f(1), Cls::SubCls::get_10());
        s.t(4);
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Out-of-block definition of a nested class method that has no prototype") {
    auto tree = SyntaxTree::fromText(R"(
class Cls;
    class SubCls;
        extern function int f();
    endclass
endclass

function int Cls::SubCls::f();
    return 1;
endfunction

function int Cls::SubCls::nope();
    return 2;
endfunction

function int Cls::Missing::f();
    return 3;
endfunction
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    // A definition with no prototype, and one naming a class that does not exist, are errors.
    auto& diags = compilation.getAllDiagnostics();
    // The class of the first one exists, so it is the method that is reported.
    std::string result = "\n" + report(diags);
    CHECK(result == R"(
source:12:14: error: out-of-block definition of 'nope' does not match any declaration in 'Cls::SubCls'
function int Cls::SubCls::nope();
             ^~~~~~~~~~~~~~~~~
source:16:14: error: use of undeclared identifier 'Missing'
function int Cls::Missing::f();
             ^~~~~~~~~~~~
)");
}

TEST_CASE("SVMake K-4457: an unused out-of-block definition is looked up by its whole class path") {
    auto tree = SyntaxTree::fromText(R"(
package p;
    class c;
        class i;
            extern task t();
        endclass
        typedef int no;
        class g #(int P = 1);
            extern task t();
        endclass
    endclass
    class i;
        extern task other();
    endclass
    task i::other(); endtask
    task p::c::i::t(); endtask
    task c::g::t(); endtask
    task p::c::i::z1(); endtask
    task p::c::z2(); endtask
    task c::i::other(); endtask
    task c::i::deep::z3(); endtask
    task c::no::z4(); endtask
    task zip::i::z5(); endtask
    task c::g::z6(); endtask
endpackage
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    std::vector<std::string> found;
    for (auto& diag : compilation.getAllDiagnostics()) {
        std::string text(toString(diag.code));
        for (auto& arg : diag.args) {
            if (auto str = std::get_if<std::string>(&arg))
                text += " " + *str;
        }
        found.push_back(text);
    }
    std::ranges::sort(found);
    CHECK(found == std::vector<std::string>{
                       "NoDeclInClass other c::i", "NoDeclInClass z1 c::i", "NoDeclInClass z2 c",
                       "NoDeclInClass z6 c::g", "NotAClass c::no", "UndeclaredIdentifier deep",
                       "UndeclaredIdentifier zip"});
}

TEST_CASE("SVMake K-376: a bare 'this' in an inline randomize-with block") {
    // IEEE 1800-2023 18.7.1: names qualified by this bind to the object being randomized,
    // and local::this to the caller's. A bare `this` used to read nameParts.back() of an
    // empty list in Lookup::withinClassRandomize (an assertion; garbage in a Release build).
    // D's `this` and C's are unrelated classes, so `this == c` binds only if `this` is the
    // randomized object, and `local::this == self` only if local::this is the caller's.
    auto tree = SyntaxTree::fromText(R"(
class C;
    rand int v;
endclass

class D;
    D self;
    function int go(C c);
        self = this;
        return c.randomize() with { this == c -> v == 5; local::this == self -> v > 0; };
    endfunction
endclass

module m;
    C c = new;
    C d;
    int ok;
    initial begin
        d = c;
        ok = c.randomize() with { this == d -> v == 6; };
        ok = c.randomize() with { this != null; };
    end
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Class specializations over a scalar and over a [0:0] vector are two classes") {
    auto tree = SyntaxTree::fromText(R"(
class D #(type T = int);
endclass
class C #(type T = int);
endclass
interface I #(type T = int);
endinterface

typedef bit sc;
typedef bit qs[$];
typedef bit[0:0] qv[$];
typedef int as[logic];
typedef int av[logic[0:0]];

module top;
    C#(bit) a1;
    C#(bit[0:0]) a2;
    C#(sc) a3;
    C#(logic) b1;
    C#(logic[0:0]) b2;
    C#(reg) b3;
    C#(qs) c1;
    C#(qv) c2;
    C#(as) d1;
    C#(av) d2;
    C#(D#(bit)) e1;
    C#(D#(bit[0:0])) e2;
    C#(D#(sc)) e3;
    C#(int unsigned) f1;
    C#(bit[31:0]) f2;
    C#(virtual I#(bit)) g1;
    C#(virtual I#(bit[0:0])) g2;
    C#(virtual I#(sc)) g3;
    C#(virtual I#(int unsigned)) h1;
    C#(virtual I#(bit[31:0])) h2;
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto same = [&](std::string_view l, std::string_view r) {
        auto type = [&](std::string_view name) {
            return &root.lookupName<VariableSymbol>("top." + std::string(name))
                        .getType()
                        .getCanonicalType();
        };
        return type(l) == type(r);
    };
    CHECK(!same("a1", "a2"));
    CHECK(same("a1", "a3"));
    CHECK(!same("b1", "b2"));
    CHECK(same("b1", "b3"));
    CHECK(!same("c1", "c2"));
    CHECK(!same("d1", "d2"));
    CHECK(!same("e1", "e2"));
    CHECK(same("e1", "e3"));
    CHECK(same("f1", "f2"));
    CHECK(!same("g1", "g2"));
    CHECK(same("g1", "g3"));
    CHECK(same("h1", "h2"));
}

// The codes of the errors in the given text, which is finished in any case.
static std::vector<DiagCode> k5203Errors(const std::string& text) {
    Compilation compilation;
    compilation.addSyntaxTree(SyntaxTree::fromText(text));
    std::vector<DiagCode> codes;
    for (auto& diag : compilation.getAllDiagnostics()) {
        if (diag.isError())
            codes.push_back(diag.code);
    }
    return codes;
}

TEST_CASE("SVMake K-5203: a virtual interface body that a specialization names first is visited") {
    auto tree = SyntaxTree::fromText(R"(
class S #(type T = int); static int s = 1; endclass
class S2 #(type T = int); static int s = 1; endclass
interface wi #(type T = int); class K2; S2 #(T) h; endclass K2 k2; endinterface
class g2 #(type U = int); static virtual wi #(U) w; typedef type(w.k2) rt; endclass
interface vi #(type T = int); class K; S #(T) h; g2 #(T) z; endclass K k; endinterface
class g #(type U = int); static virtual vi #(U) w; typedef type(w.k) rt; endclass
module t; g #(int) o; endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    std::function<bool(const Symbol&)> isLive = [&](const Symbol& asker) {
        return asker.kind != SymbolKind::ClassType || asker.as<ClassType>().isRequestedBy(isLive);
    };
    for (auto name : {"S", "S2"}) {
        auto& unit = *compilation.getRoot().compilationUnits[0];
        auto specs = unit.find(name)->as<GenericClassDefSymbol>().specializations();
        // The body of an interface without an instance asks for one too, from outside the design.
        CHECK(std::ranges::count_if(specs, [&](auto spec) {
                  return spec->template as<ClassType>().isRequestedBy(isLive);
              }) == 1);
    }
}

TEST_CASE("SVMake K-5203: which code makes an illegal virtual interface body an error") {
    const std::string decls = R"(
interface vi #(int W = 1); logic q[W - 3]; endinterface
class g #(int W = 1); static virtual vi #(W) w; endclass
)";
    const std::vector<DiagCode> none, one = {diag::ValueMustBePositive};

    CHECK(k5203Errors(decls + "module t; g #(4) o; endmodule") == none);
    CHECK(k5203Errors(decls + "module t; g #(3) o; endmodule") == one);
    CHECK(k5203Errors(decls + "class h #(int V = 1); g #(V) o; endclass module t; h #(3) o; endmodule") == one);

    // Nothing that is part of the design names it.
    CHECK(k5203Errors(decls + "class u #(int Z = 1); static virtual vi #(3) w; endclass module t; endmodule") == none);
    CHECK(k5203Errors(decls + "class u #(int Z = 1); g #(3) o; endclass module t; endmodule") == none);
    CHECK(k5203Errors(decls + "module t; if (0) begin g #(3) o; end endmodule") == none);
    CHECK(k5203Errors(decls + "module t; if (0) begin class D; typedef g #(3) o; endclass end endmodule") == none);

    // Nor does the body of a type that only such code names, or that nobody looks into.
    const std::string outer = decls + "interface oi #(int V = 1); class K; typedef g #(V) o; endclass K k; endinterface\n";
    CHECK(k5203Errors(outer + "module t; virtual oi #(3) v; endmodule") == none);
    CHECK(k5203Errors(outer + "module t; if (0) begin virtual oi #(3) v; end endmodule") == none);
    CHECK(k5203Errors(outer + "module t; virtual oi #(3) v; typedef type(v.k) rt; endmodule") == one);

    // Dead code names it first, live code after it, and the other way round.
    const std::string dead = "if (0) begin class D; typedef g #(3) o; endclass end ";
    CHECK(k5203Errors(decls + "module t; " + dead + "g #(3) o; endmodule") == one);
    CHECK(k5203Errors(decls + "module t; g #(3) o; " + dead + "endmodule") == one);

    // Dead code names it first, and only a body that is visited later names it for the design.
    const std::string later = decls + R"(
interface oi #(int V = 4); class K; virtual vi #(V) v; endclass endinterface
class h #(int V = 4); static virtual oi #(V) w; endclass
)";
    CHECK(k5203Errors(later + "module t; " + dead + "endmodule") == none);
    CHECK(k5203Errors(later + "module t; h #(3) p; " + dead + "endmodule") == one);

    // The same with another specialization than the live one.
    const std::string two = decls + "class h #(int W = 1); static virtual vi #(W) w; endclass\n";
    const std::string deadH = "if (0) begin class D; typedef h #(3) o; endclass end ";
    CHECK(k5203Errors(two + "module t; " + deadH + "endmodule") == none);
    CHECK(k5203Errors(two + "module t; " + deadH + "g #(3) o; endmodule") == one);
    CHECK(k5203Errors(two + "module t; g #(3) o; " + deadH + "endmodule") == one);
    // Specializations are visited in the order of their classes, so here the dead one is first.
    const std::string deadFirst = "class h #(int W = 1); static virtual vi #(W) w; endclass" + decls;
    CHECK(k5203Errors(deadFirst + "module t; " + deadH + "endmodule") == none);
    CHECK(k5203Errors(deadFirst + "module t; " + deadH + "g #(3) o; endmodule") == one);
}

TEST_CASE("SVMake K-5203: no elaboration task runs in a virtual interface body that is visited late") {
    const std::string decls = R"(
interface vi #(int W = 1); if (W == 3) $error("bad W"); endinterface
class g #(int W = 1); static virtual vi #(W) w; endclass
)";
    CHECK(k5203Errors(decls + "module t; g #(3) o; endmodule").empty());
    // An instance is part of the elaborated model.
    CHECK(k5203Errors(decls + "module t; g #(3) o; vi #(3) i(); endmodule") ==
          std::vector<DiagCode>{diag::ErrorTask});
}

TEST_CASE("SVMake K-5203: a recursion through specializations and virtual interfaces ends") {
    auto design = [](std::string_view next, std::string_view rest) {
        return fmt::format(R"(
typedef class g;
interface vi #(int W = 1); class K; g #({}) x; endclass K k; endinterface
class g #(int W = 1); static virtual vi #(W) w; typedef type(w.k) kt; endclass
module t; g #(1) o; {} endmodule
)",
                           next, rest);
    };
    // The design gets hold of every x, or a module names the first type.
    const std::string hold = "typedef type(o.w.k.x) rt;", named = "virtual vi #(1) v;";
    const std::vector<DiagCode> none, one = {diag::RecursiveVirtualInterface};
    for (auto& rest : {hold, named}) {
        CHECK(k5203Errors(design("W + 1", rest)) == one);
        CHECK(k5203Errors(design("W", rest)) == none);
        CHECK(k5203Errors(design("W < 40 ? W + 1 : W", rest)) == none);
        // Two at every level: the limit is met before there are 2**128 of them.
        CHECK(k5203Errors(design("2 * W) x2; g #(2 * W + 1", rest)) == one);
        // Two that are independent of each other are both reported.
        CHECK(k5203Errors(design("W + 1", rest + R"(
g2 #(1) p; typedef type(p.w.k.x) pt; endmodule
typedef class g2;
interface vi2 #(int W = 1); class K; g2 #(W + 1) x; endclass K k; endinterface
class g2 #(int W = 1); static virtual vi2 #(W) w; typedef type(w.k) kt; endclass
module n;)")).size() == 2);
    }
}

TEST_CASE("SVMake K-5203: a specialization that only an attribute names is visited") {
    const std::string decls = R"(
class C #(int W = 1); localparam P = W; logic q[W - 3]; endclass
interface vi #(int W = 1); logic q[W - 5]; endinterface
class g #(int W = 1); static virtual vi #(W) w; localparam P = W; endclass
)";
    const std::vector<DiagCode> none, one = {diag::ValueMustBePositive};
    CHECK(k5203Errors(decls + "module t; (* a = C#(4)::P *) logic q; endmodule") == none);
    CHECK(k5203Errors(decls + "module t; (* a = C#(3)::P *) logic q; endmodule") == one);
    CHECK(k5203Errors(decls + "module t; (* a = g#(5)::P *) logic q; endmodule") == one);
    CHECK(k5203Errors(decls + "module t; if (0) begin (* a = C#(3)::P *) logic q; end endmodule") == none);
}

// Types that nest through a class in the interface. The given declaration names the first one.
static std::string k5203Tree(std::string_view first, std::initializer_list<std::string_view> next) {
    std::string members;
    for (auto n : next)
        members += fmt::format(" virtual vi #({}) v{};", n, members.size());
    return fmt::format(R"(
interface vi #(int W = 1); int d; class K;{} endclass endinterface
class g #(int W = 1); static virtual vi #(W) h; endclass
module t; {} endmodule
)",
                       members, first);
}

TEST_CASE("SVMake K-5203: branching recursions through virtual interfaces end soon") {
    // The number of diagnostics isn't of interest, but there is no other one and at least one.
    auto endless = [&](const std::string& text) {
        auto codes = k5203Errors(text);
        return !codes.empty() && std::ranges::all_of(codes, [](auto code) {
            return code == diag::RecursiveVirtualInterface;
        });
    };

    // Six new types at each level: visited level by level that is 6**128, or 6**8 up to depth 8.
    for (auto first : {"g #(1) c;", "virtual vi #(1) c;"}) {
        CHECK(endless(
            k5203Tree(first, {"6*W", "6*W+1", "6*W+2", "6*W+3", "6*W+4", "6*W+5"})));
    }

    // The interfaces take turns, so each of them meets the limit at another level.
    std::string ring;
    for (int i = 0; i < 10; i++) {
        ring += fmt::format("interface r{} #(int W = 1); class K; ", i);
        for (int j = 0; j < 3; j++)
            ring += fmt::format("virtual r{} #(3*W+{}) v{}; ", (i + 1) % 10, j, j);
        ring += "endclass endinterface\n";
    }
    ring += "class g #(int W = 1); static virtual r0 #(W) h; static virtual r1 #(W) i; endclass\n";
    CHECK(endless(ring + "module t; g #(1) c; g #(2) d; endmodule"));

    // The type parameter has 2**n members.
    CHECK(endless(R"(
interface vi #(type T = int); class K; typedef struct {T a; T b;} q; virtual vi #(q) v; endclass endinterface
class g #(type T = int); static virtual vi #(T) h; endclass
module t; g #(int) c; endmodule
)"));
}

TEST_CASE("SVMake K-5203: many types that nest without an end share the way to the limit") {
    Compilation compilation;
    compilation.addSyntaxTree(SyntaxTree::fromText(R"(
class seen #(int W = 1); endclass
interface vi #(int W = 1); class K; seen #(W) s; virtual vi #(W + 1) v; endclass endinterface
class g #(int W = 1); static virtual vi #(W) h; endclass
module t; for (genvar i = 0; i < 100; i++) begin g #(1000 * i + 1) c; end endmodule
)"));
    CHECK(!compilation.getAllDiagnostics().empty());

    // They go on side by side for 4096 types. Then one of them goes down to the limit, and the
    // others stop at once: that is not 100 * 128.
    auto& unit = *compilation.getRoot().compilationUnits[0];
    auto count = unit.find("seen")->as<GenericClassDefSymbol>().numSpecializations();
    CHECK(count > 128);
    CHECK(count < 5000);
}

TEST_CASE("SVMake K-5203: a branching recursion through attributes ends soon") {
    const std::string decls = R"(
typedef class C;
interface vi #(int W = 1);
    (* a = C#(3*W)::P, b = C#(3*W+1)::P, c = C#(3*W+2)::P *) int x;
endinterface
class C #(int W = 1); localparam P = W; static virtual vi #(W) h; endclass
)";
    for (auto first : {"C #(1) c;", "virtual vi #(1) c;", "(* a = C#(1)::P *) int c;"}) {
        auto codes = k5203Errors(decls + "module t; " + first + " endmodule");
        CHECK(!codes.empty());
        CHECK(std::ranges::all_of(codes, [](auto code) {
            return code == diag::RecursiveVirtualInterface;
        }));
    }
}

TEST_CASE("SVMake K-5203: finite trees of virtual interface types are visited to the end") {
    // Only the last leaf of the tree, eleven deep, is illegal.
    auto tree = [](int bad) {
        return fmt::format(R"(
interface vi #(int W = 1); logic q[W == {} ? 0 : 1];
    class K; virtual vi #(W < 1024 ? 2*W : W) a; virtual vi #(W < 1024 ? 2*W+1 : W) b; endclass
endinterface
class g #(int W = 1); static virtual vi #(W) h; endclass
module t; g #(1) c; endmodule
)",
                           bad);
    };
    const std::vector<DiagCode> none, one = {diag::ValueMustBePositive};
    CHECK(k5203Errors(tree(0)) == none);
    CHECK(k5203Errors(tree(1024)) == one);
    CHECK(k5203Errors(tree(1500)) == one);
    CHECK(k5203Errors(tree(2047)) == one);

    // The same through attributes, 30 deep.
    const std::string attrs = R"(
typedef class C;
interface vi #(int W = 1); (* a = C#(W < 30 ? W + 1 : W)::P *) int x; endinterface
class C #(int W = 1); localparam P = W; logic q[W == 30 ? 0 : 1]; static virtual vi #(W) h; endclass
module t; C #(2) c; endmodule
)";
    CHECK(k5203Errors(attrs) == one);
}

TEST_CASE("SVMake K-5203: finite but far too many virtual interface types are an error") {
    CompilationOptions options;
    options.maxInstanceDepth = 32;
    auto run = [&](int last) {
        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(fmt::format(R"(
interface vi #(int W = 1);
    class K; virtual vi #(W < {0} ? 2*W : W) a; virtual vi #(W < {0} ? 2*W+1 : W) b; endclass
endinterface
class g #(int W = 1); static virtual vi #(W) h; endclass
module t; g #(1) c; endmodule
)",
                                                                   last)));
        std::vector<DiagCode> codes;
        for (auto& diag : compilation.getAllDiagnostics()) {
            if (diag.isError())
                codes.push_back(diag.code);
        }
        return codes;
    };
    // 32 * 128 = 4096 is the limit for what a type brings in; 4095 and 8191 types.
    CHECK(run(2048).empty());
    CHECK(run(4096) == std::vector<DiagCode>{diag::TooManyVirtualInterfaces});
}

TEST_CASE("SVMake K-5203: what leaves the interface is no error in a type that is named late") {
    auto codes = [](const std::string& text) {
        Compilation compilation;
        compilation.addSyntaxTree(SyntaxTree::fromText(text));
        std::vector<DiagCode> result;
        for (auto& diag : compilation.getAllDiagnostics()) {
            if (diag.code == diag::VirtualIfaceHierRef || diag.code == diag::VirtualIfaceIfacePort ||
                diag.isError()) {
                result.push_back(diag.code);
            }
        }
        return result;
    };
    const std::string cls = "class g #(int N = 16); static virtual vi #(N) h; endclass\n";
    const std::vector<DiagCode> none, hier = {diag::VirtualIfaceHierRef},
                                      port = {diag::VirtualIfaceIfacePort};

    // An upward name, $root, and one that is only bound in a method.
    for (auto body : {"always_comb d = t.k + N;", "always_comb d = $root.t.k + N;",
                      "function int up(); return t.k; endfunction"}) {
        const std::string text = fmt::format(
            "interface vi #(int N = 16); logic [N-1:0] d; {} endinterface\n{}", body, cls);
        CHECK(codes(text + "module t; int k; g #(3) c; endmodule") == none);
        CHECK(codes(text + "module t; int k; g #(5) c; vi #(5) i(); endmodule") == none);
        // Where a module names the type, whoever else does, nothing has changed.
        auto named = codes(text + "module t; int k; g #(3) c; virtual vi #(3) v; endmodule");
        CHECK(!named.empty());
        CHECK(std::ranges::all_of(named, [&](auto code) { return code == hier[0]; }));
    }

    const std::string text = "interface other; logic q; endinterface\n"
                             "interface vi #(int N = 16) (other o); logic [N-1:0] d; assign d = o.q; endinterface\n" +
                             cls;
    CHECK(codes(text + "module t; g #(3) c; endmodule") == none);
    CHECK(codes(text + "module t; g #(3) c; virtual vi #(3) v; endmodule") == port);

    // Another illegal declaration still is an error there.
    CHECK(codes("interface vi #(int N = 16); logic d[N - 3]; always_comb d[0] = t.k; endinterface\n" + cls +
                "module t; int k; g #(3) c; endmodule") ==
          std::vector<DiagCode>{diag::ValueMustBePositive});
}

// Interfaces whose classes name the neighbours in a ring of N * N, in both directions of each axis.
static std::string k5203Torus(int size) {
    return fmt::format(R"(
interface node #(int X = 0, int Y = 0);
    class K;
        virtual node #((X + 1) % {0}, Y) e; virtual node #((X + {0} - 1) % {0}, Y) w;
        virtual node #(X, (Y + 1) % {0}) n; virtual node #(X, (Y + {0} - 1) % {0}) s;
    endclass
endinterface
class g_node #(int X = 0, int Y = 0); static virtual node #(X, Y) h; endclass
)",
                       size);
}

TEST_CASE("SVMake K-5203: a virtual interface type is as deep as its shortest way") {
    const std::vector<DiagCode> none;

    // 256 types, none of them more than 16 steps away; there is a way through all of them, too.
    const std::string torus = k5203Torus(16);
    CHECK(k5203Errors(torus + "module t; virtual node #(0, 0) h; endmodule") == none);
    CHECK(k5203Errors(torus + "module t; g_node #(0, 0) c; endmodule") == none);

    // Two types share the way around a ring of 300, but either of them alone has 150 steps to go.
    const std::string ring = R"(
interface node #(int I = 0);
    class K; virtual node #((I + 1) % 300) n; virtual node #((I + 299) % 300) p; endclass
endinterface
class g #(int I = 0); static virtual node #(I) h; endclass
)";
    const auto tooDeep = k5203Errors(ring + "module t; g #(0) a; endmodule");
    CHECK(!tooDeep.empty());
    CHECK(std::ranges::all_of(tooDeep, [](auto code) {
        return code == diag::RecursiveVirtualInterface;
    }));
    CHECK(k5203Errors(ring + "module t; g #(0) a; g #(150) b; endmodule") == none);
    CHECK(k5203Errors(ring + "module t; virtual node #(0) a; virtual node #(150) b; endmodule") ==
          none);

    // The same through attributes, and with a second way that only a class takes.
    CHECK(k5203Errors(R"(
typedef class g;
typedef class m;
interface node #(int I = 0);
    (* a = g#((I + 1) % 250)::P, b = g#((I + 249) % 250)::P *) int x;
endinterface
interface mixed #(int I = 0);
    (* a = m#((I + 20) % 200)::P *) int x; class K; virtual mixed #((I + 1) % 200) n; endclass
endinterface
class g #(int I = 0); localparam P = I; static virtual node #(I) h; endclass
class m #(int I = 0); localparam P = I; static virtual mixed #(I) h; endclass
module t; g #(0) a; m #(0) b; endmodule
)") == none);
}

TEST_CASE("SVMake K-5203: many rings of virtual interface types don't get into each other's way") {
    // More than 4096 types altogether, but only 250 from each that the module names, up to 125 steps
    // away. Whoever stops looking at the nearest first on the way needs more than 128.
    std::string decls, vars;
    for (int i = 0; i < 40; i++) {
        decls += fmt::format(R"(
interface n{0} #(int I = 0);
    class K; virtual n{0} #((I + 1) % 250) n; virtual n{0} #((I + 249) % 250) p; endclass
endinterface
class g{0} #(int I = 0); static virtual n{0} #(I) h; endclass
)",
                             i);
        vars += fmt::format("g{} #(0) c{}; ", i, i);
    }
    CHECK(k5203Errors(decls + "module t; " + vars + "endmodule").empty());
}

TEST_CASE("SVMake K-5203: too many class specializations in a type that is named late end soon") {
    // Six more at each step. Twelve steps are allowed here, which are two billion.
    CompilationOptions options;
    options.maxInstanceDepth = 16;
    options.maxRecursiveClassSpecialization = 12;
    Compilation compilation(options);
    compilation.addSyntaxTree(SyntaxTree::fromText(R"(
class S #(int W = 0);
    S #(6*W+1) a; S #(6*W+2) b; S #(6*W+3) c; S #(6*W+4) d; S #(6*W+5) e; S #(6*W+6) f;
endclass
interface vi #(int W = 0); int d; class K; S #(W) s; endclass endinterface
class g #(int W = 0); static virtual vi #(W) h; endclass
module t; g #(1) c; endmodule
)"));
    std::vector<DiagCode> codes;
    for (auto& diag : compilation.getAllDiagnostics())
        codes.push_back(diag.code);
    CHECK(std::ranges::count(codes, diag::TooManyVirtualInterfaces) == 1);
    CHECK(std::ranges::all_of(codes, [](auto code) {
        return code == diag::TooManyVirtualInterfaces || code == diag::RecursiveClassSpecialization;
    }));

    // Nothing goes on after 16 * 512 of them.
    auto& unit = *compilation.getRoot().compilationUnits[0];
    CHECK(unit.find("S")->as<GenericClassDefSymbol>().numSpecializations() < 8192 + 16);
}

TEST_CASE("SVMake K-5203: a flat model of many registers in a type that is named late") {
    std::string regs;
    for (int i = 0; i < 17000; i++)
        regs += fmt::format("r #(B + {0}) q{0};\n", i);
    CHECK(k5203Errors("class r #(int A = 0); int v; endclass\nclass rm #(int B = 0);\n" + regs + R"(
endclass
interface vi #(int N = 0); logic d; class K; rm #(N) m; endclass endinterface
class g #(int N = 0); static virtual vi #(N) h; endclass
module t; g #(3) c; endmodule
)")
              .empty());
}

TEST_CASE("SVMake K-5203: type parameters that grow, through every kind of type") {
    const std::vector<DiagCode> one = {diag::ValueMustBePositive};
    for (auto type : {"typedef struct {T a; T b;} q;", "typedef struct packed {T a; T b;} q;",
                      "typedef union {T a; T b;} q;", "typedef union packed {T a; T b;} q;",
                      "typedef union tagged {T a; T b;} q;",
                      "typedef union tagged packed {T a; T b;} q;", "typedef T q[T];",
                      "typedef struct {T a[]; T b[2];} q;", "typedef struct {T a[$]; T b[int];} q;",
                      "typedef struct packed {T [1:0] a; T b;} q;",
                      "typedef struct {P #(T) a; P #(T) b;} q;"}) {
        INFO(type);
        const std::string decls = fmt::format(R"(
typedef class P;
interface vi #(type T = bit, int G = 0); logic x[G == 1 ? 0 : 1];
    if (G > 0) begin class K; {} virtual vi #(q, G - 1) v; endclass end
endinterface
class P #(type T = int); int z; endclass
class g #(int G = 0); static virtual vi #(bit, G) h; endclass
)",
                                              type);

        // The last body but one is illegal, and nothing in the way of it.
        CHECK(k5203Errors(decls + "module t; g #(9) c; endmodule") == one);
        CHECK(k5203Errors(decls + "module t; virtual vi #(bit, 9) c; endmodule") == one);

        // One without an end.
        auto codes = k5203Errors(decls + "module t; g #(1000) c; endmodule");
        CHECK(!codes.empty());
        // The width gets to its limit before the number of members does if it more than doubles.
        const bool isWide = std::string_view(type).find("T [1:0]") != std::string_view::npos;
        CHECK(std::ranges::all_of(codes, [&](auto code) {
            return code == diag::RecursiveVirtualInterface ||
                   (isWide && code == diag::PackedTypeTooLarge);
        }));
    }
}

TEST_CASE("SVMake K-5203: a branching recursion in a block that isn't instantiated ends soon") {
    // It is no error, and one that is behind it in the walk is still found.
    const std::string decls = R"(
interface vi #(int N = 1); logic x[N == -20 ? 0 : 1];
    if (N < 0) begin
        if (N > -20) begin class L; virtual vi #(N - 1) v; endclass end
    end
    else if (N == 1) begin
        class L; virtual vi #(-1) v; endclass
    end
    if (N == 1000000) begin
        class K; virtual vi #(3*N) a; virtual vi #(3*N+1) b; virtual vi #(3*N+2) c; endclass
    end
endinterface
)";
    CHECK(k5203Errors(decls + "module t; virtual vi #(1) h; endmodule") ==
          std::vector<DiagCode>{diag::ValueMustBePositive});
}

// Returns the value of t.p, or the names of the errors.
static std::string ext56Method(const std::string& text) {
    Compilation compilation;
    compilation.addSyntaxTree(SyntaxTree::fromText(text));
    std::string errors;
    for (auto& diag : compilation.getAllDiagnostics()) {
        if (diag.isError())
            errors += (errors.empty() ? "" : " ") + std::string(toString(diag.code));
    }
    if (!errors.empty())
        return errors;
    return compilation.getRoot().lookupName<ParameterSymbol>("t.p").getValue().toString();
}

TEST_CASE("SVMake K-5946: the return type of a method defined outside of its class") {
    // p is the width of the body's `f`, which has the return type.
    auto method = [](const std::string& before, const std::string& proto, const std::string& head,
                     const std::string& inside, const std::string& extends = "",
                     const std::string& after = "") {
        return ext56Method(before + "\nclass C " + extends + "; " + inside +
                           "\nextern static function " + proto + " f(); endclass\nfunction " +
                           head + " C::f(); return '1; endfunction\n" + after +
                           "\nmodule t; localparam int p = $bits(C::f()); endmodule");
    };
    const std::string T = "typedef bit [6:0] T;";
    const std::string inner = "typedef bit [2:0] T;";
    const std::string base = T + " class B; " + inner + " endclass";

    CHECK(method(T, "bit [6:0]", "T", inner) == "7");
    CHECK(method(T, "T", "C::T", inner) == "3");
    CHECK(method(T, "bit [6:0]", "T", "int T;") == "7");
    CHECK(method(T, "bit [6:0]", "T", "localparam T = 3;") == "7");
    CHECK(method(base, "bit [6:0]", "T", "", "extends B") == "7");
    CHECK(method("package q; " + T + " endpackage import q::*;", "bit [6:0]", "T", inner) == "7");
    CHECK(method("package q; " + T + " endpackage import q::T;", "bit [6:0]", "T", inner) == "7");
    CHECK(ext56Method("module t; if (1) begin : g " + T + " class C; " + inner +
                      " extern static function bit [6:0] f(); endclass"
                      " function T C::f(); return '1; endfunction end"
                      " localparam int p = 1; endmodule") == "1");
    // A type parameter of the scope that has the definition.
    CHECK(ext56Method("module m #(type T = bit [6:0]); class C; " + inner +
                      " extern static function bit [6:0] f(); endclass"
                      " function T C::f(); return '1; endfunction endmodule"
                      " module t; m i(); localparam int p = 1; endmodule") == "1");

    CHECK(method(T, "T", "T", inner) == "MethodReturnTypeScoped");
    CHECK(method(T, "bit [6:0]", "C::T", inner) == "MethodReturnMismatch");
    CHECK(method("", "bit [6:0]", "T", inner, "", T) == "MethodReturnMismatch");
    // Accepted as before.
    CHECK(method(base, "T", "T", "", "extends B") == "3");
    CHECK(method(T, "T", "T", T) == "7");
    // The compilation unit is not visible in a package [26.2], so this is the T of the class.
    CHECK(ext56Method("typedef bit [2:0] T; package q; class B; typedef bit [2:0] T; endclass"
                      " class C extends B; extern static function T f(); endclass"
                      " function T C::f(); return '1; endfunction endpackage"
                      " module t; localparam int p = $bits(q::C::f()); endmodule") == "3");
}

TEST_CASE("SVMake K-5946: looking for a return type imports nothing") {
    CHECK(ext56Method(R"(
package q; typedef bit [2:0] V; endpackage
import q::*;
class B; typedef bit [6:0] V; endclass
class C extends B; extern static function V f(); endclass
function V C::f(); return '1; endfunction
typedef bit [4:0] V;
module t; localparam int p = $bits(C::f()) * 10 + $bits(V); endmodule
)") == "75");
    CHECK(ext56Method(R"(
package q; typedef bit [2:0] V; endpackage
package r; typedef bit [4:0] V; endpackage
import q::*;
class B; typedef bit [6:0] V; endclass
class C extends B; extern static function V f(); endclass
function V C::f(); return '1; endfunction
import r::*;
typedef struct packed {V a;} s;
module t; localparam int p = $bits(C::f()) * 10 + $bits(s); endmodule
)") == "AmbiguousWildcardImport");
}

TEST_CASE("SVMake K-4997: no message has an empty name for what the syntax error left out") {
    for (auto text : {
             "class B; virtual task f(int a); endtask endclass\n"
             "class D extends B; virtual task f(ref logic ); endtask endclass\n"
             "module t; endmodule",
             "interface class I; pure virtual function void foo; endclass\n"
             "class  implements I; endclass\nmodule t; endmodule",
             "class B; int k; function void foo; k = randomize (k) with { this. < 10; }; "
             "endfunction endclass\nmodule t; endmodule",
             "interface class I; pure virtual function int m(int a, int  = Hold::f(a)); endclass\n"
             "class Hold; static I hi; static function int f(int a); "
             "return a == 0 ? 0 : hi.m(a - 1, 7); endfunction endclass",
             "module m; function automatic void f3(int i, ref( r); endfunction int i; "
             "initial begin automatic logic r; assert #0 (i < 0) f3(i, r); end endmodule",
         }) {
        auto tree = SyntaxTree::fromText(text);
        Compilation compilation;
        compilation.addSyntaxTree(tree);

        auto& diags = compilation.getAllDiagnostics();
        CHECK(!diags.empty());
        INFO(report(diags));
        CHECK(report(diags).find("''") == std::string::npos);
    }
}
