// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT

// Which interfaces arrive in which virtual interface types, and what the types are read as
// (SVMake K-4788, K-4941).

#include "Test.h"

#include "slang/ast/symbols/ClassSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/diagnostics/DiagnosticEngine.h"
#include "slang/text/SourceManager.h"

namespace {

constexpr std::string_view TwoDesigns = R"(
config c1; design t1; default liblist la work; endconfig
config c2; design t2; default liblist lb work; endconfig
interface hi; ck b(); ck r[2](); logic [4:0] y; endinterface
)";

struct Setup {
    std::vector<std::string> tops{"c1:config", "c2:config"};

    // Variables of packages, as "p::g", or in the design, as "t1.v"; the library of the
    // interface's child b is given for each, or of the interface if it has none. An object
    // stands for its member q.
    std::vector<std::string> vars{"p::g"};

    std::string inLibA, inLibB;
    bool warnings = false;
    bool notes = false;
};

// The libraries of what the variables stand for, and the errors. la.ck has 8 bits in s and lb.ck
// has 16. The order in which the libraries are declared must not matter; if it does, both results
// are given.
std::string arrivalsOf(std::string text, const Setup& setup = {}) {
    std::string result;
    for (bool swap : {false, true}) {
        SourceManager sm;
        SourceLibrary libA("la", swap ? 2 : 1), libB("lb", swap ? 1 : 2);
        CompilationOptions options;
        for (auto& top : setup.tops)
            options.topModules.emplace(top);

        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(text, sm));
        compilation.addSyntaxTree(
            SyntaxTree::fromText("interface ck; logic [7:0] s; endinterface\n" + setup.inLibA, sm,
                                 "source", "", {}, &libA));
        compilation.addSyntaxTree(
            SyntaxTree::fromText("interface ck; logic [15:0] s; endinterface\n" + setup.inLibB, sm,
                                 "source", "", {}, &libB));

        auto& diags = compilation.getAllDiagnostics();
        std::string found;
        for (auto& name : setup.vars) {
            const Symbol* symbol;
            if (auto pos = name.find("::"); pos != std::string::npos) {
                auto package = compilation.getPackage(name.substr(0, pos));
                REQUIRE(package);
                symbol = package->find(name.substr(pos + 2));
            }
            else {
                symbol = &compilation.getRoot().lookupName<VariableSymbol>(name);
            }
            REQUIRE(symbol);

            auto type = &symbol->as<VariableSymbol>().getType().getCanonicalType();
            if (type->isClass()) {
                symbol = type->as<ClassType>().find("q");
                REQUIRE(symbol);
                type = &symbol->as<ClassPropertySymbol>().getType().getCanonicalType();
            }
            while (type->isUnpackedArray())
                type = &type->getArrayElementType()->getCanonicalType();
            auto iface = &type->as<VirtualInterfaceType>().iface;
            if (auto child = iface->body.find("b"))
                iface = &child->as<InstanceSymbol>();
            found += std::string(iface->getDefinition().sourceLibrary.name) + " ";
        }

        DiagnosticEngine engine(sm);
        for (auto& diag : diags) {
            auto severity = getDefaultSeverity(diag.code);
            if (severity >= DiagnosticSeverity::Error ||
                (setup.warnings && diag.code == diag::VirtualIfaceUndecided)) {
                found += std::string(toString(diag.code)) + " ";
            }
            for (auto& note : diag.notes) {
                if (setup.notes && note.code != diag::NoteDeclarationHere)
                    found += "\n" + engine.formatMessage(note);
            }
        }
        if (!found.empty() && found.back() == ' ')
            found.pop_back();

        if (swap && found != result)
            return "la first: " + result + ", lb first: " + found;
        result = found;
    }
    return result;
}

// An error in both orders of the libraries, whatever else is reported.
bool isRefused(std::string_view result) {
    auto isError = [](std::string_view s) {
        return s.find("VirtualIfaceConfigNested") != std::string_view::npos;
    };
    auto pos = result.find("lb first");
    return isError(result.substr(0, pos)) &&
           (pos == std::string_view::npos || isError(result.substr(pos)));
}

// Two designs, and the first or both of them do the same. If it is only the first, the other one
// assigns its interface to variables that have nothing to do with it, so that there is no single
// kind of interface in the package that a type with no arrivals could be taken for.
std::string ways(std::string_view package, std::string_view members, bool both,
                 std::vector<std::string> vars = {"p::g"}) {
    std::string text = std::string(TwoDesigns) + "package p; virtual hi g; virtual hi z; virtual ck k; " +
                       "virtual ck zk; " + std::string(package) + " endpackage\n";
    for (auto top : {"t1", "t2"}) {
        text += "module " + std::string(top) + "; hi c(); " +
                (both || top == "t1"sv ? std::string(members)
                                         : "initial begin p::z = c; p::zk = c.b; end") +
                " endmodule\n";
    }
    INFO(text);
    return arrivalsOf(text, {.vars = std::move(vars)});
}

} // namespace

TEST_CASE("A virtual interface type is bound like the interfaces that arrive in it") {
    // 25.9: a virtual interface variable represents the instance that it is assigned. A type in
    // a package has no design of its own; if one kind of interface arrives it is read as that,
    // and two kinds are an error. No order of the library declarations has a say.
    struct Way {
        const char* package;
        const char* members;
    };
    const Way toG[] = {
        {"", "initial p::g = c;"},
        {"", "virtual hi w; initial begin w = c; p::g = w; end"},
        {"function void f(virtual hi x); g = x; endfunction", "initial p::f(c);"},
        {"virtual hi h; function virtual hi f(); return h; endfunction",
         "initial begin p::h = c; p::g = p::f(); end"},
        {"function automatic void f(ref virtual hi x); g = x; endfunction",
         "virtual hi w; initial begin w = c; p::f(w); end"},
        {"task f(inout virtual hi x); g = x; endtask",
         "virtual hi w; initial begin w = c; p::f(w); end"},
        {"task f(virtual hi x, output virtual hi y); y = x; endtask",
         "virtual hi w; initial begin p::f(c, w); p::g = w; end"},
        {"", "virtual hi w; initial begin w = c; void'($cast(p::g, w)); end"},
        {"", "virtual hi w; typedef virtual hi V; initial begin w = c; p::g = V'(w); end"},
        {"", "virtual hi w; mailbox m = new; initial begin w = c; m.put(w); m.get(p::g); end"},
        {"mailbox #(virtual hi) m;", "initial begin p::m = new; p::m.put(c); p::m.get(p::g); end"},
        {"class B; virtual function void f(virtual hi x); endfunction endclass "
         "class D extends B; virtual function void f(virtual hi x); g = x; endfunction endclass",
         "p::D d = new; p::B b; initial begin b = d; b.f(c); end"},
        {"class D; extern function void f(virtual hi x); endclass "
         "function void D::f(virtual hi x); g = x; endfunction",
         "p::D d = new; initial d.f(c);"},
        {"class db #(type T = int); static T q; endclass",
         "initial begin p::db#(virtual hi)::q = c; p::g = p::db#(virtual hi)::q; end"},
        {"", "virtual hi v, w; int n; initial begin v = c; w = c; p::g = n ? v : w; end"},
        {"virtual hi h;", "int n; initial begin p::h = c; p::g = n ? p::h : p::g; end"},
        {"virtual hi a[2];",
         "virtual hi w; initial begin w = c; p::a = '{default: w}; p::g = p::a[1]; end"},
        {"typedef struct { virtual hi x; int n; } S; S s;",
         "initial begin p::s = '{c, 1}; p::g = p::s.x; end"},
        {"virtual hi q[$];", "initial begin p::q.push_back(c); p::g = p::q[0]; end"},
    };
    for (auto& way : toG) {
        CHECK(ways(way.package, way.members, false) == "la");
        auto both = ways(way.package, way.members, true);
        INFO(both);
        CHECK(isRefused(both));
    }
}

TEST_CASE("What arrives in a virtual interface type is settled with defparams and binds") {
    auto run = [](std::string_view first, std::string_view second, std::string_view package = "",
                  const Setup& setup = {}) {
        const std::string text = std::string(TwoDesigns) + "package p; virtual hi g; " +
                                 std::string(package) +
                                 " endpackage\ninterface ex; endinterface\n"
                                 "module n #(parameter int N = 0, parameter int Due = 8); "
                                 "if (N != Due) nosuch e(); endmodule\nmodule t1; hi c(); " +
                                 std::string(first) + " endmodule\nmodule t2; hi c(); " +
                                 std::string(second) + " endmodule\n";
        INFO(text);
        return arrivalsOf(text, setup);
    };

    // The value of a defparam that reads the type, and one in a block that is only there if the
    // type is read as the first guess has it. The module n is an error with another value.
    const std::string assign = "initial p::g = c; ";
    CHECK(run(assign + "n y(); defparam y.N = $bits(p::g.b.s);", "") == "la");
    CHECK(run(assign + "n #(8) y(); if ($bits(p::g.b.s) == 16) begin : q defparam y.N = 1; end",
              "") == "la");

    // A bind that is only there under the first guess, or only under the answer.
    CHECK(run(assign + "if ($bits(p::g.b.s) == 16) begin : q bind t1 nosuch x(); end", "") == "la");
    CHECK(run(assign + "if ($bits(p::g.b.s) == 8) begin : q bind t1 n #(8) x(); end "
                       "initial $display(t1.x.N);",
              "") == "la");

    // A defparam that decides what arrives.
    const std::string hands = "module o #(parameter int N = 0); hi c(); "
                              "if (N == 1) initial p::g = c; endmodule\n";
    CHECK(run("o y(); defparam y.N = 1;", "o y();", "endpackage " + hands + "package q;") == "la");

    // One type after the other.
    CHECK(run(assign + "if ($bits(p::g.b.s) == 8) begin initial p::h = c; end "
                       "if ($bits(p::h.b.s) == 8) begin initial p::i = c; end",
              "", "virtual hi h, i;", {.vars = {"p::g", "p::h", "p::i"}}) == "la la la");

    // If the type is assigned what it is not, there is no answer.
    CHECK(run("if ($bits(p::g.b.s) == 16) begin initial p::g = c; end",
              "if ($bits(p::g.b.s) == 8) begin initial p::g = c; end")
              .find("VirtualIfaceUnsettled") != std::string::npos);
}

TEST_CASE("SVMake K-4999: a comparison brings nothing into a virtual interface type") {
    // Interfaces from la arrive in g, and from lb in h.
    auto run = [](std::string_view what, std::string_view more = "") {
        const std::string text = std::string(TwoDesigns) + "package p; virtual hi g; " +
                                 "virtual hi h; virtual hi ga[2]; virtual hi ha[2]; bit r; " +
                                 std::string(more) +
                                 " endpackage\nmodule t1; hi c(); initial begin p::g = c; " +
                                 "p::ga[0] = c; " + std::string(what) + " end endmodule\n" +
                                 "module t2; hi c(); initial begin p::h = c; p::ha[0] = c; end " +
                                 "endmodule\n";
        INFO(text);
        return arrivalsOf(text, {.vars = {"p::g", "p::h", "p::ga", "p::ha"}});
    };
    CHECK(run("") == "la lb la lb");
    for (auto op : {"==", "!=", "===", "!=="}) {
        INFO(op);
        CHECK(run(fmt::format("p::r = p::g {} p::h;", op)) == "la lb la lb");
        CHECK(run(fmt::format("p::r = p::ga {} p::ha;", op)) == "la lb la lb");
    }

    // The operands of a comparison are still looked into.
    CHECK(run("p::r = p::same(c) == p::h;",
              "virtual hi k; function virtual hi same(virtual hi v); k = v; return v; endfunction") ==
          "la lb la lb");

    // An assignment does bring it.
    CHECK(isRefused(run("p::h = p::g;")));
    CHECK(isRefused(run("p::r = p::h == p::g; p::h = p::g;")));
    CHECK(isRefused(run("p::r = p::h == p::g; p::f(p::h); p::f(p::g);",
                        "task automatic f(ref virtual hi q); endtask")));
}

TEST_CASE("SVMake K-4958: a module that is in no design can use the interface of any library") {
    auto run = [](std::string_view inModule, const Setup& setup = {}, std::string_view top = "") {
        const std::string text = std::string(TwoDesigns) + "package p; virtual hi g; endpackage\n" +
                                 "module u; virtual hi v; virtual ck k; int n; " +
                                 std::string(inModule) + " endmodule\nmodule t1; hi c(); " +
                                 "initial p::g = c; " + std::string(top) +
                                 " endmodule\nmodule t2; hi c(); endmodule\n";
        INFO(text);
        return arrivalsOf(text, setup);
    };

    // A member that only one library's ck has, directly and in an instance of the interface.
    for (bool inA : {true, false}) {
        Setup setup;
        (inA ? setup.inLibA : setup.inLibB) = "interface sub; int q; endinterface\n";
        (inA ? setup.inLibB : setup.inLibA) = "interface sub; int z; endinterface\n";
        const std::string hs = "endmodule interface hs; sub s(); endinterface module w; virtual hs h; ";
        CHECK(run(hs + "int a, b; initial begin a = h.s.q; b = h.s.z; end", setup) == "la");
        // In a module of the design one of them is wrong, and what no library has is wrong anywhere.
        CHECK(run(hs + "int a, b; initial begin a = h.s.q; b = h.s.z; end", setup, "w y();")
                  .find("CouldNotResolveHierarchicalPath") != std::string::npos);
        CHECK(run(hs + "int a; initial a = h.s.nosuch;", setup).find(
                  "CouldNotResolveHierarchicalPath") != std::string::npos);
    }
    CHECK(run("initial n = v.nosuch;").find("CouldNotResolveHierarchicalPath") != std::string::npos);
    CHECK(run("initial n = v.b.s;") == "la");

    // What the type stands for in the module does not have to fit either.
    CHECK(run("initial p::g = v;") == "la");
    CHECK(run("initial v = p::g;") == "la");

    // The same if the interface itself is in both libraries, but not in a module of the design.
    Setup both{.inLibA = "interface hz; logic [7:0] s; endinterface\n",
               .inLibB = "interface hz; logic [15:0] s; endinterface\n"};
    const std::string hz = "endmodule package q; virtual hz g; endpackage module w; virtual hz v; ";
    for (auto hands : {"initial q::g = v;", "initial v = q::g;"}) {
        CHECK(run(hz + hands, both, "hz z(); initial q::g = z;") == "la");
        auto used = both;
        used.tops = {"c1:config", "c3:config"};
        CHECK(run(hz + hands, used,
                  "hz z(); initial q::g = z; endmodule config c3; design t3; default liblist lb "
                  "work; endconfig module t3; w y();")
                  .find("BadAssignment") != std::string::npos);
    }

    // Without a config the names are plainly wrong.
    Setup plain{.tops = {"t1", "t2"}, .inLibB = "interface zz; endinterface\n"};
    CHECK(run("initial n = v.b.nosuch;", plain).find("CouldNotResolveHierarchicalPath") !=
          std::string::npos);
    Setup unconfigured{.tops = {"t1", "t2"},
                       .inLibA = "interface hy; int a; endinterface\n",
                       .inLibB = "interface hy; int b; endinterface\n"};
    CHECK(run("virtual hy y; initial n = y.a + y.b;", unconfigured)
              .find("CouldNotResolveHierarchicalPath") != std::string::npos);

    // An interface of another name is the wrong type in any library.
    CHECK(run("initial v = k;").find("BadAssignment") != std::string::npos);
}

TEST_CASE("A virtual interface type in which nothing arrives") {
    Setup setup{.vars = {"p::g", "p::h"}, .warnings = true};
    const std::string package = "package p; virtual hi g, h; int n = $bits(h.b.s); endpackage\n";

    // It is like the others for the same interface, so that a package doesn't say two things.
    CHECK(arrivalsOf(std::string(TwoDesigns) + package +
                         "module t1; hi c(); initial p::g = c; endmodule\n"
                         "module t2; endmodule\n",
                     setup) == "la la");

    // The lists differ, and what they say of this interface does not.
    const std::string iface = "interface hi; ck b(); endinterface\n";
    const std::string tops = "module t1; endmodule\nmodule t2; endmodule\n";
    CHECK(arrivalsOf("config c1; design t1; default liblist lb work; endconfig\n"
                     "config c2; design t2; default liblist lb la work; endconfig\n" +
                         iface + package + tops,
                     setup) == "lb lb");
    setup.inLibA = setup.inLibB = iface;
    CHECK(arrivalsOf("config c1; design t1; default liblist lb work; endconfig\n"
                     "config c2; design t2; default liblist lb la work; endconfig\n" +
                         package + tops,
                     setup) == "lb lb");
    setup.inLibA = setup.inLibB = "";

    // Otherwise there is no answer, and a read of what differs gets a warning (SVMake K-4963).
    CHECK(arrivalsOf(std::string(TwoDesigns) + package + tops, setup) ==
          "la first: la la VirtualIfaceUndecided, lb first: lb lb VirtualIfaceUndecided");
    CHECK(arrivalsOf(std::string(TwoDesigns) +
                         "package p; virtual hi g, h; int n = $bits(h.y); endpackage\n" + tops,
                     setup)
              .find("VirtualIfaceUndecided") == std::string::npos);

    // The argument of a class is what those who name the class have there.
    auto spec = [&](bool both) {
        std::string text = std::string(TwoDesigns) +
                           "package p; virtual hi g, h; class db #(type T = int); T q; "
                           "function int f(); return $bits(q.b.s); endfunction "
                           "endclass endpackage\n";
        for (std::string n : {"1", "2"}) {
            text += "module t" + n + "; " +
                    (both || n == "2" ? "p::db #(virtual hi) o = new;" : "") + " endmodule\n";
        }
        return arrivalsOf(text, setup);
    };
    CHECK(spec(false) == "la first: la la, lb first: lb lb");
    CHECK(spec(true) ==
          "la first: la la VirtualIfaceUndecided, lb first: lb lb VirtualIfaceUndecided");
}

TEST_CASE("A class for a virtual interface type that is named under two library lists") {
    // One class has one body, and nothing is ever assigned. The instance u only names the class
    // and has a list of its own, so they don't agree. All designs do, and that decides, not the
    // order of the libraries. The warning stays, as u by itself would read the other one.
    const std::string text =
        "interface hi; ck b(); endinterface\n"
        "package p; class C #(type T = int); T q; "
        "static function int bits(); C #(T) c; return $bits(c.q.b.s); endfunction "
        "endclass endpackage\n"
        "module u; p::C #(virtual hi) x; endmodule\n"
        "module t; u y(); p::C #(virtual hi) x; "
        "initial $display(p::C #(virtual hi)::bits()); endmodule\n"
        "module t2; endmodule\n"
        "config c; design t; default liblist la work; instance t.y liblist lb work; endconfig\n"
        "config c2; design t2; default liblist la work; endconfig\n"
        "config c3; design t2; default liblist lb work; endconfig\n";
    Setup setup{.tops = {"c:config"}, .vars = {"t.x", "t.y.x"}, .warnings = true};
    CHECK(arrivalsOf(text, setup) == "la la VirtualIfaceUndecided");
    setup.tops = {"c:config", "c2:config"};
    CHECK(arrivalsOf(text, setup) == "la la VirtualIfaceUndecided");

    // If the designs don't agree either, there is nothing else to go by (SVMake K-4963).
    setup.tops = {"c:config", "c3:config"};
    CHECK(arrivalsOf(text, setup) ==
          "la first: la la VirtualIfaceUndecided, lb first: lb lb VirtualIfaceUndecided");
}

TEST_CASE("What is assigned in the body of a virtual interface type does not arrive") {
    // The interface hands its own child to a package. In the type hh of the package that is no
    // instance of any design.
    CHECK(arrivalsOf(std::string(TwoDesigns) +
                         "package p; virtual hi g; virtual hh y; endpackage\n"
                         "interface hh; hi i(); initial p::g = i; endinterface\n"
                         "module t1; hh c(); endmodule\nmodule t2; endmodule\n",
                     {.vars = {"p::g"}}) == "la");
}

TEST_CASE("A virtual interface type in an instance that has a library list of its own") {
    // SVMake K-4941, and the rules for what is inside of the interface: the type is bound as the
    // instance beside it, or as the one that arrives.
    auto run = [](std::string_view clause, std::string_view assignment, Setup setup) {
        setup.tops = {"c:config"};
        return arrivalsOf("config c; design t; default liblist la work; " + std::string(clause) +
                              " endconfig\ninterface hi; ck b(); endinterface\n"
                              "package p; virtual hi g; endpackage\n"
                              "module k; hi c(); hi d(); virtual hi v; initial begin " +
                              std::string(assignment) +
                              " end endmodule\nmodule t; k y(); endmodule\n",
                          setup);
    };

    const Setup inner{.vars = {"t.y.v"}};
    CHECK(run("instance t.y liblist lb work;", "", inner) == "lb");
    CHECK(run("instance t.y liblist lb work;", "v = c;", inner) == "lb");
    CHECK(run("cell k liblist lb work;", "v = c;", inner) == "lb");
    CHECK(run("instance t.y.c liblist lb work;", "v = c;", inner) == "lb");
    CHECK(run("instance t.y.c.b use lb.ck;", "v = c;", inner) == "lb");
    CHECK(run("instance t.y.c.b use lb.ck;", "v = d;", inner) == "la");
    CHECK(run("instance t.y.c.b use lb.ck;", "", inner) == "la");
    CHECK(run("instance t.y.c.b use lb.ck;", "p::g = c;", {}) == "lb");
    CHECK(run("instance t.y.c.b use lb.ck;", "v = c; v = d;", inner)
              .find("VirtualIfaceConfigNested") != std::string::npos);
}

TEST_CASE("An untyped mailbox brings no interface of other parameters") {
    const std::string text = R"(
config c; design t; default liblist la work; cell x use lb.x; endconfig
interface hi #(int N = 1); ck b(); endinterface
package p; virtual hi g; endpackage
module t;
    hi c(); hi #(4) d();
    virtual hi v; virtual hi #(4) w;
    mailbox m = new;
    initial begin v = c; w = d; m.put(v); m.put(w); m.get(p::g); m.get(w); end
endmodule
)";
    CHECK(arrivalsOf(text, {.tops = {"c:config"}}) == "la");
}

TEST_CASE("Two kinds of interfaces in one virtual interface type: the message") {
    CHECK(arrivalsOf(std::string(TwoDesigns) + "package p; virtual hi g; endpackage\n"
                                               "module t1; hi c(); initial p::g = c; endmodule\n"
                                               "module t2; hi c(); endmodule\n"
                                               "module t3; hi c(); initial p::g = c; endmodule\n"
                                               "config c3; design t3; "
                                               "default liblist lb work; endconfig\n",
                     {.tops = {"c1:config", "c3:config"}, .notes = true}) ==
          "la first: la VirtualIfaceConfigNested \n"
          "the configuration binds this instance to a different definition or different parameters "
          "than the virtual interface type does\n"
          "this instance is 'ck' from library 'lb', and in the virtual interface type it is 'ck' "
          "from library 'la'\n"
          "the same type gets 't1.c' of another top-level design here, and that is bound "
          "differently from 't3.c', "
          "lb first: lb VirtualIfaceConfigNested \n"
          "the configuration binds this instance to a different definition or different parameters "
          "than the virtual interface type does\n"
          "this instance is 'ck' from library 'la', and in the virtual interface type it is 'ck' "
          "from library 'lb'\n"
          "the same type gets 't3.c' of another top-level design here, and that is bound "
          "differently from 't1.c'");
}

TEST_CASE("Two kinds of interfaces in one virtual interface type: within one design") {
    // The note differs, as there is no design here that is right alone.
    CHECK(arrivalsOf(std::string(TwoDesigns) + "package p; virtual hi g; endpackage\n"
                                               "module t1; hi c(); endmodule\n"
                                               "module t2; hi c(); endmodule\n"
                                               "module t; hi c(); hi d(); initial p::g = c; "
                                               "initial p::g = d; endmodule\n"
                                               "config c; design t; default liblist la work; "
                                               "instance t.d.b use lb.ck; endconfig\n",
                     {.tops = {"c:config"}, .notes = true})
              .find("gets 't.c' here, and that is bound differently from 't.d'") !=
          std::string::npos);
}

TEST_CASE("Two kinds of interfaces in one virtual interface type: one of two designs is wrong") {
    // The design of zt is wrong by itself and the one of ta is right. An instance of ta is of the
    // same kind as zt.c and comes first, which must not make it a conflict of two designs.
    auto run = [](std::string_view statements) {
        std::string result;
        for (bool swap : {false, true}) {
            Setup setup{.notes = true};
            if (swap)
                std::swap(setup.tops[0], setup.tops[1]);
            result += arrivalsOf("config c1; design ta; default liblist la work; endconfig\n"
                                 "config c2; design zt; default liblist la work; "
                                 "instance zt.d.b use lb.ck; endconfig\n"
                                 "interface hi; ck b(); endinterface\n"
                                 "package p; virtual hi g, h; endpackage\n"
                                 "module ta; hi c(); initial p::g = c; endmodule\n"
                                 "module zt; hi c(); hi d(); virtual hi v, w; initial begin " +
                                     std::string(statements) + " end endmodule\n",
                                 setup);
        }
        return result;
    };
    auto count = [](std::string_view text, std::string_view what) {
        size_t n = 0;
        for (auto pos = text.find(what); pos != text.npos; pos = text.find(what, pos + 1))
            n++;
        return n;
    };

    constexpr auto Here = "gets 'zt.c' here, and that is bound differently from 'zt.d'"sv;
    constexpr auto Other = "of another top-level design"sv;
    for (auto statements : {"p::g = c; p::g = d;", "p::g = d; p::g = c;",
                            "v = d; p::g = v; p::g = c;", "v = d; w = c; p::g = w; p::g = v;"}) {
        auto result = run(statements);
        INFO(statements << result);
        CHECK(count(result, Here) == 2);
        CHECK(count(result, Other) == 0);
    }

    // What gets into g is a conflict of two designs, and what gets into h is not.
    auto result = run("v = d; w = c; p::g = v; p::h = v; p::h = w;");
    INFO(result);
    CHECK(count(result, Here) == 2);
}

TEST_CASE("One class for a virtual interface type, whatever its body is") {
    // The types are written alike, so there is one class [8.25], also where the body of one of
    // them is not the one that its place gives. Here that differs in the child, and the modports
    // are of two bodies.
    const std::string text = R"(
config c; design t; default liblist la work; instance t.c.b use lb.ck; endconfig
interface hi; ck b(); logic z; modport m(input z); endinterface
package p;
    typedef virtual hi.m V;
    class db #(type T = int); static T q; endclass
    V g;
    virtual hi.m h, i;
endpackage
module t;
    hi c(); hi d();
    initial begin
        p::g = c; p::h = d;
        p::db#(p::V)::q = p::g;
        p::i = p::db#(virtual hi.m)::q;
    end
endmodule
)";
    // The declaration of h and i is one type, so i can't have a kind of its own.
    CHECK(isRefused(arrivalsOf(text, {.tops = {"c:config"}, .vars = {"p::i"}})));

    auto two = text;
    two.replace(two.find("hi.m h, i;"), 10, "hi.m h; virtual hi.m i;");
    CHECK(arrivalsOf(two, {.tops = {"c:config"}, .vars = {"p::g", "p::h", "p::i"}}) ==
          "lb la lb");

    // A static member of a second class would silently be another variable.
    SourceManager sm;
    SourceLibrary libA("la", 1), libB("lb", 2);
    CompilationOptions options;
    options.topModules.emplace("c:config");
    Compilation compilation(options);
    compilation.addSyntaxTree(SyntaxTree::fromText(two, sm));
    for (auto lib : {&libA, &libB}) {
        compilation.addSyntaxTree(
            SyntaxTree::fromText("interface ck; endinterface", sm, "source", "", {}, lib));
    }
    NO_COMPILATION_ERRORS;
    auto& db = compilation.getPackage("p")->find<GenericClassDefSymbol>("db");
    CHECK(db.specializations().size() == 1);
}

TEST_CASE("A conditional expression of children of two virtual interfaces") {
    // Neither operand has a type that is written anywhere. The two are of one interface, but what
    // is below it is not, so the result can't be read as either.
    auto run = [](std::string_view operands) {
        return arrivalsOf(R"(
config c1; design t1; default liblist la work; endconfig
config c2; design t2; default liblist lb work; endconfig
interface mid; ck b(); endinterface
interface hi; mid m(); endinterface
package p; virtual hi u; virtual hi h; endpackage
module t1; hi c(); int n; initial begin p::u = c; $display($bits((n ? )" +
                              std::string(operands) + R"().b.s)); end endmodule
module t2; hi c(); initial p::h = c; endmodule
)",
                          {.vars = {}});
    };
    CHECK(isRefused(run("p::u.m : p::h.m")));
    CHECK(isRefused(run("p::h.m : p::u.m")));
    CHECK(run("p::u.m : p::u.m") == "");
}
TEST_CASE("A child of an interface in a virtual interface is of the kind that arrived") {
    // The type of `u.b` is a part of what `u` holds. It can get to another type without any
    // conversion: as the default of a pattern, or as an operand of a conditional expression
    // that has the type of the other operand.
    struct Way {
        const char* package;
        const char* members;
    };
    const Way toK[] = {
        {"", "virtual hi u; initial begin u = c; p::k = u.b; end"},
        {"", "virtual hi u; initial begin u = c; p::k = u.r[1]; end"},
        {"virtual hi h;", "virtual hi u; int n; initial begin u = c; p::h = c; "
                          "p::k = n ? u.b : p::h.b; end"},
        {"virtual ck a[2];", "virtual hi u; int n; initial begin u = c; p::a = n ? u.r : u.r; "
                             "p::k = p::a[0]; end"},
        {"virtual ck a[2];",
         "virtual hi u; initial begin u = c; p::a = '{default: u.b}; p::k = p::a[0]; end"},
        {"typedef struct { virtual ck x; virtual ck y[2]; } S; S s;",
         "virtual hi u; initial begin u = c; p::s = '{default: u.b}; p::k = p::s.y[0]; end"},
        {"virtual ck a[2][2];",
         "virtual hi u; initial begin u = c; p::a = '{default: u.r}; p::k = p::a[0][0]; end"},
        {"class db #(type T = int); static T q; endclass",
         "virtual hi u; initial begin u = c; p::db#(virtual ck)::q = u.b; "
         "p::k = p::db#(virtual ck)::q; end"},
    };
    for (auto& way : toK) {
        CHECK(ways(way.package, way.members, false, {"p::k"}) == "la");
        auto both = ways(way.package, way.members, true, {"p::k"});
        INFO(both);
        CHECK(isRefused(both));
    }

    // Two operands of different kinds have no type in common, in either order.
    for (auto operands : {"p::u.b : p::h.b", "p::h.b : p::u.b"}) {
        const std::string text = std::string(TwoDesigns) +
                                 "package p; virtual hi u; virtual hi h; endpackage\n"
                                 "module t1; hi c(); int n; initial begin p::u = c; "
                                 "$display($bits((n ? " +
                                 operands +
                                 ").s)); end endmodule\n"
                                 "module t2; hi c(); initial p::h = c; endmodule\n";
        auto result = arrivalsOf(text, {.vars = {"p::u", "p::h"}});
        INFO(result);
        CHECK(result.starts_with("la lb "));
        CHECK(result.size() > 6);
    }
}

TEST_CASE("A type outside of the design is the interface that arrives, from any library") {
    // The type follows the library list of the design. Clauses can bring an interface of the same
    // name from another library, and then that is what the type stands for.
    Setup setup{.tops = {"c:config"},
                .inLibA = "interface hi; ck b(); logic z; modport m(input z); endinterface\n",
                .inLibB = "interface hi; ck b(); logic z; modport n(input z); int only; "
                           "endinterface\n"};
    auto run = [&](std::string_view clause, std::string_view package, std::string_view members,
                   std::string var = "p::g") {
        setup.vars = {std::move(var)};
        return arrivalsOf("config c; design t; default liblist la lb work; " +
                              std::string(clause) + " endconfig\npackage p; " +
                              std::string(package) + " endpackage\nmodule t; hi c(); " +
                              std::string(members) + " endmodule\n",
                          setup);
    };

    // The child still follows the list: a use clause names no list for what is below (33.4.1.6).
    const std::string g = "virtual hi g; ";
    CHECK(run("instance t.c use lb.hi;", g + "int n = $bits(g.only);", "initial p::g = c;") ==
          "la");
    CHECK(run("instance t.c liblist lb;", g + "int n = $bits(g.only);", "initial p::g = c;") ==
          "lb");
    CHECK(run("cell hi liblist lb;", g + "int n = $bits(g.only);", "initial p::g = c;") == "lb");
    CHECK(run("instance t.c liblist lb;",
              g + "class db #(type T = int); static T q; endclass typedef db#(virtual hi) D;",
              "initial begin p::D::q = c; p::g = p::D::q; end") == "lb");
    CHECK(run("instance t.c liblist lb;", "virtual hi g, h;",
              "virtual hi v; int n; initial begin p::h = c; p::g = n ? p::h : p::g; end") == "lb");

    // One class, though the type that it is named with has the interface of another library.
    CHECK(run("instance t.c liblist lb;",
              "typedef virtual hi V; V g; virtual hi h; virtual hi i; "
              "class db #(type T = int); static T q; endclass",
              "hi d(); initial begin p::g = c; p::h = d; p::db#(p::V)::q = p::g; "
              "p::i = p::db#(virtual hi)::q; end",
              "p::i") == "lb");

    // The modport is a part of the type [25.9], and an interface without it is of another type.
    CHECK(run("instance t.c liblist lb;", "virtual hi.m g;", "initial p::g = c;")
              .find("BadAssignment") != std::string::npos);
    CHECK(run("instance t.c liblist lb;", "virtual hi.m g; virtual hi h;", "initial p::h = c;") ==
          "la");
    CHECK(run("instance t.c liblist lb;", "virtual hi.n g; virtual hi h;", "initial p::h = c;")
              .find("NotAModport") != std::string::npos);

    // Two interfaces from two libraries are still two types.
    CHECK(run("instance t.c liblist lb;", g, "hi d(); initial begin p::g = c; p::g = d; end")
              .find("BadAssignment") != std::string::npos);

    // A type in a module is in the design and has the interface of its list.
    CHECK(run("instance t.c liblist lb;", g, "virtual hi v; initial v = c;", "t.v") ==
          "la BadAssignment");
}

// The codes of the diagnostics for the given source, in the order of the source.
static std::string codesOf(std::string_view text) {
    auto tree = SyntaxTree::fromText(text);
    Compilation compilation;
    compilation.addSyntaxTree(tree);

    std::string result;
    for (auto& diag : compilation.getAllDiagnostics()) {
        if (!result.empty())
            result += ' ';
        result += toString(diag.code);
    }
    return result;
}

TEST_CASE("SVMake K-6080: a virtual interface as a type default in a definition nobody uses") {
    const std::string i = "interface I #(int W = 1); logic x; endinterface\n";
    const std::string t = "\nmodule t; endmodule";
    auto run = [&](std::string_view text) { return codesOf(i + std::string(text) + t); };

    CHECK(run("interface K #(parameter type V = virtual I); endinterface") == "");
    CHECK(run("module K #(parameter int N, parameter type V = virtual I); V v; endmodule") == "");
    CHECK(run("module K #(int N, type A = virtual I #(2), type B = A); B b; endmodule") == "");
    CHECK(run("class C #(type X = int); X x; endclass\n"
              "module K #(int N, type V = C#(virtual I)); V v; endmodule") == "");
    CHECK(run("module K #(int N); module L #(int M, type V = virtual I); endmodule endmodule") ==
          "");

    // The default is still checked.
    CHECK(run("interface K #(type V = virtual I.nomp); endinterface") == "NotAModport");
    CHECK(run("interface K #(type V = virtual I #(.Q(1))); endinterface") ==
          "ParameterDoesNotExist");

    // A type that contains itself has no end.
    CHECK(codesOf("interface I #(type V = virtual I); endinterface\nmodule t; endmodule") != "");
}

TEST_CASE("SVMake K-6088: interfaces that name themselves twice in their type defaults") {
    for (std::string params :
         {"type V = virtual I, type W = virtual I",
          "int N = 0, type V = virtual I #(N + 1), type W = virtual I #(N + 2)"}) {
        const std::string i = "interface I #(" + params + "); endinterface\n";
        for (auto use : {"module t; endmodule", "module t; virtual I v; endmodule",
                         "module t; I v(); endmodule"}) {
            CHECK(codesOf(i + use).starts_with("RecursiveVirtualInterface"));
        }
    }
}

TEST_CASE("SVMake K-6087: a wrong name in a type default in a definition nobody uses") {
    for (std::string head : {"module K #(int N, parameter type V = ",
                             "interface K #(parameter type V = "}) {
        const std::string tail = head[0] == 'm' ? "); V v; endmodule" : "); V v; endinterface";
        auto run = [&](std::string_view type) {
            return codesOf("interface I #(int W = 1); endinterface\n"
                           "class C #(int W = 1); endclass\n" +
                           head + std::string(type) + tail + "\nmodule t; endmodule");
        };
        CHECK(run("logic [undeclared:0]") == "UndeclaredIdentifier");
        CHECK(run("undeclared") == "UndeclaredIdentifier");
        CHECK(run("logic [a.b.c:0]") == ""); // no upward name is known here
        CHECK(run("C#(undeclared)") == "UndeclaredIdentifier");
        CHECK(run("virtual I #(undeclared)") == "UndeclaredIdentifier");
        CHECK(run("struct packed { logic [undeclared:0] m; }") == "UndeclaredIdentifier");
        CHECK(run("logic [3:0]") == "");
    }

    CHECK(codesOf("module K #(int N, type struct V = int); endmodule\nmodule t; endmodule") ==
          "WrongLanguageVersion TypeRestrictionMismatch");
}

TEST_CASE("SVMake K-5906: a virtual interface type that only untaken generate blocks name") {
    auto run = [](std::string_view members) {
        return codesOf("interface mi #(parameter int W = 8); if (W > 4) begin : g logic x; end "
                       "modport mp(input .x(g.x)); endinterface\n" +
                       std::string(members));
    };
    const std::string bad = run("module t; virtual mi #(4) v; endmodule");
    CHECK(bad != "");

    // The block can be there to keep the parameter values out.
    CHECK(run("module t; if (0) begin : l virtual mi #(4) v; end endmodule") == "");
    CHECK(run("module t; if (1) begin : m end else begin : l virtual mi #(4) v; end "
              "endmodule") == "");
    CHECK(run("module t; for (genvar k = 0; k < 0; k++) begin : l virtual mi #(4) v; end "
              "endmodule") == "");
    CHECK(run("module t; if (0) begin : l class C; virtual mi #(4) v; endclass C c; end "
              "endmodule") == "");

    CHECK(run("module t; if (0) begin : l virtual mi #(4) v; end "
              "if (0) begin : k virtual mi #(4) w; end endmodule") == "");

    // Anything else that names it counts, in either order.
    CHECK(run("module t; if (0) begin : l virtual mi #(4) v; end virtual mi #(4) w; endmodule") ==
          bad);
    CHECK(run("module t; virtual mi #(4) w; if (0) begin : l virtual mi #(4) v; end endmodule") ==
          bad);
    CHECK(run("module t; if (1) begin : l virtual mi #(4) v; end endmodule") == bad);
    CHECK(run("module t; if (0) begin : l virtual mi #(4) v; end endmodule\n"
              "module un #(int N); virtual mi #(4) v; endmodule") == bad);
    CHECK(run("module un #(int N); virtual mi #(4) v; endmodule\nmodule t; endmodule") == bad);
    CHECK(run("module un #(int N); if (0) begin : l virtual mi #(4) v; end endmodule\n"
              "module t; endmodule") == bad);

    // That goes for what only a visit of the body finds as well.
    const std::string mv = "interface mv #(parameter int W = 8); if (W <= 4) begin : g "
                           "initial begin int i; i.f = 1; end end endinterface\n";
    const std::string badVisit = codesOf(mv + "module t; virtual mv #(4) v; endmodule");
    CHECK(badVisit != "");
    CHECK(codesOf(mv + "module t; if (0) begin : l virtual mv #(4) v; end endmodule") == "");
    CHECK(codesOf(mv + "module t; if (0) begin : l virtual mv #(4) v; end virtual mv #(4) w; "
                       "endmodule") == badVisit);

    // An interface that nothing else uses is checked as if nobody named it.
    CHECK(codesOf("interface mj; logic [nosuchw:0] z; endinterface\n"
                  "module t; if (0) begin : l virtual mj v; end endmodule") ==
          "UndeclaredIdentifier");
    CHECK(codesOf("interface mk; logic [nosuchw:0] z; endinterface\n"
                  "interface mj; class C; virtual mk k; endclass endinterface\n"
                  "module t; if (0) begin : l virtual mj v; end endmodule") ==
          "UndeclaredIdentifier VirtualIfaceHierRef");
    CHECK(codesOf("interface mk; logic [nosuchw:0] z; endinterface\n"
                  "interface mj; mk k[2](); endinterface\n"
                  "module t; if (0) begin : l virtual mj v; end endmodule") ==
          "UndeclaredIdentifier");
    CHECK(codesOf("interface mk; logic [nosuchw:0] z; endinterface\n"
                  "interface mj; mk k[2](); endinterface\nmodule t; endmodule") == "");
    CHECK(codesOf("interface mk; logic [nosuchw:0] z; endinterface\n"
                  "interface mj; if (0) begin : g mk k(); end endinterface\n"
                  "module t; if (0) begin : l virtual mj v; end endmodule") == "");

    // K-6089: no block of an interface that nobody uses is instantiated.
    CHECK(run("module t; endmodule") == "");
}

TEST_CASE("SVMake K-5104: a bad assignment between arrays of interfaces tells the sizes") {
    auto run = [](std::string_view type, std::string_view value) {
        auto tree = SyntaxTree::fromText(fmt::format(R"(
interface bus; endinterface
interface other; endinterface
module t;
    bus b[2](); bus c[2][3](); other o[3]();
    virtual bus {} = {};
endmodule
)",
                                                     type, value));
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        std::string result;
        for (auto& diag : compilation.getAllDiagnostics()) {
            result += toString(diag.code);
            for (auto& note : diag.notes) {
                if (note.code == diag::NoteIfaceArraySize) {
                    DiagnosticEngine engine(compilation.getSourceManager()
                                                ? *compilation.getSourceManager()
                                                : SyntaxTree::getDefaultSourceManager());
                    result += ": " + engine.formatMessage(note);
                }
            }
        }
        return result;
    };
    CHECK(run("v[2]", "b") == "");
    CHECK(run("v[3]", "b") == "BadAssignment: the value has 2 elements ([0:1]) and the target type "
                              "has 3 ([0:2])");
    CHECK(run("v[2][2]", "c") == "BadAssignment: the value has 3 elements ([0:2]) and the target "
                                 "type has 2 ([0:1])");
    CHECK(run("v[2]", "o") == "BadAssignment");
    CHECK(run("v", "b") == "BadAssignment");
}
