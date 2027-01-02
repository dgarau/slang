// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//
// SVMake VAMS P0.1: Verilog-AMS (Accellera VAMS-2023) semantics.

#include "Test.h"
#include <fstream>
#include <map>

#include "slang/analysis/AnalysisManager.h"
#include "slang/ast/ASTSerializer.h"
#include "slang/ast/ASTVisitor.h"
#include "slang/ast/Compilation.h"
#include "slang/ast/EvalContext.h"
#include "slang/ast/SystemSubroutine.h"
#include "slang/ast/symbols/AnalogSymbols.h"
#include "slang/diagnostics/VamsDiags.h"
#include "slang/parsing/Parser.h"
#include "slang/parsing/Preprocessor.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxPrinter.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/text/Json.h"
#include "slang/text/SourceManager.h"

namespace {

const char* const VamsPrefix = "`begin_keywords \"VAMS-2023\"\n";

// Closes every `begin_keywords that the text leaves open; slang reports one without its
// `end_keywords (22.14).
std::string closed(std::string text) {
    auto count = [&](std::string_view word) {
        int n = 0;
        for (auto pos = text.find(word); pos != std::string::npos; pos = text.find(word, pos + 1))
            n++;
        return n;
    };
    for (int n = count("`begin_keywords") - count("`end_keywords"); n > 0; n--)
        text += "\n`end_keywords\n";
    return text;
}

Bag vamsOptions(std::vector<std::string> defines = {}) {
    PreprocessorOptions ppo;
    ppo.additionalIncludePaths.push_back(findTestDir() + "vams");
    ppo.predefines = std::move(defines);
    Bag bag;
    bag.set(ppo);
    return bag;
}

std::shared_ptr<SyntaxTree> vamsTree(const std::string& text, const Bag& options = vamsOptions(),
                                     std::string_view name = "source") {
    return SyntaxTree::fromText(closed(VamsPrefix + text), options, name);
}

std::vector<DiagCode> codes(Compilation& compilation) {
    std::vector<DiagCode> result;
    for (auto& d : compilation.getAllDiagnostics())
        result.push_back(d.code);
    return result;
}

const NetSymbol& net(Compilation& compilation, std::string_view path) {
    return compilation.getRoot().lookupName<NetSymbol>(path);
}

} // namespace

TEST_CASE("VAMS natures and disciplines") {
    auto tree = vamsTree(R"(
nature Base
    units = "u"; access = Bx; abstol = 1e-3;
    idt_nature = Base; my_attr = 7;
endnature
nature Flowy units = "f"; access = Fy; abstol = 1; endnature
nature Derived : Base;
    abstol = 1u;
endnature
discipline bd
    potential Derived;
    flow Flowy;
    potential.abstol = 1n;
enddiscipline
nature FromDisc : bd.potential
endnature
discipline \logic ;
    domain discrete;
enddiscipline
discipline empty
enddiscipline
discipline sigflow; potential Base; domain continuous; enddiscipline
module m; endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto base = compilation.getNature("Base");
    auto derived = compilation.getNature("Derived");
    auto fromDisc = compilation.getNature("FromDisc");
    REQUIRE(base);
    REQUIRE(derived);
    REQUIRE(fromDisc);
    CHECK(base->getParent() == nullptr);
    CHECK(base->getAccessName() == "Bx");
    CHECK(base->getUnits() == "u");
    CHECK(base->getAbsTol() == 1e-3);
    CHECK(base->getIdtNature() == base);
    CHECK(base->getDdtNature() == base);
    REQUIRE(base->getUserAttributes().size() == 1);
    CHECK(base->getUserAttributes()[0].name == "my_attr");

    CHECK(derived->getParent() == base);
    CHECK(&derived->getBase() == base);
    CHECK(derived->getAccessName() == "Bx");
    CHECK(derived->getUnits() == "u");
    CHECK(derived->getAbsTol() == 1e-6);
    CHECK(fromDisc->getParent() == derived);
    CHECK(fromDisc->getAbsTol() == 1e-6);

    auto bd = compilation.getDiscipline("bd");
    REQUIRE(bd);
    CHECK(bd->getPotential() == derived);
    CHECK(bd->getFlow() == compilation.getNature("Flowy"));
    CHECK(bd->getDomain() == DisciplineSymbol::Domain::Unspecified);
    CHECK(bd->isContinuous());

    auto logic = compilation.getDiscipline("logic");
    REQUIRE(logic);
    CHECK(logic->getDomain() == DisciplineSymbol::Domain::Discrete);
    CHECK(logic->isNatureless());
    CHECK(!logic->isContinuous());

    auto empty = compilation.getDiscipline("empty");
    REQUIRE(empty);
    CHECK(empty->isDomainless());

    // Not in any scope's name map (V-H3).
    CHECK(compilation.getNatures().size() == 4);
    CHECK(compilation.getDisciplines().size() == 4);
    CHECK(compilation.isAccessName("Bx"));
    CHECK(!compilation.isAccessName("V"));
}

TEST_CASE("VAMS nature and discipline errors") {
    auto tree = vamsTree(R"(
nature NoAttrs
endnature
nature Good units = "V"; access = V; abstol = 1; endnature
nature Child : Good
    access = W; units = "x";
endnature
nature BadAccess units = "V"; access = "V"; abstol = 1; endnature
nature BadUnits units = 3; access = U; abstol = 1; endnature
nature BadParent : Nope endnature
nature BadDdt units = "V"; access = D; abstol = 1; ddt_nature = Nope; endnature
discipline d1
    potential Missing;
    flow Good;
enddiscipline
discipline d2
    potential Good;
    flow Good;
enddiscipline
discipline d3
    potential Good;
    potential Good;
    domain continuous;
    domain discrete;
enddiscipline
module m; endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    auto count = [&](DiagCode code) { return std::ranges::count(c, code); };
    CHECK(count(diag::NatureMissingAttribute) == 3);
    CHECK(count(diag::NatureAttributeChanged) == 2);
    CHECK(count(diag::NatureAttributeNotName) == 1);
    CHECK(count(diag::NatureUnitsNotString) == 1);
    CHECK(count(diag::UnknownNature) == 3);
    CHECK(count(diag::DisciplineAccessConflict) == 1);
    CHECK(count(diag::DisciplineDuplicateBinding) == 2);
}

TEST_CASE("VAMS Annex D standard definitions elaborate clean") {
    auto text = R"(
`include "disciplines.vams"
`include "constants.vams"
module m;
    localparam real u0 = `P_U0;
    localparam real q = `P_Q;
    localparam real pi = `M_PI;
    electrical a;
endmodule
)";
    auto check = [&](std::vector<std::string> defines, double u0, double q) {
        auto tree = vamsTree(text, vamsOptions(std::move(defines)));
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        NO_COMPILATION_ERRORS;

        auto& root = compilation.getRoot();
        CHECK(root.lookupName<ParameterSymbol>("m.u0").getValue().real() == u0);
        CHECK(root.lookupName<ParameterSymbol>("m.q").getValue().real() == q);

        auto electrical = compilation.getDiscipline("electrical");
        REQUIRE(electrical);
        REQUIRE(electrical->getPotential());
        REQUIRE(electrical->getFlow());
        CHECK(electrical->getPotential()->name == "Voltage");
        CHECK(electrical->getPotential()->getAccessName() == "V");
        CHECK(electrical->getPotential()->getAbsTol() == 1e-6);
        CHECK(electrical->getFlow()->name == "Current");
        CHECK(electrical->getFlow()->getAccessName() == "I");
        CHECK(electrical->getFlow()->getIdtNature() == compilation.getNature("Charge"));
        CHECK(compilation.getDiscipline("logic")->getDomain() ==
              DisciplineSymbol::Domain::Discrete);
        CHECK(compilation.getDiscipline("voltage")->getFlow() == nullptr);
        CHECK(net(compilation, "m.a").discipline == electrical);
    };

    check({}, 4.0e-7 * 3.14159265358979323846, 1.602176462e-19);
    check({"PHYSICAL_CONSTANTS_NIST2018"}, 1.25663706212e-6, 1.602176634e-19);
}

TEST_CASE("VAMS discipline nets and ports") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module res(p, n);
    inout p, n;
    electrical p, n;
endmodule
module top;
    electrical in, out;
    electrical [3:0] bus;
    res r1(in, out);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto electrical = compilation.getDiscipline("electrical");
    CHECK(net(compilation, "top.in").discipline == electrical);
    CHECK(net(compilation, "top.r1.p").discipline == electrical);
    CHECK(net(compilation, "top.bus").discipline == electrical);
    CHECK(net(compilation, "top.bus").getType().getBitWidth() == 4);
    CHECK(net(compilation, "top.in").getType().getBitWidth() == 1);

    auto& top = compilation.getRoot().lookupName<InstanceSymbol>("top");
    CHECK(top.getDefinition().isVams);
}

TEST_CASE("VAMS disciplines are invisible to SystemVerilog") {
    // V-H3: natures and disciplines are in no scope; an SV module of the same unit may use
    // their names, and an SV `electrical a;` is not a discipline net.
    auto tree = SyntaxTree::fromText(std::string(VamsPrefix) + R"(
`include "disciplines.vams"
module v; electrical a; endmodule
`end_keywords
module s;
    logic Voltage, electrical, V;
endmodule
module s2;
    electrical b;
endmodule
)",
                                     vamsOptions());
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    REQUIRE(c.size() == 1);
    CHECK(c[0] == diag::UndeclaredIdentifier);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<InstanceSymbol>("v").getDefinition().isVams);
    CHECK(!root.lookupName<InstanceSymbol>("s").getDefinition().isVams);
    CHECK(!root.lookupName<InstanceSymbol>("s2").getDefinition().isVams);
}

TEST_CASE("VAMS ground declarations") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical gnd, a;
    ground gnd;
    ground electrical g2;
    wire w;
    ground w;
    ground undeclared;
    ground logic dg;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    CHECK(c == std::vector<DiagCode>{diag::GroundNotContinuous, diag::UndeclaredIdentifier,
                                     diag::GroundNotContinuous});

    CHECK(net(compilation, "m.gnd").isGround);
    CHECK(!net(compilation, "m.a").isGround);
    CHECK(net(compilation, "m.g2").isGround);
    CHECK(net(compilation, "m.g2").discipline == compilation.getDiscipline("electrical"));
}

TEST_CASE("VAMS branches") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a, b;
    electrical [1:0] v;
    branch (a, b) ab;
    branch (a) ag;
    branch (v[1], b) vb;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto& ab = root.lookupName<BranchSymbol>("m.ab");
    REQUIRE(ab.getPositive().net);
    CHECK(ab.getPositive().net->name == "a");
    REQUIRE(ab.getNegative());
    REQUIRE(ab.getNegative()->net);
    CHECK(ab.getNegative()->net->name == "b");
    CHECK(ab.getDiscipline() == compilation.getDiscipline("electrical"));

    auto& ag = root.lookupName<BranchSymbol>("m.ag");
    REQUIRE(ag.getPositive().net);
    CHECK(ag.getPositive().net->name == "a");
    CHECK(ag.getNegative() == nullptr);

    auto& vb = root.lookupName<BranchSymbol>("m.vb");
    REQUIRE(vb.getPositive().net);
    CHECK(vb.getPositive().net->name == "v");
    CHECK(vb.getPositive().index == 1);
}

TEST_CASE("VAMS branch errors") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    electrical [1:0] v;
    magnetic mg;
    logic \logic_var ;
    wire w;
    real r;
    branch (a, a) same;
    branch (w) nodisc;
    branch (r) notnet;
    branch (a, mg) mismatch;
    branch (v) vec;
    branch (<a>) portb;
    branch (m.a) hier;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    std::ranges::sort(c, [](DiagCode x, DiagCode y) { return x.getCode() < y.getCode(); });
    // `branch (<a>) portb;` names a net that is no port, `branch (m.a) hier;` is legal, and
    // `branch (v) vec;` is a vector branch (LANG-2 E).
    std::vector<DiagCode> expected{diag::PortBranchNotPort,
                                   diag::BranchTerminalNotNet, diag::BranchTerminalNoDiscipline,
                                   diag::BranchDisciplineMismatch, diag::BranchSameTerminal};
    std::ranges::sort(expected, [](DiagCode x, DiagCode y) { return x.getCode() < y.getCode(); });
    CHECK(c == expected);
}

TEST_CASE("VAMS discipline compatibility (3.11.1)") {
    auto tree = vamsTree(R"(
nature V1 units = "V"; access = V1; abstol = 1; endnature
nature V1d : V1 endnature
nature V2 units = "V"; access = V2; abstol = 1; endnature
nature A1 units = "A"; access = A1; abstol = 1; endnature
nature A2 units = "Amp"; access = A2; abstol = 1; endnature
discipline e1 potential V1; flow A1; enddiscipline
discipline e1d potential V1d; flow A1; enddiscipline
discipline e2 potential V2; flow A1; enddiscipline
discipline e3 potential V1; flow A2; enddiscipline
discipline sig potential V1; enddiscipline
discipline cont domain continuous; enddiscipline
discipline disc domain discrete; enddiscipline
discipline none enddiscipline
module m; endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto d = [&](std::string_view n) -> const DisciplineSymbol& {
        return *compilation.getDiscipline(n);
    };
    CHECK(d("e1").isCompatibleWith(d("e1")));  // self
    CHECK(d("e1").isCompatibleWith(d("e1d"))); // derived nature
    CHECK(d("e1").isCompatibleWith(d("e2")));  // same units
    CHECK(!d("e1").isCompatibleWith(d("e3"))); // flow natures incompatible
    CHECK(d("e1").isCompatibleWith(d("sig"))); // non-existent flow binding
    CHECK(d("e1").isCompatibleWith(d("cont"))); // natureless, same domain
    CHECK(!d("e1").isCompatibleWith(d("disc"))); // different domains
    CHECK(d("e1").isCompatibleWith(d("none")));  // domainless
    CHECK(d("disc").isCompatibleWith(d("none")));
}

TEST_CASE("VAMS natures are deduplicated across compilation units") {
    // V-C1: each file has its own preprocessor, so the include guard does not span them.
    auto unit = R"(
`include "disciplines.vams"
module m_@@; electrical a; endmodule
)";
    auto make = [&](std::string_view suffix, const SourceLibrary* lib = nullptr) {
        std::string text = closed(std::string(VamsPrefix) + unit);
        text.replace(text.find("@@"), 2, suffix);
        return SyntaxTree::fromText(text, getSourceManager(), "unit", "", vamsOptions(), lib);
    };

    {
        Compilation compilation;
        compilation.addSyntaxTree(make("a"));
        compilation.addSyntaxTree(make("b"));
        NO_COMPILATION_ERRORS;
        CHECK(compilation.getDisciplines().size() == 11);
        CHECK(net(compilation, "m_a.a").discipline == net(compilation, "m_b.a").discipline);
    }
    {
        SourceLibrary libA("libA", 1), libB("libB", 2);
        Compilation compilation;
        compilation.addSyntaxTree(make("a", &libA));
        compilation.addSyntaxTree(make("b", &libB));
        NO_COMPILATION_ERRORS;
    }
    {
        Compilation compilation;
        compilation.addSyntaxTree(vamsTree(
            "nature N units = \"V\"; access = N1; abstol = 1; endnature\nmodule a; endmodule\n"));
        compilation.addSyntaxTree(vamsTree(
            "nature N units = \"V\"; access = N2; abstol = 1; endnature\nmodule b; endmodule\n"));
        auto c = codes(compilation);
        REQUIRE(c.size() == 1);
        CHECK(c[0] == diag::NatureRedefinition);
    }
}


TEST_CASE("VAMS analog blocks and contributions") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m(p, n);
    inout p, n;
    electrical p, n, x;
    branch (p, n) br;
    parameter real r = 1k;
    real v;
    analog begin
        v = V(p, n);
        I(p, n) <+ v / r;
        I(br) <+ potential(p, n) * 1u;
        V(x) <+ flow(br);
        if (v > 0.5) I(x) <+ 0.0;
    end
    analog initial begin
        v = 0;
    end
    analog I(x, n) <+ ddt(V(x, n)) + idt(V(x), 0) + transition(v, 0, 1n, 1n) + limexp(v);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    std::vector<const AnalogBlockSymbol*> blocks;
    for (auto& member : body.members()) {
        if (member.kind == SymbolKind::AnalogBlock)
            blocks.push_back(&member.as<AnalogBlockSymbol>());
    }
    REQUIRE(blocks.size() == 3);
    CHECK(!blocks[0]->isInitial);
    CHECK(blocks[1]->isInitial);

    // Walk the first block: four contributions, each to a branch access.
    struct {
        int contributions = 0, potential = 0, flow = 0, named = 0;
    } counter;
    blocks[0]->getBody().visit(makeVisitor(
        [&](auto& v, const ContributionStatement& stmt) {
            counter.contributions++;
            v.visitDefault(stmt);
        },
        [&](auto& v, const BranchAccessExpression& expr) {
            if (expr.access == BranchAccessExpression::Access::Potential)
                counter.potential++;
            else
                counter.flow++;
            if (expr.branch)
                counter.named++;
            v.visitDefault(expr);
        }));
    CHECK(counter.contributions == 4);
    CHECK(counter.potential == 3);
    CHECK(counter.flow == 4);
    CHECK(counter.named == 2);
}

TEST_CASE("VAMS access functions follow the discipline's natures") {
    auto tree = vamsTree(R"(
nature Vx units = "V"; access = Vx; abstol = 1u; endnature
nature Ix units = "A"; access = Ix; abstol = 1p; endnature
nature Va units = "V"; access = V; abstol = 1u; endnature
nature Ia units = "A"; access = I; abstol = 1p; endnature
discipline ex potential Vx; flow Ix; enddiscipline
discipline ea potential Va; flow Ia; enddiscipline
discipline \logic ; domain discrete; enddiscipline
module m;
    ex a, b;
    ea c;
    \logic d;
    real r;
    analog begin
        r = Vx(a, b) + Ix(a);
        r = V(a);
        r = V(c) + I(c);
        r = V(d);
        r = Vx(c);
    end
endmodule
module user;
    function real V(input real q); return q; endfunction
    ea c;
    real r;
    analog r = V(1.5);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    std::vector<std::pair<DiagCode, size_t>> got;
    for (auto& d : compilation.getAllDiagnostics())
        got.push_back({d.code, compilation.getSourceManager()->getLineNumber(d.location)});
    // Lines: 17 r = V(a) (ex has Vx/Ix), 19 r = V(d) (discrete), 20 r = Vx(c) (ea has V/I).
    CHECK(got == std::vector<std::pair<DiagCode, size_t>>{{diag::AccessFunctionMismatch, 17},
                                                         {diag::BranchTerminalNoDiscipline, 19},
                                                         {diag::AccessFunctionMismatch, 20}});
}

TEST_CASE("VAMS builtin keywords start statements") {
    // V-M2: potential/flow and the other builtin keywords are possible expression starts.
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a, b;
    branch (a, b) br;
    analog begin
        potential(a) <+ 1.0;
        flow(br) <+ 0.0;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("VAMS contribution errors") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x;
    analog begin
        x <+ 1.0;
        if (x<+2) x = 1;
    end
    analog initial V(a) <+ 1.0;
    always @(x) V(a) <+ 1.0;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    CHECK(c == std::vector<DiagCode>{diag::ContributionTargetNotBranch,
                                     diag::ContributionOperatorInExpression,
                                     diag::ContributionInAnalogInitial,
                                     diag::ContributionOutsideAnalog});
}

TEST_CASE("VAMS math builtins evaluate in constant expressions") {
    auto tree = vamsTree(R"(
module m;
    parameter real a = log(100);
    parameter real b = ln(exp(1.0));
    parameter real c = sqrt(16) + pow(2, 10) + hypot(3, 4) + atan2(0, 1);
    parameter real d = sin(0) + cos(0) + floor(2.5) + ceil(2.5);
    parameter integer e = abs(-3) + min(4, 7) + max(4, 7);
    parameter real f = abs(-2.5) + min(1.5, 2) + ln1p(0) + expm1(0);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
    auto& root = compilation.getRoot();
    auto val = [&](std::string_view p) { return root.lookupName<ParameterSymbol>(p).getValue(); };
    CHECK(val("m.a").real() == 2.0);
    CHECK(val("m.b").real() == 1.0);
    CHECK(val("m.c").real() == 4.0 + 1024.0 + 5.0 + 0.0);
    CHECK(val("m.d").real() == 0.0 + 1.0 + 2.0 + 3.0);
    CHECK(val("m.e").integer() == 3 + 4 + 7);
    CHECK(val("m.f").real() == 2.5 + 1.5);

    auto bad = vamsTree("module n; parameter real p = sin(1, 2); endmodule\n");
    Compilation c2;
    c2.addSyntaxTree(bad);
    CHECK(codes(c2) == std::vector<DiagCode>{diag::TooManyArguments});
}

TEST_CASE("VAMS analog operators are analog-only") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x;
    parameter real p = ddt(1.0);
    always @(x) x = idt(x);
    analog initial x = transition(x);
    analog x = analysis(x);
    analog x = laplace_nd(x, {1}, {1});
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    auto count = [&](DiagCode code) { return std::ranges::count(c, code); };
    CHECK(count(diag::AnalogOperatorOutsideAnalog) == 2);
    CHECK(count(diag::NotAllowedInAnalogInitial) == 1);
    CHECK(count(diag::AnalysisArgNotString) == 1);
    CHECK(count(diag::AnalogArgNotVector) == 1);
}

TEST_CASE("VAMS $abstime and analysis()") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real t;
    integer k;
    always @(t) t = $abstime;
    analog begin
        t = $abstime;
        k = analysis("tran", "ac");
        V(a) <+ t;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto sv = SyntaxTree::fromText("module s; real t; initial t = $abstime; endmodule\n");
    Compilation c2;
    c2.addSyntaxTree(sv);
    CHECK(codes(c2) == std::vector<DiagCode>{diag::UnknownSystemName});
}

TEST_CASE("VAMS digital-only statements in analog blocks") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x;
    event e;
    analog begin
        #1 x = 1;
        wait (x > 0) x = 2;
        fork x = 3; join
        x <= 4;
    end
    initial #5u x = 1;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    auto count = [&](DiagCode code) { return std::ranges::count(c, code); };
    CHECK(count(diag::NotAllowedInAnalog) == 4);
    CHECK(count(diag::ScaledDelay) == 1);
}

TEST_CASE("VAMS builtins as arguments and keyword builtins from SV macros") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
`define SINE sin(1.0)
module m;
    electrical a;
    real x;
    function real f(input real p, input real q); return p + q; endfunction
    analog begin
        $display(ddt(x), sin(x));
        x = f(1, sin(x)) + f(abs(x), 2);
        x = `SINE;
    end
endmodule
`end_keywords
package s;
    function real f(); return `SINE; endfunction
endpackage
module s2;
    real y;
    initial y = `SINE;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    // L9: outside a VAMS definition (here a package) a macro-carried builtin finds nothing.
    // A module that expands one is VAMS itself (CR-H1), so `s2` binds it.
    CHECK(codes(compilation) == std::vector<DiagCode>{diag::UnknownSystemName});
    CHECK(compilation.getRoot().lookupName<InstanceSymbol>("s2").getDefinition().isVams);
}


TEST_CASE("VAMS analog events") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a, gnd;
    ground gnd;
    real x;
    integer n;
    analog begin
        @(initial_step) x = 0;
        @(initial_step("tran", "dc")) x = 1;
        @(final_step) $display("done");
        @(cross(V(a) - 0.5, 1)) n = n + 1;
        @(cross(V(a), , 1e-9)) n = 0;
        @(initial_step or cross(V(a), -1)) x = 2;
        V(a) <+ x;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    std::vector<const AnalogEventControl*> events;
    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    body.visit(makeVisitor([&](auto& v, const AnalogEventControl& ev) {
        events.push_back(&ev);
        v.visitDefault(ev);
    }));
    REQUIRE(events.size() == 7);
    CHECK(events[0]->eventKind == AnalogBuiltinKind::InitialStep);
    CHECK(events[0]->analyses.empty());
    CHECK(events[1]->eventKind == AnalogBuiltinKind::InitialStep);
    CHECK(std::ranges::equal(events[1]->analyses, std::vector<std::string_view>{"tran", "dc"}));
    CHECK(events[2]->eventKind == AnalogBuiltinKind::FinalStep);
    CHECK(events[3]->eventKind == AnalogBuiltinKind::Cross);
    REQUIRE(events[3]->args.size() == 2);
    CHECK(events[3]->args[0]->kind == ExpressionKind::BinaryOp);
    REQUIRE(events[4]->args.size() == 3);
    CHECK(events[4]->args[1] == nullptr);
    CHECK(events[4]->args[2] != nullptr);
    CHECK(events[5]->eventKind == AnalogBuiltinKind::InitialStep);
    CHECK(events[6]->eventKind == AnalogBuiltinKind::Cross);
}

TEST_CASE("VAMS cross() in digital code, initial_step only in analog") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical in;
    reg q = 1'b0;
    always @(cross(V(in) - 0.5, +1, 1.0e-12)) q <= ~q;
    initial @(cross(V(in))) q = 1;
    always @(initial_step) q = 0;
    always @(posedge cross(V(in))) q = 0;
    initial q = initial_step;
    analog @(cross(V(in), 1.5)) q = 1;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    CHECK(c == std::vector<DiagCode>{diag::AnalogEventInDigital, diag::AnalogEventNotInEventControl,
                                     diag::AnalogEventNotInEventControl,
                                     diag::CrossDirectionInvalid});

    auto& root = compilation.getRoot();
    auto& body = root.lookupName<InstanceSymbol>("m").body;
    // SVMake VAMS P0.4 C6: a digital cross() binds as a SignalEventControl on a hidden A2D
    // variable (it was an AnalogEventControl in P0.1).
    int crossInAlways = 0;
    body.visit(makeVisitor([&](auto& v, const ProceduralBlockSymbol& pb) {
        if (pb.getBody().kind == StatementKind::Timed) {
            auto& timing = pb.getBody().as<TimedStatement>().timing;
            CHECK(timing.kind != TimingControlKind::AnalogEvent);
            if (timing.kind == TimingControlKind::SignalEvent &&
                timing.as<SignalEventControl>().analogEvent) {
                crossInAlways++;
            }
        }
        v.visitDefault(pb);
    }));
    CHECK(crossInAlways == 2);
}

TEST_CASE("VAMS contributions are not allowed in event statements") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    reg clk;
    real x;
    analog begin
        @(cross(V(a))) V(a) <+ 1.0;
        @(initial_step) begin
            if (x > 0) I(a) <+ 1.0;
        end
        @(posedge clk) x = V(a);
        V(a) <+ x;
    end
    analog @(above(V(a))) V(a) <+ 1.0;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    CHECK(c == std::vector<DiagCode>{diag::ContributionInEventStatement,
                                     diag::ContributionInEventStatement,
                                     diag::ContributionInEventStatement});
}

TEST_CASE("VAMS digital events in analog blocks are legal") {
    // V-H4: VAMS-2023 5.10.5, A.6.5 analog_event_expression.
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    reg clk;
    real x;
    analog begin
        @(posedge clk) x = V(a);
        @(clk or initial_step) x = 0;
        V(a) <+ x;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("VAMS P0.5 fixtures compile clean") {
    // V-H6: byte-for-byte copies of svmake tests/rtl/vams/proto/*.vams, mapped to VAMS-2023.
    auto dir = findTestDir() + "vams/proto/";
    for (auto name : {"p1_rc_step.vams", "p2_diode_rect.vams", "p3_cmp_dff_rc.vams",
                      "p4_relax_osc.vams", "p5_steps_smoke.vams"}) {
        INFO(name);
        PreprocessorOptions ppo;
        ppo.additionalIncludePaths.push_back(findTestDir() + "vams");
        ppo.keywordMapping.push_back({".../*.vams", KeywordVersion::vams_2023});
        Bag bag;
        bag.set(ppo);
        auto tree = SyntaxTree::fromFile(dir + name, getSourceManager(), bag);
        REQUIRE(tree);
        Compilation compilation(bag);
        compilation.addSyntaxTree(*tree);
        NO_COMPILATION_ERRORS;

        // The whole design serializes, and a default visitor reaches every VAMS node kind.
        JsonWriter writer;
        ASTSerializer serializer(compilation, writer);
        serializer.serialize(compilation.getRoot());
        CHECK(!writer.view().empty());

        std::set<std::string_view> seen;
        compilation.getRoot().visit(makeVisitor(
            [&](auto& v, const AnalogBlockSymbol& s) {
                seen.insert("AnalogBlock");
                v.visitDefault(s);
            },
            [&](auto& v, const ContributionStatement& s) {
                seen.insert("Contribution");
                v.visitDefault(s);
            },
            [&](auto& v, const BranchAccessExpression& e) {
                seen.insert("BranchAccess");
                v.visitDefault(e);
            },
            [&](auto& v, const NetSymbol& n) {
                if (n.discipline)
                    seen.insert("DisciplineNet");
                if (n.isGround)
                    seen.insert("Ground");
                v.visitDefault(n);
            }));
        for (auto k : {"AnalogBlock", "Contribution", "BranchAccess", "DisciplineNet", "Ground"})
            CHECK(seen.contains(k));

        // The analysis pass (drivers, multi-driver, unused) must accept the analog design.
        compilation.freeze();
        analysis::AnalysisManager analysis;
        analysis.analyze(compilation);
        auto adiags = filterWarnings(analysis.getDiagnostics());
        if (!adiags.empty())
            FAIL_CHECK(report(adiags));
    }
}

TEST_CASE("VAMS AST walk and serialization") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module res(p, n);
    inout p, n;
    electrical p, n;
    parameter real r = 1k;
    analog I(p, n) <+ V(p, n) / r;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("res").body;
    const AnalogBlockSymbol* block = nullptr;
    for (auto& member : body.members()) {
        if (member.kind == SymbolKind::AnalogBlock)
            block = &member.as<AnalogBlockSymbol>();
    }
    REQUIRE(block);

    JsonWriter writer;
    ASTSerializer serializer(compilation, writer);
    serializer.setIncludeAddresses(false);
    serializer.serialize(*block);
    // L11: the golden covers the VAMS subtree only (the analog block of `res`).
    CHECK(writer.view() ==
          R"({"name":"","kind":"AnalogBlock","isInitial":false,"body":{"kind":"Contribution",)"
          R"("lhs":{"kind":"BranchAccess","type":"real","access":"flow","nature":"Current",)"
          R"("discipline":"electrical","positive":{"kind":"NamedValue","type":"logic","symbol":"p"},)"
          R"("negative":{"kind":"NamedValue","type":"logic","symbol":"n"}},"rhs":{"kind":"BinaryOp",)"
          R"("type":"real","op":"Divide","left":{"kind":"BranchAccess","type":"real",)"
          R"("access":"potential","nature":"Voltage","discipline":"electrical","positive":)"
          R"({"kind":"NamedValue","type":"logic","symbol":"p"},"negative":{"kind":"NamedValue",)"
          R"("type":"logic","symbol":"n"}},"right":{"kind":"NamedValue","type":"real","symbol":"r",)"
          R"("constant":"1000"}}}})");
}

TEST_CASE("VAMS t_vams_kwd_bad: every VAMS-2.3 keyword line is a syntax error") {
    auto path = findTestDir() + "vams/t_vams_kwd_bad.v";
    auto tree = SyntaxTree::fromFile(path, getSourceManager());
    REQUIRE(tree);
    Compilation compilation;
    compilation.addSyntaxTree(*tree);
    auto& sm = getSourceManager();

    // Expected: for each `int <word>;` line, a parse error at the word's column when the word
    // is a VAMS-2.3 keyword, otherwise (assert) an undeclared type `int` at column 3.
    auto text = sm.getSourceText((*tree)->root().getFirstToken().location().buffer());
    std::map<size_t, std::pair<size_t, bool>> expected; // line -> (column, isKeyword)
    size_t lineNo = 1, pos = 0;
    while (pos < text.size()) {
        auto end = text.find('\n', pos);
        auto line = text.substr(pos, end == std::string_view::npos ? text.size() - pos : end - pos);
        if (line.starts_with("  int ") && line.ends_with(";")) {
            auto word = line.substr(6, line.size() - 7);
            // Every word in Verilator's list is a VAMS-2.3 keyword except `assert` (an SV
            // keyword the list includes); decided here independently of the keyword tables.
            bool kw = word != "assert";
            expected[lineNo] = {kw ? 7 : 3, kw};
        }
        lineNo++;
        if (end == std::string_view::npos)
            break;
        pos = end + 1;
    }
    REQUIRE(expected.size() == 65);

    // Parse diagnostics per line (the tree's), and semantic ones (the compilation's).
    std::map<size_t, std::vector<std::pair<size_t, DiagCode>>> parse, all;
    for (auto& d : (*tree)->diagnostics())
        parse[sm.getLineNumber(d.location)].push_back({sm.getColumnNumber(d.location), d.code});
    for (auto& d : compilation.getAllDiagnostics()) {
        if (d.isError())
            all[sm.getLineNumber(d.location)].push_back({sm.getColumnNumber(d.location), d.code});
    }
    for (auto& [line, exp] : expected) {
        INFO("line " << line);
        auto& [col, kw] = exp;
        if (kw) {
            // A reserved word in a declarator position: a syntax error on that line.
            CHECK(parse.contains(line));
        }
        else {
            // `int assert;` is syntactically fine in VAMS (neither word is reserved); it fails
            // only because `int` is not a type in Verilog-AMS.
            CHECK(!parse.contains(line));
            REQUIRE(all.contains(line));
            CHECK(all[line][0] == std::pair<size_t, DiagCode>{3, diag::UndeclaredIdentifier});
        }
    }
}


TEST_CASE("VAMS t_vams_kwd_bad words one at a time") {
    // Each `int <word>;` alone in a module under VAMS-2.3: a syntax error exactly when the word
    // is reserved (independent of the tables), so no line hides behind another's recovery.
    for (auto word : {"above", "abs", "absdelay", "abstol", "ac_stim", "access", "acos", "acosh",
                      "aliasparam", "analog", "analysis", "branch", "connect", "connectmodule",
                      "connectrules", "continuous", "cross", "ddt", "ddt_nature", "ddx",
                      "discipline", "discrete", "domain", "driver_update", "endconnectrules",
                      "enddiscipline", "endnature", "endparamset", "exclude", "final_step",
                      "flicker_noise", "flow", "from", "ground", "idt", "idt_nature", "idtmod",
                      "inf", "initial_step", "laplace_nd", "laplace_np", "laplace_zd",
                      "laplace_zp", "last_crossing", "limexp", "max", "merged", "min", "nature",
                      "net_resolution", "noise_table", "paramset", "potential", "resolveto",
                      "slew", "split", "timer", "transition", "units", "white_noise", "zi_nd",
                      "zi_np", "zi_zd", "zi_zp", "assert"}) {
        INFO(word);
        auto tree = SyntaxTree::fromText("`begin_keywords \"VAMS-2.3\"\nmodule t;\n  int " +
                                         std::string(word) + ";\nendmodule\n`end_keywords\n");
        bool reserved = std::string_view(word) != "assert";
        CHECK(tree->diagnostics().empty() == !reserved);
    }
}

TEST_CASE("VAMS P1 forms are reported, not silently accepted") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a = 5.0;
    wire electrical b;
endmodule
module ansi(inout electrical p);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    // The nodeset initializer. The other two forms are served since FRONT-2.
    CHECK(c == std::vector<DiagCode>{diag::VamsNotSupported});

    // Misuse of the new expression kinds is diagnosed, not asserted.
    auto t2 = vamsTree(R"(
`include "disciplines.vams"
module n;
    electrical a;
    real r;
    parameter real p = V(a);
    analog V(a) = 1.0;
    analog r = V(a, a);
endmodule
)");
    Compilation c2;
    c2.addSyntaxTree(t2);
    CHECK(codes(c2).size() == 3);

    auto t3 = vamsTree(R"(
`include "disciplines.vams"
`default_nettype none
module k; electrical a; analog V(a) <+ 1.0; endmodule
)");
    Compilation c3;
    c3.addSyntaxTree(t3);
    auto d3 = c3.getAllDiagnostics();
    CHECK(d3.empty());
}

// ----- C5: closing-review fixes -----

TEST_CASE("VAMS definitions with VAMS text anywhere are VAMS (CR-H1)") {
    auto& sm = getSourceManager();
    sm.assignText("cr_abody.vams", "analog begin x = 1.5k; end\n");

    PreprocessorOptions ppo;
    ppo.keywordMapping.push_back({"*.vams", KeywordVersion::vams_2023});
    ppo.additionalIncludePaths.push_back(findTestDir() + "vams");
    Bag bag;
    bag.set(ppo);

    auto isVams = [](Compilation& c, std::string_view name) {
        return c.getRoot().lookupName<InstanceSymbol>(name).getDefinition().isVams;
    };

    // An SV module that includes a .vams body with an analog block.
    {
        auto tree = SyntaxTree::fromText(R"(
module si;
    real x;
`include "cr_abody.vams"
    initial #10 $display("%f", x);
endmodule
module plain; endmodule
)",
                                         sm, "cr_i.sv", "", bag);
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        NO_COMPILATION_ERRORS;
        CHECK(isVams(compilation, "si"));
        CHECK(!isVams(compilation, "plain"));
    }

    // An in-module `begin_keywords "VAMS-2023" (an error, but the definition is still VAMS).
    {
        auto tree = SyntaxTree::fromText(R"(
module sj;
    real x;
`begin_keywords "VAMS-2023"
    analog x = 1.0;
`end_keywords
endmodule
module after; endmodule
)",
                                         sm, "cr_j.sv", "", bag);
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        CHECK(isVams(compilation, "sj"));
        CHECK(!isVams(compilation, "after"));
    }

    // A macro defined in VAMS source that expands VAMS syntax inside an SV module.
    {
        auto tree = SyntaxTree::fromText(R"(
`begin_keywords "VAMS-2023"
`define AB analog x = sin(1.0);
`end_keywords
module sk;
    real x;
    `AB
endmodule
)",
                                         sm, "cr_k.sv", "", bag);
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        CHECK(isVams(compilation, "sk"));
    }
}

TEST_CASE("VAMS analog initial restrictions and event-statement rules (CR-M1..M3)") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x;
    analog initial begin
        @(initial_step) x = 1;
        @(cross(x - 1, 1)) x = 2;
        x = V(a);
        x = ddt(x);
    end
    analog begin
        @(cross(V(a) - 1, 1)) x = ddt(V(a));
        @(initial_step) @(cross(V(a) - 1, 1)) x = 1;
        V(a) <+ x;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    auto count = [&](DiagCode code) { return std::ranges::count(c, code); };
    CHECK(count(diag::NotAllowedInAnalogInitial) == 4);
    CHECK(count(diag::AnalogOperatorInEvent) == 1);
    CHECK(count(diag::NestedAnalogEvent) == 1);
    CHECK(count(diag::AnalogOperatorOutsideAnalog) == 0);
    CHECK(c.size() == 6);
}

TEST_CASE("VAMS closing-review LOW fixes (CR-L1..L4, L8, L9)") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
nature Cy1 : Cy2 endnature
nature Cy2 : Cy1 endnature
nature BadTol units = "V"; access = BT; abstol = "x"; endnature
module m;
    electrical a, b;
    real x;
    wire #(1u, 2n) w;
    branch (a, b, a) b3;
    always @(V(a)) x = 1;
    initial #(5u) x = 2;
    analog begin : blk
        electrical z;
        I(a) <+ "str";
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    auto count = [&](DiagCode code) { return std::ranges::count(c, code); };
    CHECK(count(diag::NatureCycle) >= 1);
    CHECK(count(diag::NatureAbsTolNotNumeric) == 1);
    CHECK(count(diag::ScaledDelay) == 3);
    CHECK(count(diag::BranchTooManyTerminals) == 1);
    CHECK(count(diag::BranchTerminalNotNet) == 0);
    CHECK(count(diag::VamsNotSupported) == 1);
    CHECK(count(diag::NetDeclaredInBlock) == 1);
    CHECK(count(diag::ContributionValueNotNumeric) == 1);

    // In SystemVerilog an `e` real is not a scale factor (CR-L1).
    auto sv = SyntaxTree::fromText("module s; real r; initial #1.5e r = 1; endmodule\n");
    Compilation c2;
    c2.addSyntaxTree(sv);
    for (auto& d : c2.getAllDiagnostics())
        CHECK(d.code != diag::ScaledDelay);
}

TEST_CASE("VAMS nature redefinitions name both sites and the macro (CR-L6)") {
    auto unitA = std::string(VamsPrefix) +
                 "`define VOLTAGE_ABSTOL 1e-3\n`include \"disciplines.vams\"\nmodule a; endmodule\n";
    auto unitB = std::string(VamsPrefix) + "`include \"disciplines.vams\"\nmodule b; endmodule\n";
    Compilation compilation;
    compilation.addSyntaxTree(SyntaxTree::fromText(closed(unitA), vamsOptions(), "a"));
    compilation.addSyntaxTree(SyntaxTree::fromText(closed(unitB), vamsOptions(), "b"));
    auto diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    auto& d = diags[0];
    CHECK(d.code == diag::NatureRedefinition);
    CHECK(d.isError());
    REQUIRE(d.notes.size() == 2);
    CHECK(d.notes[0].code == diag::NotePreviousDefinition);
    CHECK(d.notes[1].code == diag::NoteBodiesDifferInMacro);
    CHECK(report(diags).find("VOLTAGE_ABSTOL") != std::string::npos);
}

TEST_CASE("VAMS natures and disciplines share the module-level scope (CR-L7, 3.13.1)") {
    // VAMS-2023 3.13.1: natures and disciplines are defined at the same level of scope as
    // modules. The LRM gives no rule for a clash, so it is a warning.
    auto tree = vamsTree(R"(
nature Same units = "V"; access = S; abstol = 1; endnature
discipline Same potential Same; enddiscipline
discipline mod1 domain discrete; enddiscipline
module mod1; endmodule
module top; mod1 u(); endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto diags = compilation.getAllDiagnostics();
    int warnings = 0;
    for (auto& d : diags) {
        CHECK(d.code == diag::VamsNameConflict);
        CHECK(!d.isError());
        warnings++;
    }
    CHECK(warnings == 2);
}

TEST_CASE("VAMS constants.vams marks itself as a modified copy (CR-L11)") {
    std::ifstream in(findTestDir() + "vams/constants.vams", std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK(text.find("modified copy of the VAMS-2023 Annex D text: one correction") !=
          std::string::npos);
    CHECK(text.find("this marker line, and layout whitespace") != std::string::npos);
    CHECK(text.find("\xE2\x80\x98") == std::string::npos); // no U+2018 left
}

// ----- C6: C5 re-check fixes -----

TEST_CASE("VAMS intra-assignment timing controls in analog code (C5-M1)") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x, y;
    analog begin
        x = @(cross(V(a), 1)) 1.0;
        y = #1 2.0;
        V(a) <+ x + y;
    end
    analog initial begin
        x = #1 3.0;
        y = @(initial_step) 4.0;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto c = codes(compilation);
    CHECK(c == std::vector<DiagCode>(4, diag::NotAllowedInAnalog));
}

TEST_CASE("VAMS scale-factor reals carried by macros mark the definition (C5-L2)") {
    // The reviewer's input, as one preprocessor stream (--single-unit): a VAMS region defines
    // the macros, an SV module and a $unit class use them.
    auto tree = SyntaxTree::fromText(R"(
`begin_keywords "VAMS-2023"
`define D 5u
`define K 2k
`end_keywords
module sv;
    real r;
    real k = `K;
    initial #`D r = 1;
endmodule
class C;
    task t(); #`D; endtask
endclass
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(compilation.getRoot().lookupName<InstanceSymbol>("sv").getDefinition().isVams);
    auto c = codes(compilation);
    CHECK(std::ranges::count(c, diag::ScaledDelay) == 2);
}

TEST_CASE("VAMS cross() accepts any integer direction (5.10.3.1, SVMake VAMS P0.4 C0)") {
    // "For any other values of dir, the cross() function does not generate an event and does not act to control the
    // timestep": legal, inert. Only a non-integer direction is an error.
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical in;
    reg q = 1'b0;
    parameter integer d = 5;
    always @(cross(V(in) - 0.5, 5, 1.0e-12)) q <= ~q;
    always @(cross(V(in) - 0.5, d)) q <= ~q;
    real r;
    analog begin
        @(cross(V(in), -2)) r = 1;
        @(cross(V(in), 2.0)) r = 0;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(codes(compilation).empty());
}

namespace {

// SVMake VAMS P0.4 C6 helpers: the members of @a scope that are hidden A2D variables, and every
// SignalEventControl under @a scope.
std::vector<const VariableSymbol*> a2dVars(const Scope& scope) {
    std::vector<const VariableSymbol*> result;
    for (auto& member : scope.members()) {
        if (member.kind == SymbolKind::Variable &&
            member.as<VariableSymbol>().flags.has(VariableFlags::VamsA2D)) {
            result.push_back(&member.as<VariableSymbol>());
        }
    }
    return result;
}

std::vector<const SignalEventControl*> signalEvents(const Symbol& symbol) {
    std::vector<const SignalEventControl*> result;
    symbol.visit(makeVisitor([&](auto& v, const SignalEventControl& ev) {
        result.push_back(&ev);
        v.visitDefault(ev);
    }));
    return result;
}

} // namespace

TEST_CASE("VAMS P0.4 C6: a digital @(cross) is a signal event on a hidden A2D variable") {
    // The leading form and the nested form of VAMS-2023 Figure 8-3 (plain, named, with a local
    // declaration, parenthesized), an event list and an initial: every digital cross() control.
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical in;
    reg clk = 0;
    reg q = 1'b0;
    always @(cross(V(in) - 0.5, +1, 1.0e-12, 1e-6, clk)) q <= ~q;
    always begin
        @(cross(V(in) - 0.25, -1)) q = 0;
    end
    always begin : blk
        integer k;
        @((cross(V(in), 0))) k = 1;
    end
    always @(cross(V(in)) or posedge clk) q = 1;
    initial @(cross(V(in), , 1e-9)) q = 1;
    real r;
    analog @(cross(V(in) - 0.5, 1)) r = 1;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    auto vars = a2dVars(body);
    REQUIRE(vars.size() == 5);
    auto registered = compilation.getVamsA2DVariables(body);
    REQUIRE(registered.size() == 5);
    for (size_t i = 0; i < vars.size(); i++) {
        CHECK(vars[i]->name == "__vams_a2d_" + std::to_string(i));
        CHECK(registered[i] == vars[i]);
        CHECK(vars[i]->flags.has(VariableFlags::CompilerGenerated));
        CHECK(vars[i]->getType().isMatching(compilation.getType(
            64, IntegralFlags::Unsigned | IntegralFlags::TwoState)));
        CHECK(vars[i]->getHierarchicalPath() == "m.__vams_a2d_" + std::to_string(i));
    }

    std::vector<const SignalEventControl*> a2d;
    for (auto ev : signalEvents(body)) {
        if (ev->analogEvent)
            a2d.push_back(ev);
    }
    REQUIRE(a2d.size() == 5);
    for (size_t i = 0; i < a2d.size(); i++) {
        auto& ev = *a2d[i];
        CHECK(ev.edge == EdgeKind::None);
        CHECK(!ev.iffCondition);
        CHECK(ev.expr.kind == ExpressionKind::NamedValue);
        CHECK(ev.getVamsA2DVariable() == vars[i]);
        CHECK(&ev.expr.as<NamedValueExpression>().symbol == vars[i]);
        CHECK(ev.analogEvent->eventKind == AnalogBuiltinKind::Cross);
    }
    // The leading form keeps all five arguments.
    REQUIRE(a2d[0]->analogEvent->args.size() == 5);
    CHECK(a2d[0]->analogEvent->args[0]->kind == ExpressionKind::BinaryOp);
    CHECK(a2d[0]->analogEvent->args[1]->kind == ExpressionKind::UnaryOp);
    CHECK(a2d[0]->analogEvent->args[4]->kind == ExpressionKind::NamedValue);
    REQUIRE(a2d[1]->analogEvent->args.size() == 2);
    REQUIRE(a2d[4]->analogEvent->args.size() == 3);
    CHECK(a2d[4]->analogEvent->args[1] == nullptr);

    // The nested form: the begin-end body's first statement is the timed statement.
    int lists = 0;
    body.visit(makeVisitor([&](auto& v, const EventListControl& list) {
        lists++;
        REQUIRE(list.events.size() == 2);
        CHECK(list.events[0]->as<SignalEventControl>().getVamsA2DVariable() == vars[3]);
        CHECK(!list.events[1]->as<SignalEventControl>().analogEvent);
        v.visitDefault(list);
    }));
    CHECK(lists == 1);

    // The analog-context cross() is unchanged: still an AnalogEventControl.
    std::vector<const AnalogEventControl*> analog;
    body.visit(makeVisitor([&](auto& v, const AnalogEventControl& ev) {
        analog.push_back(&ev);
        v.visitDefault(ev);
    }));
    REQUIRE(analog.size() == 1);
    CHECK(analog[0]->eventKind == AnalogBuiltinKind::Cross);
    REQUIRE(analog[0]->args.size() == 2);

    // The serialized control carries the cross() event.
    JsonWriter writer;
    ASTSerializer serializer(compilation, writer);
    serializer.setIncludeAddresses(false);
    serializer.serialize(*a2d[1]);
    CHECK(writer.view().find(R"("symbol":"__vams_a2d_1")") != std::string_view::npos);
    CHECK(writer.view().find(R"("analogEvent":{"kind":"AnalogEvent","event":"cross")") !=
          std::string_view::npos);
}

TEST_CASE("VAMS P0.4 C6: A2D variables are per instance and per generate block") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module det(in);
    input in;
    electrical in;
    reg q = 0;
    always @(cross(V(in) - 0.5, 1)) q <= ~q;
    always @(cross(V(in) - 0.5, -1)) q <= ~q;
endmodule
module top;
    electrical a;
    det u1(a);
    det u2(a);
    reg q;
    for (genvar i = 0; i < 2; i++) begin : g
        always @(cross(V(a) - i)) q = i;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto& u1 = root.lookupName<InstanceSymbol>("top.u1").body;
    auto& u2 = root.lookupName<InstanceSymbol>("top.u2").body;
    auto v1 = a2dVars(u1);
    auto v2 = a2dVars(u2);
    REQUIRE(v1.size() == 2);
    REQUIRE(v2.size() == 2);
    CHECK(v1[0]->getHierarchicalPath() == "top.u1.__vams_a2d_0");
    CHECK(v1[1]->getHierarchicalPath() == "top.u1.__vams_a2d_1");
    CHECK(v2[0]->getHierarchicalPath() == "top.u2.__vams_a2d_0");
    CHECK(v2[1]->getHierarchicalPath() == "top.u2.__vams_a2d_1");
    CHECK(v1[0] != v2[0]);

    // Each body's controls wait on that body's own variables, whatever the instance cache did.
    for (auto [body, vars] : {std::pair{&u1, v1}, std::pair{&u2, v2}}) {
        auto evs = signalEvents(*body);
        REQUIRE(evs.size() == 2);
        CHECK(evs[0]->getVamsA2DVariable() == vars[0]);
        CHECK(evs[1]->getVamsA2DVariable() == vars[1]);
        REQUIRE(evs[1]->analogEvent);
        REQUIRE(evs[1]->analogEvent->args.size() == 2);
    }

    auto& top = root.lookupName<InstanceSymbol>("top").body;
    CHECK(a2dVars(top).empty());
    std::vector<const VariableSymbol*> genVars;
    top.visit(makeVisitor([&](auto& v, const GenerateBlockSymbol& block) {
        for (auto var : a2dVars(block))
            genVars.push_back(var);
        v.visitDefault(block);
    }));
    REQUIRE(genVars.size() == 2);
    CHECK(genVars[0]->getHierarchicalPath() == "top.g[0].__vams_a2d_0");
    CHECK(genVars[1]->getHierarchicalPath() == "top.g[1].__vams_a2d_0");
}

TEST_CASE("VAMS-OWED C6F-L3: the A2D walk is gated on a VAMS definition") {
    // Plain SystemVerilog, with procedural blocks and a covergroup cross: no walk at all.
    auto plain = SyntaxTree::fromText(R"(
module p;
    logic clk, a, b;
    int n;
    always @(posedge clk) n <= n + 1;
    always_comb b = a;
    initial n = 0;
    covergroup cg @(posedge clk);
        ca: coverpoint a;
        cb: coverpoint b;
        cross ca, cb;
    endgroup
    cg c = new;
endmodule
)");
    {
        Compilation compilation;
        compilation.addSyntaxTree(plain);
        NO_COMPILATION_ERRORS;
        CHECK(!compilation.hasVamsDefinitions());
        CHECK(compilation.getVamsA2DWalkCount() == 0);
    }

    // A VAMS design: a digital @(cross) in a generate-if block and in a generate-for block. Both
    // blocks get their members before they are attached to the module, so a parent-walking gate
    // would drop both variables.
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module top;
    parameter integer USE = 1;
    electrical a;
    reg q;
    if (USE) begin : g_if
        always @(cross(V(a) - 0.5)) q = 1;
    end
    for (genvar i = 0; i < 2; i++) begin : g_for
        always @(cross(V(a) - i)) q = i;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
    CHECK(compilation.hasVamsDefinitions());

    auto& top = compilation.getRoot().lookupName<InstanceSymbol>("top").body;
    std::vector<std::string> paths;
    top.visit(makeVisitor([&](auto& v, const GenerateBlockSymbol& block) {
        for (auto var : a2dVars(block))
            paths.push_back(var->getHierarchicalPath());
        v.visitDefault(block);
    }));
    REQUIRE(paths.size() == 3);
    CHECK(paths[0] == "top.g_if.__vams_a2d_0");
    CHECK(paths[1] == "top.g_for[0].__vams_a2d_0");
    CHECK(paths[2] == "top.g_for[1].__vams_a2d_0");
    CHECK(compilation.getVamsA2DWalkCount() >= 3);
}

TEST_CASE("VAMS-OWED C6F-L4: an A2D variable serializes its vams_a2d flag") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module top;
    electrical a;
    reg q;
    always @(cross(V(a) - 0.5)) q = 1;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
    auto& top = compilation.getRoot().lookupName<InstanceSymbol>("top").body;
    auto vars = a2dVars(top);
    REQUIRE(vars.size() == 1);
    JsonWriter writer;
    ASTSerializer serializer(compilation, writer);
    serializer.serialize(*vars[0]);
    std::string json(writer.view());
    CHECK(json.find("compiler_generated,vams_a2d") != std::string::npos);

    // Plain SV keeps its JSON: a covergroup's option variable is compiler_generated only.
    auto plain = SyntaxTree::fromText(R"(
module p;
    logic clk, a;
    covergroup cg @(posedge clk);
        coverpoint a;
    endgroup
endmodule
)");
    {
        Compilation compilation;
        compilation.addSyntaxTree(plain);
        NO_COMPILATION_ERRORS;
        JsonWriter pw;
        ASTSerializer ps(compilation, pw);
        ps.serialize(compilation.getRoot());
        std::string pjson(pw.view());
        CHECK(pjson.find("vams_a2d") == std::string::npos);
        CHECK(pjson.find("compiler_generated") != std::string::npos);
    }
}

TEST_CASE("VAMS P0.4 C6: user code cannot name an A2D variable") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module det(in);
    input in;
    electrical in;
    reg q = 0;
    always @(cross(V(in) - 0.5, 1)) q <= ~q;
    initial q = __vams_a2d_0;
endmodule
module top;
    electrical a;
    det u1(a);
    initial $display(u1.__vams_a2d_0);
endmodule
)");
    Compilation comp1;
    comp1.addSyntaxTree(tree);
    CHECK(codes(comp1) ==
          std::vector<DiagCode>{diag::UndeclaredIdentifier, diag::CouldNotResolveHierarchicalPath});

    {
        // A user declaration of the same name is the user's own; the hidden one does not collide.
        auto tree2 = vamsTree(R"(
    `include "disciplines.vams"
    module m;
        electrical in;
        reg q = 0;
        reg [63:0] __vams_a2d_0;
        always @(cross(V(in) - 0.5, 1)) q <= ~q;
        initial __vams_a2d_0 = 5;
    endmodule
    )");
        Compilation compilation;
        compilation.addSyntaxTree(tree2);
        NO_COMPILATION_ERRORS;
        auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
        auto vars = a2dVars(body);
        REQUIRE(vars.size() == 1);
        auto user = body.find("__vams_a2d_0");
        REQUIRE(user);
        CHECK(user != vars[0]);
        CHECK(!user->as<VariableSymbol>().flags.has(VariableFlags::VamsA2D));
        auto evs = signalEvents(body);
        REQUIRE(evs.size() == 1);
        CHECK(evs[0]->getVamsA2DVariable() == vars[0]);
    }
}

TEST_CASE("VAMS $bound_step (9.17.2, Table 9-14; SVMake VAMS N-BS)") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real f;
    analog initial $bound_step(1e-6);
    analog begin
        $bound_step(0.05 / 1e6);
        if (V(a) > 0.5) $bound_step(1n);
        @(cross(V(a) - 0.5)) $bound_step(2);
        V(a) <+ sin(2.0 * 3.14159 * 1e6 * $abstime);
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    int calls = 0;
    compilation.getRoot().visit(makeVisitor([&](auto& v, const CallExpression& call) {
        if (call.isSystemCall() && call.getSubroutineName() == "$bound_step") {
            auto& sub = *std::get<1>(call.subroutine).subroutine;
            CHECK(sub.kind == SubroutineKind::Task);
            CHECK(sub.analogKind == AnalogBuiltinKind::BoundStep);
            CHECK(call.type->isVoid());
            calls++;
        }
        v.visitDefault(call);
    }));
    CHECK(calls == 4);

    // An analog user-defined function (4.7) is not parsed by the fork yet (P1), so a $bound_step inside one is
    // unreachable: the declaration is a parse error before the call is bound.
    auto fn = vamsTree(R"(
`include "disciplines.vams"
module f;
    analog function real g;
        input x;
        real x;
        begin
            $bound_step(x);
            g = x;
        end
    endfunction
endmodule
)");
    CHECK(fn->diagnostics().empty());
    Compilation c4;
    c4.addSyntaxTree(fn);
    CHECK(codes(c4) == std::vector<DiagCode>{diag::AnalogTaskInDigital});

    auto bad = vamsTree(R"(
`include "disciplines.vams"
module b;
    electrical a;
    real x;
    always @(x) $bound_step(1);
    analog begin
        $bound_step();
        $bound_step(1, 2);
        x = $bound_step(1);
        V(a) <+ 0;
    end
endmodule
)");
    Compilation c2;
    c2.addSyntaxTree(bad);
    auto got = codes(c2);
    auto count = [&](DiagCode code) { return std::ranges::count(got, code); };
    CHECK(count(diag::AnalogTaskInDigital) == 1);
    CHECK(count(diag::TooFewArguments) == 1);
    CHECK(count(diag::TooManyArguments) == 1);
    CHECK(count(diag::BadAssignment) == 1);   // x = $bound_step(1): a task has no value
    CHECK(got.size() == 4);

    auto sv = SyntaxTree::fromText("module s; initial $bound_step(1); endmodule\n");
    Compilation c3;
    c3.addSyntaxTree(sv);
    CHECK(codes(c3) == std::vector<DiagCode>{diag::UnknownSystemName});
}

// ----- SVMake VAMS FRONT-1 -----

namespace {

// Without the warnings about style that these small designs provoke.
std::vector<DiagCode> judged(std::vector<DiagCode> found) {
    std::erase_if(found, [](DiagCode code) {
        return code == diag::IntFloatConv || code == diag::FloatIntConv ||
               code == diag::ConstantConversion || code == diag::UnnamedGenerate;
    });
    return found;
}

// The codes of the diagnostics of a design; tops are named so that a default out of
// range is judged as in any other instance.
std::vector<DiagCode> front1(const std::string& text, std::vector<std::string> tops = {"top"},
                             std::vector<std::string> overrides = {}) {
    CompilationOptions co;
    for (auto& t : tops)
        co.topModules.emplace(t);
    co.paramOverrides = std::move(overrides);
    Bag bag = vamsOptions();
    bag.set(co);

    Compilation compilation(bag);
    auto tree = vamsTree(text, bag);
    std::vector<DiagCode> result;
    for (auto& d : tree->diagnostics())
        result.push_back(d.code);
    if (!result.empty())
        return result;
    compilation.addSyntaxTree(tree);
    return judged(codes(compilation));
}

std::vector<DiagCode> range1(const std::string& decl, const std::string& assign = "") {
    return front1("module c; parameter " + decl + "; endmodule\nmodule top; c " +
                  (assign.empty() ? "" : "#(" + assign + ") ") + "u(); endmodule\n");
}

const std::vector<DiagCode> NoDiags;

} // namespace

TEST_CASE("VAMS parameter value ranges (3.4.2, FRONT-1)") {
    // The LRM's own examples.
    CHECK(front1(R"(
module top;
  parameter real neg_rail = -15 from [-50:0);
  parameter integer pos_rail = 15 from (0:50);
  parameter real gain = 1 from [1:1000];
  parameter real val3 = 0 from [0:10) exclude (10:20) exclude (20:30] ;
  parameter integer pole = 1 from [0:3] exclude 2;
  parameter real n2 = 1 exclude 0 exclude (1+1)*2;
  parameter string t = "NMOS" from '{ "NMOS", "PMOS" };
  parameter real cgs = 1 from (-inf:0.5] from (0.75:inf);
  parameter real a[0:1] = '{1.0, 2.0} from (0:inf);
endmodule
)") == NoDiags);

    auto bad = std::vector<DiagCode>{diag::ParamValueOutOfRange};
    CHECK(range1("real r = 1 from [0:10)", ".r(0)") == NoDiags);
    CHECK(range1("real r = 1 from [0:10)", ".r(10)") == bad);
    CHECK(range1("real r = 1 from (0:10]", ".r(0)") == bad);
    CHECK(range1("real r = 1 from (0:10]", ".r(10)") == NoDiags);
    CHECK(range1("real r = 1 from [0:1] from [5:6]", ".r(5.5)") == NoDiags);
    CHECK(range1("real r = 1 from [0:1] from [5:6]", ".r(3)") == bad);
    CHECK(range1("real r = 1 from [0:1] from [5:6] exclude 5.5", ".r(5.5)") == bad);
    CHECK(range1("real r = 1 exclude (1 ? 3 : 4)", ".r(4)") == NoDiags);
    CHECK(range1("real r = 1 exclude ((1 ? 3 : 4) : 5)", ".r(4)") == bad);
    CHECK(range1("real r = 1 exclude (1+1)*2", ".r(4)") == bad);
    CHECK(range1("real r = 1 exclude (1+1)*2", ".r(2)") == NoDiags);
    CHECK(range1("real r = -1 from (-inf:0]", ".r(1e-30)") == bad);
    CHECK(range1("integer r = 1 from [1:3]", ".r(3.4)") == NoDiags);
    CHECK(range1("integer r = 1 from [1:3.8]", ".r(3.6)") == bad);
    CHECK(range1("r = 1 from (0:2.5)", ".r(2.4)") == NoDiags);
    CHECK(range1("integer r = 1 from [0:3]", ".r('bx)") == bad);
    CHECK(range1("string t = \"a\" exclude '{ \"\" }", ".t(\"\")") == bad);
    CHECK(range1("t = \"NPN\" from '{ \"NPN\", \"PNP\" }", ".t(\"NPX\")") == bad);
    CHECK(range1("t = \"NPN\" from '{ \"NPN\", \"PNP\" }", ".t(\"PNP\")") == NoDiags);
    CHECK(range1("real a[0:1] = '{1.0, 2.0} from (0:inf)", ".a('{1.0, -2.0})") == bad);

    // The bounds are the instance's own; exact where a real is not.
    CHECK(range1("real m = 10, r = 1 from [0:m]", ".m(5), .r(7)") == bad);
    CHECK(range1("real m = 10, r = 1 from [0:m]", ".m(100), .r(50)") == NoDiags);
    CHECK(range1("signed [63:0] r = 1 from [0:64'sd9007199254740992]",
                 ".r(64'sd9007199254740993)") == bad);

    // Bad ranges.
    CHECK(range1("real r = 3 from [5:1]") == std::vector<DiagCode>{diag::ParamRangeBadBounds});
    CHECK(range1("real r = 3 from [3:3]") == std::vector<DiagCode>{diag::ParamRangeBadBounds});
    CHECK(range1("real r = inf from [0:inf)") == std::vector<DiagCode>{diag::ParamRangeInfValue});
    CHECK(range1("real r = 3 from [\"a\":4]") ==
          std::vector<DiagCode>{diag::ParamRangeNotNumeric});
}

TEST_CASE("VAMS parameter ranges judge the value of the instance (3.4.2, FRONT-1)") {
    const std::string dev = "module c; parameter real r = -1 from [0:inf); endmodule\n";
    auto bad = std::vector<DiagCode>{diag::ParamValueOutOfRange};

    // A bad default that every instance overrides is no error, one that is kept is.
    CHECK(front1(dev + "module top; c #(.r(2)) u(); c v(); defparam v.r = 3; endmodule") ==
          NoDiags);
    CHECK(front1(dev + "module top; c #(.r(2)) u(); c v(); endmodule") == bad);
    CHECK(front1(dev + "module top; if (0) begin c v(); end endmodule") == NoDiags);
    CHECK(front1(dev + "module top; endmodule") == NoDiags);
    CHECK(front1("module c; parameter real r = 1 from (0:inf); endmodule\n"
                 "module top; c u(); defparam u.r = 0; endmodule") == bad);
    CHECK(front1("module top; parameter real r = 1 from (0:5); endmodule", {"top"}, {"r=9"}) ==
          bad);
    CHECK(front1("module top; parameter real r = -1 from (0:5); endmodule", {"top"}, {"r=4"}) ==
          NoDiags);

    // A top that only is one because nothing instantiates it: a warning for its own default.
    CHECK(front1(dev + "module top; endmodule", {}) ==
          std::vector<DiagCode>{diag::ParamDefaultOutOfRange});
    CHECK(front1(dev + "module top; endmodule", {}, {"r=-5"}) == bad);
    CHECK(front1(dev + "module top; c u(); endmodule", {}) == bad);
    CHECK(front1(dev + "module top; endmodule", {"top", "c"}) == bad);

    // Identical instances share one elaborated body; the error is there all the same.
    CHECK(front1(dev + "module top; c #(-3) u(); c #(-3) v(); endmodule") == bad);
}

TEST_CASE("VAMS parameter aliases (3.4.7, FRONT-1)") {
    const std::string dev = "module c; parameter real r = 1; aliasparam rr = r; aliasparam r0 = "
                            "r; parameter integer n = 2; localparam real k = 2*r; endmodule\n";
    auto inTop = [&](const std::string& body) {
        return front1(dev + "module top; " + body + " endmodule");
    };

    {
        Compilation compilation(vamsOptions());
        compilation.addSyntaxTree(
            vamsTree(dev + "module top; c #(.rr(5)) u(); c #(3, 4) v(); c w(); c x(); "
                           "defparam w.r0 = 6; endmodule"));
        CHECK(judged(codes(compilation)) == NoDiags);
        auto& root = compilation.getRoot();
        auto value = [&](std::string_view path) {
            auto sym = root.lookupName(path);
            REQUIRE(sym);
            return sym->as<ParameterSymbol>().getValue().convertToReal().real();
        };
        CHECK(value("top.u.r") == 5);
        CHECK(value("top.u.k") == 10);
        CHECK(value("top.v.r") == 3);
        CHECK(value("top.v.n") == 4);
        CHECK(value("top.w.r") == 6);
        CHECK(value("top.w.k") == 12);
        CHECK(value("top.x.r") == 1);
    }

    auto conflict = std::vector<DiagCode>{diag::ParamAliasConflict};
    CHECK(inTop("c #(.rr(5), .r(5)) u();") == conflict);
    CHECK(inTop("c #(.rr(5), .r0(5)) u();") == conflict);
    CHECK(inTop("c #(.r(5)) u(); defparam u.rr = 5;") == conflict);
    CHECK(inTop("c #(5) u(); defparam u.rr = 5;") == conflict);
    CHECK(inTop("c u(); defparam u.r = 5; defparam u.rr = 5;") == conflict);

    // The same name twice is no alias error, also in a module that has aliases.
    CHECK(inTop("c #(.r(2)) u(); defparam u.r = 5;") == NoDiags);
    CHECK(inTop("c #(.rr(2)) u(); defparam u.rr = 5;") == NoDiags);
    CHECK(inTop("c #(.r(), .rr(5)) u();") == NoDiags);

    auto one = [&](const std::string& items) {
        return front1("module top; parameter real r = 1; " + items + " endmodule");
    };
    CHECK(one("aliasparam rr = r; localparam real q = rr;") ==
          std::vector<DiagCode>{diag::ParamAliasReference});
    CHECK(one("aliasparam rr = r; real rr;") == std::vector<DiagCode>{diag::Redefinition});
    CHECK(one("aliasparam rr = nosuch;") == std::vector<DiagCode>{diag::ParamAliasTarget});
    CHECK(one("localparam real k = 2; aliasparam rr = k;") ==
          std::vector<DiagCode>{diag::ParamAliasTarget});
    CHECK(one("aliasparam rr = r; aliasparam r9 = rr;") ==
          std::vector<DiagCode>{diag::ParamAliasTarget});
    CHECK(one("aliasparam m = $mfactor;") == std::vector<DiagCode>{diag::VamsNotSupported});
    CHECK(one("if (1) begin aliasparam rr = r; end") ==
          std::vector<DiagCode>{diag::ParamAliasInGenerate});

    // From the command line.
    const std::string t = "module top; parameter real r = 1; aliasparam rr = r; endmodule";
    CHECK(front1(t, {"top"}, {"rr=7"}) == NoDiags);
    CHECK(front1(t, {"top"}, {"r=3", "rr=7"}) == conflict);
}

TEST_CASE("VAMS parameter syntax is no syntax of SystemVerilog (FRONT-1)") {
    auto tree = SyntaxTree::fromText(R"(
module m #(parameter int from = 1, exclude = 2, inf = 3) (input aliasparam);
    int timer, above, absdelta, analog;
    initial timer = from + exclude + inf;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("VAMS analog functions (4.7, FRONT-1)") {
    // The LRM's examples 1 to 3 and the calls of 4.7.3 (val1 and so on are analog variables).
    const std::string lrm = R"(
module top;
  parameter real pg = 2;
  real dummy, val1, val2, l, dl, w, dw, ar, per, x[0:1], y[0:1], p, q;
  analog function real maxValue;
    input n1, n2;
    real n1, n2;
    begin
      maxValue = (n1 > n2) ? n1 : n2;
    end
  endfunction
  analog function real geomcalc;
    input l, w;
    output area, perim;
    real l, w, area, perim;
    begin
      area = l * w;
      perim = 2 * ( l + w );
    end
  endfunction
  analog function real arrayadd;
    inout [0:1]a;
    input [0:1]b;
    real a[0:1], b[0:1];
    integer i;
    begin
      for(i = 0; i < 2; i = i + 1) begin
        a[i] = a[i] + b[i];
      end
    end
  endfunction
  analog function own;
    input x; real x; parameter real k = 3; real m;
    begin m = k * x * pg; own = m; if (x > 2) return 2 * own; end
  endfunction
  analog function integer nested; input x; real x; nested = own(own(x)); endfunction
  analog function string s; input x; string x; s = x; endfunction
  analog begin
    dummy = maxValue(val1, val2);
    dummy = geomcalc(l-dl, w-dw, ar, per);
    dummy = arrayadd(x, y) + arrayadd('{p, q}, y) + nested(1.0);
  end
endmodule
)";
    Compilation compilation(vamsOptions());
    compilation.addSyntaxTree(vamsTree(lrm));
    CHECK(judged(codes(compilation)) == NoDiags);
    auto& root = compilation.getRoot();
    auto& own = root.lookupName("top.own")->as<SubroutineSymbol>();
    CHECK(own.isAnalog);
    CHECK(own.getReturnType().isFloating());
    CHECK(own.defaultLifetime == VariableLifetime::Automatic);
    CHECK(own.returnValVar->lifetime == VariableLifetime::Automatic);
    CHECK(root.lookupName("top.nested")->as<SubroutineSymbol>().getReturnType().isIntegral());
    CHECK(root.lookupName("top.s")->as<SubroutineSymbol>().getReturnType().isString());

    auto fn = [&](const std::string& text, const std::string& more = "") {
        return front1("`include \"disciplines.vams\"\nmodule top; electrical a; real m, q;\n" +
                      text + "\n" + more + " endmodule");
    };
    auto one = [](DiagCode code) { return std::vector<DiagCode>{code}; };
    CHECK(fn("analog function real f; real x; f = 1; endfunction") ==
          one(diag::AnalogFunctionNoFormal));
    CHECK(fn("analog function real f; input x; f = x; endfunction") ==
          one(diag::AnalogFunctionFormalType));
    CHECK(fn("analog function real f; input x; real x; f = m*x; endfunction") ==
          one(diag::AnalogFunctionReference));
    CHECK(fn("analog function real f; input x; real x; f = V(a)*x; endfunction") ==
          one(diag::AnalogFunctionSyntax));
    CHECK(fn("analog function real f; input x; real x; f = ddt(x); endfunction") ==
          one(diag::AnalogOperatorOutsideAnalog));
    CHECK(fn("analog function real f; input x; real x; begin f = x; V(a) <+ x; end endfunction")
              .size() == 1);
    CHECK(fn("analog function real f; input x; real x; begin : nb f = x; end endfunction") ==
          one(diag::AnalogFunctionSyntax));
    CHECK(fn("analog function real f; input x; real x; f = (x > 0) ? f(x-1) : 0; endfunction") ==
          one(diag::AnalogFunctionRecursion));
    CHECK(fn("analog function real f; input x; real x; f = g(x); endfunction "
             "analog function real g; input x; real x; g = f(x); endfunction") ==
          one(diag::AnalogFunctionRecursion));
    CHECK(fn("analog function real f(input real x); f = x; endfunction") ==
          one(diag::AnalogFunctionSyntax));
    CHECK(fn("analog function [3:0] f; input x; real x; f = x; endfunction") ==
          one(diag::AnalogFunctionType));
    CHECK(fn("analog function automatic real f; input x; real x; f = x; endfunction") ==
          one(diag::AnalogFunctionSyntax));
    CHECK(fn("analog function real f; inout [0:1] a; real a[0:2]; f = a[0]; endfunction") ==
          one(diag::PortDeclDimensionsMismatch));

    const std::string twice = "analog function real f; input x; real x; f = 2*x; endfunction\n"
                              "analog function real o; input x; output y; real x, y; "
                              "begin y = x; o = x; end endfunction\n";
    CHECK(fn(twice, "initial q = f(2.0);") == one(diag::AnalogFunctionInDigital));
    CHECK(fn(twice, "wire w; assign w = f(2.0) > 1;") == one(diag::AnalogFunctionInDigital));
    CHECK(fn(twice, "localparam real k = f(2.0);") == one(diag::AnalogFunctionInDigital));
    CHECK(fn(twice, "function real g; input x; real x; g = f(x); endfunction") ==
          one(diag::AnalogFunctionInDigital));
    CHECK(fn(twice, "analog q = o(1.0, V(a));") == one(diag::AnalogFunctionOutputArg));
    CHECK(fn(twice, "analog q = o(1.0, m + 1);") == one(diag::AnalogFunctionOutputArg));
    CHECK(fn(twice, "analog q = o(1.0, m) + f(V(a));") == NoDiags);

    // Every function calls the one before twice: the check has a memo.
    std::string chain = "analog function real f0; input x; real x; f0 = x; endfunction\n";
    for (int i = 1; i < 60; i++) {
        auto n = std::to_string(i), p = std::to_string(i - 1);
        chain += "analog function real f" + n + "; input x; real x; f" + n + " = f" + p +
                 "(x) + f" + p + "(x); endfunction\n";
    }
    CHECK(fn(chain) == NoDiags);
}

TEST_CASE("VAMS genvar loops in analog blocks (5.9.3, FRONT-1)") {
    auto text = [](const std::string& body, const std::string& decls = "") {
        return "`include \"disciplines.vams\"\nmodule top; electrical a, b; genvar i, j; "
               "integer n; real s; " +
               decls + "\n analog " + body + "\nendmodule";
    };
    auto loop = [&](const std::string& body, const std::string& decls = "") {
        return front1(text(body, decls));
    };
    auto one = [](DiagCode code) { return std::vector<DiagCode>{code}; };

    // The values each copy of the innermost statement sees, as `i*10+j`.
    auto values = [&](const std::string& body, const std::string& decls = "") {
        Compilation compilation(vamsOptions());
        compilation.addSyntaxTree(vamsTree(text(body, decls)));
        CHECK(judged(codes(compilation)) == NoDiags);
        std::vector<int> result;
        auto visitor = makeVisitor([&](auto&, const ContributionStatement& stmt) {
            ASTContext context(compilation.getRoot(), LookupLocation::max);
            EvalContext eval(context);
            result.push_back(int(stmt.rhs.eval(eval).convertToReal().real()));
        });
        for (auto& member : compilation.getRoot().topInstances[0]->body.members()) {
            if (member.kind == SymbolKind::AnalogBlock)
                member.as<AnalogBlockSymbol>().getBody().visit(visitor);
        }
        return result;
    };
    using V = std::vector<int>;
    CHECK(values("for (i = 0; i < 3; i = i + 1) I(a) <+ i;") == V{0, 1, 2});
    CHECK(values("for (i = 2; i >= -1; i = i - 1) I(a) <+ i;") == V{2, 1, 0, -1});
    CHECK(values("for (i = 0; i < 0; i = i + 1) I(a) <+ i;") == V{});
    CHECK(values("for (i = 1; i < 20; i = i * 2) I(a) <+ i;") == V{1, 2, 4, 8, 16});
    CHECK(values("for (i=0;i<3;i=i+1) for (j=0;j<=i;j=j+1) I(a) <+ i*10+j;") ==
          V{0, 10, 11, 20, 21, 22});
    CHECK(values("for (i=0;i<2;i=i+1) begin : nb parameter real k = 2*i; begin : deep "
                 "parameter real d = k + 5; I(a) <+ d; end end") == V{5, 7});
    CHECK(values("lbl: for (i=0;i<2;i=i+1) I(a) <+ i;") == V{0, 1});
    CHECK(values("begin for (i=0;i<2;i=i+1) begin : x1 real t; I(a) <+ i; end "
                 "begin : x2 real t; I(a) <+ 7; end end") == V{0, 1, 7});

    // Legal in a genvar loop.
    CHECK(loop("for (i=0;i<2;i=i+1) @(cross(V(a) - i)) s = i;") == NoDiags);
    CHECK(loop("for (i=0;i<2;i=i+1) V(a) <+ ddt(i*V(b));") == NoDiags);
    CHECK(loop("for (n=0;n<2;n=n+1) begin : q real y; if (n==1) break; y = n; s = y; end") ==
          NoDiags);
    CHECK(loop("for (i=0;i<2;i=i+1) while (n<3) begin n = n + 1; if (n==2) break; end") ==
          NoDiags);

    // Each iteration has a variable of its own.
    {
        Compilation compilation(vamsOptions());
        compilation.addSyntaxTree(vamsTree(
            text("for (i=0;i<3;i=i+1) begin : nb real x; x = i; I(a) <+ x; end")));
        CHECK(judged(codes(compilation)) == NoDiags);
        std::set<const Symbol*> vars;
        for (auto& member : compilation.getRoot().topInstances[0]->body.members()) {
            if (member.kind == SymbolKind::AnalogBlock) {
                member.as<AnalogBlockSymbol>().getBody().visit(
                    makeVisitor([&](auto&, const NamedValueExpression& e) {
                        if (e.symbol.name == "x")
                            vars.insert(&e.symbol);
                    }));
            }
        }
        CHECK(vars.size() == 3);
    }

    // Errors.
    CHECK(loop("for (i=0;i<3;i=i) I(a) <+ 1;") == one(diag::GenvarLoopEndless));
    CHECK(loop("for (i=0;i<1'bx;i=i+1) I(a) <+ 1;") == one(diag::GenvarLoopUnknownCondition));
    CHECK(loop("for (i=0;i<n;i=i+1) I(a) <+ 1;").size() == 1);
    CHECK(loop("for (i=0;i<20000;i=i+1) for (j=0;j<20000;j=j+1) I(a) <+ 1;") ==
          one(diag::MaxGenerateStepsExceeded));
    CHECK(loop("for (i=0;i<3;i=i+1) for (i=0;i<2;i=i+1) I(a) <+ 1;") ==
          one(diag::GenvarLoopSameGenvar));
    CHECK(loop("for (i=0;i<3;i=i+1) begin i = 5; end").size() == 1);
    CHECK(loop("for (i=0;i<3;i=i+1) if (i==1) break;") == one(diag::GenvarLoopJump));
    CHECK(loop("for (n=0;n<3;n=n+1) for (i=0;i<3;i=i+1) if (i==1) continue;") ==
          one(diag::GenvarLoopJump));
    // The loop of an event's statement (5.5.2) holds what that statement can.
    CHECK(loop("@(final_step) for (i=0;i<3;i=i+1) s = i;") == NoDiags);
    CHECK(loop("@(final_step) if (n > 0) for (i=0;i<3;i=i+1) for (j=0;j<2;j=j+1) s = V(a)*i;") ==
          NoDiags);
    CHECK(loop("@(final_step) for (i=0;i<3;i=i+1) I(a) <+ 1;").size() == 1);
    CHECK(loop("@(final_step) for (i=0;i<3;i=i+1) s = ddt(V(a));").size() == 1);
    CHECK(loop("@(final_step) for (i=0;i<3;i=i+1) @(cross(V(a))) s = 1;") ==
          one(diag::NestedAnalogEvent));
    CHECK(loop("@(final_step) for (i=0;i<3;i=i+1) if (i==1) break;") == one(diag::GenvarLoopJump));
    CHECK(loop("initial for (i=0;i<3;i=i+1) s = i;") == one(diag::GenvarLoopNotAllowed));

    // What is wrong in a block that no scope lists is reported.
    CHECK(loop("for (i=0;i<3;i=i+1) begin : nb real x; x = nosuch; end") ==
          one(diag::UndeclaredIdentifier));
    CHECK(loop("for (i=0;i<3;i=i+1) begin : nb real x[0:nosuch]; s = i; end") ==
          one(diag::UndeclaredIdentifier));
    CHECK(loop("for (n=0;n<3;n=n+1) begin : nb real x[0:nosuch]; s = n; end") ==
          one(diag::UndeclaredIdentifier));

    // 5.9: any other loop.
    auto inLoop = one(diag::NotAllowedInAnalogLoop);
    CHECK(loop("for (n=0;n<3;n=n+1) I(a) <+ 1;") == inLoop);
    CHECK(loop("while (n<3) begin n = n+1; s = ddt(V(a)); end") == inLoop);
    CHECK(loop("repeat (3) @(cross(V(a))) s = 1;") == inLoop);
    CHECK(loop("for (n=0;n<3;n=n+1) for (i=0;i<3;i=i+1) I(a) <+ 1;") == inLoop);
}

TEST_CASE("VAMS genvar loops and instance caching (FRONT-1)") {
    // Two identical instances: the second one takes its body from the cache.
    const std::string text = R"(
`include "disciplines.vams"
module c(p); inout p; electrical p; parameter integer w = 1; genvar i;
  analog for (i=0;i<w;i=i+1) begin : nb real x; x = i; I(p) <+ x; end
endmodule
module top; electrical x, y, z; c #(2) u(x); c #(2) v(y); c #(3) t(z); endmodule
)";
    Compilation compilation(vamsOptions());
    compilation.addSyntaxTree(vamsTree(text));
    CHECK(judged(codes(compilation)) == NoDiags);
    auto count = [&](std::string_view path) {
        int n = 0;
        auto& body = compilation.getRoot().lookupName(path)->as<InstanceSymbol>().body;
        for (auto& member : body.members()) {
            if (member.kind == SymbolKind::AnalogBlock) {
                member.as<AnalogBlockSymbol>().getBody().visit(
                    makeVisitor([&](auto&, const ContributionStatement&) { n++; }));
            }
        }
        return n;
    };
    CHECK(count("top.u") == 2);
    CHECK(count("top.v") == 2);
    CHECK(count("top.t") == 3);

    CHECK(front1("`include \"disciplines.vams\"\n"
                 "module c(p); inout p; electrical p; genvar i; analog for (i=0;i<2;i=i+1) begin "
                 ": nb real x; x = nosuch; end endmodule\n"
                 "module top; electrical x, y; c u(x); c v(y); endmodule") ==
          std::vector<DiagCode>{diag::UndeclaredIdentifier});
}

TEST_CASE("VAMS FRONT-1: the same result with and without instance caching") {
    // Nested genvar loops, a value range and an alias in a cell that is instantiated three times.
    // x is i*10+j over j <= i < w: 0 + 10 + 11 for w = 2, and 20 + 21 + 22 more for w = 3.
    struct Instance {
        int contributions;
        int64_t sum;
        bool operator==(const Instance&) const = default;
    };
    struct Case {
        const char* value;
        const char* instances;
        std::vector<DiagCode> diags;
        std::vector<Instance> expected; // a, b, d
        bool same;                      // b has a's body as its canonical one
    };
    // An error in the body makes the whole analog block a bad statement: nothing in it is visited.
    const Instance two{3, 21}, three{6, 84}, none{0, 0};
    const Case cases[] = {
        {"i*10+j", "c a(x); c b(y); c d(z);", {}, {two, two, two}, true},
        {"nosuch",
         "c a(x); c b(y); c d(z);",
         {diag::UndeclaredIdentifier},
         {none, none, none},
         true},
        {"i*10+j", "c a(x); c b(y); c d(z); defparam b.ww = 3;", {}, {two, three, two}, false},
        {"i*10+j",
         "c a(x); c b(y); c #(.ww(12)) d(z);",
         {diag::ParamValueOutOfRange},
         {two, two}, // not judged: d
         true},
        {"i*10+j",
         "c a(x); c b(y); c d(z); defparam b.ww = 0;",
         {diag::ParamValueOutOfRange},
         {two, none, two},
         false},
    };

    for (auto& test : cases) {
        for (bool caching : {true, false}) {
            CAPTURE(test.value, test.instances, caching);
            const std::string text = std::string(R"(
`include "disciplines.vams"
module c(p); inout p; electrical p;
  parameter integer w = 2 from [1:9]; aliasparam ww = w; genvar i, j;
  analog for (i=0;i<w;i=i+1) begin : o for (j=0;j<=i;j=j+1) begin : q
    real x; x = )") + test.value + R"(; I(p) <+ x*1m; end end
endmodule
module top; electrical x, y, z; )" + test.instances +
                                     "\nendmodule\n";
            CompilationOptions co;
            if (!caching)
                co.flags |= CompilationFlags::DisableInstanceCaching;
            Bag bag = vamsOptions();
            bag.set(co);
            Compilation compilation(bag);
            compilation.addSyntaxTree(vamsTree(text, bag));
            CHECK(judged(codes(compilation)) == test.diags);

            std::vector<Instance> found;
            for (auto name : {"top.a", "top.b", "top.d"}) {
                auto& instance = compilation.getRoot().lookupName<InstanceSymbol>(name);
                Instance result{0, 0};
                bool own = true;
                for (auto& member : instance.body.members()) {
                    if (member.kind != SymbolKind::AnalogBlock)
                        continue;
                    member.as<AnalogBlockSymbol>().getBody().visit(makeVisitor(
                        [&](auto& v, const ContributionStatement& stmt) {
                            result.contributions++;
                            v.visitDefault(stmt);
                        },
                        [&](auto& v, const BlockStatement& stmt) {
                            // Every iteration's block belongs to this instance's own body.
                            if (stmt.blockSymbol) {
                                auto scope = stmt.blockSymbol->getParentScope();
                                while (scope && scope->asSymbol().kind != SymbolKind::InstanceBody)
                                    scope = scope->asSymbol().getParentScope();
                                own &= scope && &scope->asSymbol() == &instance.body;
                            }
                            v.visitDefault(stmt);
                        },
                        [&](auto&, const AssignmentExpression& expr) {
                            EvalContext eval(instance.body);
                            auto value = expr.right().eval(eval);
                            if (value.isReal())
                                result.sum += int64_t(value.real());
                        }));
                }
                CHECK(own);
                found.push_back(result);
            }
            for (size_t i = 0; i < test.expected.size(); i++) {
                CAPTURE(i, found[i].contributions, found[i].sum);
                CHECK(found[i] == test.expected[i]);
            }
            // It is recorded in both modes; only with caching does the elaboration skip b's body.
            auto& b = compilation.getRoot().lookupName<InstanceSymbol>("top.b");
            CHECK((b.getCanonicalBody() != nullptr) == test.same);
        }
    }
}

TEST_CASE("VAMS FRONT-1: above, timer and absdelta as events") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x, period;
    integer on;
    analog begin
        @(above(V(a) - 2.5)) x = 1;
        @(above(V(a), 1n, , on)) x = 2;
        @(timer(0, period)) x = 3;
        @(timer(1n, , 1p, on) or cross(V(a))) x = 4;
        V(a) <+ x;
    end
    always @(above(V(a))) x = 5;
    always @(timer(1n, 2n)) x = 6;
    always @(absdelta(V(a), 0.1, , 1u)) x = V(a);
    initial begin
        @(absdelta(V(a), 0.1) or timer(5n)) x = 7;
        x = @(above(V(a))) 8;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    std::vector<AnalogBuiltinKind> analog, digital;
    compilation.getRoot().visit(makeVisitor(
        [&](auto&, const AnalogEventControl& ev) { analog.push_back(ev.eventKind); },
        [&](auto&, const SignalEventControl& ev) {
            REQUIRE(ev.analogEvent);
            CHECK(ev.getVamsA2DVariable());
            digital.push_back(ev.analogEvent->eventKind);
        }));
    using AK = AnalogBuiltinKind;
    CHECK(analog == std::vector{AK::Above, AK::Above, AK::Timer, AK::Timer, AK::Cross});
    CHECK(digital == std::vector{AK::Above, AK::Timer, AK::AbsDelta, AK::AbsDelta, AK::Timer,
                                 AK::Above});
}

TEST_CASE("VAMS FRONT-1: event function errors") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x;
    analog begin
        @(above(V(a), -1n)) x = 1;
        @(timer(1n, -1n)) x = 1;
        @(timer(1n, 1n, -1p)) x = 1;
        @(absdelta(V(a), 0.1)) x = 1;
        @(above()) x = 1;
        @(timer(1, 2, 3, 4, 5)) x = 1;
        V(a) <+ above(V(a));
    end
    always @(absdelta(V(a))) x = 5;
    always @(absdelta(V(a), )) x = 5;
    always @(absdelta(V(a), -0.1)) x = 5;
    always @(posedge above(V(a))) x = 5;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(codes(compilation) ==
          std::vector<DiagCode>{diag::AnalogEventTolerance, diag::AnalogEventTolerance,
                                diag::AnalogEventInAnalog, diag::TooFewArguments,
                                diag::TooManyArguments, diag::AnalogEventNotInEventControl,
                                diag::TooFewArguments, diag::EmptyArgNotAllowed,
                                diag::AnalogEventTolerance, diag::AnalogEventNotInEventControl});
}

TEST_CASE("VAMS FRONT-1: analog operators and small-signal functions bind") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a, b;
    branch (a, b) br;
    parameter real num[0:1] = '{1.0, 2.0};
    parameter integer n = 2;
    real x;
    analog begin
        x = ddx(V(a) * 2, V(a)) + ddx(x, I(br)) + ddx(x, I(a, b));
        x = idtmod(V(a)) + idtmod(V(a), 0, 1, , 1u);
        x = absdelay(V(a), 1n) + absdelay(V(a), x, 2n);
        x = slew(V(a)) + slew(V(a), 1e6, -1e6);
        x = last_crossing(V(a)) + last_crossing(V(a), +1);
        x = laplace_nd(V(a), '{1.0}, '{1, 1n}) + laplace_zp(V(a), , '{-1.0, 0.0}, 1u);
        x = laplace_np(V(a), num, '{n{1.0}}) + laplace_zd(V(a), '{0, 0}, num);
        x = zi_nd(V(a), '{1.0}, '{1.0, 0.5}, 1n) + zi_zp(V(a), , '{0.5, 0.0}, 1n, x, 0);
        x = zi_np(V(a), num, , 1n, 1n) + zi_zd(V(a), '{0.5, 0}, num, 1n);
        I(a) <+ ac_stim() + ac_stim("ac", 1, 0) + white_noise(x) + white_noise(x, "w");
        I(a) <+ flicker_noise(x, 1) + flicker_noise(x, 1, "f") + noise_table('{1, 2, 3, 4});
        I(a) <+ noise_table_log("file.txt", "t");
        x = $limit(V(a)) + $limit(V(a, b), "pnjlim", $vt, 0.6) + $limit(V(a), lim, 0.5);
    end
    analog function real lim;
        input v, old, step;
        real v, old, step;
        begin
            lim = v;
            $discontinuity(-1);
        end
    endfunction
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("VAMS OPER-2: Laplace coefficients that are not constant, a nature as tolerance") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    parameter real num[0:1] = '{1.0, 2.0};
    real x, tau;
    real v[0:3];
    analog begin
        x = laplace_nd(V(a), '{1.0, tau}, '{1, tau, 2*tau + 1n});
        x = laplace_nd(V(a), v, v[0:1]) + laplace_nd(V(a), num, '{2{tau}});
        x = laplace_zp(V(a), '{-tau, 0}, '{-1/tau, 0.0}, tau);
        x = laplace_zd(V(a), , '{1, tau}, Voltage) + laplace_np(V(a), '{1}, v, Current);
    end
endmodule

// A name of the scope comes before a nature.
module n;
    electrical a;
    parameter real Voltage = 1n;
    real x;
    analog x = laplace_nd(V(a), '{1}, '{1, 1n}, Voltage);
endmodule

module k;
    electrical a;
    parameter real num[0:1] = '{1.0, 2.0};
    real x, tau;
    analog x = laplace_nd(V(a), '{1}, '{tau, num[1]});
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto tolerance = [&](std::string_view instance) {
        const Expression* found = nullptr;
        compilation.getRoot().lookupName<InstanceSymbol>(instance).visit(makeVisitor(
            [&](auto& visitor, const CallExpression& call) {
                if (call.arguments().size() == 4)
                    found = call.arguments()[3];
                visitor.visitDefault(call);
            }));
        return found;
    };
    auto nature = tolerance("m");
    REQUIRE(nature);
    REQUIRE(nature->kind == ExpressionKind::ArbitrarySymbol);
    CHECK(nature->as<ArbitrarySymbolExpression>().symbol == compilation.getNature("Current"));
    auto parameter = tolerance("n");
    REQUIRE(parameter);
    CHECK(parameter->getConstant());

    // An element that is constant keeps its value beside one that is not.
    const Expression* pattern = nullptr;
    compilation.getRoot().lookupName<InstanceSymbol>("k").visit(
        makeVisitor([&](auto&, const CallExpression& call) { pattern = call.arguments()[2]; }));
    REQUIRE(pattern);
    auto elements = pattern->as<SimpleAssignmentPatternExpression>().elements();
    REQUIRE(elements.size() == 2);
    CHECK(!elements[0]->getConstant());
    REQUIRE(elements[1]->getConstant());
    CHECK(elements[1]->getConstant()->real() == 2.0);
    CHECK(parameter->kind == ExpressionKind::NamedValue);
}

TEST_CASE("VAMS FRONT-1: analog operator argument errors") {
    auto check = [](std::string_view expr, DiagCode code, const char* prefix = "x = ") {
        auto tree = vamsTree(std::string("`include \"disciplines.vams\"\nmodule m;\n"
                                         "electrical a, b; branch (a, b) br; real x; real v[0:1];\n"
                                         "reg [3:0] r;\n"
                                         "analog ") +
                             prefix + std::string(expr) + ";\n" + R"(
analog function real two; input a, b; real a, b; two = a; endfunction
analog function real out; input a; output b; real a, b; begin b = 1; out = a; end endfunction
function real dig(input real a, input real b); return a; endfunction
endmodule
)");
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        INFO(expr);
        CHECK(codes(compilation) == std::vector<DiagCode>{code});
    };
    check("ddx(x, x)", diag::DdxProbe);
    check("ddx(x, V(a, b))", diag::DdxProbe);
    check("ddx(x, V(br))", diag::DdxProbe);
    check("ddx(x)", diag::TooFewArguments);
    check("absdelay(x, 1n, x)", diag::ConstEvalNonConstVariable);
    check("slew(x, 1, 2, 3)", diag::TooManyArguments);
    check("slew()", diag::TooFewArguments);
    check("laplace_nd(x, {1'b1, 1'b0}, '{1})", diag::AnalogArgNotVector);
    check("laplace_nd(x, '{1}, 1)", diag::AnalogArgNotVector);
    check("laplace_nd(x, '{1})", diag::TooFewArguments);
    check("laplace_nd(x, '{1}, x)", diag::AnalogArgNotVector);
    check("laplace_nd(x, '{1}, '{1}, Nothing)", diag::UndeclaredIdentifier);
    check("laplace_nd(x, '{1}, '{1}, br)", diag::NotAValue);
    check("zi_nd(x, v, '{1}, 1n)", diag::ConstEvalNonConstVariable);
    check("zi_nd(x, '{1}, '{x}, 1n)", diag::ConstEvalNonConstVariable);
    check("zi_zp(x, , '{x, 0}, 1n)", diag::ConstEvalNonConstVariable);
    check("noise_table('{1, x})", diag::ConstEvalNonConstVariable, "I(a) <+ ");
    check("zi_nd(x, '{1}, '{1})", diag::TooFewArguments);
    check("zi_nd(x, '{1}, '{1}, x)", diag::ConstEvalNonConstVariable);
    check("white_noise(x, 1)", diag::AnalogArgNotString);
    check("ac_stim(1)", diag::AnalogArgNotString);
    check("noise_table(1)", diag::AnalogArgNotVector);
    check("$limit(x)", diag::LimitProbe);
    check("$limit(V(a), 1)", diag::LimitFunction);
    check("$limit(V(a), dig)", diag::LimitFunction);
    check("$limit(V(a), two, 1)", diag::LimitFunctionFormals);
    check("$limit(V(a), out)", diag::LimitFunctionFormals);
    check("$simparam(1)", diag::AnalogArgNotString);
    check("$simparam()", diag::TooFewArguments);
    check("$temperature(1)", diag::TooManyArguments);
    check("$vt(300, 1)", diag::TooManyArguments);
    check("$discontinuity(-2)", diag::DiscontinuityDegree, "");
    check("$discontinuity(0.5)", diag::DiscontinuityDegree, "");
    check("$discontinuity(x)", diag::ConstEvalNonConstVariable, "");
    check("while (x < 1) x = slew(x)", diag::NotAllowedInAnalogLoop, "");
    check("while (x < 1) x = $limit(V(a))", diag::NotAllowedInAnalogLoop, "");
}

TEST_CASE("VAMS FRONT-1: environment functions") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real x, y;
    string s;
    analog begin
        x = $temperature + $vt + $vt(300) + $vt($temperature + 10);
        x = x + $simparam("gmin") + $simparam("tnom", 27);
        s = $simparam$str("analysis_name");
        $discontinuity;
        @(cross(V(a))) $discontinuity(1);
        V(a) <+ x;
    end
    initial y = $temperature + $vt + $simparam("gmin", 1);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto bad = vamsTree(R"(
module n;
    parameter real t = $temperature;
    real x;
    initial x = slew(1.0);
    initial $discontinuity(0);
    initial x = $simparam("gmin", "x");
endmodule
)");
    Compilation c2;
    c2.addSyntaxTree(bad);
    CHECK(codes(c2) == std::vector<DiagCode>{diag::SysFuncNotConst,
                                             diag::AnalogOperatorOutsideAnalog,
                                             diag::AnalogTaskInDigital, diag::BadSystemSubroutineArg});
}

TEST_CASE("VAMS FRONT-1: `default_transition") {
    auto tree = vamsTree(R"(
module first; endmodule
`default_transition 10n
module a; endmodule
`define TR 5
`default_transition `TR // comment
module b; endmodule module b2; endmodule
`default_transition 1.5e-9 module c; endmodule
`define SET `default_transition 2n
`SET
module d; endmodule
`resetall
module e; endmodule
)");
    CHECK(tree->diagnostics().empty());
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
    auto value = [&](std::string_view name) {
        return compilation.getRoot()
            .lookupName<InstanceSymbol>(name)
            .getDefinition()
            .defaultTransition;
    };
    CHECK(!value("first"));
    CHECK(value("a") == 10e-9);
    CHECK(value("b") == 5.0);
    CHECK(value("b2") == 5.0);
    CHECK(value("c") == 1.5e-9);
    CHECK(value("d") == 2e-9);
    CHECK(!value("e"));

    // The metadata made from the syntax alone has the same values.
    auto meta = parsing::ParserMetadata::fromSyntax(tree->root());
    REQUIRE(meta.nodeMeta.size() == 7);
    CHECK(meta.nodeMeta[1].second.defaultTransition == 10e-9);
    CHECK(!meta.nodeMeta[6].second.defaultTransition);

    auto check = [](std::string_view text, DiagCode code) {
        auto tree = vamsTree(std::string(text));
        INFO(text);
        REQUIRE(tree->diagnostics().size() == 1);
        CHECK(tree->diagnostics()[0].code == code);
        // The module after the directive is still there.
        CHECK(tree->getMetadata().nodeMeta.size() == 1);
    };
    check("`default_transition\nmodule m; endmodule\n", diag::DefaultTransitionValue);
    check("`default_transition module m; endmodule\n", diag::DefaultTransitionValue);
    check("`default_transition -1n\nmodule m; endmodule\n", diag::DefaultTransitionNegative);
    check("`default_transition 1n + 1n\nmodule m; endmodule\n", diag::VamsNotSupported);
    check("`default_transition (1n)\nmodule m; endmodule\n", diag::VamsNotSupported);
    check("module m;\n`default_transition 1n\nendmodule\n", diag::DefaultTransitionInside);

    // A macro of the user keeps its meaning; SystemVerilog has no such directive.
    auto macro = vamsTree("`define default_transition 1.5\n"
                          "module m; real x = `default_transition; endmodule\n");
    CHECK(macro->diagnostics().empty());
    auto sv = SyntaxTree::fromText("`default_transition 1n\nmodule m; endmodule\n");
    REQUIRE(!sv->diagnostics().empty());
    CHECK(sv->diagnostics()[0].code == diag::UnknownDirective);
}

// ----- FRONT-2: connection syntax -----

namespace {

const char* const Annex = "`include \"disciplines.vams\"\n";

/// The diagnostics of Verilog-AMS text with the standard disciplines, without two warnings of
/// SystemVerilog that are off by default.
std::vector<DiagCode> front2(const std::string& text) {
    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(Annex + text));
    auto result = codes(compilation);
    std::erase(result, diag::CaseDefault);
    std::erase(result, diag::IntBoolConv);
    if (result.empty()) {
        // Every design that binds must also serialize and pass the analysis.
        JsonWriter writer;
        ASTSerializer serializer(compilation, writer);
        serializer.serialize(compilation.getRoot());

        compilation.freeze();
        analysis::AnalysisManager manager;
        manager.analyze(compilation);
        for (auto& d : manager.getDiagnostics())
            result.push_back(d.code);
    }
    return result;
}

using Codes = std::vector<DiagCode>;

} // namespace

namespace {

const std::string ConnectModules = R"(
connectmodule l2e(c, e); parameter real vh = 1.0; parameter real vl = 0.0; localparam k = 1; aliasparam top = vh;
    input c; output e; ddiscrete c; electrical e;
    analog V(e) <+ transition(c ? vh : vl);
endmodule
connectmodule e2l(e, c);
    input e; output c; electrical e; ddiscrete c; reg c;
    always @(cross(V(e) - 0.5, 1)) c = 1;
endmodule
)";

} // namespace

TEST_CASE("VAMS FRONT-2: connect modules (7.5)") {
    auto design = [](const std::string& text, CompilationOptions options = {}) {
        options.flags &= ~CompilationFlags::AllowTopLevelIfacePorts;
        Compilation compilation(options);
        compilation.addSyntaxTree(vamsTree(Annex + text));
        std::vector<std::string> tops;
        for (auto top : compilation.getRoot().topInstances)
            tops.emplace_back(top->name);
        return std::pair(tops, codes(compilation));
    };
    using Names = std::vector<std::string>;

    // Never a top, but checked as another unused module is.
    CHECK(design(ConnectModules + "module top; endmodule\n") == std::pair(Names{"top"}, Codes{}));
    CHECK(front2(ConnectModules + "module top; endmodule\n").empty());
    CHECK(design(ConnectModules) == std::pair(Names{}, Codes{diag::NoTopModules}));
    CHECK(front2("connectmodule c(a); input a; analog x = 1; endmodule\nmodule top; endmodule\n") ==
          Codes{diag::UndeclaredIdentifier});

    CompilationOptions options;
    options.topModules.emplace("l2e");
    CHECK(design(ConnectModules + "module top; endmodule\n", options) ==
          std::pair(Names{}, Codes{diag::InvalidTopModule, diag::NoTopModules}));
    options.flags |= CompilationFlags::AllowInvalidTop;
    CHECK(design(ConnectModules + "module top; endmodule\n", options) ==
          std::pair(Names{}, Codes{diag::InvalidTopModule, diag::NoTopModules}));
    options.topModules = {"cfg"};
    CHECK(design(ConnectModules + "config cfg; design l2e; endconfig\n", options) ==
          std::pair(Names{}, Codes{diag::InvalidTopModule, diag::NoTopModules}));

    // One can be instantiated by hand.
    CHECK(design(ConnectModules +
                 "module top; electrical e; reg c; l2e #(.vh(3)) u(c, e); endmodule\n") ==
          std::pair(Names{"top"}, Codes{}));

    // Only at the level of the modules.
    CHECK(front2("module top; connectmodule c(a); input a; endmodule\nendmodule\n") ==
          Codes{diag::ConnectModuleNested});
    CHECK(front2("module top; if (1) begin : g connectmodule c(a); input a; endmodule end "
                 "endmodule\n") == Codes{diag::NotAllowedInGenerate, diag::ConnectModuleNested});

    // No keyword in SystemVerilog.
    auto sv = SyntaxTree::fromText("module connectmodule; int connectrules, connect, merged, split,"
                                   " resolveto; endmodule\n");
    CHECK(sv->diagnostics().empty());

    // The design does not name its connect modules, so none is reported as unused.
    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(Annex + ConnectModules + "module top; endmodule\n"));
    CHECK(codes(compilation).empty());
    compilation.freeze();
    analysis::AnalysisOptions analysisOptions;
    analysisOptions.flags = analysis::AnalysisFlags::CheckUnused;
    analysis::AnalysisManager manager(analysisOptions);
    manager.analyze(compilation);
    for (auto& d : manager.getDiagnostics())
        CHECK(d.code != diag::UnusedDefinition);
}

TEST_CASE("VAMS FRONT-2: connect rules (7.7)") {
    auto rules = [](const std::string& text) {
        return front2(ConnectModules + "module plain; endmodule\nconnectrules cr; " + text +
                      " endconnectrules\n");
    };

    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(Annex + R"(
connectrules cr;
    connect l2e;
    connect e2l split;
    connect l2e merged #(.vh(3.3), .vl(0.1));
    connect l2e ddiscrete, electrical;
    connect e2l split input electrical, output ddiscrete;
    connect l2e output electrical, input \logic ;
    connect l2e #(2.5) inout ddiscrete, inout electrical;
    connect ddiscrete, \logic resolveto ddiscrete;
    connect ddiscrete \logic resolveto exclude;
    connect l2e input ddiscrete output electrical;
endconnectrules
)"s + ConnectModules + "module top; endmodule\n"));
    CHECK(codes(compilation).empty());
    REQUIRE(compilation.getConnectRules().size() == 1);
    auto& cr = *compilation.getConnectRules()[0];
    CHECK(cr.name == "cr");

    auto insertions = cr.getInsertions();
    REQUIRE(insertions.size() == 8);
    auto ddiscrete = compilation.getDiscipline("ddiscrete");
    auto logic = compilation.getDiscipline("logic");
    auto electrical = compilation.getDiscipline("electrical");
    auto check = [&](size_t i, std::string_view module, bool isSplit, const DisciplineSymbol* a,
                     const DisciplineSymbol* b, std::optional<ArgumentDirection> da,
                     std::optional<ArgumentDirection> db) {
        INFO(i);
        CHECK(insertions[i].module->name == module);
        CHECK(insertions[i].isSplit == isSplit);
        CHECK(insertions[i].disciplines[0] == a);
        CHECK(insertions[i].disciplines[1] == b);
        CHECK(insertions[i].directions[0] == da);
        CHECK(insertions[i].directions[1] == db);
    };
    using enum ArgumentDirection;
    check(0, "l2e", false, nullptr, nullptr, {}, {});
    check(1, "e2l", true, nullptr, nullptr, {}, {});
    check(2, "l2e", false, nullptr, nullptr, {}, {});
    check(3, "l2e", false, ddiscrete, electrical, {}, {});
    check(4, "e2l", true, electrical, ddiscrete, In, Out);
    check(5, "l2e", false, electrical, logic, Out, In);
    check(6, "l2e", false, ddiscrete, electrical, InOut, InOut);
    check(7, "l2e", false, ddiscrete, electrical, In, Out);

    auto resolutions = cr.getResolutions();
    REQUIRE(resolutions.size() == 2);
    for (auto& r : resolutions)
        CHECK(std::ranges::equal(r.disciplines, std::array{ddiscrete, logic}));
    CHECK(resolutions[0].target == ddiscrete);
    CHECK(resolutions[1].target == nullptr);

    CHECK(rules("connect l2e #(.top(2));").empty());
    CHECK(rules("connect l2e #(.vh());").empty());
    CHECK(rules("connect nosuch;") == Codes{diag::ConnectUnknownModule});
    CHECK(rules("connect plain;") == Codes{diag::ConnectNotConnectModule});
    CHECK(rules("connect l2e ddiscrete, nosuch;") == Codes{diag::UnknownDiscipline});
    CHECK(rules("connect ddiscrete, nosuch resolveto ddiscrete;") == Codes{diag::UnknownDiscipline});
    CHECK(rules("connect ddiscrete, \\logic resolveto nosuch;") == Codes{diag::UnknownDiscipline});
    CHECK(rules("connect l2e #(.nosuch(1));") == Codes{diag::ConnectUnknownParameter});
    CHECK(rules("connect l2e #(.k(1));") == Codes{diag::ConnectUnknownParameter});
    CHECK(rules("connect l2e #(.vh(1), .vh(2));") == Codes{diag::DuplicateParamAssignment});
    CHECK(rules("connect l2e #(.vh(1), .top(2));") == Codes{diag::DuplicateParamAssignment});
    CHECK(rules("connect l2e #(1, 2, 3);") == Codes{diag::TooManyParamAssignments});
    CHECK(rules("connect l2e #(1, .vl(3));") == Codes{diag::MixingOrderedAndNamedParams});
    CHECK(rules("connect l2e #(.vh(nosuch));") == Codes{diag::UndeclaredIdentifier});
    CHECK(rules("connect l2e #(.vh($time));") == Codes{diag::ConnectParameterNotConstant});
    CHECK(rules("connect l2e ddiscrete, \\logic ;") == Codes{diag::ConnectTwoDisciplines});
    CHECK(rules("connect l2e electrical, thermal;") == Codes{diag::ConnectTwoDisciplines});
    for (std::string pair : {"input ddiscrete, input electrical", "output ddiscrete, output electrical",
                             "inout ddiscrete, input electrical", "input ddiscrete, electrical",
                             "ddiscrete, output electrical"}) {
        INFO(pair);
        CHECK(rules("connect l2e " + pair + ";") == Codes{diag::ConnectDirections});
    }

    // The same block read twice is one; another body is an error.
    const std::string block = "connectrules cr; connect l2e; endconnectrules\n";
    CHECK(front2(ConnectModules + "module top; endmodule\n" + block + block).empty());
    CHECK(front2(ConnectModules + "module top; endmodule\n" + block +
                 "connectrules cr; connect e2l; endconnectrules\n") ==
          Codes{diag::NatureRedefinition});
}

TEST_CASE("VAMS FRONT-2: malformed connect rules are errors and end") {
    for (std::string text :
         {"connect ;", "connect , , ;", "connect l2e #(;", "connect", "connect l2e", "connect l2e ddiscrete;",
          "connect l2e ddiscrete, ;", "connect l2e input;", "connect resolveto;",
          "connect ddiscrete, resolveto ddiscrete;", "connect ddiscrete resolveto;", "nonsense;",
          "connect l2e split merged;", "resolveto x;", "connect ddiscrete, "}) {
        for (std::string end : {" endconnectrules\n", " module x; endmodule\n", "\n"}) {
            INFO(text << end);
            auto tree = vamsTree(Annex + ConnectModules + "connectrules cr; " + text + end);
            CHECK(!tree->diagnostics().empty());
        }
    }
    CHECK(!vamsTree("connectrules")->diagnostics().empty());
    CHECK(!vamsTree("module top; connectrules cr; endconnectrules endmodule\n")->diagnostics().empty());
}

TEST_CASE("VAMS FRONT-2: wreal nets (3.7)") {
    auto check = [](const std::string& text, std::string_view path, bool isArray = false) {
        INFO(text);
        Compilation compilation;
        compilation.addSyntaxTree(vamsTree(Annex + text));
        CHECK(codes(compilation) == Codes{});
        auto& n = net(compilation, path);
        CHECK(n.netType.netKind == NetType::WReal);
        auto type = &n.getType();
        if (isArray)
            type = type->getArrayElementType();
        REQUIRE(type);
        CHECK(type->isMatching(compilation.getRealType()));
        CHECK(front2(text) == Codes{});
    };

    check("module m; wreal w; assign w = 1.5; endmodule\n", "m.w");
    check("module m; wreal w = 1.5; endmodule\n", "m.w");
    check("module m; wreal v, w = 1.5; assign v = w; endmodule\n", "m.w");
    check("module m; wreal ddiscrete w = 1.5; endmodule\n", "m.w");
    check("module m; wreal w[0:1]; assign w[0] = 1.5; endmodule\n", "m.w", true);
    check("module m(input wreal w); endmodule\n", "m.w");
    check("module m(input wreal v, w); endmodule\n", "m.w");
    check("module m(inout wreal w); endmodule\n", "m.w");
    check("module m(w); input w; wreal w; endmodule\n", "m.w");
    check("module m(w); wreal w; input w; endmodule\n", "m.w");
    check("module m(w); input wreal w; endmodule\n", "m.w");
    check("module m(w); inout w; wreal w; endmodule\n", "m.w");

    // The LRM's example.
    check(R"(
module drv(in, out);
    input in; output out; wreal in; electrical out;
    analog begin V(out) <+ in; end
endmodule
module top();
    real stim; electrical load; wreal wrstim;
    assign wrstim = stim;
    drv f1(wrstim, load);
    always begin #1 stim = stim + 0.1; end
endmodule
)",
          "top.wrstim");

    CHECK(front2("module m; wreal [3:0] w; endmodule\n") == Codes{diag::VamsNotSupported});
    CHECK(front2("module m(input wreal [3:0] w); endmodule\n") == Codes{diag::VamsNotSupported});
    CHECK(front2("module m; wreal signed w; endmodule\n") == Codes{diag::WRealType});
    CHECK(front2("module m; wreal real w; endmodule\n") == Codes{diag::WRealType});
    CHECK(front2("module m; wreal (strong0, strong1) w = 1.0; endmodule\n") ==
          Codes{diag::WRealModifier});
    CHECK(front2("module m; wreal #3 w = 1.0; endmodule\n") == Codes{diag::WRealModifier});
    CHECK(front2("module m; wreal vectored w = 1.0; endmodule\n").front() == diag::WRealModifier);
    CHECK(front2("module m; wreal w; initial w = 1.0; endmodule\n") == Codes{diag::AssignToNet});
    CHECK(!vamsTree("`default_nettype wreal\nmodule m; endmodule\n")->diagnostics().empty());
    CHECK(SyntaxTree::fromText("module wreal; int merged; endmodule\n")->diagnostics().empty());

    // One driver at most.
    CHECK(front2("module m; wreal w; assign w = 1.0; assign w = 2.0; endmodule\n") ==
          Codes{diag::MultipleWRealDrivers});
    CHECK(front2("module m; wreal w = 1.0; assign w = 2.0; endmodule\n") ==
          Codes{diag::MultipleWRealDrivers});
    CHECK(front2("module d(output wreal o); assign o = 1.0; endmodule\n"
                 "module m; wreal w; d u(w); d v(w); endmodule\n") ==
          Codes{diag::MultipleWRealDrivers});
    CHECK(front2("module m(input wreal i); assign i = 1.0; endmodule\n") ==
          Codes{diag::MultipleWRealDrivers});

    // An inout port joins two nets, and is not another driver.
    CHECK(front2("module io(inout wreal p); endmodule\n"
                 "module d(inout wreal p); assign p = 1.0; endmodule\n"
                 "module m; wreal w; d a(w); io b(w), c(w); endmodule\n") == Codes{});
    CHECK(front2("module io(inout wreal p); endmodule\nmodule d(output wreal o); assign o = 1.0; "
                 "endmodule\nmodule m; wreal w; d a(w); io b(w); endmodule\n") == Codes{});
}

TEST_CASE("VAMS FRONT-2: a wreal net and a net of another type at a port (3.7)") {
    for (std::string direction : {"input", "output", "inout"}) {
        for (std::string kind : {"wire", "tri"}) {
            for (std::string ports : {"(w)", "(.p(w))", "(.p((w)))"}) {
                CHECK(front2("module c(p); " + direction + " p; wreal p; endmodule\nmodule m; " +
                             kind + " w; c u" + ports + "; endmodule\n") == Codes{});
                CHECK(front2("module c(p); " + direction + " p; " + kind +
                             " p; endmodule\nmodule m; wreal w; c u" + ports + "; endmodule\n") ==
                      Codes{});
            }
            for (std::string ports : {"(.p)", "(.*)"}) {
                CHECK(front2("module c(p); " + direction + " p; wreal p; endmodule\nmodule m; " +
                             kind + " p; c u" + ports + "; endmodule\n") == Codes{});
            }
        }
        for (std::string kind : {"wand", "wor", "tri0", "tri1", "trireg", "uwire", "supply0"}) {
            INFO(direction << " " << kind);
            CHECK(front2("module c(p); " + direction + " p; wreal p; endmodule\nmodule m; " + kind +
                         " w; c u(w); endmodule\n") == Codes{diag::WRealConnection});
            CHECK(front2("module c(p); " + direction + " p; wreal p; endmodule\nmodule m; " + kind +
                         " p; c u(.*); endmodule\n") == Codes{diag::WRealConnection});
        }
    }

    // An implicit net is a wire.
    CHECK(front2("module c(inout wreal p); endmodule\nmodule m; c u(w), v(w); endmodule\n") ==
          Codes{diag::ImplicitNet});
    CHECK(front2("module c(inout wreal p); endmodule\nmodule m; wire [1:0] w; c u(w); endmodule\n") ==
          Codes{diag::WRealConnection});
    // A real expression is no net.
    CHECK(front2("module c(input wreal p); endmodule\nmodule m; real r; c u(r), v(r + 1.0); "
                 "endmodule\n") == Codes{});
    // A name that is not declared yet stays an error.
    CHECK(front2("module c(input p); endmodule\nmodule m; c u(w); wreal w; endmodule\n") ==
          front2("module c(input p); endmodule\nmodule m; c u(w); wire w; endmodule\n"));
}

TEST_CASE("VAMS FRONT-2: `default_discipline (3.8, 10.2)") {
    using List = std::vector<parsing::DefaultDiscipline>;
    const std::string text = Annex + R"(
module a; endmodule
`default_discipline ddiscrete
module b; endmodule
`default_discipline \logic wire
`default_discipline ddiscrete reg // comment
module c; endmodule
`define DISC \logic
`default_discipline `DISC module d; endmodule
`default_discipline
module e; endmodule
`default_discipline ddiscrete tri1 module f; endmodule
`resetall
module g; endmodule
`define SET `default_discipline ddiscrete wreal
`SET
module h; endmodule
`default_discipline /* none */ module i; endmodule
)"s;
    const std::map<std::string_view, List> expected{
        {"a", {}},
        {"b", {{TokenKind::Unknown, "ddiscrete"}}},
        {"c",
         {{TokenKind::Unknown, "ddiscrete"},
          {TokenKind::WireKeyword, "logic"},
          {TokenKind::RegKeyword, "ddiscrete"}}},
        {"d",
         {{TokenKind::Unknown, "logic"},
          {TokenKind::WireKeyword, "logic"},
          {TokenKind::RegKeyword, "ddiscrete"}}},
        {"e", {}},
        {"f", {{TokenKind::Tri1Keyword, "ddiscrete"}}},
        {"g", {}},
        {"h", {{TokenKind::WRealKeyword, "ddiscrete"}}},
        {"i", {}}};

    auto tree = vamsTree(text);
    CHECK(tree->diagnostics().empty());
    CHECK(SyntaxPrinter::printFile(*tree).find("`default_discipline ddiscrete reg // comment\n") !=
          std::string::npos);
    // Also from a tree that is made of syntax nodes.
    auto rebuilt = parsing::ParserMetadata::fromSyntax(tree->root());
    REQUIRE(rebuilt.nodeMeta.size() == expected.size());
    for (auto& [decl, node] : rebuilt.nodeMeta) {
        INFO(decl->header->name.valueText());
        CHECK((node.defaultDisciplines == expected.at(decl->header->name.valueText())));
    }

    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(codes(compilation) == Codes{});
    for (auto top : compilation.getRoot().topInstances) {
        INFO(top->name);
        CHECK((top->getDefinition().defaultDisciplines == expected.at(top->name)));
    }

    for (std::string qualifier : {"integer", "real", "reg", "wreal", "wire", "tri", "wand", "triand",
                                  "wor", "trior", "trireg", "tri0", "tri1", "supply0", "supply1"}) {
        INFO(qualifier);
        CHECK(front2("`default_discipline ddiscrete " + qualifier + "\nmodule m; endmodule\n") ==
              Codes{});
    }

    // Each directive is checked once, also when no module follows.
    CHECK(front2("`default_discipline nosuch\nmodule m; endmodule\nmodule n; endmodule\n") ==
          Codes{diag::UnknownDiscipline});
    CHECK(front2("module m; endmodule\n`default_discipline nosuch") ==
          Codes{diag::UnknownDiscipline});
    CHECK(front2("`default_discipline electrical\nmodule m; endmodule\n") ==
          Codes{diag::DefaultDisciplineContinuous});

    auto check = [](const std::string& source, DiagCode code) {
        INFO(source);
        auto t = vamsTree(source);
        REQUIRE(t->diagnostics().size() == 1);
        CHECK(t->diagnostics()[0].code == code);
        CHECK(SyntaxPrinter::printFile(*t).find(source) != std::string::npos);
    };
    check("`default_discipline ddiscrete uwire\nmodule m; endmodule\n",
          diag::DefaultDisciplineQualifier);
    check("`default_discipline ddiscrete other words\nmodule m; endmodule\n",
          diag::DefaultDisciplineQualifier);
    check("`default_discipline wire\nmodule m; endmodule\n", diag::DefaultDisciplineName);
    check("module m;\n`default_discipline ddiscrete\nendmodule\n", diag::VamsNotSupported);

    // A macro of that name goes first, and SystemVerilog has no such directive.
    auto macro = vamsTree("`define default_discipline(x) localparam P = x;\n"
                          "module m; `default_discipline(3) endmodule\n");
    CHECK(macro->diagnostics().empty());
    auto sv = SyntaxTree::fromText("`default_discipline ddiscrete\nmodule m; endmodule\n");
    REQUIRE(!sv->diagnostics().empty());
    CHECK(sv->diagnostics()[0].code == diag::UnknownDirective);
}

TEST_CASE("VAMS: no net of an analog discipline is undriven (VD-85)") {
    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(Annex + R"(
module r(p, n, o, d, w);
    inout p, n; output o, d, w;
    electrical p, n, o, mid;
    ddiscrete d;
    electrical idle;
    wire u;
    real x;
    analog begin
        I(p, mid) <+ V(p, mid);
        I(mid, n) <+ V(mid, n);
        V(o) <+ u ? 1.0 : 0.0;
    end
endmodule
)"s));
    CHECK(codes(compilation) == Codes{});

    compilation.freeze();
    analysis::AnalysisOptions options;
    options.flags = analysis::AnalysisFlags::CheckUnused |
                    analysis::AnalysisFlags::CheckInstanceDrivers;
    analysis::AnalysisManager manager(options);
    manager.analyze(compilation);

    std::vector<std::pair<DiagCode, std::string>> found;
    for (auto& d : manager.getDiagnostics())
        found.emplace_back(d.code, std::get<std::string>(d.args[0]));
    std::ranges::sort(found, [](auto& a, auto& b) { return a.second < b.second; });

    // The digital nets keep their warnings, and an analog net that nothing uses is still unused.
    CHECK(found == std::vector<std::pair<DiagCode, std::string>>{
                       {diag::UndrivenPort, "d"},
                       {diag::UnusedNet, "idle"},
                       {diag::UndrivenNet, "u"},
                       {diag::UndrivenPort, "w"},
                       {diag::UnusedVariable, "x"}});
}

TEST_CASE("VAMS FRONT-2: a discipline line attaches to a net or reg (3.6.3, 6.5.2.2)") {
    // The lines in every order, for a reg and for a wire.
    std::vector<std::string> lines{"output o;", "reg o;", "ddiscrete o;"};
    std::ranges::sort(lines);
    do {
        auto text = "module m(o); " + lines[0] + lines[1] + lines[2] +
                    " initial o = 1; endmodule\n";
        INFO(text);
        Compilation compilation;
        compilation.addSyntaxTree(vamsTree(Annex + text));
        CHECK(codes(compilation).empty());
        auto& sym = compilation.getRoot().lookupName<VariableSymbol>("m.o");
        CHECK(compilation.getDisciplineOf(sym) == compilation.getDiscipline("ddiscrete"));
        CHECK(front2(text).empty());
    } while (std::ranges::next_permutation(lines).found);

    lines = {"inout p;", "wire p;", "electrical p;"};
    std::ranges::sort(lines);
    do {
        auto text = "module m(p); " + lines[0] + lines[1] + lines[2] +
                    " analog V(p) <+ 1; endmodule\n";
        INFO(text);
        Compilation compilation;
        compilation.addSyntaxTree(vamsTree(Annex + text));
        CHECK(codes(compilation).empty());
        CHECK(net(compilation, "m.p").discipline == compilation.getDiscipline("electrical"));
        CHECK(front2(text).empty());
    } while (std::ranges::next_permutation(lines).found);

    // The name is known from the first of the two lines on.
    CHECK(front2("module m; electrical w; analog V(w) <+ 1; wire w; endmodule\n").empty());
    CHECK(front2("module m; ddiscrete w; wire v; assign v = w; reg w; endmodule\n").empty());

    // A port whose direction line has a type makes its own symbol.
    for (auto text : {"module m(o); output reg o; ddiscrete o; initial o = 1; endmodule\n",
                      "module m(o); ddiscrete o; output reg o; initial o = 1; endmodule\n",
                      "module m(o); output reg [3:0] o; ddiscrete [3:0] o; endmodule\n"}) {
        INFO(text);
        Compilation compilation;
        compilation.addSyntaxTree(vamsTree(Annex + std::string(text)));
        CHECK(codes(compilation).empty());
        auto& sym = compilation.getRoot().lookupName<VariableSymbol>("m.o");
        CHECK(compilation.getDisciplineOf(sym) == compilation.getDiscipline("ddiscrete"));
    }
    CHECK(front2("module m(p); inout wire p; electrical p; analog V(p) <+ 1; endmodule\n").empty());
    CHECK(front2("module m(o); output reg o; ddiscrete o; ddiscrete o; endmodule\n") ==
          Codes{diag::Redefinition});

    // `ground` after the discipline.
    CHECK(front2("module m; wire g; electrical g; ground g; endmodule\n").empty());
    CHECK(front2("module m; wire g; ground g; electrical g; endmodule\n") ==
          Codes{diag::GroundNotContinuous});

    // In a generate block the line declares a net of its own.
    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(
        Annex + "module m; wire w; if (1) begin : g electrical w; end endmodule\n"s));
    CHECK(codes(compilation).empty());
    CHECK(net(compilation, "m.w").discipline == nullptr);
    CHECK(net(compilation, "m.g.w").discipline == compilation.getDiscipline("electrical"));
}

TEST_CASE("VAMS FRONT-2: disciplines in port and net declarations (3.7, 6.5.2)") {
    auto check = [](const std::string& text, std::string_view path, std::string_view discipline,
                    uint32_t width = 1) {
        INFO(text);
        Compilation compilation;
        compilation.addSyntaxTree(vamsTree(Annex + text));
        CHECK(codes(compilation).empty());
        auto& n = net(compilation, path);
        CHECK(n.discipline == compilation.getDiscipline(discipline));
        CHECK(n.getType().getBitWidth() == width);
    };

    check("module m(inout electrical p, n); endmodule\n", "m.p", "electrical");
    check("module m(inout electrical p, n); endmodule\n", "m.n", "electrical");
    check("module m(inout electrical p, input c); endmodule\n", "m.c", "");
    check("module m(inout electrical [3:0] p); endmodule\n", "m.p", "electrical", 4);
    check("module m(output ddiscrete p); endmodule\n", "m.p", "ddiscrete");
    check("module m(input voltage, output current); endmodule\n", "m.voltage", "");
    check("module m(p); inout electrical p; endmodule\n", "m.p", "electrical");
    check("module m(p); inout electrical p; electrical p; endmodule\n", "m.p", "electrical");
    check("module m(p); electrical p; inout electrical p; endmodule\n", "m.p", "electrical");
    check("module m(p); inout electrical p; wire p; endmodule\n", "m.p", "electrical");
    check("module m(p); inout electrical [0:2] p; endmodule\n", "m.p", "electrical", 3);
    check("module m; wire electrical w; endmodule\n", "m.w", "electrical");
    check("module m; wire electrical [1:0] w; endmodule\n", "m.w", "electrical", 2);
    check("module m; wire a; wire electrical w; wire b; assign a = b; endmodule\n", "m.b", "");
    check("module m; wand ddiscrete w; endmodule\n", "m.w", "ddiscrete");
    check("`default_nettype tri1\nmodule m; electrical w; endmodule\n", "m.w", "electrical");
    check("`default_nettype tri1\nmodule m(inout electrical w); endmodule\n", "m.w", "electrical");

    CHECK(front2("module m(o); output ddiscrete o; reg o; initial o = 1; endmodule\n").empty());
    CHECK(front2("module m(o); reg o; output ddiscrete o; initial o = 1; endmodule\n").empty());

    // No discipline names in SystemVerilog text.
    auto tree = SyntaxTree::fromText("typedef logic electrical;\n"
                                     "module m(input electrical a); wire electrical b; endmodule\n");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("VAMS FRONT-2: discipline declaration errors") {
    auto one = [](std::string_view items) {
        return front2("module m; "s + std::string(items) + " endmodule\n");
    };

    // 3.10: two disciplines.
    CHECK(one("wire w; electrical w; thermal w;") == Codes{diag::DisciplineConflict});
    CHECK(one("electrical w; thermal w;") == Codes{diag::DisciplineConflict});
    CHECK(front2("module m(p); inout electrical p; thermal p; endmodule\n") ==
          Codes{diag::DisciplineConflict});
    CHECK(one("electrical w; electrical w;") == Codes{diag::Redefinition});
    CHECK(one("electrical w, w;") == Codes{diag::Redefinition});
    CHECK(one("wire w; electrical w, w;") == Codes{diag::Redefinition});
    CHECK(front2("module m(inout electrical p); electrical p; endmodule\n") ==
          Codes{diag::Redefinition});

    // 6.5.2.2: equal ranges.
    CHECK(one("wire [3:0] w; electrical [3:0] w;").empty());
    CHECK(one("wire [3:0] w; electrical [0:3] w;") == Codes{diag::DisciplineRangeMismatch});
    CHECK(one("wire [3:0] w; electrical w;") == Codes{diag::DisciplineRangeMismatch});
    CHECK(one("wire w; electrical [3:0] w;") == Codes{diag::DisciplineRangeMismatch});
    CHECK(one("reg signed [3:0] w; ddiscrete [3:0] w;").empty());
    CHECK(one("reg w [0:3]; ddiscrete w;") == Codes{diag::DisciplineNotReg});
    CHECK(one("wire w [0:3]; ddiscrete w;") == Codes{diag::VamsNotSupported});

    // Regs are digital.
    CHECK(one("reg w; electrical w;") == Codes{diag::DisciplineOnVariable});
    CHECK(one("electrical w; reg w;") == Codes{diag::DisciplineOnVariable});
    CHECK(one("real w; ddiscrete w;") == Codes{diag::DisciplineNotReg});
    CHECK(one("integer w; ddiscrete w;") == Codes{diag::DisciplineNotReg});

    // Other kinds of names.
    CHECK(one("parameter w = 1; electrical w;") == Codes{diag::RedefinitionDifferentType});
    for (auto text : {"genvar w; electrical w;",
                      "electrical a; branch (a) w; electrical w;"}) {
        INFO(text);
        CHECK(one(text) == Codes{diag::Redefinition});
    }

    // A digital driver in the declaration of an analog net.
    for (auto text :
         {"wire w = 1'b1; electrical w;", "electrical w; wire w = 1'b1;",
          "wire electrical w = 1'b1;", "wand w = 1'b1; electrical w;", "wire #3 w; electrical w;",
          "supply1 w; electrical w;", "electrical w; tri1 w;", "trireg w; electrical w;",
          "supply0 electrical w;"}) {
        INFO(text);
        CHECK(one(text) == Codes{diag::VamsNotSupported});
    }
    CHECK(one("wire (pull0, pull1) w = 1'b1; electrical w;") == Codes{diag::VamsNotSupported});
    CHECK(one("wire w = 1'b1; ddiscrete w;").empty());
    CHECK(one("wire ddiscrete w = 1'b1;").empty());

    // Refused by name.
    CHECK(one("reg ddiscrete w;") == Codes{diag::VamsNotSupported});
    CHECK(front2("module m(input electrical wire a); endmodule\n") ==
          Codes{diag::VamsNotSupported});
    CHECK(front2("module m(a); output ddiscrete reg a; endmodule\n") ==
          Codes{diag::VamsNotSupported});

    // 3.6.2.2: a discrete discipline binds no natures (VD-84).
    CHECK(front2("discipline dv; potential Voltage; domain discrete; enddiscipline\n"
                 "module m; endmodule\n") == Codes{diag::DisciplineDiscreteNature});
}

TEST_CASE("VAMS FRONT-2: the ranges are judged per instance") {
    std::string text = R"(
module s(i, o);
    parameter W = 2;
    input [0:W-1] i; output [W-1:0] o;
    reg [W-1:0] o;
    ddiscrete [0:W-1] i;
    ddiscrete [W-1:0] o;
    initial o = ~i;
endmodule
module bad(o);
    parameter W = 2;
    output [W-1:0] o;
    reg [W-1:0] o;
    ddiscrete [1:0] o;
endmodule
module top;
    wire [4:0] w; wire [1:0] a; wire [2:0] b;
    s #(.W(5)) u(5'b00110, w);
    bad g(a);
)";
    CHECK(front2(text + "endmodule\n").empty());
    CHECK(front2(text + "bad #(.W(3)) h(b); endmodule\n") == Codes{diag::DisciplineRangeMismatch});
}

namespace {

const char* const Res = "module res(p, n); inout p, n; electrical p, n; parameter real r = 1k;\n"
                        "branch (p, n) br; analog I(br) <+ V(br)/r; endmodule\n";

} // namespace

TEST_CASE("VAMS FRONT-2: hierarchical access (5.5.4, 5.5.5, 5.6.8)") {
    std::string design = Annex + std::string(Res) + R"(
module top;
    electrical a, gnd;
    ground gnd;
    res u1(a, gnd), u2(a, gnd);
    res arr[1:0](a, gnd);
    branch (u1.p, u2.p) hb;
    real x;
    analog begin
        x = V(u1.p);
        x = V(u1.p, u2.n);
        x = I(u2.br);
        x = V(u2.branch(p, n));
        x = I(u1.branch(<p>));
        x = I(<u2.p>);
        x = V(hb);
        x = V(arr[1].branch(n, p));
        x = u2.r;
        x = V($root.top.u2.br);
        I(u1.br) <+ 1m;
        V(u1.branch(p)) <+ 1;
    end
    always @(cross(V(u1.p) - 1.0, 1)) $display("x");
endmodule
)";

    for (bool caching : {true, false}) {
        INFO(caching);
        CompilationOptions options;
        if (!caching)
            options.flags |= CompilationFlags::DisableInstanceCaching;
        Compilation compilation(options);
        compilation.addSyntaxTree(vamsTree(design));
        CHECK(codes(compilation).empty());

        auto body = [&](std::string_view path) {
            return &compilation.getRoot().lookupName<InstanceSymbol>(path).body;
        };
        auto u1 = body("top.u1"), u2 = body("top.u2");
        auto netOf = [](const InstanceBodySymbol* b, std::string_view name) {
            return &b->find(name)->as<NetSymbol>();
        };

        std::vector<const BranchAccessExpression*> all;
        for (auto& block : body("top")->membersOfType<AnalogBlockSymbol>()) {
            block.getBody().visit(makeVisitor(
                [&](auto&, const BranchAccessExpression& e) { all.push_back(&e); }));
        }
        REQUIRE(all.size() >= 11);
        CHECK(all[0]->positive.net == netOf(u1, "p"));
        CHECK(!all[0]->negative);
        CHECK(!all[0]->owner);
        CHECK(all[1]->positive.net == netOf(u1, "p"));
        CHECK(all[1]->negative->net == netOf(u2, "n"));
        CHECK(all[2]->branch == u2->find("br"));
        CHECK(all[2]->access == BranchAccessExpression::Access::Flow);
        CHECK(all[3]->owner == u2);
        CHECK(!all[3]->branch);
        CHECK(all[3]->positive.net == netOf(u2, "p"));
        CHECK(all[3]->negative->net == netOf(u2, "n"));
        CHECK(all[4]->owner == u1);
        CHECK(all[4]->port == u1->findPort("p"));
        CHECK(!all[4]->positive.net);
        CHECK(all[5]->port == u2->findPort("p"));
        CHECK(!all[5]->owner);
        CHECK(all[6]->branch->getPositive().net == netOf(u1, "p"));
        CHECK(all[6]->branch->getNegative()->net == netOf(u2, "p"));
        CHECK(all[7]->positive.net->name == "n");
        CHECK(all[7]->owner->parentInstance->arrayPath.size() == 1);
        CHECK(all[8]->branch == u2->find("br"));
        CHECK(all[9]->branch == u1->find("br"));
        CHECK(all[10]->owner == u1);

        // A port, an owner and a branch are part of the identity.
        CHECK(!all[4]->isEquivalentTo(*all[5]));
        CHECK(!all[3]->isEquivalentTo(*all[1]));
        CHECK(all[2]->isEquivalentTo(*all[2]));

        JsonWriter writer;
        ASTSerializer serializer(compilation, writer);
        serializer.serialize(compilation.getRoot());
        CHECK(writer.view().find("\"owner\"") != std::string_view::npos);
        CHECK(writer.view().find("\"port\"") != std::string_view::npos);
    }

    // Upward names, by the name of a module and of an instance (6.7.1).
    CHECK(front2(R"(
module leaf; real x; analog x = V(mid.w) + V(top.a) + I(top.m.br); endmodule
module mid; electrical w; branch (w) br; leaf l(); analog V(br) <+ 1; endmodule
module top; electrical a; analog V(a) <+ 1; mid m(); endmodule
)") == Codes(3, diag::UpwardHierarchicalName)); // a warning that is off by default
}

TEST_CASE("VAMS FRONT-2: an access through an upward name does not share its instance") {
    // `n` is another net in each half of the design; a shared body would give one for both.
    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(Annex + R"(
module leaf; real x; analog x = I(h.br) + I(h.branch(n)) + I(<h.n>); endmodule
module half(n); inout n; electrical n; branch (n) br; analog I(br) <+ V(br); leaf l(); endmodule
module top; electrical a, b; half h1(a); half h2(b); half h(a); endmodule
)"s));
    CHECK(codes(compilation) == Codes(3, diag::UpwardHierarchicalName));

    // `u` is another instance in each parent; only the one of m2 lacks what the leaf names. The
    // error is lost if the second leaf takes its body from the first.
    for (auto access : {"I(u.br)", "I(u.branch(n))", "I(<u.n>)"}) {
        INFO(access);
        Compilation other;
        other.addSyntaxTree(vamsTree(Annex + R"(
module good(n); inout n; electrical n; branch (n) br; analog I(br) <+ V(br); endmodule
module poor(q); inout q; electrical q; analog I(q) <+ V(q); endmodule
module leaf; real x; analog x = )"s +
                                      access + R"(; endmodule
module m1(a); inout a; electrical a; good u(a); leaf l(); endmodule
module m2(a); inout a; electrical a; poor u(a); leaf l(); endmodule
module top; electrical a; m1 x1(a); m2 x2(a); endmodule
)"));
        auto found = codes(other);
        CHECK(std::ranges::any_of(found, [](DiagCode code) {
            return code != diag::UpwardHierarchicalName;
        }));
    }
}

TEST_CASE("VAMS FRONT-2: port branches (3.12.1, 5.4.3)") {
    auto check = [](const std::string& items) {
        INFO(items);
        return front2("module top(p, q, v); inout p, q; input [1:0] v; electrical p, q, w;\n"
                      "electrical [1:0] v; real x; " +
                      items + " endmodule\n");
    };

    CHECK(check("analog x = I(<p>);").empty());
    CHECK(check("analog x = flow(<p>);").empty());
    CHECK(check("branch (<p>) pb; analog x = I(pb);").empty());
    CHECK(check("branch (<p>) pa, pb; analog x = I(pb) + I(pa);").empty());
    CHECK(check("analog if (x < p && p > x) x = 1;").size() > 0);

    CHECK(check("analog x = V(<p>);") == Codes{diag::PortBranchPotential});
    CHECK(check("branch (<p>) pb; analog x = V(pb);") == Codes{diag::PortBranchPotential});
    CHECK(check("analog I(<p>) <+ 1;") == Codes{diag::PortBranchContribution});
    CHECK(check("branch (<p>) pb; analog I(pb) <+ 1;") == Codes{diag::PortBranchContribution});
    CHECK(check("analog x = I(<w>);") == Codes{diag::PortBranchNotPort});
    CHECK(check("branch (<w>) pb;") == Codes{diag::PortBranchNotPort});
    CHECK(check("analog x = I(<x>);") == Codes{diag::PortBranchNotPort});
    CHECK(check("analog x = I(<nosuch>);") == Codes{diag::UndeclaredIdentifier});
    CHECK(check("analog x = I(<p>, q);") == Codes{diag::PortBranchTerminals});
    CHECK(check("analog x = I(q, <p>);") == Codes{diag::PortBranchTerminals});
    CHECK(check("branch (<p>, q) pb;") == Codes{diag::PortBranchTerminals});
    CHECK(check("analog x = I(<v>);") == Codes{diag::VamsNotSupported});
    CHECK(check("analog x = sin(<p>);") == Codes{diag::PortBranchMisplaced});
    CHECK(check("analog x = Temp(<p>);") == Codes{diag::AccessFunctionMismatch});

    // An explicit and an ANSI port.
    CHECK(front2("module m(.x(p)); inout p; electrical p; real y; analog y = I(<p>); endmodule\n")
              .empty());
    CHECK(front2("module m(inout electrical p); real y; analog y = I(<p>); endmodule\n").empty());
}

TEST_CASE("VAMS FRONT-2: hierarchical access errors") {
    auto check = [](const std::string& items) {
        INFO(items);
        return front2(std::string(Res) +
                      "module top; electrical a; wire d; real x; res u(a, a); reg [1:0] vec; " +
                      items + " endmodule\n");
    };

    CHECK(check("analog x = V(u.nosuch);") == Codes{diag::CouldNotResolveHierarchicalPath});
    CHECK(check("analog x = V(u.r);") == Codes{diag::BranchTerminalNotNet});
    CHECK(check("analog x = Temp(u.br);") == Codes{diag::AccessFunctionMismatch});
    CHECK(check("analog x = V(u.branch(p, p));") == Codes{diag::BranchSameTerminal});
    // Names of the reader are not found in the other instance.
    CHECK(check("analog x = V(u.branch(p, a));") == Codes{diag::UndeclaredIdentifier});
    CHECK(check("analog x = V(u.branch(r));") == Codes{diag::HierarchicalBranchTerminal});
    CHECK(check("analog x = V(u.branch(p + 1));") == Codes{diag::HierarchicalBranchTerminal});
    CHECK(check("analog x = V(u.branch(p[0]));") == Codes{diag::HierarchicalBranchTerminal});
    CHECK(check("analog x = V(a.branch(p));") == Codes{diag::HierarchicalBranchNotInstance});
    CHECK(check("analog x = V(nosuch.branch(p));") == Codes{diag::UndeclaredIdentifier});
    CHECK(check("analog x = u.branch(p);") == Codes{diag::HierarchicalBranchMisplaced});
    CHECK(check("analog x = sin(u.branch(p));") == Codes{diag::HierarchicalBranchMisplaced});
}

TEST_CASE("VAMS FRONT-2: indirect contributions (5.6.7)") {
    // The LRM's ideal opamp, and the other forms of the left side.
    Compilation compilation;
    compilation.addSyntaxTree(vamsTree(Annex + R"(
module opamp(out, pin, nin);
    inout out, pin, nin;
    electrical out, pin, nin;
    parameter real c = 2;
    analog begin
        V(out) : V(pin, nin) == 0;
        V(out) : ddt(V(pin)) == 1.0 == c;
        V(out) : idt(V(pin), 0) == (c > 0) ? 1 : 2;
        V(out) : idtmod(I(<pin>), 0, 1) == V(nin) + 1;
        I(out) : I(<pin>) == 0;
    end
endmodule
)"s));
    CHECK(codes(compilation) == Codes{});

    std::vector<const IndirectContributionStatement*> all;
    compilation.getRoot().visit(makeVisitor(
        [&](auto&, const IndirectContributionStatement& s) { all.push_back(&s); }));
    REQUIRE(all.size() == 5);
    CHECK(all[0]->target.kind == ExpressionKind::BranchAccess);
    CHECK(all[0]->probe.as<BranchAccessExpression>().negative->net->name == "nin");
    CHECK(all[0]->value.type->isFloating());
    CHECK(all[1]->probe.kind == ExpressionKind::Call);

    // The equation ends at the first `==`: the value is `1.0 == c`.
    auto& value = all[1]->value.unwrapImplicitConversions();
    REQUIRE(value.kind == ExpressionKind::BinaryOp);
    CHECK(value.as<BinaryExpression>().op == BinaryOperator::Equality);
    CHECK(all[2]->value.unwrapImplicitConversions().kind == ExpressionKind::ConditionalOp);

    auto one = [](const std::string& stmt) {
        INFO(stmt);
        return front2("module m(a, b); inout a, b; electrical a, b; parameter p = 1; genvar i;\n"
                      "reg d; real x; integer k; analog begin " +
                      stmt + " end endmodule\n");
    };

    CHECK(one("if (p) V(a) : V(b) == 0; else V(a) : V(b) == 1;").empty());
    CHECK(one("if (0) V(a) : V(b) == 0;").empty());
    CHECK(one("case (p) 1: V(a) : V(b) == 0; default: ; endcase").empty());
    CHECK(one("for (i = 0; i < 2; i = i + 1) begin if (i == 0) V(a) : V(b) == 0; end").empty());
    CHECK(one("if (p) begin : blk V(a) : V(b) == 0; end").empty());

    const Codes cond{diag::IndirectContributionCondition};
    CHECK(one("if (V(b) > 1) V(a) : V(b) == 0;") == cond);
    CHECK(one("if (x > 1) begin if (p) V(a) : V(b) == 0; end") == cond);
    CHECK(one("if (p) ; else if (d) ; else V(a) : V(b) == 0;") == cond);
    CHECK(one("case (k) 1: V(a) : V(b) == 0; endcase") == cond);
    CHECK(one("case (1) k: V(a) : V(b) == 0; endcase") == cond);
    CHECK(one("if (analysis(\"tran\") && x > 1) V(a) : V(b) == 0;") == cond);

    CHECK(one("if (analysis(\"tran\")) V(a) : V(b) == 0;") == Codes{diag::VamsNotSupported});
    CHECK(one("if (!analysis(\"dc\") && p) V(a) : V(b) == 0;") == Codes{diag::VamsNotSupported});
    for (auto name : {"ic", "nodeset", "static"}) {
        CHECK(one("if (analysis(\"tran\", \""s + name + "\")) V(a) : V(b) == 0;") ==
              Codes{diag::IndirectContributionAnalysis});
    }

    CHECK(one("V(a) : x == 0;") == Codes{diag::IndirectContributionProbe});
    CHECK(one("V(a) : sin(V(b)) == 0;") == Codes{diag::IndirectContributionProbe});
    CHECK(one("V(a) : ddt(x) == 0;") == Codes{diag::IndirectContributionProbe});
    CHECK(one("V(a) : V(b) + 1 == 0;") == Codes{diag::IndirectContributionProbe});
    CHECK(one("x() : V(b) == 0;").size() == 1);
    CHECK(one("I(<a>) : V(b) == 0;") == Codes{diag::PortBranchContribution});
    CHECK(one("V(a) : V(b) == \"s\";") == Codes{diag::ContributionValueNotNumeric});
    CHECK(one("V(a) : V(b) = 0;").size() > 0);
    CHECK(one("while (p) V(a) : V(b) == 0;") == Codes{diag::NotAllowedInAnalogLoop});
    CHECK(one("@(initial_step) V(a) : V(b) == 0;") ==
          Codes{diag::ContributionInEventStatement});
    CHECK(front2("module m; electrical a; initial V(a) : V(a) == 0; endmodule\n") ==
          Codes{diag::ContributionOutsideAnalog});
    CHECK(front2("module m; electrical a; analog initial V(a) : V(a) == 0; endmodule\n") ==
          Codes{diag::ContributionInAnalogInitial});
    CHECK(front2("module m; electrical a; analog function real f; input x; real x;\n"
                 "V(a) : V(a) == 0; endfunction endmodule\n")
              .size() > 0);

    // A user function named V as a case label in digital code.
    CHECK(front2("module m; function integer V; input integer x; V = x; endfunction\n"
                 "initial case (3) V(2): ; V(3): $display(\"hit\"); endcase endmodule\n")
              .empty());
}

TEST_CASE("VAMS SYNC-2: access functions in digital code have a variable for their value") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module s(a);
    inout a;
    electrical a, gnd;
    ground gnd;
    real y;
    reg q;
    function real twice(input real g);
        twice = 2.0 * V(a);
    endfunction
    task show;
        begin : b
            $display("%g", V(a, gnd));
        end
    endtask
    initial begin : named
        integer k;
        y = potential(a) + I(a);
        for (k = 0; k < 2; k = k + 1) y = y + V(a);
    end
    always @(cross(V(a) - 0.5, 1)) q = V(a) > 0.1;
    analog V(a, gnd) <+ V(a) / 2.0;
endmodule
module top;
    electrical x, z;
    s u1(x), u2(z);
    genvar i;
    for (i = 0; i < 2; i = i + 1) begin : g
        electrical n;
        initial #1 $display("%g", V(n));
    end
endmodule
module plain;
    function real V(input real g);
        V = g;
    endfunction
    initial $display("%g", V(1.0));
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    using enum Compilation::VamsHidden;
    size_t digital = 0, other = 0;
    flat_hash_set<const VariableSymbol*> used;
    compilation.getRoot().visit(makeVisitor([&](auto& v, const BranchAccessExpression& e) {
        if (e.digitalValue) {
            digital++;
            used.insert(e.digitalValue);
            CHECK(e.digitalValue->getType().isMatching(compilation.getRealType()));
            CHECK(e.digitalValue->flags.has(VariableFlags::VamsA2D));
            // The nets it names are not values that the digital code reads.
            size_t names = 0;
            e.visitExprs(makeVisitor([&](auto&, const NamedValueExpression&) { names++; }));
            CHECK(names == 0);
        }
        else {
            other++;
        }
        v.visitDefault(e);
    }));
    // 6 in each instance of s, and one in each generate block. The argument of cross() is not
    // visited (it is analog code), nor has the analog block any.
    CHECK(digital == 14);
    CHECK(used.size() == 14);
    CHECK(other == 2 * 2);

    auto& u1 = compilation.getRoot().lookupName<InstanceSymbol>("top.u1").body;
    auto vars = compilation.getVamsHiddenVariables(u1, Read);
    REQUIRE(vars.size() == 6);
    CHECK(vars[5]->getHierarchicalPath() == "top.u1.__vams_rd_5");
    CHECK(compilation.getVamsA2DVariables(u1).size() == 1);
    auto& plain = compilation.getRoot().lookupName<InstanceSymbol>("plain").body;
    CHECK(compilation.getVamsHiddenVariables(plain, Read).size() == 1); // and nothing uses it
}

TEST_CASE("VAMS SYNC-2: analog events in tasks and functions are signal events") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    task automatic w(input real th);
        begin : b
            @(cross(V(a) - 0.5, 1) or timer(1u));
        end
    endtask
    initial begin w(1.0); w(2.0); end
    analog V(a) <+ 1.0;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    CHECK(compilation.getVamsA2DVariables(body).size() == 2);
    auto events = signalEvents(body);
    REQUIRE(events.size() == 2);
    for (size_t i = 0; i < 2; i++) {
        REQUIRE(events[i]->analogEvent);
        CHECK(events[i]->getVamsA2DVariable() == compilation.getVamsA2DVariables(body)[i]);
    }
}

TEST_CASE("VAMS SYNC-2: @(x) on a variable that an analog event statement assigns") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    real s, t, w;
    integer n;
    reg r;
    analog begin
        @(timer(1n, 1n)) begin : b
            real w;
            s = V(a);
            n = n + 1;
            w = 2.0;
        end
        t = V(a);
    end
    always @(s) r = 1;
    always @s r = 1;
    initial @(s or posedge r or n) r = 1;
    always @(t) r = 1;       // ordinary code assigns it
    always @(w) r = 1;       // another w
    always @(posedge n[0]) r = 1;
    always @(s + 1.0) r = 1;
    initial begin : c
        reg s;
        @(s) r = 1;          // another s
    end
    genvar i;
    for (i = 0; i < 2; i = i + 1) begin : g
        real x;
        analog @(timer(1n, 1n)) x = i;
        always @(x) r = 1;
        always @(n) r = 1;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    std::string served;
    for (auto ev : signalEvents(body)) {
        if (!ev->assignedVariable) {
            CHECK(!ev->getVamsA2DVariable());
            served += '-';
            continue;
        }
        REQUIRE(ev->getVamsA2DVariable());
        CHECK(ev->edge == EdgeKind::None);
        auto symbol = ev->assignedVariable->getSymbolReference();
        REQUIRE(symbol);
        served += symbol->name;
    }
    CHECK(served == "sss-n-----xnxn");
}

TEST_CASE("VAMS SYNC-2: digital events and named events in analog code") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    reg r = 0, ck;
    reg [3:0] v;
    event e, ae;
    integer n;
    analog begin
        @(posedge r) n = 1;
        @(negedge ck or cross(V(a)) or v) n = 2;
        @((r or e)) n = 3;
        @e n = 4;
        @(initial_step or timer(1n)) begin
            n = 5;
            -> ae;
        end
        begin : b
            reg [3:0] v;
            @(v[0]) n = 6;   // not the v of the module: no variable
        end
        V(a) <+ 1.0;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    using enum Compilation::VamsHidden;
    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    auto terms = compilation.getVamsHiddenVariables(body, D2AEvent);
    REQUIRE(terms.size() == 7);
    CHECK(terms[0]->name == "__vams_d2a_0");
    REQUIRE(compilation.getVamsA2DVariables(body).size() == 1);

    std::vector<const VariableSymbol*> found;
    for (auto& member : body.membersOfType<AnalogBlockSymbol>()) {
        member.getBody().visit(makeVisitor(
            [&](auto&, const SignalEventControl& ev) { found.push_back(ev.d2aVariable); },
            [&](auto&, const EventTriggerStatement& s) {
                CHECK(s.a2dVariable == compilation.getVamsA2DVariables(body)[0]);
            }));
    }
    REQUIRE(found.size() == 7);
    for (size_t i = 0; i < 6; i++)
        CHECK(found[i] == terms[i]);
    CHECK(!found[6]);

    // The processes: each counts one term with the term's own edge, or triggers.
    std::string shapes;
    for (auto& p : body.membersOfType<ProceduralBlockSymbol>()) {
        REQUIRE(p.vamsCounter);
        auto& timed = p.getBody().as<TimedStatement>();
        auto& ev = timed.timing.as<SignalEventControl>();
        CHECK(!ev.d2aVariable);
        if (p.vamsTrigger) {
            CHECK(ev.expr.getSymbolReference() == p.vamsCounter);
            CHECK(timed.stmt.as<EventTriggerStatement>().target.getSymbolReference()->name == "ae");
            shapes += '>';
            continue;
        }
        shapes += ev.edge == EdgeKind::PosEdge ? 'p' : ev.edge == EdgeKind::NegEdge ? 'n' : '.';
        auto& next = timed.stmt.as<ExpressionStatement>().expr.as<UnaryExpression>();
        CHECK(next.op == UnaryOperator::Postincrement);
        CHECK(next.operand().getSymbolReference() == p.vamsCounter);
    }
    CHECK(shapes == "pn....>.");
}

TEST_CASE("VAMS SYNC-2: errors in the digital events of analog code") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    integer n, k;
    genvar i;
    reg [3:0] v;
    analog begin
        @(posedge nope) n = 1;
        @(timer(1n)) -> n;
        for (i = 0; i < 2; i = i + 1)
            @(posedge v[i]) n = 1;    // no process: it could not see i
        V(a) <+ 1.0;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    CHECK(compilation.getVamsHiddenVariables(body, Compilation::VamsHidden::D2AEvent).size() == 1);
    CHECK(codes(compilation) == std::vector<DiagCode>{diag::UndeclaredIdentifier, diag::NotAnEvent});
}

TEST_CASE("VAMS CONN-1: out-of-module discipline declarations (3.10)") {
    const std::string pre = std::string(Annex) + R"(
discipline highvolt; potential Voltage; flow Current; enddiscipline
module leaf(p); inout p; endmodule
module u1; leaf l(n); electrical m; reg q; real r; endmodule
)";

    // The discipline of the net at each path, or "-".
    using Table = std::vector<std::pair<std::string, std::string>>;
    auto check = [&](const std::string& text, const Table& table, const Codes& expected = {},
                     const std::string& sv = {}) {
        INFO(text);
        Compilation c;
        c.addSyntaxTree(vamsTree(pre + text));
        if (!sv.empty())
            c.addSyntaxTree(SyntaxTree::fromText(sv));

        // Without two warnings that are off by default.
        auto found = codes(c);
        std::erase(found, diag::ImplicitNet);
        std::erase(found, diag::UpwardHierarchicalName);
        CHECK(found == expected);
        for (auto& [path, name] : table) {
            INFO(path);
            auto symbol = c.getRoot().lookupName(path);
            REQUIRE(symbol);
            auto d = c.getDisciplineOf(symbol->as<ValueSymbol>());
            CHECK((d ? d->name : "-") == name);
        }
    };

    // An implicit net, a declared one and a reg. The declaration elsewhere wins over the local.
    check("module top; u1 u(); electrical u.m; highvolt u.n; ddiscrete u.q; endmodule\n",
          {{"top.u.n", "highvolt"}, {"top.u.m", "electrical"}, {"top.u.q", "ddiscrete"}});
    check("module top; u1 u(); highvolt u.m; endmodule\n", {{"top.u.m", "highvolt"}});

    // Only the instance that is named.
    check("module top; u1 a(); u1 b(); u1 c[1:0](); highvolt a.m, c[1].m; endmodule\n",
          {{"top.a.m", "highvolt"},
           {"top.b.m", "electrical"},
           {"top.c[0].m", "electrical"},
           {"top.c[1].m", "highvolt"}});

    // From each instance of the declaring module, at its own place.
    check("module mid; u1 u(); highvolt u.m; endmodule\n"
          "module top; mid x(); mid y(); u1 z(); endmodule\n",
          {{"top.x.u.m", "highvolt"}, {"top.y.u.m", "highvolt"}, {"top.z.m", "electrical"}});

    // Another top module, $root, the own module's name, and a top named from below.
    check("module t1; u1 u(); endmodule\nmodule t2; highvolt t1.u.m; endmodule\n",
          {{"t1.u.m", "highvolt"}});
    check("module top; u1 u(); highvolt $root.top.u.m; endmodule\n", {{"top.u.m", "highvolt"}});
    check("module top; wire w; u1 u(); electrical top.w, top.u.n; endmodule\n",
          {{"top.w", "electrical"}, {"top.u.n", "electrical"}});
    check("module probe; highvolt top.u.m; endmodule\nmodule top; u1 u(); probe p(); endmodule\n",
          {{"top.u.m", "highvolt"}});

    // Generate blocks, in the name and around the declaration.
    check("module top; genvar i;\n"
          "for (i = 0; i < 2; i = i + 1) begin : g wire w; u1 u(); end\n"
          "if (1) begin : h wire w; electrical w2; highvolt g[1].w, h.w; end\n"
          "if (0) begin : k highvolt g[0].w; end\n"
          "endmodule\n",
          {{"top.g[0].w", "-"},
           {"top.g[1].w", "highvolt"},
           {"top.h.w", "highvolt"},
           {"top.h.w2", "electrical"}});

    // Local and hierarchical names in one list, a port among them.
    check("module top(p); inout p; u1 u(), v(); electrical p, u.n, w, v.n, z; endmodule\n",
          {{"top.p", "electrical"},
           {"top.u.n", "electrical"},
           {"top.w", "electrical"},
           {"top.v.n", "electrical"},
           {"top.z", "electrical"}});

    // A body that has nothing else to elaborate, by its port.
    check("module e(input wire a); endmodule\n"
          "module top; wire x; e u(x); electrical u.a; endmodule\n",
          {{"top.u.a", "electrical"}, {"top.x", "-"}});

    // The hierarchy is the one that defparams and binds leave.
    check("module v; parameter n = 0; if (n) begin : g wire w; end else begin : k wire w; end\n"
          "endmodule\n"
          "module top; v a(); v b(); defparam a.n = 1; electrical a.g.w, b.k.w; endmodule\n",
          {{"top.a.g.w", "electrical"}, {"top.b.k.w", "electrical"}});
    check("module top; u1 u(); endmodule\n"
          "module u1b; electrical m; endmodule\nmodule t2; highvolt top.u.x.m; endmodule\n",
          {{"top.u.x.m", "highvolt"}}, {}, "bind u1 u1b x();\n");

    // Analog code sees the discipline, and `ground` accepts it.
    check("module a; wire n; ground n; analog I(n) <+ V(n); endmodule\n"
          "module top; a x(); electrical x.n; endmodule\n",
          {{"top.x.n", "electrical"}});
    check("module a; wire n; analog I(n) <+ V(n); endmodule\nmodule top; a x(); a y();\n"
          "electrical x.n; endmodule\n",
          {}, {diag::BranchTerminalNoDiscipline, diag::BranchTerminalNoDiscipline});
    check("module a; wire n; analog I(n) <+ V(n); endmodule\nmodule top; a x(); a y();\n"
          "electrical x.n, y.n; endmodule\n",
          {{"top.x.n", "electrical"}, {"top.y.n", "electrical"}});

    // The same discipline twice is fine; two different ones are not, though compatible.
    check("module p1; electrical top.u.n; endmodule\nmodule p2; electrical top.u.n; endmodule\n"
          "module top; u1 u(); p1 a(); p2 b(); endmodule\n",
          {{"top.u.n", "electrical"}});
    check("module p1; electrical top.u.n; endmodule\nmodule p2; highvolt top.u.n; endmodule\n"
          "module top; u1 u(); p1 a(); p2 b(); endmodule\n",
          {}, {diag::DisciplineConflict});

    // A hierarchical name for a net of the declaring instance is a local declaration (3.10): two
    // different ones conflict, and one from another module goes before it.
    const Codes conflict{diag::DisciplineConflict};
    check("module top; electrical w; highvolt top.w; endmodule\n", {{"top.w", "electrical"}},
          conflict);
    check("module top; highvolt top.w; electrical w; endmodule\n", {{"top.w", "electrical"}},
          conflict);
    check("module top; if (1) begin : h electrical w; highvolt h.w; end endmodule\n",
          {{"top.h.w", "electrical"}}, conflict);
    check("module top; wire w; if (1) begin : h electrical top.w; end highvolt top.w; endmodule\n",
          {}, conflict);
    check("module top; electrical w; electrical top.w; endmodule\n", {{"top.w", "electrical"}});
    check("module o; highvolt top.w; endmodule\n"
          "module top; wire w; electrical top.w; o x(); endmodule\n",
          {{"top.w", "highvolt"}});
    check("module top; electrical w; electrical top.w; o x(); endmodule\n"
          "module o; highvolt top.w; endmodule\n",
          {{"top.w", "highvolt"}});
    check("module o; electrical top.w; endmodule\n"
          "module top; electrical w; highvolt top.w; o x(); endmodule\n",
          {{"top.w", "electrical"}}, conflict);
    // Another instance of the same module is not the one that has the net.
    check("module c; parameter p = 0; electrical w; if (p) begin : g highvolt top.a.w; end\n"
          "endmodule\nmodule top; c a(); c #(1) b(); endmodule\n",
          {{"top.a.w", "highvolt"}, {"top.b.w", "electrical"}});

    // One node cannot stand for an array or a structure.
    const Codes unsupported{diag::VamsNotSupported};
    check("module c; wire n[1:0]; endmodule\nmodule top; c u(); electrical u.n; endmodule\n", {},
          unsupported);
    check("module top; c u(); electrical u.n; endmodule\n", {}, unsupported,
          "module c; wire logic n[1:0]; endmodule\n");
    check("module top; c u(); electrical u.n; endmodule\n", {}, unsupported,
          "module c; typedef struct { logic a, b; } st; wire st n; endmodule\n");
    check("module c; wire [1:0] n; endmodule\nmodule top; c u(); electrical u.n; endmodule\n",
          {{"top.u.n", "electrical"}});

    // A discipline is no obstacle to a virtual interface, a defparam or a bind is.
    const std::string vif = "interface jj; parameter q = 0; endinterface\n"
                            "interface ii; parameter p = 0; wire w; if (1) begin : g wire x; end\n"
                            "jj j();\n"
                            "endinterface\n"
                            "module t; ii i(); virtual ii v; initial v = i; endmodule\n";
    check("module top; t t1(); ddiscrete t1.i.w, t1.i.g.x; endmodule\n",
          {{"top.t1.i.w", "ddiscrete"}, {"top.t1.i.g.x", "ddiscrete"}}, {}, vif);
    check("module top; t t1(); ddiscrete t1.i.w; defparam t1.i.p = 0; endmodule\n", {},
          {diag::VirtualIfaceDefparam}, vif);
    check("module top; t t1(); ddiscrete t1.i.w; defparam t1.i.j.q = 0; endmodule\n", {},
          {diag::VirtualIfaceDefparam}, vif);
    check("module top; t t1(); ddiscrete t1.i.w; endmodule\n", {}, {diag::VirtualIfaceDefparam},
          vif + "interface b; endinterface\nbind top.t1.i b x();\n");

    check("module top; u1 u(); electrical u.nosuch; endmodule\n", {},
          {diag::CouldNotResolveHierarchicalPath});
    check("module top; u1 u(); electrical nosuch.n; endmodule\n", {}, {diag::UndeclaredIdentifier});
    check("module top; u1 u(); nosuch u.n; endmodule\n", {}, {diag::UnknownDiscipline});
    check("module top; u1 u(); electrical u.l; endmodule\n", {}, {diag::DisciplineTargetKind});
    check("module top; u1 u(); electrical u.q; endmodule\n", {}, {diag::DisciplineOnVariable});
    check("module top; u1 u(); ddiscrete u.r; endmodule\n", {}, {diag::DisciplineNotReg});
    check("module top; u1 u(); electrical u.n[0]; endmodule\n", {},
          {diag::UnexpectedSelection});
    check("module top; u1 u(); electrical [1:0] u.n; endmodule\n", {}, {diag::VamsNotSupported});
    check("module g; electrical n; ground n; endmodule\n"
          "module top; g u(); ddiscrete u.n; endmodule\n",
          {}, {diag::GroundNotContinuous});
    check("module low; highvolt b.m; endmodule\n"
          "module top; low a(); u1 b(); endmodule\n",
          {}, {diag::VamsNotSupported});
    check("module low; highvolt mid.w; endmodule\nmodule mid; wire w; low a(); endmodule\n"
          "module top; mid b(); endmodule\n",
          {}, {diag::VamsNotSupported});

    // A hierarchy without an end is reported and not followed here.
    check("module r; r x(); electrical top.q; endmodule\nmodule top; wire q; r a(); endmodule\n",
          {}, {diag::MaxInstanceDepthExceeded});

    // The whole way, with the serializer and the analysis.
    CHECK(front2("module a; wire n; analog I(n) <+ V(n); endmodule\n"
                 "module top; a x(); electrical x.n, y; endmodule\n")
              .empty());
}

TEST_CASE("VAMS LANG-2 E: % of real numbers (4.2.4)") {
    auto value = [](const std::string& init) {
        auto tree = vamsTree("module m; localparam real p = " + init + "; endmodule\n");
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        CHECK(codes(compilation).empty());
        return double(
            compilation.getRoot().lookupName<ParameterSymbol>("m.p").getValue().real());
    };
    CHECK(value("5.5 % 2.0") == 1.5);
    CHECK(value("-5.5 % 2") == -1.5);
    CHECK(value("5.5 % -2.0") == 1.5);
    CHECK(value("7 % 2.5") == 2.0);
    // a - floor(a/b)*b, which is not fmod()
    CHECK(value("1.0 % 0.1") == 0.0);

    auto one = [](const std::string& text, bool vams = true) {
        auto tree = vams ? vamsTree(text) : SyntaxTree::fromText(text, std::string_view("source"));
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        return codes(compilation);
    };
    CHECK(one("module m; localparam real p = 5.5 % 0.0; endmodule\n") ==
          std::vector<DiagCode>{diag::DivisionByZero, diag::ConstEvalRealModuloByZero});
    CHECK(one("module m; localparam real z = 0; localparam real p = z != 0 ? 5.5 % z : 7; "
              "endmodule\n") == NoDiags);
    CHECK(one("module m; real r, s; initial r = s % 2.0; endmodule\n") == NoDiags);
    CHECK(one("module m; real r, s; initial r = s % 2.0; endmodule\n", false) ==
          std::vector<DiagCode>{diag::BadBinaryExpression});
    CHECK(one("module m; real r = $ln1p(1.0) + $expm1(1.0) + $abs(-1.0) + $min(1, 2) + "
              "$max(1, 2); endmodule\n") == NoDiags);
    CHECK(one("module m; real r = $ln1p(1.0); endmodule\n", false) ==
          std::vector<DiagCode>{diag::UnknownSystemName});
}

TEST_CASE("VAMS LANG-2 E: vector branches (3.12)") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module w(q);
    inout [1:3] q;
    electrical [1:3] q;
    electrical [5:3] p;
    electrical [0:0] n;
    electrical g;
    branch (p, q) br, up[5:7], down[2:0];
    branch (p, g) shared;
    branch (q[1:2], p[3+:2]) part;
    branch (n, g) one;
    branch (p[4], q[2]) scalar;
    genvar i;
    analog begin
        for (i = 0; i < 3; i = i + 1) V(br[i]) <+ i;
        V(one) <+ 1;
        V(one[0]) <+ 1;
    end
endmodule
module m;
    electrical [1:3] q;
    w u(q);
    analog I(q[1]) <+ V(u.up[6]) + V(u.br[2]);
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto get = [&](std::string_view name) -> const BranchSymbol& {
        return compilation.getRoot().lookupName<BranchSymbol>("m.u." + std::string(name));
    };
    // The nets of an element, by the numbers in their declarations; 9: the scalar net g.
    auto ends = [&](const BranchSymbol& b) {
        REQUIRE(b.getPositive().net);
        REQUIRE(b.getNegative());
        return std::pair(b.getPositive().index.value_or(9), b.getNegative()->index.value_or(9));
    };
    auto element = [&](std::string_view name, int32_t i) {
        auto e = get(name).getElement(i);
        REQUIRE(e);
        return ends(*e);
    };
    using Ends = std::pair<int32_t, int32_t>;

    CHECK(get("br").getRange() == ConstantRange{0, 2});
    CHECK(element("br", 0) == Ends{5, 1});
    CHECK(element("br", 1) == Ends{4, 2});
    CHECK(element("br", 2) == Ends{3, 3});
    CHECK(!get("br").getElement(3));
    CHECK(!get("br").getElement(-1));
    CHECK(get("br").getElement(1) == get("br").getElement(1));
    CHECK(get("br").getElement(1)->name == "br[1]");
    CHECK(get("br").getElement(1)->getDiscipline() == get("br").getDiscipline());
    CHECK(get("br").getElement(0) != get("up").getElement(5));
    CHECK(element("up", 5) == Ends{5, 1});
    CHECK(element("up", 7) == Ends{3, 3});
    CHECK(!get("up").getElement(0));
    CHECK(element("down", 2) == Ends{5, 1});
    CHECK(element("down", 0) == Ends{3, 3});
    CHECK(element("shared", 0) == Ends{5, 9});
    CHECK(element("shared", 2) == Ends{3, 9});
    CHECK(get("part").getRange() == ConstantRange{0, 1});
    CHECK(element("part", 0) == Ends{1, 4});
    CHECK(element("part", 1) == Ends{2, 3});
    CHECK(get("one").getElement(0) == &get("one"));
    CHECK(!get("scalar").getRange());
    CHECK(!get("scalar").getElement(0));
}

TEST_CASE("VAMS LANG-2 E: errors in vector branches") {
    auto check = [](const std::string& decl, const std::string& statement = "") {
        auto tree = vamsTree("`include \"disciplines.vams\"\nmodule m; electrical [3:5] p; "
                             "electrical [1:3] q; electrical a, b; integer k; " +
                             decl + " analog begin I(a) <+ 0; " + statement +
                             " end endmodule\n");
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        return codes(compilation);
    };
    using Codes = std::vector<DiagCode>;
    const std::string br = "branch (p, q) br; branch (a, b) s;";
    CHECK(check(br, "V(br[2]) <+ 1;") == Codes{});
    CHECK(check(br, "V(br) <+ 1;") == Codes{diag::BranchVectorAccess});
    CHECK(check(br, "V(p) <+ 1;") == Codes{diag::BranchVectorAccess});
    CHECK(check(br, "V(br[3]) <+ 1;") == Codes{diag::BranchIndexRange});
    CHECK(check(br, "V(br[-1]) <+ 1;") == Codes{diag::BranchIndexRange});
    CHECK(check(br, "V(br[0:1]) <+ 1;") == Codes{diag::BranchElementSelect});
    CHECK(check(br, "V(br[0][0]) <+ 1;") == Codes{diag::BranchElementSelect});
    CHECK(check(br, "V(s[0]) <+ 1;") == Codes{diag::BranchNotVector});
    CHECK(check(br, "V(br[k]) <+ 1;") == Codes{diag::ConstEvalNonConstVariable});
    CHECK(check("branch (p, q[1:2]) b1;") == Codes{diag::BranchTerminalSizes});
    CHECK(check("branch (p, q) b1[0:3];") == Codes{diag::BranchRangeSize});
    CHECK(check("branch (a, b) b1[0:1];") == Codes{diag::BranchRangeScalar});
    CHECK(check("branch (p, q) b1[0:2][0:1];") == Codes{diag::BranchDimensions});
    CHECK(check("branch (p, p) b1;") == Codes{diag::BranchSameTerminal});
    CHECK(check("branch (p, p[4]) b1;") == Codes{diag::BranchSameTerminal});
    CHECK(check("electrical [0:4999] n; branch (n) b1;") == Codes{diag::BranchTooLarge});
}

TEST_CASE("VAMS LANG-2 E: an unrolled analog loop keeps its header") {
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module m;
    electrical a;
    genvar i;
    real s;
    analog begin
        for (i = 1; i < 6; i = i + 2) s = i;
        for (i = 0; i < 0; i = i + 1) s = i;
    end
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
    std::vector<std::vector<int32_t>> loops;
    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    for (auto& member : body.membersOfType<AnalogBlockSymbol>()) {
        member.getBody().visit(makeVisitor([&](auto& visitor, const StatementList& list) {
            if (list.genvarLoop) {
                auto& loop = *list.genvarLoop;
                CHECK(loop.variable->name == "i");
                CHECK(loop.stop->kind == ExpressionKind::BinaryOp);
                loops.emplace_back();
                for (auto& index : loop.indices)
                    loops.back().push_back(index.as<int32_t>().value());
            }
            visitor.visitDefault(list);
        }));
    }
    CHECK(loops == std::vector<std::vector<int32_t>>{{1, 3, 5}, {}});
}

TEST_CASE("VAMS TABLE: $table_model (9.21)") {
    // The three calls of 9.21.5, then every other form of the source and the control string.
    auto tree = vamsTree(R"(
`include "disciplines.vams"
module example_tb(a, b);
    electrical a, b;
    inout a, b;
    parameter string fn = "sample.dat";
    parameter string ctl = "1L,1E;1";
    parameter untyped = "other.dat";
    parameter real px[0:2] = '{0.0, 1.0, 2.0};
    localparam integer pf[0:2] = '{0, 1, 4};
    real x[0:11], y[0:11], f_xy[0:11], two[0:2][0:11];
    integer k;
    real r, d;
    analog function real f;
        input v;
        real v;
        f = $table_model(v, "sample.dat");
    endfunction
    analog begin
        I(a, b) <+ $table_model(0.0, V(a, b), "sample.dat");
        I(a, b) <+ $table_model(0.0, V(a, b), y, x, f_xy);
        I(a, b) <+ $table_model(0, V(a, b), '{0.0, 0.0, 0.5, 0.5}, '{1.0, 2.0, 1.0, 2.0},
                                '{0.5, 1.0, 1.0, 1.5}, "1L,1L");
        r = $table_model(V(a), fn, ctl) + $table_model(k, untyped, "3CL") + f(V(a));
        r = $table_model(V(a), V(b), r, $abstime, {"dir/", fn}, "");
        r = $table_model(V(a), px, pf) + $table_model(V(a), px, pf, "D");
        r = $table_model(V(a), '{3{1.0}}, '{0.0, r, V(b)}, ctl) + $table_model(V(a), two, "1");
        r = $table_model(V(a), '{0, 1}, '{5, 6}, '{7.5, 8}, "I,1");
        if (k > 1) r = $table_model(V(a), "late.dat");
        @(cross(V(a))) r = $table_model(V(a), "late.dat");
    end
    initial d = $table_model(0.5, d, "sample.dat", "1,1");
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    size_t calls = 0;
    compilation.getRoot().visit(makeVisitor([&](auto& v, const CallExpression& call) {
        if (call.isSystemCall() && call.getSubroutineName() == "$table_model") {
            calls++;
            CHECK(call.type->isFloating());
            auto& info = std::get<CallExpression::SystemCallInfo>(call.subroutine);
            CHECK(info.subroutine->analogKind == AnalogBuiltinKind::TableModel);
        }
        v.visitDefault(call);
    }));
    CHECK(calls >= 15);
}

TEST_CASE("VAMS TABLE: $table_model argument errors") {
    auto check = [](std::string_view expr, DiagCode code) {
        auto tree = vamsTree(std::string("`include \"disciplines.vams\"\nmodule m;\n"
                                         "electrical a; real x; string s; real v[0:1];\n"
                                         "string names[0:1]; real q[$];\n"
                                         "analog x = ") +
                             std::string(expr) + ";\nendmodule\n");
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        INFO(expr);
        CHECK(codes(compilation) == std::vector<DiagCode>{code});
    };
    check("$table_model()", diag::TooFewArguments);
    check("$table_model(x)", diag::TooFewArguments);
    check("$table_model(\"d\", \"1\")", diag::TableModelNoInput);
    check("$table_model(v, v)", diag::TableModelNoInput);
    check("$table_model(x, x)", diag::TableModelNoSource);
    check("$table_model(x, \"d\", 1)", diag::AnalogArgNotString);
    check("$table_model(x, \"d\", v)", diag::AnalogArgNotString);
    check("$table_model(x, v, v, x)", diag::AnalogArgNotString);
    check("$table_model(x, \"d\", \"1\", \"1\")", diag::TooManyArguments);
    check("$table_model(x, v, v, \"1\", v)", diag::TooManyArguments);
    check("$table_model(x, s)", diag::ConstEvalNonConstVariable);
    check("$table_model(x, \"d\", s)", diag::ConstEvalNonConstVariable);
    check("$table_model(x, v)", diag::TableModelArray);
    check("$table_model(x, v, names)", diag::TableModelArray);
    check("$table_model(x, q, v)", diag::TableModelArray);
    check("$table_model(x, x, v, v)", diag::TableModelArrayCount);
    check("$table_model(x, , \"d\")", diag::EmptyArgNotAllowed);

    // Never a constant; and no name of SystemVerilog.
    auto bad = vamsTree(R"(
module n;
    parameter real t = $table_model(0.5, "d");
endmodule
)");
    Compilation c2;
    c2.addSyntaxTree(bad);
    CHECK(codes(c2) == std::vector<DiagCode>{diag::SysFuncNotConst});

    auto sv = SyntaxTree::fromText(R"(
module n;
    real x;
    initial x = $table_model(0.5, "d");
endmodule
)");
    Compilation c3;
    c3.addSyntaxTree(sv);
    CHECK(codes(c3) == std::vector<DiagCode>{diag::UnknownSystemName});
}

TEST_CASE("VAMS WIDE-2: a decimal number above 2^31-1 has 64 bits (2.6.1)") {
    // The parameters before the module are in the compilation unit, which is no VAMS scope.
    auto tree = vamsTree(R"(
localparam U = 2400000000;
module m;
    localparam F = 2400000000;
    localparam real R = 2400000000, P = 2*F, S = 3000000000 + 3000000000, M = -3000000000,
                    Q = 1.0/4000000000, X = max(F, 1), Y = abs(-3000000000), Z = min(5000000000, 2*F);
    localparam A = 2147483647, B = 2147483648, C = -2147483648;
    localparam D = 9223372036854775807, E = 9223372036854775808, G = 18446744073709551616;
    localparam integer K = 4294967295;
    localparam V = max(64'd5000000000, 1), W = abs(-3);
    localparam H = 'd4294967295, J = 64'd5000000000, L = 'sd4294967295;
endmodule
)");
    Compilation compilation;
    compilation.addSyntaxTree(tree);
    CHECK(codes(compilation) == std::vector<DiagCode>{diag::ConstantConversion}); // K

    auto& body = compilation.getRoot().lookupName<InstanceSymbol>("m").body;
    auto value = [&](std::string_view name) {
        return body.find<ParameterSymbol>(name).getValue();
    };
    auto real = [&](std::string_view name) { return double(value(name).real()); };
    auto type = [&](std::string_view name) {
        return body.find<ParameterSymbol>(name).getType().toString();
    };
    CHECK(real("R") == 2.4e9);
    CHECK(real("P") == 4.8e9);
    CHECK(real("S") == 6e9);
    CHECK(real("M") == -3e9);
    CHECK(real("Q") == 2.5e-10);
    CHECK(real("X") == 2.4e9);
    CHECK(real("Y") == 3e9);
    CHECK(real("Z") == 4.8e9);

    // At least 32 bits is what the standard asks for; 1800-2023 would take 33 here, where twice
    // the number wraps.
    CHECK(value("F").integer().getBitWidth() == 64);
    CHECK(value("F").integer().isSigned());
    CHECK(value("A").integer().getBitWidth() == 32);
    CHECK(value("B").integer() == 2147483648ll);
    CHECK(value("C").integer() == -2147483648ll);
    CHECK(value("D").integer().getBitWidth() == 64);
    CHECK(value("D").integer() == INT64_MAX);
    CHECK(value("E").integer().getBitWidth() == 65);
    CHECK(value("E").toString() == "65'sd9223372036854775808");
    CHECK(value("G").integer().getBitWidth() == 66);
    CHECK(value("K").integer() == -1);

    // Numbers with a base are as they were.
    CHECK(value("V").integer().getBitWidth() == 32);
    CHECK(value("W").integer().getBitWidth() == 32);
    CHECK(value("H").integer().getBitWidth() == 32);
    CHECK(value("H").integer() == 4294967295ll);
    CHECK(value("J").integer().getBitWidth() == 64);
    CHECK(!value("J").integer().isSigned());
    CHECK(value("L").integer().getBitWidth() == 33);
    CHECK(compilation.getRoot().compilationUnits[0]->find<ParameterSymbol>("U").getValue()
              .integer() == 2400000000ll);

    // The literal says what it is, also with 1800-2023, and no other one does.
    auto options = vamsOptions();
    ParserOptions parserOptions;
    parserOptions.languageVersion = LanguageVersion::v1800_2023;
    options.set(parserOptions);
    CompilationOptions compOptions;
    compOptions.languageVersion = LanguageVersion::v1800_2023;
    options.set(compOptions);
    auto newer = vamsTree(
        "module m; integer i; initial i = 2147483648 + 2147483647 + 64'd5000000000; endmodule",
        options);
    Compilation c2(options);
    c2.addSyntaxTree(newer);
    CHECK(codes(c2) == std::vector<DiagCode>{diag::ConstantConversion});
    std::vector<bool> wide;
    c2.getRoot().visit(makeVisitor([&](auto&, const IntegerLiteral& lit) {
        wide.push_back(lit.isVamsWide);
        if (lit.isVamsWide)
            CHECK(lit.getValue().getBitWidth() == 64);
    }));
    CHECK(wide == std::vector<bool>{true, false, false});
}

TEST_CASE("VAMS WIDE-2: the number follows the text it is used in") {
    // `next` is what leaves Verilog-AMS text right after the number; each number that is cut warns.
    auto check = [](const std::string& text, std::vector<int64_t> values, size_t warnings) {
        auto tree = SyntaxTree::fromText(closed(text), vamsOptions());
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        INFO(text);
        size_t count = 0;
        for (auto code : codes(compilation)) {
            CHECK(code == diag::SignedIntegerOverflow);
            count++;
        }
        CHECK(count == warnings);
        std::vector<int64_t> found;
        for (auto& param : compilation.getRoot()
                               .compilationUnits[0]
                               ->membersOfType<ParameterSymbol>())
            found.push_back(*param.getValue().integer().as<int64_t>());
        CHECK(found == values);
    };
    const std::string vams = "`begin_keywords \"VAMS-2023\"\n", end = "`end_keywords\n";
    check("localparam A = 3000000000;\n" + vams + "localparam B = 3000000000;\n" + end +
              "localparam C = 3000000000;\n",
          {-1294967296, 3000000000, -1294967296}, 2);

    // A macro's text is read where it is defined, and belongs to the text that uses it.
    check("`define N 3000000000\n" + vams + "localparam B = `N;\n" + end + "localparam C = `N;\n",
          {3000000000, -1294967296}, 1);
    check(vams + "`define N 3000000000\nlocalparam B = `N;\n" + end + "localparam C = `N;\n",
          {3000000000, -1294967296}, 1);

    // The parser looks at the token after the number before it takes the number's value.
    check(vams + "localparam B = 3000000000\n" + end + "; localparam C =\n" + vams +
              "3000000000\n" + end + ";\n",
          {3000000000, 3000000000}, 0);
    check("localparam B = 3000000000\n" + vams + "; localparam C =\n" + end + "3000000000\n" + vams +
              ";\n",
          {-1294967296, -1294967296}, 2);
}

TEST_CASE("VAMS WIDE-2: comparisons that a wide number changes") {
    auto check = [](std::string_view statement, std::vector<DiagCode> expected) {
        auto tree = vamsTree("`define ALL(x) ((x) == 4294967295)\n`define IS(x, op, y) ((x) op (y))\n"
                             "module m; integer i, k; reg [31:0] r; reg [63:0] w; reg b;\n"
                             "parameter integer N = -1; parameter [31:0] U1 = 1; parameter F = 4294967295;\n"
                             "parameter [63:0] Z = 64'd4294967295;\n"
                             "initial " +
                             std::string(statement) + "\nendmodule\n");
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        INFO(statement);
        CHECK(codes(compilation) == expected);
    };
    const std::vector<DiagCode> wide{diag::VamsWideCompare}, range{diag::VamsWideRange}, none;

    check("b = ~r == 4294967295;", wide);
    check("b = (r - 1) == 4294967295;", wide);
    check("b = -r == 4294967295;", wide);
    check("b = (r << 1) == 4294967294;", wide);
    check("b = (r + 1) < 4294967295;", wide);
    check("b = ~r !== F;", {diag::SignCompare, diag::VamsWideCompare});
    check("b = (r + 4294967295) == 5;", wide);
    check("b = (i | 4294967295) == -1;", wide);
    check("b = (i >> 4) == 4294967295;", {diag::SignedLogicalShift, diag::VamsWideCompare});
    check("b = (i > 0 ? i : 4294967295) == -1;", wide);
    check("b = (N + 1) == 4294967295;", wide);
    check("b = (N + 1) == (1 ? F : F);", wide);
    check("case (~r) 32'hFFFFFFFF: k = 1; 3000000000: k = 2; default: k = 3; endcase", wide);

    check("case (i) 4294967295: k = 1; default: k = 2; endcase", range);
    check("case (4294967295) i: k = 1; default: k = 2; endcase", range);
    check("case (r) 5000000000: k = 1; 4294967295: k = 2; default: k = 3; endcase",
          {diag::CaseOutsideRange, diag::CaseTypeMismatch, diag::VamsWideRange});
    check("b = N == 4294967295;", range);
    check("b = -1 == 4294967295;", range);
    check("b = i == F;", range);
    check("b = F + 1 != i;", range);
    check("b = `ALL(i);", range);
    check("b = `IS(i, ==, 4294967295);", none);

    // casez and casex compare as case does.
    check("casez (i) 4294967295: k = 1; default: k = 2; endcase", range);
    check("casex (i) 4294967295: k = 1; default: k = 2; endcase", range);
    check("casez (r - 1) 4294967295: k = 1; default: k = 2; endcase", wide);
    check("casex (r - 1) 4294967295: k = 1; default: k = 2; endcase", wide);

    // A condition is a comparison with zero.
    const std::vector<DiagCode> truth{diag::VamsWideTruth},
        both{diag::IntBoolConv, diag::VamsWideTruth};
    check("while (r + 4294967295) r = r + 4294967295;", both);
    check("for (r = 5; r + F; r = r - 1) k = 1;",
          {diag::IntBoolConv, diag::VamsWideTruth, diag::ArithOpMismatch});
    check("if (r + 4294967295) k = 1;", both);
    check("if (~r ^ 4294967295) k = 1;", truth);
    check("b = !(r + 4294967295);", truth);
    check("b = (r + 4294967295) && b;", both);
    check("k = (r + 4294967295) ? 1 : 2;", both);
    check("if ((r + 1) >> (F - F)) k = 1;", none);
    check("if (((r + 1) & F) >> 1) k = 1;", {diag::BitwiseOpMismatch});
    check("if (((r + 1) | 4294967296) >> 1) k = 1;",
          {diag::VamsWideTruth, diag::BitwiseOpMismatch});
    check("if (i ^ 4294967295) k = 1;", truth);
    check("if (i & 4294967295) k = 1;", none);
    check("if (r ^ 4294967295) k = 1;", none);
    check("if (i | 4294967295) k = 1;", {diag::IntBoolConv});
    check("if (b ? r : 4294967295) k = 1;", {diag::IntBoolConv});
    check("if (r - 32'd4294967295) k = 1;", {diag::IntBoolConv});
    check("if (w + 4294967295) k = 1;", {diag::IntBoolConv});

    // A parameter has no size to see in a concatenation.
    check("w = {r, F};", {diag::WidthTruncate, diag::VamsWideConcat});
    check("w = {2{F}};", {diag::ConstantConversion, diag::VamsWideConcat});
    check("w = {r, r & F};",
          {diag::WidthTruncate, diag::VamsWideConcat, diag::BitwiseOpMismatch});
    check("w = {r, 32'd3000000000};", none);
    check("w = {Z};", none);

    // Equal in 64 bits if, and only if, equal in 32.
    check("b = (i & 2147483648) != 0;", none);
    check("case (i & 4294967295) 5: k = 1; default: k = 2; endcase", none);
    check("b = (i & 2147483648) == ~r;",
          {diag::SignConversion, diag::SignCompare, diag::VamsWideCompare});
    check("b = (32'hFFFFFFFF + U1) == (r & 4294967295);", wide);
    check("if (U1 + 32'hFFFFFFFF + 4294967296) k = 1;", both);
    check("b = (i & 4294967295) < 5;", wide);
    check("b = (((r + 4294967295) >> 1) & 4294967295) == 5;", wide); // another low half

    // Right as they are, or told by the analysis of tautological comparisons.
    check("b = r == 4294967295;", none);
    check("b = i == 4294967295;", none);
    check("b = i == -2147483648;", none);
    check("b = (r & 15) == 4294967295;", none);
    check("b = (r >> 4) < 4294967295;", none);
    check("b = ~r == 32'hFFFFFFFF;", none);
    check("b = ~w == 4294967295;", none);
    check("b = (Z - 1) == 4294967295;", none);
    check("b = (r + 1) == 64'd4294967295;", none);
    check("b = ~b == (r == 4294967295);", none);
    check("k = i * 3000000000;", none);
}
