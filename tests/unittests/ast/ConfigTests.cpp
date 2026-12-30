// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT

#include "Test.h"
#include <fstream>

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/ast/symbols/VariableSymbols.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/driver/Driver.h"
#include "slang/syntax/SyntaxPrinter.h"
#include "slang/util/OS.h"
#include "slang/util/ScopeGuard.h"
#include "slang/util/String.h"

using namespace slang::driver;

TEST_CASE("Duplicate modules in different source libraries") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib2.get());
    auto tree3 = SyntaxTree::fromText(R"(
module top;
    mod m();
endmodule
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree3);
    NO_COMPILATION_ERRORS;

    auto& lib =
        compilation.getRoot().lookupName<InstanceSymbol>("top.m").getDefinition().sourceLibrary;
    CHECK(&lib == lib1.get());
}

TEST_CASE("Driver library default ordering") {
    auto guard = OS::captureOutput();

    Driver driver;
    driver.addStandardArgs();

    auto testDir = findTestDir();
    auto args = fmt::format("testfoo --libmap \"{0}libtest/testlib.map\" \"{0}libtest/top.sv\"",
                            testDir);
    CHECK(driver.parseCommandLine(args));
    CHECK(driver.processOptions());
    CHECK(driver.parseAllSources());

    auto compilation = driver.createCompilation();
    driver.reportCompilation(*compilation, false);
    CHECK(driver.reportDiagnostics(false));

    auto& m = compilation->getRoot().lookupName<InstanceSymbol>("top.m");
    CHECK(m.getDefinition().sourceLibrary.name == "lib1");
}

TEST_CASE("Driver library explicit ordering") {
    auto guard = OS::captureOutput();

    Driver driver;
    driver.addStandardArgs();

    auto testDir = findTestDir();
    auto args = fmt::format(
        "testfoo --libmap \"{0}libtest/testlib.map\" \"{0}libtest/top.sv\" -Llib2,lib1", testDir);
    CHECK(driver.parseCommandLine(args));
    CHECK(driver.processOptions());
    CHECK(driver.parseAllSources());

    auto compilation = driver.createCompilation();
    driver.reportCompilation(*compilation, false);
    CHECK(driver.reportDiagnostics(false));

    auto& m = compilation->getRoot().lookupName<InstanceSymbol>("top.m");
    CHECK(m.getDefinition().sourceLibrary.name == "lib2");
}

TEST_CASE("Top module in a library") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
module top;
endmodule
)");

    CompilationOptions options;
    options.topModules.emplace("lib1.mod");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;

    auto topInstances = compilation.getRoot().topInstances;
    CHECK(topInstances.size() == 1);
    CHECK(topInstances[0]->name == "mod");
}

TEST_CASE("Config block top modules") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    localparam int i = 1;
    design frob;
endconfig

module frob;
endmodule

module bar;
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto topInstances = compilation.getRoot().topInstances;
    CHECK(topInstances.size() == 1);
    CHECK(topInstances[0]->name == "frob");
}

TEST_CASE("Config in library, disambiguate with module name") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule

config cfg;
    design mod;
endconfig
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
module mod;
endmodule

module cfg;
endmodule

config cfg;
    design mod;
endconfig
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib2.get());
    auto tree3 = SyntaxTree::fromText(R"(
module mod;
endmodule

config cfg;
    design mod;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("lib2.cfg:config");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree3);
    NO_COMPILATION_ERRORS;

    auto top = compilation.getRoot().topInstances[0];
    CHECK(top->name == "mod");
    CHECK(top->getDefinition().sourceLibrary.name == "lib2");
}

TEST_CASE("Config that targets library cell") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
config cfg;
    design lib1.mod;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Config block error missing module") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design frob libfoo.bar;
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InvalidTopModule);
    CHECK(diags[1].code == diag::InvalidTopModule);
}

TEST_CASE("Config default liblist") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
module mod;
endmodule

module top;
    mod m1();
endmodule

config cfg;
    design top;
    default liblist lib1;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;

    auto& m1 = compilation.getRoot().lookupName<InstanceSymbol>("top.m1");
    auto& lib = m1.getDefinition().sourceLibrary;
    CHECK(lib.name == "lib1");
}

TEST_CASE("Config cell overrides") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
module mmm;
endmodule

module nnn;
endmodule

module top;
    mod m1();
    foo f1();
    bar b1();
    nnn n1();
endmodule

config cfg;
    design top;
    cell mod liblist lib1;
    cell foo use mmm;
    cell bar use lib1.mod;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Config instance overrides") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.b.f2 use bar;
endconfig

module foo;
endmodule

module bar;
endmodule

module baz;
    foo f1(), f2();
endmodule

module top;
    baz b();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& inst = compilation.getRoot().lookupName<InstanceSymbol>("top.b.f2");
    CHECK(inst.getDefinition().name == "bar");
}

TEST_CASE("Config instance override errors") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.b.f2 use bar;
    instance top.b.f3 use somelib.foo;
    instance top.b.f4 use lib1.mod;
    instance top.b.f5 use lib1.foo;
    instance top.b.f6 liblist lib1;
    instance top.i.p use foo;
endconfig

module foo;
endmodule

module baz;
    foo f1(), f2();
    foo f3(), f4(), f5(), f6();
endmodule

module top;
    baz b();
    I i();
endmodule

program prog;
endprogram

interface I;
    prog p(), q();
endinterface
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::UnknownModule);
    CHECK(diags[1].code == diag::UnknownLibrary);
    CHECK(diags[2].code == diag::UnknownModule);
    CHECK(diags[3].code == diag::UnknownModule);
    CHECK(diags[4].code == diag::InvalidInstanceForParent);
}

TEST_CASE("Config inherited liblist") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
module baz;
    mod m();
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib2.get());

    auto tree3 = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.b liblist lib1 lib2;
endconfig

module top;
    baz b();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree3);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Config hierarchical config target") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module qq;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.b use cfg2;
endconfig

config cfg2;
    design baz;
    instance baz.f1 use mod;
    instance baz.f1 liblist lib1;
endconfig

module mod;
    qq q1();
endmodule

module baz;
    foo f1();
endmodule

module top;
    baz b();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree1);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Config instance paths with two roots") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design foo bar;
    instance foo.a use m1;
    instance bar.a use m2;
endconfig

module m1;
endmodule

module m2;
endmodule

module foo;
    some_mod a();
endmodule

module bar;
    some_mod a();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& root = compilation.getRoot();
    auto& fooA = root.lookupName<InstanceSymbol>("foo.a");
    CHECK(fooA.getDefinition().name == "m1");

    auto& barA = root.lookupName<InstanceSymbol>("bar.a");
    CHECK(barA.getDefinition().name == "m2");
}

TEST_CASE("Config warning / error cases") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top top;
    default liblist foo;
    cell b use c;
    cell b use d;
    instance top.foo use lib1.c;
    instance top.foo use d;
    instance foo.bar use e;
    instance top.blah1 use qq;
    instance top.blah2 use rr;
    instance top.blah2 use #(.A(1));
    cell foo.bar use baz;
endconfig

module a; endmodule
module b; endmodule

config qq;
    design a b;
endconfig

config rr;
    design a;
endconfig

module top;
    asdf blah1();
    asdf blah2();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 10);
    CHECK(diags[0].code == diag::ConfigDupTop);
    CHECK(diags[1].code == diag::WarnUnknownLibrary);
    CHECK(diags[2].code == diag::UnusedConfigCell);
    CHECK(diags[3].code == diag::DupConfigRule);
    CHECK(diags[4].code == diag::UnusedConfigInstance);
    CHECK(diags[5].code == diag::DupConfigRule);
    CHECK(diags[6].code == diag::ConfigInstanceWrongTop);
    CHECK(diags[7].code == diag::ParameterDoesNotExist);
    CHECK(diags[8].code == diag::WarnUnknownLibrary);
    CHECK(diags[9].code == diag::NestedConfigMultipleTops);
}

TEST_CASE("Config param overrides applied to nested configs") {
    auto tree = SyntaxTree::fromText(R"(
module sub #(parameter P = 1, Q = 2) ();
endmodule

module top;
    sub x();
    sub y();
endmodule

config cs;
    design sub;
endconfig

config cs2;
    design sub;
    instance sub use #(.Q(7));
endconfig

config ct;
    design top;
    instance top.x use cs #(.P(5)) : config;
    instance top.y use cs2 #(.P(6)) : config;
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("ct");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    // The nested config's own overrides win over the parent's.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ConfigParamsIgnored);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<ParameterSymbol>("top.x.P").getValue().integer() == 5);
    CHECK(root.lookupName<ParameterSymbol>("top.y.P").getValue().integer() == 1);
    CHECK(root.lookupName<ParameterSymbol>("top.y.Q").getValue().integer() == 7);
}

TEST_CASE("Config rules with param overrides") {
    auto tree = SyntaxTree::fromText(R"(
module adder #(parameter ID = "id", W = 8, D = 512)();
    initial $display("ID = %s, W = %d, D = %d", ID, W, D);
endmodule : adder

module top;
    parameter WIDTH = 16;
    adder a1();
endmodule

config cfg1;
    design work.top;
    instance top use #(.WIDTH(32));
    instance top.a1 use #(.W(top.WIDTH));
endconfig

module top4 ();
    parameter S = 16;
    adder #(.ID("a1")) a1();
    adder #(.ID("a2")) a2();
    adder #(.ID("a3")) a3();
    adder #(.ID("a4")) a4();
endmodule

config cfg2;
    localparam S = 24;
    design top4;
    instance top4.a1 use #(.W(top4.S));
    instance top4.a2 use #(.W(S));
endconfig

module top5 ();
    parameter WIDTH = 64, DEPTH = 1024, ID = "A1";
    adder #(.ID(ID), .W(WIDTH), .D(DEPTH)) a1();
endmodule

config cfg3;
    design top5;
    instance top5.a1 use #(.W());
endconfig

module top6 ();
    adder #(.W(64), .D(1024)) a1();
endmodule

config cfg4;
    design top6;
    instance top6.a1 use #();
endconfig

module test;
    top8 t();
    defparam t.WIDTH = 64;
    defparam t.a1.W = 16;
endmodule

module top8 ();
    parameter WIDTH = 32;
    adder #(.ID("a1")) a1();
    adder #(.ID("a2"), .W(WIDTH)) a2();
endmodule

config cfg6;
    design test;
    instance test.t use #(.WIDTH(48));
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");
    options.topModules.emplace("cfg2");
    options.topModules.emplace("cfg3");
    options.topModules.emplace("cfg4");
    options.topModules.emplace("cfg6");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto getParam = [&](std::string_view name) {
        auto& param = compilation.getRoot().lookupName<ParameterSymbol>(name);
        return param.getValue();
    };

    CHECK(getParam("top.a1.W").integer() == 32);
    CHECK(getParam("top.a1.D").integer() == 512);
    CHECK(getParam("top4.a1.W").integer() == 16);
    CHECK(getParam("top4.a2.W").integer() == 24);
    CHECK(getParam("top5.a1.W").integer() == 8);
    CHECK(getParam("top5.a1.D").integer() == 1024);
    CHECK(getParam("top6.a1.W").integer() == 8);
    CHECK(getParam("top6.a1.D").integer() == 512);
    CHECK(getParam("test.t.a1.W").integer() == 16);
    CHECK(getParam("test.t.a2.W").integer() == 48);
}

TEST_CASE("A config's empty use #() takes precedence over a command-line override and a defparam (33.4.3) (SVMake K-3315)") {
    // 33.4.3: `use #()` sets every parameter of the instance back to its default, and a configuration
    // takes precedence over a defparam. The command-line `QB=7` reaches tb (no rule) and not ta
    // (`use #()`); tw keeps the named `.QB(3)`; the defparam on t.a1 loses to `use #()`.
    auto tree = SyntaxTree::fromText(R"(
module ta #(parameter int QB = 1);
endmodule

module tb #(parameter int QB = 1);
endmodule

module tw #(parameter int QB = 1);
endmodule

module adder #(parameter int W = 8);
endmodule

module td;
    adder a1();
    adder a2();
    defparam a1.W = 16;
    defparam a2.W = 32;
endmodule

config cfg;
    design ta tb tw td;
    instance ta use #();
    instance tw use #(.QB(3));
    instance td.a1 use #();
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg");
    options.paramOverrides.push_back("QB=7");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto getParam = [&](std::string_view name) {
        return compilation.getRoot().lookupName<ParameterSymbol>(name).getValue().integer();
    };
    CHECK(getParam("ta.QB") == 1);
    CHECK(getParam("tb.QB") == 7);
    CHECK(getParam("tw.QB") == 3);
    CHECK(getParam("td.a1.W") == 8);
    CHECK(getParam("td.a2.W") == 32);
}

TEST_CASE("An instance rule's use clause keeps the inherited library list (33.4.1.6) (SVMake K-3717)") {
    // "The use clause has no effect on the current value of the library list", so an instance
    // whose rule has only parameters is searched for in the list it inherits (33.4.1.5).
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto compile = [&](std::string_view config, std::string_view top) {
        auto& sm = SyntaxTree::getDefaultSourceManager();
        auto tree1 = SyntaxTree::fromText(R"(
module m #(parameter int P = 1);
endmodule

module only1 #(parameter int P = 1);
endmodule

module mid #(parameter int P = 1);
    m q();
endmodule
)",
                                          sm, "source", "", {}, lib1.get());
        auto tree2 = SyntaxTree::fromText(R"(
module m #(parameter int P = 1);
endmodule
)",
                                          sm, "source", "", {}, lib2.get());

        // The default library holds another m, and the only only0.
        auto tree3 = SyntaxTree::fromText(R"(
module m #(parameter int P = 1);
endmodule

module only0 #(parameter int P = 1);
endmodule
)");
        auto tree4 = SyntaxTree::fromText(top);
        auto tree5 = SyntaxTree::fromText(config);

        CompilationOptions options;
        options.topModules.emplace("cfg");

        auto compilation = std::make_unique<Compilation>(options);
        compilation->addSyntaxTree(tree1);
        compilation->addSyntaxTree(tree2);
        compilation->addSyntaxTree(tree3);
        compilation->addSyntaxTree(tree4);
        compilation->addSyntaxTree(tree5);
        return compilation;
    };

    auto check = [&](std::string_view config, std::string_view top,
                     std::initializer_list<std::tuple<std::string_view, const SourceLibrary*, int>>
                         expected) {
        CAPTURE(config);
        auto ptr = compile(config, top);
        auto& compilation = *ptr;
        NO_COMPILATION_ERRORS;

        for (auto& [path, lib, value] : expected) {
            CAPTURE(path);
            auto& inst = compilation.getRoot().lookupName<InstanceSymbol>(path);
            auto& def = inst.getDefinition();
            if (lib)
                CHECK(&def.sourceLibrary == lib);
            else
                CHECK(def.sourceLibrary.isDefault);

            auto& param = inst.body.find<ParameterSymbol>("P");
            CHECK(param.getValue().integer() == value);
        }
    };

    auto l1 = lib1.get();
    auto l2 = lib2.get();

    auto two = "module top; m y(), z(); endmodule"sv;
    auto nested = "module top; mid a(); endmodule"sv;

    // A cell found only in the list: this was an unknown module.
    SECTION("a cell only in the list") {
        check("config cfg; design top; default liblist lib1; instance top.y use #(); endconfig",
              "module top; only1 #(5) y(); endmodule", {{"top.y", l1, 1}});
    }

    // A cell the parent's library has too: this bound the parent library's m.
    SECTION("a cell the parent's library has too") {
        check("config cfg; design top; default liblist lib1 lib2; instance top.y use #(); "
              "endconfig",
              two, {{"top.y", l1, 1}, {"top.z", l1, 1}});
        check("config cfg; design top; default liblist lib1 lib2; instance top.y use #(.P(7)); "
              "endconfig",
              two, {{"top.y", l1, 7}, {"top.z", l1, 1}});
    }

    // Instance arrays.
    SECTION("instance arrays") {
        check("config cfg; design top; default liblist lib2 lib1; instance top.v use #(.P(7)); "
              "endconfig",
              "module top; m v[1:0](); endmodule", {{"top.v[0]", l2, 7}, {"top.v[1]", l2, 7}});
    }

    // The list comes from an ancestor's liblist clause, not from the default clause.
    SECTION("an ancestor's liblist clause") {
        check("config cfg; design top; default liblist lib1; instance top.a liblist lib2 lib1; "
              "instance top.a.q use #(.P(7)); endconfig",
              nested, {{"top.a", l1, 1}, {"top.a.q", l2, 7}});
    }

    // The instance passes the inherited list on to its own children.
    SECTION("the instance's children") {
        check("config cfg; design top; default liblist lib2 lib1; instance top.a use #(.P(7)); "
              "endconfig",
              nested, {{"top.a", l1, 7}, {"top.a.q", l2, 1}});
    }

    // A nested configuration's own list applies below it.
    SECTION("a nested configuration") {
        check("config sub; design lib1.mid; default liblist lib2 lib1; "
              "instance mid.q use #(.P(7)); endconfig\n"
              "config cfg; design top; default liblist lib1; instance top.a use sub:config; "
              "endconfig",
              nested, {{"top.a", l1, 1}, {"top.a.q", l2, 7}});
    }

    // The rule's own liblist still wins, in either order.
    SECTION("the rule's own liblist clause") {
        check("config cfg; design top; default liblist lib1; instance top.y use #(.P(7)); "
              "instance top.y liblist lib2; endconfig",
              two, {{"top.y", l2, 7}, {"top.z", l1, 1}});
        check("config cfg; design top; default liblist lib1; instance top.y liblist lib2; "
              "instance top.y use #(.P(7)); endconfig",
              two, {{"top.y", l2, 7}, {"top.z", l1, 1}});
    }

    // An instance rule is taken over a cell rule for the same parameters.
    SECTION("an instance rule and a cell rule") {
        check("config cfg; design top; default liblist lib1; cell m use #(.P(3)); "
              "instance top.y use #(.P(7)); endconfig",
              two, {{"top.y", l1, 7}, {"top.z", l1, 3}});
    }

    // An empty list, selected or inherited, is the parent's library (33.4.1.5).
    SECTION("an empty list") {
        check("config cfg; design top; default liblist lib1; instance top.y liblist; "
              "instance top.y use #(.P(7)); endconfig",
              two, {{"top.y", nullptr, 7}, {"top.z", l1, 1}});
        check("config cfg; design top; instance top.y use #(.P(7)); endconfig", two,
              {{"top.y", nullptr, 7}, {"top.z", nullptr, 1}});
    }

    // The parent's library is searched only when there is no list, so a cell the list does not
    // hold is unknown, with the rule as without it (33.4.1.5).
    SECTION("a cell outside the list") {
        auto top = "module top; only0 y(); endmodule"sv;
        for (auto config :
             {"config cfg; design top; default liblist lib1; endconfig"sv,
              "config cfg; design top; default liblist lib1; instance top.y use #(); endconfig"sv,
              "config cfg; design top; default liblist lib1; instance top.y use #(.P(7)); "
              "endconfig"sv}) {
            CAPTURE(config);
            auto compilation = compile(config, top);
            auto& diags = compilation->getAllDiagnostics();
            REQUIRE(diags.size() == 1);
            CHECK(diags[0].code == diag::UnknownModule);
        }
    }
}

TEST_CASE("A nested module declaration under a config instance rule (3.12.1, 23.4) (SVMake K-3745)") {
    // The nested scope is searched first, "including nested module declarations" (3.12.1), so an
    // instance rule does not turn a nested m into a global one. The nested ones have Nested = 1.
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto check = [&](std::string_view config, std::string_view source,
                     std::initializer_list<std::tuple<std::string_view, int, int>> expected) {
        CAPTURE(config);
        CAPTURE(source);

        auto tree1 = SyntaxTree::fromText(R"(
module m #(parameter int P = 1);
    localparam int Nested = 0;
endmodule
)",
                                          SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                          lib1.get());
        auto tree2 = SyntaxTree::fromText(source);
        auto tree3 = SyntaxTree::fromText(config);

        CompilationOptions options;
        options.topModules.emplace("cfg");

        Compilation compilation(options);
        compilation.addSyntaxTree(tree1);
        compilation.addSyntaxTree(tree2);
        compilation.addSyntaxTree(tree3);
        NO_COMPILATION_ERRORS;

        for (auto& [path, nested, value] : expected) {
            CAPTURE(path);
            auto& body = compilation.getRoot().lookupName<InstanceSymbol>(path).body;
            CHECK(body.find<ParameterSymbol>("Nested").getValue().integer() == nested);
            CHECK(body.find<ParameterSymbol>("P").getValue().integer() == value);
        }
    };

#define NESTED_M "module m #(parameter int P = 1); localparam int Nested = 1; endmodule "
#define GLOBAL_M "module m #(parameter int P = 1); localparam int Nested = 0; endmodule "

    auto top = "module top; " NESTED_M "m y(), z(); endmodule"sv;

    // The inherited list finds lib1's m before the parent's library.
    SECTION("a cell of that name in the inherited list") {
        check("config cfg; design top; default liblist lib1 work; instance top.y use #(.P(7)); "
              "endconfig",
              top, {{"top.y", 1, 7}, {"top.z", 1, 1}});
    }

    SECTION("a global cell of that name in the same library") {
        check("config cfg; design top; default liblist work; instance top.y use #(.P(7)); "
              "endconfig",
              GLOBAL_M "module top; " NESTED_M "m y(), z(); endmodule",
              {{"top.y", 1, 7}, {"top.z", 1, 1}});
    }

    SECTION("the rule's own liblist clause") {
        check("config cfg; design top; instance top.y liblist lib1 work; endconfig", top,
              {{"top.y", 1, 1}, {"top.z", 1, 1}});
    }

    SECTION("no list") {
        check("config cfg; design top; instance top.y use #(.P(7)); endconfig", top,
              {{"top.y", 1, 7}, {"top.z", 1, 1}});
    }

    // Declared further out than the scope of the instance.
    SECTION("an outer scope") {
        check("config cfg; design top; default liblist lib1 work; instance top.g.y use #(.P(7)); "
              "instance top.i.y use #(.P(8)); endconfig",
              "module top; " NESTED_M "if (1) begin : g m y(); end "
              "module inner; m y(); endmodule inner i(); endmodule",
              {{"top.g.y", 1, 7}, {"top.i.y", 1, 8}});
    }

    // A nested module with no ports that is never instantiated is instantiated once, under its
    // own name (23.4).
    SECTION("an implicit instance") {
        check("config cfg; design top; default liblist lib1 work; instance top.m use #(.P(7)); "
              "endconfig",
              "module top; module m; parameter int P = 1; localparam int Nested = 1; endmodule "
              "endmodule",
              {{"top.m", 1, 7}});
    }

    // Another module's nested m is not visible.
    SECTION("a module nested elsewhere") {
        check("config cfg; design top; default liblist lib1 work; instance top.y use #(.P(7)); "
              "endconfig",
              "module other; " NESTED_M "m x(); endmodule module top; other o(); m y(); endmodule",
              {{"top.o.x", 1, 1}, {"top.y", 0, 7}});
    }

    // An explicit use of a library cell is still that cell.
    SECTION("a use clause that names a cell") {
        check("config cfg; design top; default liblist lib1 work; instance top.y use lib1.m; "
              "endconfig",
              top, {{"top.y", 0, 1}, {"top.z", 1, 1}});
    }

#undef NESTED_M
#undef GLOBAL_M
}

TEST_CASE("An instance clause and a cell clause that select one instance (33.4.1) (SVMake K-3746)") {
    // Each clause supplies only what it states (a cell, a library list, parameters), and the
    // instance clause wins where both state the same thing. Every module here is in lib1 and in
    // lib2, and m is in the default library too.
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto compile = [&](std::string_view config, std::string_view top) {
        constexpr auto m = "module m #(parameter int P = 1); endmodule\n"sv;
        constexpr auto both = "module m #(parameter int P = 1); endmodule\n"
                              "module mid #(parameter int P = 1); m #(5) q(); endmodule\n"
                              "module mid2 #(parameter int P = 1); m #(5) q(); endmodule\n"
                              "module noP; endmodule\n"sv;

        auto& sm = SyntaxTree::getDefaultSourceManager();
        CompilationOptions options;
        options.topModules.emplace("cfg");

        auto compilation = std::make_unique<Compilation>(options);
        compilation->addSyntaxTree(
            SyntaxTree::fromText(both, sm, "source", "", {}, lib1.get()));
        compilation->addSyntaxTree(
            SyntaxTree::fromText(both, sm, "source", "", {}, lib2.get()));
        compilation->addSyntaxTree(SyntaxTree::fromText(m));
        compilation->addSyntaxTree(SyntaxTree::fromText(top));
        compilation->addSyntaxTree(SyntaxTree::fromText(config));
        return compilation;
    };

    // Every diagnostic is compared, as an unused rule is only a warning.
    auto check = [&](std::string_view config, std::string_view top,
                     std::initializer_list<std::tuple<std::string_view, const SourceLibrary*, int>>
                         expected,
                     std::vector<DiagCode> codes = {}) {
        CAPTURE(config);
        auto compilation = compile(config, top);

        std::vector<DiagCode> found;
        for (auto& diag : compilation->getAllDiagnostics())
            found.push_back(diag.code);
        CHECK(found == codes);

        for (auto& [path, lib, value] : expected) {
            CAPTURE(path);
            auto& inst = compilation->getRoot().lookupName<InstanceSymbol>(path);
            auto& library = inst.getDefinition().sourceLibrary;
            CHECK((library.isDefault ? nullptr : &library) == lib);
            CHECK(inst.body.find<ParameterSymbol>("P").getValue().integer() == value);
        }
    };

    auto l1 = lib1.get();
    auto l2 = lib2.get();

    auto leaf = "module top; m #(5) y(); endmodule"sv;
    auto nested = "module top; mid #(5) a(); endmodule"sv;
    const std::vector<DiagCode> unusedCell{diag::UnusedConfigCell};

    // SVMake probe round 78, row 20.
    SECTION("the cell clause gives the list, the instance clause parameters") {
        check("config cfg; design top; default liblist lib1 work; cell m liblist lib2; "
              "instance top.y use #(.P(7)); endconfig",
              leaf, {{"top.y", l2, 7}});
    }

    // Rows 21 and 21V.
    SECTION("the instance's children inherit the cell clause's list") {
        check("config cfg; design top; default liblist work lib1; cell mid liblist lib2 lib1; "
              "instance top.a use #(); endconfig",
              nested, {{"top.a", l2, 1}, {"top.a.q", l2, 5}});
        check("config cfg; design top; default liblist work lib1; cell mid liblist lib2 lib1; "
              "instance top.a use #(.P(7)); endconfig",
              nested, {{"top.a", l2, 7}, {"top.a.q", l2, 5}});
    }

    // Row 22.
    SECTION("the cell clause gives the list, the instance clause the cell") {
        check("config cfg; design top; default liblist work lib1; cell mid liblist lib2 lib1; "
              "instance top.a use lib1.mid; endconfig",
              nested, {{"top.a", l1, 5}, {"top.a.q", l2, 5}});
    }

    // Row 23.
    SECTION("the cell clause gives the cell, the instance clause parameters") {
        check("config cfg; design top; default liblist lib1 work; cell m use lib2.m; "
              "instance top.y use #(.P(7)); endconfig",
              leaf, {{"top.y", l2, 7}});
    }

    SECTION("the instance clause's own list replaces the cell clause's") {
        check("config cfg; design top; cell m liblist lib2; instance top.y liblist lib1; "
              "instance top.y use #(.P(7)); endconfig",
              leaf, {{"top.y", l1, 7}}, unusedCell);
        check("config cfg; design top; default liblist lib1; cell m liblist lib2; "
              "instance top.y liblist; instance top.y use #(.P(7)); endconfig",
              leaf, {{"top.y", nullptr, 7}}, unusedCell);
    }

    // The list is searched "in the absence of an applicable binding expansion clause" (33.4.1.5).
    SECTION("the cell clause gives the cell, the instance clause the list") {
        check("config cfg; design top; default liblist work; cell mid use lib2.mid; "
              "instance top.a liblist lib1; endconfig",
              nested, {{"top.a", l2, 5}, {"top.a.q", l1, 5}});
    }

    SECTION("the cell clause gives parameters") {
        check("config cfg; design top; cell m use #(.P(3)); instance top.y liblist lib2; "
              "endconfig",
              leaf, {{"top.y", l2, 3}});
        check("config cfg; design top; cell m use #(.P(3)); instance top.y use lib2.m; "
              "endconfig",
              leaf, {{"top.y", l2, 3}});
        check("config cfg; design top; cell m use #(.P(3)); instance top.y use #(.P(7)); "
              "endconfig",
              leaf, {{"top.y", nullptr, 7}}, unusedCell);
    }

    // The cell clause "names the cell to which it applies" (33.4.1.4): its parameters are not
    // for a cell of another name that the instance clause selects, whether or not that cell has
    // a parameter of the same name.
    SECTION("the cell clause's parameters and an instance bound to another cell") {
        auto two = "module top; mid a(), b(); endmodule"sv;
        check("config cfg; design top; default liblist lib1; cell mid use #(.P(3)); "
              "instance top.a use lib1.mid2; endconfig",
              two, {{"top.a", l1, 1}, {"top.b", l1, 3}});
        check("config cfg; design top; default liblist lib1; cell mid use #(.P(3)); "
              "instance top.a use lib1.noP; endconfig",
              two, {{"top.b", l1, 3}});
        check("config cfg; design top; default liblist lib1; cell mid use #(.P(3)); "
              "instance top.a use lib2.mid; endconfig",
              two, {{"top.a", l2, 3}, {"top.b", l1, 3}});

        // The list is still the cell clause's.
        check("config cfg; design top; default liblist lib1; cell mid use #(.P(3)); "
              "cell mid liblist lib2; instance top.a use lib1.mid2; endconfig",
              two, {{"top.a", l1, 1}, {"top.a.q", l2, 5}, {"top.b", l2, 3}});

        // Nothing is taken, so the cell clause is unused.
        check("config cfg; design top; default liblist lib1; cell mid use #(.P(3)); "
              "instance top.a use lib1.mid2; endconfig",
              nested, {{"top.a", l1, 5}}, unusedCell);
    }

    SECTION("a top cell") {
        auto top = "module top #(parameter int P = 1); m #(5) y(); endmodule"sv;
        check("config cfg; design top; default liblist lib1; cell top liblist lib2; "
              "instance top use #(.P(7)); endconfig",
              top, {{"top", nullptr, 7}, {"top.y", l2, 5}});
    }

    // A cell clause with a library name applies where that library's cell is considered.
    SECTION("a cell clause with a library name") {
        check("config cfg; design top; default liblist lib1; cell lib1.m use lib2.m; "
              "instance top.y use #(.P(7)); endconfig",
              leaf, {{"top.y", l2, 7}});

        // Parameters only: this was an assertion failure without an instance clause.
        check("config cfg; design top; default liblist lib1; cell lib1.m use #(.P(3)); endconfig",
              leaf, {{"top.y", l1, 3}});
        check("config cfg; design top; default liblist lib2; cell lib1.m use #(.P(3)); endconfig",
              leaf, {{"top.y", l2, 5}}, unusedCell);
        check("config cfg; design top; cell lib1.m use #(.P(3)); instance top.y liblist lib1; "
              "endconfig",
              leaf, {{"top.y", l1, 3}});
        check("config cfg; design top; default liblist lib1; cell mid liblist lib2; "
              "cell lib2.mid use #(.P(3)); endconfig",
              nested, {{"top.a", l2, 3}, {"top.a.q", l2, 5}});
    }

    SECTION("nested configurations") {
        // The nested configuration's rules apply below the instance (33.4.2), not the outer
        // cell clause's list.
        check("config sub; design lib1.mid; default liblist lib1; endconfig\n"
              "config cfg; design top; cell mid liblist lib2; instance top.a use sub:config; "
              "endconfig",
              nested, {{"top.a", l1, 5}, {"top.a.q", l1, 5}}, unusedCell);
        check("config sub; design lib1.mid; default liblist lib1; cell m liblist lib2; "
              "instance mid.q use #(.P(7)); endconfig\n"
              "config cfg; design top; instance top.a use sub:config; endconfig",
              nested, {{"top.a", l1, 5}, {"top.a.q", l2, 7}});

        // Parameters given with a nested configuration are for its top cell, whichever clause
        // gives them.
        check("config sub; design lib1.mid; default liblist lib1; endconfig\n"
              "config cfg; design top; cell mid use sub:config; instance top.a use #(.P(7)); "
              "endconfig",
              nested, {{"top.a", l1, 7}, {"top.a.q", l1, 5}});
    }
}

TEST_CASE("Parameters of a cell clause and an instance clause apply together (33.4.3) (SVMake K-3753)") {
    // Both clauses' parameters apply, by name; the instance clause's win, and its empty list
    // resets every parameter. A parameter that neither names keeps what the design gives it
    // (33.4.3, Example 4). Every parameter's own default is 1 and the design passes 5.
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);
    const std::string defaults = "#(parameter int P = 1, Q = 1, R = 1)";

    using Values = std::array<int, 3>;
    auto check = [&](std::string_view rules, std::string_view top,
                     std::initializer_list<std::pair<std::string_view, Values>> expected,
                     std::vector<DiagCode> codes = {}, std::vector<std::string> overrides = {}) {
        CAPTURE(rules);
        CAPTURE(top);

        auto cells = "module m " + defaults + "; endmodule\nmodule m2 " + defaults +
                     "; endmodule\nmodule mid; m #(.P(5), .Q(5), .R(5)) q(); endmodule\n";
        auto config = "config cfg; localparam S = 6; design top; default liblist lib1; " +
                      std::string(rules) + " endconfig";

        CompilationOptions options;
        options.topModules.emplace("cfg");
        options.paramOverrides = overrides;

        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(
            cells, SyntaxTree::getDefaultSourceManager(), "source", "", {}, lib1.get()));
        compilation.addSyntaxTree(SyntaxTree::fromText(
            cells, SyntaxTree::getDefaultSourceManager(), "source2", "", {}, lib2.get()));
        compilation.addSyntaxTree(SyntaxTree::fromText(top));
        auto configTree = SyntaxTree::fromText(config);
        compilation.addSyntaxTree(configTree);

        std::vector<DiagCode> found;
        for (auto& diag : compilation.getAllDiagnostics())
            found.push_back(diag.code);
        CHECK(found == codes);

        for (auto& [path, values] : expected) {
            CAPTURE(path);
            auto& body = compilation.getRoot().lookupName<InstanceSymbol>(path).body;
            auto get = [&](std::string_view name) {
                return body.find<ParameterSymbol>(name).getValue().integer().as<int>().value();
            };
            CHECK(Values{get("P"), get("Q"), get("R")} == values);
        }

        // Combining the two leaves the configuration's own syntax as it was.
        CHECK(SyntaxPrinter::printFile(*configTree) == config);
    };

    auto leaf = "module top; m #(.P(5), .Q(5), .R(5)) y(); endmodule"sv;
    const std::vector<DiagCode> unusedCell{diag::UnusedConfigCell};

    SECTION("different parameters") {
        check("cell m use #(.P(3)); instance top.y use #(.Q(7));", leaf, {{"top.y", {3, 7, 5}}});
        check("instance top.y use #(.Q(7)); cell m use #(.P(3));", leaf, {{"top.y", {3, 7, 5}}});

        // Each value is evaluated in the configuration.
        check("cell m use #(.P(S)); instance top.y use #(.Q(S + 1));", leaf,
              {{"top.y", {6, 7, 5}}});

        // Only the instance that the clause names has the instance clause's.
        check("cell m use #(.P(3)); instance top.y use #(.Q(7));",
              "module top; m #(.P(5), .Q(5), .R(5)) y(), z(); endmodule",
              {{"top.y", {3, 7, 5}}, {"top.z", {3, 5, 5}}});
    }

    SECTION("the same parameter") {
        check("cell m use #(.P(3), .Q(4)); instance top.y use #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});

        // Nothing is left for the cell clause to supply.
        check("cell m use #(.P(3)); instance top.y use #(.P(7), .R(8));", leaf,
              {{"top.y", {7, 5, 8}}}, unusedCell);
    }

    // "A parameter override with empty parentheses will set the parameter back to its default".
    SECTION("one parameter with no value") {
        check("cell m use #(.P(3), .Q(4)); instance top.y use #(.P());", leaf,
              {{"top.y", {1, 4, 5}}});
        check("cell m use #(.P()); instance top.y use #(.Q(7));", leaf, {{"top.y", {1, 7, 5}}});
    }

    SECTION("an empty list") {
        check("cell m use #(.P(3)); instance top.y use #();", leaf, {{"top.y", {1, 1, 1}}},
              unusedCell);
        check("cell m use #(); instance top.y use #(.Q(7));", leaf, {{"top.y", {1, 7, 1}}});
    }

    SECTION("an instance clause with no parameter list") {
        check("cell m use #(.P(3)); instance top.y liblist lib1;", leaf, {{"top.y", {3, 5, 5}}});
        check("cell m use #(.P(3)); instance top.y use lib1.m;", leaf, {{"top.y", {3, 5, 5}}});
    }

    // The cell clause's parameters are for the cell it names (33.4.1.4).
    SECTION("an instance clause that names the cell") {
        check("cell m use #(.P(3)); instance top.y use lib1.m #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});
        check("cell m use #(.P(3)); instance top.y use lib1.m2 #(.Q(7));", leaf,
              {{"top.y", {5, 7, 5}}}, unusedCell);
    }

    SECTION("a cell clause that names the cell") {
        check("cell m use lib1.m2 #(.P(3)); instance top.y use #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});
    }

    // Both take precedence over a defparam for the same parameter; the others take the defparam.
    SECTION("a defparam") {
        auto top = "module top; m #(.P(5), .Q(5), .R(5)) y(); "
                   "defparam y.P = 9, y.Q = 9, y.R = 9; endmodule"sv;
        check("cell m use #(.P(3)); instance top.y use #(.Q(7));", top, {{"top.y", {3, 7, 9}}});
        check("cell m use #(); instance top.y use #(.Q(7));", top, {{"top.y", {1, 7, 1}}});
    }

    SECTION("a top cell") {
        auto top = "module top " + defaults + "; endmodule";
        check("cell top use #(.P(3)); instance top use #(.Q(7));", top, {{"top", {3, 7, 1}}});
        check("cell top use #(.P(3)); instance top use #(.Q(7));", top, {{"top", {3, 7, 9}}}, {},
              {"P=9", "Q=9", "R=9"});
    }

    SECTION("an instance array") {
        check("cell m use #(.P(3)); instance top.y use #(.Q(7));",
              "module top; m #(.P(5), .Q(5), .R(5)) y[1:0](); endmodule",
              {{"top.y[0]", {3, 7, 5}}, {"top.y[1]", {3, 7, 5}}});
    }

    SECTION("a nested configuration") {
        check("instance top.a use sub:config; endconfig\n"
              "config sub; design lib1.mid; default liblist lib1; cell m use #(.P(3)); "
              "instance mid.q use #(.Q(7));",
              "module top; mid a(); endmodule", {{"top.a.q", {3, 7, 5}}});
    }

    SECTION("a cell clause with a library name") {
        check("cell lib1.m use #(.P(3)); instance top.y use #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});

        // Two cell clauses apply together as well (SVMake K-3754).
        check("cell lib1.m use #(.P(3)); cell m use #(.R(4));", leaf, {{"top.y", {3, 5, 4}}});
        check("cell lib1.m use #(.P(3)); cell m use #(.R(4)); instance top.y use #(.Q(7));", leaf,
              {{"top.y", {3, 7, 4}}});
    }

    SECTION("a parameter that does not exist") {
        check("cell m use #(.X(3)); instance top.y use #(.Q(7));", leaf, {{"top.y", {5, 7, 5}}},
              {diag::ParameterDoesNotExist});
    }

    // A cell clause's parameters are for the cell it names, or for the selected cell if it
    // names none (33.4.1.4). Under an instance clause that binds another cell they are not
    // taken; a cell of the same name in another library takes them.
    SECTION("an instance clause that binds another cell") {
        check("cell m use lib1.m2 #(.P(3)); instance top.y use lib2.m #(.Q(7));", leaf,
              {{"top.y", {5, 7, 5}}}, unusedCell);
        check("cell m use lib1.m2 #(.P(3)); instance top.y use lib2.m;", leaf,
              {{"top.y", {5, 5, 5}}}, unusedCell);
        check("cell m use m2 #(.P(3)); instance top.y use lib2.m;", leaf, {{"top.y", {5, 5, 5}}},
              unusedCell);
        check("cell m use lib1.m2 #(.P(3)); instance top.y use lib2.m2 #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});
        check("cell m use lib1.m #(.P(3)); instance top.y use lib2.m #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});
    }

    // A cell clause with a library name and parameters only is for that library's cell, also
    // when the instance clause names the cell.
    SECTION("an instance clause that names a cell, and a cell clause with a library name") {
        check("cell lib1.m use #(.P(3)); instance top.y use lib1.m #(.Q(7));", leaf,
              {{"top.y", {3, 7, 5}}});
        check("cell lib1.m use #(.P(3)); instance top.y use lib1.m;", leaf,
              {{"top.y", {3, 5, 5}}});
        check("cell lib1.m use #(.P(3), .R(4)); instance top.y use lib1.m #(.P(7));", leaf,
              {{"top.y", {7, 5, 4}}});
        check("cell lib1.m use #(.P(3)); instance top.y use lib2.m #(.Q(7));", leaf,
              {{"top.y", {5, 7, 5}}}, unusedCell);
        check("cell lib1.m use #(.P(3)); instance top.y use lib1.m2 #(.Q(7));", leaf,
              {{"top.y", {5, 7, 5}}}, unusedCell);

        // A clause that selects another cell gives its parameters to that cell.
        check("cell lib1.m use lib2.m #(.P(3)); instance top.y use lib1.m #(.Q(7));", leaf,
              {{"top.y", {5, 7, 5}}}, unusedCell);

        // Both cell clauses apply; the one with the library name wins (SVMake K-3754).
        check("cell lib1.m use #(.P(3)); cell m use #(.R(4)); instance top.y use lib1.m #(.Q(7));",
              leaf, {{"top.y", {3, 7, 4}}});
        check("cell lib1.m use #(.P(3)); cell m use #(.P(6), .R(4)); instance top.y use lib1.m;",
              leaf, {{"top.y", {3, 5, 4}}});
    }
}

// Elaborates a configuration over two libraries that declare the same cells, and
// checks what each path is bound to, as "library.cell P Q R".
static void checkBindings(std::string_view configs, std::string_view design,
                          std::initializer_list<std::pair<std::string_view, std::string>> expected,
                          std::vector<DiagCode> codes = {}) {
    CAPTURE(configs);
    CAPTURE(design);

    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);
    const std::string params = " #(parameter int P = 1, Q = 1, R = 1)";
    auto cells = "module m" + params + "; endmodule\nmodule m2" + params +
                 "; endmodule\nmodule mid" + params + "; m q(); endmodule\nmodule mid2" + params +
                 "; m q(); endmodule\n";

    CompilationOptions options;
    options.topModules.emplace("cfg");
    Compilation compilation(options);
    compilation.addSyntaxTree(SyntaxTree::fromText(cells, SyntaxTree::getDefaultSourceManager(),
                                                   "source", "", {}, lib1.get()));
    compilation.addSyntaxTree(SyntaxTree::fromText(cells, SyntaxTree::getDefaultSourceManager(),
                                                   "source2", "", {}, lib2.get()));
    compilation.addSyntaxTree(SyntaxTree::fromText(design));
    compilation.addSyntaxTree(SyntaxTree::fromText(configs));

    std::vector<DiagCode> found;
    for (auto& diag : compilation.getAllDiagnostics())
        found.push_back(diag.code);
    CHECK(found == codes);

    for (auto& [path, binding] : expected) {
        CAPTURE(path);
        auto sym = compilation.getRoot().lookupName(path);
        REQUIRE(sym);
        auto& body = sym->as<InstanceSymbol>().body;
        auto result = body.getDefinition().sourceLibrary.name + "." +
                      std::string(body.getDefinition().name);
        for (auto name : {"P", "Q", "R"}) {
            auto value = body.find<ParameterSymbol>(name).getValue().integer().as<int>().value();
            result += " " + std::to_string(value);
        }
        CHECK(result == binding);
    }
}

TEST_CASE("Every cell clause that selects an instance applies (33.4.1.4) (SVMake K-3754)") {
    auto check = [](std::string_view rules, std::string binding,
                    std::vector<DiagCode> codes = {}) {
        checkBindings("config cfg; design top; default liblist lib1; " + std::string(rules) +
                          " endconfig",
                      "module top; m y(); endmodule", {{"top.y", binding}}, codes);
    };

    // A clause with a library name is for the cell the instance is bound to, by any clause.
    check("cell m use lib2.m; cell lib2.m use #(.P(3));", "lib2.m 3 1 1");
    check("cell m use lib2.m2; cell lib2.m2 use #(.P(3));", "lib2.m2 3 1 1");
    check("instance top.y use lib2.m2; cell lib2.m2 use #(.P(3));", "lib2.m2 3 1 1");
    check("instance top.y liblist lib2; cell lib2.m use #(.P(3)); cell m use #(.R(4));",
          "lib2.m 3 1 4");

    // The clause that names the cell wins, then the one with the library name.
    check("cell m use lib2.m #(.P(4)); cell lib2.m use #(.P(3), .Q(6));", "lib2.m 4 6 1");
    check("cell lib1.m use lib1.m2 #(.P(4)); cell m use #(.Q(5));", "lib1.m2 4 1 1");

    // An empty list resets what the clauses after it give (33.4.3).
    check("cell lib1.m use #(); cell m use #(.P(3)); instance top.y use #(.Q(7));", "lib1.m 1 7 1",
          {diag::UnusedConfigCell});

    // A clause that replaces the cell says nothing of the cell itself.
    check("instance top.y use lib1.m; cell lib1.m use lib2.m #(.P(3));", "lib1.m 1 1 1",
          {diag::UnusedConfigCell});

    // The list of the plain clause is for the children in any case.
    checkBindings("config cfg; design top; default liblist lib1; cell mid liblist lib2 lib1;"
                  "cell lib2.mid use lib1.mid2; endconfig",
                  "module top; mid a(); endmodule",
                  {{"top.a", "lib1.mid2 1 1 1"}, {"top.a.q", "lib2.m 1 1 1"}});
}

TEST_CASE("A cell clause for the cell that another one names is followed (SVMake K-3754)") {
    auto check = [](std::string_view rules, std::string binding,
                    std::vector<DiagCode> codes = {}) {
        checkBindings("config cfg; design top; default liblist lib1; " + std::string(rules) +
                          " endconfig",
                      "module top; m y(); endmodule", {{"top.y", binding}}, codes);
    };

    // The parameters are those of the clause that names the last cell.
    check("cell m use lib2.m; cell lib2.m use lib1.m2;", "lib1.m2 1 1 1");
    check("cell m use lib2.m #(.P(3)); cell lib2.m use lib1.m2 #(.Q(4));", "lib1.m2 1 4 1");
    check("cell lib1.m use lib2.m; cell lib2.m use lib2.m2; cell lib2.m2 use #(.R(5));",
          "lib2.m2 1 1 5");

    // It ends at a cell that names itself, and before one that was passed.
    check("cell m use lib2.m; cell lib2.m use lib2.m #(.P(3));", "lib2.m 3 1 1");
    check("cell lib1.m use lib2.m; cell lib2.m use lib1.m;", "lib2.m 1 1 1",
          {diag::UnusedConfigCell});

    // An instance clause that names a cell isn't replaced.
    check("instance top.y use lib2.m; cell lib2.m use lib1.m2;", "lib2.m 1 1 1",
          {diag::UnusedConfigCell});

    // One with parameters only leaves the cell to the cell clauses.
    check("instance top.y use #(.P(7)); cell m use lib2.m; cell lib2.m use lib1.m2 #(.Q(4));",
          "lib1.m2 7 4 1");

    // A nested configuration ends it as well.
    checkBindings("config cfg; design top; default liblist lib1; cell mid use lib2.mid;"
                  "cell lib2.mid use sub:config; endconfig\n"
                  "config sub; design lib1.mid2; default liblist lib2; endconfig",
                  "module top; mid a(); endmodule",
                  {{"top.a", "lib1.mid2 1 1 1"}, {"top.a.q", "lib2.m 1 1 1"}});
    checkBindings("config cfg; design top; default liblist lib1; cell m use lib2.nosuch; endconfig",
                  "module top; m y(); endmodule", {}, {diag::UnknownModule, diag::UnknownModule});

    // The clauses behind the instance's rule, with the library of each one's cell.
    auto tree = SyntaxTree::fromText(R"(
config cfg; design top; cell m use m2; cell work.m2 use m3; endconfig
module m; endmodule
module m2; endmodule
module m3; endmodule
module top; m y(); endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg");
    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto& inst = compilation.getRoot().lookupName<InstanceSymbol>("top.y");
    CHECK(inst.getDefinition().name == "m3");
    REQUIRE(inst.configRule);
    REQUIRE(inst.configRule->sources.size() == 2);
    for (auto& source : inst.configRule->sources)
        CHECK(source.library == &inst.getDefinition().sourceLibrary);
}

TEST_CASE("An instance clause selects a bound instance by its path (33.4.1.3, 23.11) (SVMake K-3748)") {
    auto check = [](std::string_view rules, std::string_view design,
                    std::initializer_list<std::pair<std::string_view, std::string>> expected,
                    std::vector<DiagCode> codes = {}) {
        checkBindings("config cfg; design top; default liblist lib1; " + std::string(rules) +
                          " endconfig",
                      design, expected, codes);
    };
    const std::vector<DiagCode> unusedInstance{diag::UnusedConfigInstance};

    auto inst = "module top; mid2 a(); mid2 c(); bind top.a mid b(); endmodule"sv;
    check("instance top.a.b use lib2.mid #(.P(3)); instance top.a.b.q use #(.Q(4));", inst,
          {{"top.a.b", "lib2.mid 3 1 1"},
           {"top.a.b.q", "lib1.m 1 4 1"},
           {"top.a.q", "lib1.m 1 1 1"}});
    check("instance top.a.b liblist lib2;", inst,
          {{"top.a.b", "lib2.mid 1 1 1"}, {"top.a.b.q", "lib2.m 1 1 1"}});

    // Several clauses apply together, as without a bind (SVMake K-3752).
    check("cell mid liblist lib2; cell lib2.mid use #(.P(3)); instance top.a.b use #(.Q(4));", inst,
          {{"top.a.b", "lib2.mid 3 4 1"}, {"top.a.b.q", "lib2.m 1 1 1"}});

    // Each target of a module name has its own path, and each instance of the directive.
    auto byModule = "module top; mid2 a(); mid2 c(); bind mid2 m b(), e(); endmodule"sv;
    check("instance top.c.b use #(.P(3)); instance top.a.e use lib2.m2;", byModule,
          {{"top.a.b", "lib1.m 1 1 1"},
           {"top.c.b", "lib1.m 3 1 1"},
           {"top.a.e", "lib2.m2 1 1 1"},
           {"top.c.e", "lib1.m 1 1 1"}});

    // Without a library it is the one of the cell that the instance is bound into (33.4.1.6).
    check("instance top.a liblist lib2; instance top.a.b use mid2;", inst,
          {{"top.a", "lib2.mid2 1 1 1"}, {"top.a.b", "lib2.mid2 1 1 1"}});
    check("instance top.a liblist lib2; cell mid use mid2;", inst,
          {{"top.a.b", "lib2.mid2 1 1 1"}});

    // The clause gives the cell, so the name the instance is declared with isn't looked up.
    check("instance top.a.b use lib1.m2;", "module top; mid a(); bind a nosuch b(); endmodule",
          {{"top.a.b", "lib1.m2 1 1 1"}});

    // A clause for another place is unused, and no error whatever it says.
    check("instance top.x.b use lib2.nosuch;", inst, {{"top.a.b", "lib1.mid 1 1 1"}},
          unusedInstance);
    check("instance top.x.b use nolib.m;", byModule, {{"top.a.b", "lib1.m 1 1 1"}},
          unusedInstance);
    check("instance top.c.b use lib2.m2;", "module mh; m2 b(); endmodule\n"
          "module top; mid2 a(); mid2 c(); m2 z(); bind top.a mid b(); bind top.c m b(); endmodule",
          {{"top.a.b", "lib1.mid 1 1 1"}, {"top.c.b", "lib2.m2 1 1 1"}});

    // One that applies gives the errors it gives without a bind.
    check("instance top.a.b use lib2.nosuch;", inst, {}, {diag::UnknownModule});
    check("instance top.c.b use lib2.nosuch;", byModule, {}, {diag::UnknownModule});
    check("instance top.a.b use nolib.m;", inst, {}, {diag::UnknownLibrary});
    check("instance top.a.b use #(.X(3));", inst, {}, {diag::ParameterDoesNotExist});
    check("instance top.a.b liblist lib2;", "module mh; endmodule\n"
          "module top; mid2 a(); bind top.a mh b(); endmodule", {}, {diag::UnknownModule});
}

TEST_CASE("The paths of a bind's configuration start at its own root (23.11) (SVMake K-4776)") {
    // `sub` is used for both instances. The bind stands in one and its target in the other,
    // so the path in `sub` isn't that of the bound instance.
    auto design = R"(
module mu #(parameter int P = 1);
    mid x();
    if (P == 5) begin : g
        bind top.c.x m b();
    end
endmodule
module top; mu #(5) a(); mu c(); endmodule
)"sv;
    auto configs = [](std::string_view more, std::string_view rule) {
        return "config cfg; design top; default liblist lib1 work; "
               "instance top.a use sub:config; " +
               std::string(more) + " endconfig\nconfig sub; design mu; default liblist lib2; " +
               std::string(rule) + " endconfig";
    };
    const std::vector codes{diag::UpwardHierarchicalName, diag::UnusedConfigInstance};
    auto rule = "instance mu.x.b use #(.P(9));"sv;
    checkBindings(configs("instance top.c use sub:config;", rule), design,
                  {{"top.c.x.b", "lib2.m 1 1 1"}}, codes);
    checkBindings(configs("", rule), design, {{"top.c.x.b", "lib2.m 1 1 1"}}, codes);

    // Nor does the target's configuration say anything about it, but the bind's does.
    checkBindings(configs("instance top.c.x.b use #(.P(9)); ", "cell m use #(.Q(4));"), design,
                  {{"top.c.x.b", "lib2.m 1 4 1"}}, codes);

    // Each use of it binds below itself.
    checkBindings(configs("instance top.c use sub:config;", rule), R"(
module mu; mid x(); bind x m b(); endmodule
module top; mu a(); mu c(); endmodule
)", {{"top.a.x.b", "lib2.m 9 1 1"}, {"top.c.x.b", "lib2.m 9 1 1"}});

    // The design's own configuration has a root for each of its tops.
    checkBindings("config cfg; design top top2; default liblist lib1; "
                  "instance top2.a.b use #(.P(7)); instance top.a.e use #(.P(6)); endconfig",
                  "module top; mid a(); bind top2.a m b(); bind mid m e(); endmodule\n"
                  "module top2; mid a(); endmodule",
                  {{"top2.a.b", "lib1.m 7 1 1"},
                   {"top.a.e", "lib1.m 6 1 1"},
                   {"top2.a.e", "lib1.m 1 1 1"}},
                  {diag::UpwardHierarchicalName});
}

TEST_CASE("Binds that bring defparams under a configuration (23.11) (SVMake K-4780)") {
    auto check = [](std::string_view rules, std::string_view bound,
                    std::initializer_list<std::pair<std::string_view, std::string>> expected) {
        checkBindings("config cfg; design top; default liblist lib1 work; " + std::string(rules) +
                          " endconfig",
                      "module md; m q(); defparam q.Q = 27; endmodule\n"
                      "module hi; md q(); bind top.gc.c.q " +
                          std::string(bound) +
                          " x(); endmodule\n"
                          "module top; if (1) begin : gc hi c(); end bind top.gc.c.q md b2(); "
                          "endmodule",
                      expected, {diag::UpwardHierarchicalName});
    };

    check("", "md",
          {{"top.gc.c.q.q", "lib1.m 1 27 1"},
           {"top.gc.c.q.b2.q", "lib1.m 1 27 1"},
           {"top.gc.c.q.x.q", "lib1.m 1 27 1"}});

    // The clause gives the module with the defparam, by its path in the design.
    check("instance top.gc.c.q.x use work.md; instance top.gc.c.q.x.q use #(.P(4));", "m",
          {{"top.gc.c.q.q", "lib1.m 1 27 1"},
           {"top.gc.c.q.b2.q", "lib1.m 1 27 1"},
           {"top.gc.c.q.x.q", "lib1.m 4 27 1"}});
}

TEST_CASE("A nested configuration for a bound instance (33.4.2) (SVMake K-3748, K-4777)") {
    auto check = [](std::string_view rules, std::string_view sub,
                    std::initializer_list<std::pair<std::string_view, std::string>> expected,
                    std::vector<DiagCode> codes = {}) {
        checkBindings("config cfg; localparam S = 9; design top; default liblist lib1; " +
                          std::string(rules) +
                          " endconfig\nconfig sub; localparam S = 5; design lib1.mid; "
                          "default liblist lib1; " +
                          std::string(sub) + " endconfig",
                      "module top; mid2 a(); bind a mid b(); endmodule", expected, codes);
    };

    // The parameters of the use clause are read in the outer configuration (33.4.3).
    auto sub = "instance mid liblist lib2; instance mid.q use #(.Q(S));"sv;
    for (auto clause : {"instance top.a.b use work.sub #(.P(S)) :config;",
                        "cell mid use work.sub #(.P(S)) :config;"}) {
        check(clause, sub, {{"top.a.b", "lib1.mid 9 1 1"}, {"top.a.b.q", "lib2.m 1 5 1"}});
    }
    check("instance top.a.b use work.sub:config;", "instance mid use #(.P(S));",
          {{"top.a.b", "lib1.mid 5 1 1"}});

    // An instance clause can't reach into it, as without a bind.
    check("instance top.a.b use work.sub:config; instance top.a.b.q use #(.P(7));", "", {},
          {diag::ConfigInstanceUnderOtherConfig});
    check("cell mid use work.sub:config; instance top.a.b.q use #(.P(7));", "", {},
          {diag::ConfigInstanceUnderOtherConfig});
}

TEST_CASE("A clause that binds a program into an interface (23.11) (SVMake K-3748)") {
    auto design = R"(
program p #(parameter int P = 1); endprogram
interface j #(parameter int P = 1); endinterface
interface i #(parameter int P = 1); endinterface
module top; i a(); bind top.a )"s;
    auto check = [&](std::string_view cell, std::string_view rules, std::vector<DiagCode> codes) {
        checkBindings("config cfg; design top; default liblist work; " + std::string(rules) +
                          " endconfig",
                      design + std::string(cell) + " b(); endmodule", {}, codes);
    };
    check("p", "", {diag::BindIntoInterface});
    check("j", "instance top.a.b use p;", {diag::BindIntoInterface});
    check("p", "instance top.a.b use j;", {});
}

TEST_CASE("A nested configuration's rule on its own top is evaluated in it (SVMake K-3775)") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto check = [&](std::string_view sub, std::vector<DiagCode> codes, int p, int q,
                     std::string_view use = "sub:config") {
        CAPTURE(sub);
        auto cells = "module m #(parameter int P = 1, Q = 1); endmodule\n"
                     "module mid; m #(.P(5), .Q(5)) q(); endmodule\n";
        auto config = "config cfg; localparam S = 9; design top; default liblist lib1; "
                      "instance top.a use " +
                      std::string(use) + "; endconfig\nconfig sub; " + std::string(sub) +
                      " endconfig";

        CompilationOptions options;
        options.topModules.emplace("cfg");
        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(
            cells, SyntaxTree::getDefaultSourceManager(), "source", "", {}, lib1.get()));
        compilation.addSyntaxTree(
            SyntaxTree::fromText("module top; m #(.P(5), .Q(5)) a(); endmodule"));
        compilation.addSyntaxTree(SyntaxTree::fromText(config));

        std::vector<DiagCode> found;
        for (auto& diag : compilation.getAllDiagnostics())
            found.push_back(diag.code);
        CHECK(found == codes);

        auto& body = compilation.getRoot().lookupName<InstanceSymbol>("top.a").body;
        auto get = [&](std::string_view name) {
            return body.find<ParameterSymbol>(name).getValue().integer().as<int>().value();
        };
        CHECK(get("P") == p);
        CHECK(get("Q") == q);
    };

    // Both configurations declare S: the nested one's is taken.
    check("localparam S = 2; design lib1.m; default liblist lib1; instance m use #(.P(S));", {},
          2, 5);
    check("localparam S = 2; design lib1.m; default liblist lib1; cell m use #(.P(S));", {}, 2,
          5);

    // Only the nested configuration declares T.
    check("localparam T = 3; design lib1.m; default liblist lib1; instance m use #(.Q(T));", {},
          5, 3);

    // The use clause's own parameters are evaluated in the configuration of that clause.
    check("localparam S = 2; design lib1.m; default liblist lib1;", {}, 9, 5,
          "sub #(.P(S)):config");
}

TEST_CASE("The library list on a nested configuration's own top is inherited (SVMake K-3784)") {
    // 33.4.1.3, 33.4.1.5, 33.4.2: the list selected for a configuration's top cell is the one
    // the instances below it are searched with, whether the configuration is the design's or a
    // nested one.
    auto work = std::make_unique<SourceLibrary>("wk", 1);
    auto la = std::make_unique<SourceLibrary>("la", 2);
    auto lb = std::make_unique<SourceLibrary>("lb", 3);

    struct Found {
        std::string z, y;
        int p = 0;
        std::vector<DiagCode> codes;
    };
    auto run = [&](std::string_view cfg, std::string_view configs, std::string_view path) {
        auto leaves = "module m; l i(); endmodule\nmodule l; endmodule\n"s;
        CompilationOptions options;
        options.topModules.emplace(cfg);
        Compilation compilation(options);
        auto add = [&](const std::string& text, const SourceLibrary* lib) {
            compilation.addSyntaxTree(SyntaxTree::fromText(
                text, SyntaxTree::getDefaultSourceManager(), "source", "", {}, lib));
        };
        add("module top; zw z(); zw a[1:0](); endmodule\n"
            "module zw #(parameter int P = 1); m x(); yw y(); endmodule\n"
            "module yw; m x(); endmodule\n" +
                leaves,
            work.get());
        add(leaves, la.get());
        add(leaves, lb.get());
        compilation.addSyntaxTree(SyntaxTree::fromText(std::string(configs)));

        Found found;
        for (auto& diag : compilation.getAllDiagnostics())
            if (diag.code != diag::UnusedConfigCell)
                found.codes.push_back(diag.code);
        auto lib = [&](const std::string& p) {
            auto& leaf = compilation.getRoot().lookupName<InstanceSymbol>(p);
            return std::string(leaf.getDefinition().sourceLibrary.name);
        };
        found.z = lib(std::string(path) + ".x.i");
        found.y = lib(std::string(path) + ".y.x.i");
        found.p = compilation.getRoot()
                      .lookupName<InstanceSymbol>(path)
                      .body.find<ParameterSymbol>("P")
                      .getValue()
                      .integer()
                      .as<int>()
                      .value();
        return found;
    };
    auto check = [&](std::string_view outer, std::string_view sub, std::string_view path,
                     std::string_view z, std::string_view y, int p = 1) {
        CAPTURE(outer, sub, path);
        auto configs = "config cfg; design wk.top; default liblist wk; " + std::string(outer) +
                       " endconfig\nconfig sub; design wk.zw; default liblist wk; " +
                       std::string(sub) + " endconfig\n" +
                       "config in1; design wk.yw; default liblist wk; instance yw liblist lb wk; "
                       "endconfig\nconfig in2; design wk.yw; default liblist la wk; endconfig\n";
        auto found = run("cfg", configs, path);
        CHECK(found.codes.empty());
        CHECK(found.z == z);
        CHECK(found.y == y);
        CHECK(found.p == p);
    };

    auto nested = "instance top.z use work.sub:config;";
    check(nested, "", "top.z", "wk", "wk");
    check(nested, "instance zw liblist lb wk;", "top.z", "lb", "lb");
    check(nested, "cell zw liblist lb wk;", "top.z", "lb", "lb");
    // Both clauses: the instance clause's list (K-3746); an inner instance's own list wins.
    check(nested, "cell zw liblist la wk; instance zw liblist lb wk;", "top.z", "lb", "lb");
    check(nested, "instance zw liblist lb wk; instance zw.y liblist la wk;", "top.z", "lb", "la");
    // The list from one clause, the parameters from another.
    check(nested, "instance zw use #(.P(5)); cell zw liblist lb wk;", "top.z", "lb", "lb", 5);
    check(nested, "cell wk.zw use #(.P(7)); cell zw liblist lb wk;", "top.z", "lb", "lb", 7);
    // Reached by a cell clause, and in every element of an array.
    check("cell zw use work.sub:config;", "instance zw liblist lb wk;", "top.z", "lb", "lb");
    check("cell zw use work.sub:config;", "instance zw liblist lb wk;", "top.a[1]", "lb", "lb");
    // Two levels deep: each configuration's own list, else its own default.
    check(nested, "instance zw liblist la wk; instance zw.y use work.in1:config;", "top.z", "la", "lb");
    check(nested, "instance zw liblist lb wk; instance zw.y use work.in2:config;", "top.z", "lb", "la");

    // The design's own top combines its cell clauses in the same way.
    auto found = run("own",
                     "config own; design wk.zw; default liblist wk; cell wk.zw use #(.P(7)); "
                     "cell zw liblist lb wk; endconfig\n",
                     "zw");
    CHECK(found.codes.empty());
    CHECK(found.z == "lb");
    CHECK(found.p == 7);
}

TEST_CASE("Config cell overrides with param assignments") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    cell top use #(.A(1));
    cell f use #(.B(2));
endconfig

module f #(parameter int B);
endmodule

module top #(parameter int A);
    f foo();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto getParam = [&](std::string_view name) {
        auto& param = compilation.getRoot().lookupName<ParameterSymbol>(name);
        return param.getValue();
    };

    CHECK(getParam("top.A").integer() == 1);
    CHECK(getParam("top.foo.B").integer() == 2);
}

TEST_CASE("Config param overrides with nested config path") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    cell f use cfg2 : config;
endconfig

config cfg2;
    design f;
    cell f use #(.B(5));
endconfig

module f #(parameter int B);
endmodule

module top;
    f foo();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;

    auto getParam = [&](std::string_view name) {
        auto& param = compilation.getRoot().lookupName<ParameterSymbol>(name);
        return param.getValue();
    };

    CHECK(getParam("top.foo.B").integer() == 5);
}

TEST_CASE("Config cell overrides with specific target lib") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module qq;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    cell lib1.f use #(.A(4));
    cell lib1.f use baz;
    cell top liblist lib1;
endconfig

module baz #(parameter int A);
endmodule

module top;
    f foo();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree1);
    NO_COMPILATION_ERRORS;

    auto getParam = [&](std::string_view name) {
        auto& param = compilation.getRoot().lookupName<ParameterSymbol>(name);
        return param.getValue();
    };

    CHECK(getParam("top.foo.A").integer() == 4);
}

TEST_CASE("Config override top cell with specific target lib") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module qq #(parameter int A);
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
config cfg1;
    design lib1.qq;
    cell lib1.qq use #(.A(4));
    cell qq use #(.A(5));
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree1);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UnusedConfigCell);

    auto getParam = [&](std::string_view name) {
        auto& param = compilation.getRoot().lookupName<ParameterSymbol>(name);
        return param.getValue();
    };

    CHECK(getParam("qq.A").integer() == 4);
}

TEST_CASE("Config invalid top cell override rule") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top use foo;
endconfig

config cfg2;
    design top2;
    cell top2 use foo;
endconfig

module top;
endmodule

module top2;
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");
    options.topModules.emplace("cfg2");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::ConfigOverrideTop);
    CHECK(diags[1].code == diag::ConfigOverrideTop);
}

TEST_CASE("Duplicate config blocks") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top use foo;
endconfig

config cfg1;
    design top;
endconfig
)");

    Compilation compilation;
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::Redefinition);
}

TEST_CASE("Config instance path underneath a hierarchical config error") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    cell f use cfg2 : config;
    instance top.foo.q use l;
endconfig

config cfg2;
    design bar;
endconfig

module bar;
endmodule

module top;
    f foo();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ConfigInstanceUnderOtherConfig);
}

TEST_CASE("Multiple tops with same name error") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
endconfig

config cfg2;
    design top;
endconfig

module top;
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");
    options.topModules.emplace("cfg2");
    options.topModules.emplace("top");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::MultipleTopDupName);
    CHECK(diags[1].code == diag::MultipleTopDupName);
}

TEST_CASE("Displaying library binding info") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module foo;
    localparam string S = $sformatf("%L");
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.foo use lib1.foo;
endconfig

module top;
    f foo();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;

    auto& param = compilation.getRoot().lookupName<ParameterSymbol>("top.foo.S");
    CHECK(param.getValue().str() == "lib1.foo");
}

TEST_CASE("Config params target primitives") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.foo use p1;
    cell bar use p2;
    cell bar use #(.A(1));
    instance top.foo use #(.B(1));
endconfig

primitive p1 (output c, input a, b);
    table 00:0; endtable
endprimitive

primitive p2 (output c, input a, b);
    table 00:0; endtable
endprimitive

module top;
    wire a, b, c;
    f foo(c, a, b);
    bar bar(c, a, b);
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::ConfigParamsForPrimitive);
    CHECK(diags[1].code == diag::ConfigParamsForPrimitive);
}

TEST_CASE("Invalid top module with unknown library") {
    auto tree = SyntaxTree::fromText(R"(
module top;
endmodule
)");

    CompilationOptions options;
    options.topModules.emplace("nolib.foo");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InvalidTopModule);
}

TEST_CASE("Config liblist omits library of instantiated cell") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);

    auto tree1 = SyntaxTree::fromText(R"(
module leaf;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
module top;
    leaf u();
endmodule

config cfg;
    design top;
    default liblist work;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::UnknownModule);
    REQUIRE(diags[0].notes.size() == 1);
    CHECK(diags[0].notes[0].code == diag::NoteDefInUnsearchedLib);
    CHECK(report(diags).find("'leaf' is defined in library 'lib1'") != std::string::npos);
}

TEST_CASE("Config target multiple primitives") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.b1 use p1;
    instance top.b2 use p1;
endconfig

primitive p1 (output c, input a, b);
    table 00:0; endtable
endprimitive

module top;
    wire a, b, c;
    bar b1(c, a, b), b2(c, a, b);
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Config prim instance with module override") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    cell foo use m;
    instance top.b2 use m;
endconfig

module m #(parameter int A);
endmodule

module top;
    foo (supply0, pull1) b1();
    baz #3 b2(), b3();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");
    options.flags |= CompilationFlags::AllowBareValParamAssignment;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::InstanceWithStrength);
    CHECK(diags[1].code == diag::UnknownPrimitive);
}

TEST_CASE("Config target multiple primitives with explicit primitive syntax") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.b1 use p1;
    instance top.b2 use p1;
endconfig

primitive p1 (output c, input a, b);
    table 00:0; endtable
endprimitive

module top;
    wire a, b, c;
    bar (supply0, pull1) b1(c, a, b), b2(c, a, b);
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Configs with binds") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto tree1 = SyntaxTree::fromText(R"(
module mod;
endmodule

module baz #(parameter int A);
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib1.get());

    auto tree2 = SyntaxTree::fromText(R"(
module foo;
    m m2();
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source", "", {},
                                      lib2.get());

    auto tree3 = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.m1 liblist lib1;
    cell next liblist work lib2;
    cell baz liblist lib1;
    cell baz use #(.A(1));
endconfig

module m;
    localparam int J = 9;
endmodule

module next;
    bind top.m1 foo f1();
    bind top.m1 baz baz1();
endmodule

module top;
    mod m1();
    next n1();
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree3);
    compilation.addSyntaxTree(tree2);
    NO_COMPILATION_ERRORS;

    auto& param = compilation.getRoot().lookupName<ParameterSymbol>("top.m1.f1.m2.J");
    CHECK(param.getValue().integer() == 9);
}

TEST_CASE("Configs with libraries and interconnect busses example") {
    auto realLib = std::make_unique<SourceLibrary>("realLib", 1);
    auto logicLib = std::make_unique<SourceLibrary>("logicLib", 2);

    auto cfgs = SyntaxTree::fromText(R"(
config cfgReal;
    design logicLib.top;
    default liblist realLib logicLib;
endconfig

config cfgLogic;
    design logicLib.top;
    default liblist logicLib realLib;
endconfig
)");

    auto topSv = SyntaxTree::fromText(R"(
module top();
    logic rst;
    interconnect aBus[0:3][0:1];
    logic [0:3] dBus;
    driver driverArray[0:3](aBus);
    cmp cmpArray[0:3](aBus,rst,dBus);
endmodule : top
)",
                                      SyntaxTree::getDefaultSourceManager(), "top.sv", "", {},
                                      logicLib.get());

    auto netsPkg = SyntaxTree::fromText(R"(
package NetsPkg;
    nettype real realNet;
endpackage : NetsPkg
)");

    auto driverSvr = SyntaxTree::fromText(R"(
module driver
    import NetsPkg::*;
    #(parameter int delay = 30,
                int iterations = 256)
    (output realNet out[0:1]);
    timeunit 1ns / 1ps;
    real outR[1:0];
    assign out = outR;
    initial begin
        outR[0] = 0.0;
        outR[1] = 3.3;
        for (int i = 0; i < iterations; i++) begin
            #delay outR[0] += 0.2;
            outR[1] -= 0.2;
        end
    end
endmodule : driver
)",
                                          SyntaxTree::getDefaultSourceManager(), "driver.svr", "",
                                          {}, realLib.get());

    auto driverSv = SyntaxTree::fromText(R"(
module driver #(parameter int delay = 30,
                          int iterations = 256)
               (output wire logic out[0:1]);
    timeunit 1ns / 1ps;
    logic [0:1] outvar;

    assign out[0] = outvar[0];
    assign out[1] = outvar[1];

    initial begin
        outvar = '0;
        for (int i = 0; i < iterations; i++)
            #delay outvar++;
    end
endmodule : driver
)",
                                         SyntaxTree::getDefaultSourceManager(), "driver.sv", "", {},
                                         logicLib.get());

    auto cmpSvr = SyntaxTree::fromText(R"(
module cmp
    import NetsPkg::*;
    #(parameter real hyst = 0.65)
    (input realNet inA[0:1],
     input logic rst,
     output logic out);
    timeunit 1ns / 1ps;
    real updatePeriod = 100.0;

    initial out = 1'b0;

    always #updatePeriod begin
        if (rst) out <= 1'b0;
        else if (inA[0] > inA[1]) out <= 1'b1;
        else if (inA[0] < inA[1] - hyst) out <= 1'b0;
    end
endmodule : cmp
)",
                                       SyntaxTree::getDefaultSourceManager(), "cmp.svr", "", {},
                                       realLib.get());

    auto cmpSv = SyntaxTree::fromText(R"(
module cmp #(parameter real hyst = 0.65)
            (input wire logic inA[0:1],
             input logic rst,
             output logic out);

    initial out = 1'b0;

    always @(inA[0], inA[1], rst) begin
        if (rst) out <= 1'b0;
        else if (inA[0] & ~inA[1]) out <= 1'b1;
        else out <= 1'b0;
    end
endmodule : cmp
)",
                                      SyntaxTree::getDefaultSourceManager(), "cmp.sv", "", {},
                                      logicLib.get());

    for (auto cfgName : {"cfgReal", "cfgLogic"}) {
        CompilationOptions options;
        options.topModules.emplace(cfgName);
        options.defaultTimeScale = TimeScale::fromString("1ns/1ns");

        Compilation compilation(options);
        compilation.addSyntaxTree(cfgs);
        compilation.addSyntaxTree(topSv);
        compilation.addSyntaxTree(netsPkg);
        compilation.addSyntaxTree(driverSvr);
        compilation.addSyntaxTree(driverSv);
        compilation.addSyntaxTree(cmpSvr);
        compilation.addSyntaxTree(cmpSv);
        NO_COMPILATION_ERRORS;
    }
}

TEST_CASE("Configs with virtual interfaces") {
    // None of these configs change anything inside the interface instances,
    // so all of the virtual interface assignments are fine.
    auto tree = SyntaxTree::fromText(R"(
interface inner #(parameter int W = 1);
    logic [W-1:0] b;
endinterface

interface ifc #(parameter int P = 1);
    inner n();
endinterface

module sib #(parameter int X = 1);
endmodule

module sub #(parameter int X = 1);
    ifc i();
    virtual ifc v = i;
endmodule

module top;
    ifc i1();
    ifc i2();
    virtual ifc v1 = i1;
    virtual ifc #(4) v2 = i2;
    sib s();
    sub u();
endmodule

config cfg;
    design top;
    default liblist work;
    instance top.i2 use #(.P(4));
    instance top.s use #(.X(2));
    instance top.u use #(.X(3));
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    NO_COMPILATION_ERRORS;
}

TEST_CASE("Configs that change instances inside virtual interfaces") {
    auto tree = SyntaxTree::fromText(R"(
interface inner #(parameter int W = 1);
    logic [W-1:0] b;
endinterface

interface inner2;
    logic [7:0] b;
endinterface

interface leaf;
endinterface

interface leaf2;
endinterface

interface ifc;
    inner n();
endinterface

interface deep;
    ifc f();
endinterface

interface other;
    leaf l();
endinterface

module sub;
    ifc i();
    virtual ifc v = i;
endmodule

module top;
    ifc i1();
    ifc i2();
    ifc i3();
    deep d();
    other o();
    sub u();
    virtual ifc v1 = i1;
    virtual ifc v2 = i2;
    virtual ifc v3 = i3;
    virtual deep v4 = d;
    virtual other v5 = o;
endmodule

config cfg_sub;
    design sub;
    instance sub.i.n use #(.W(2));
endconfig

config cfg;
    design top;
    default liblist work;
    instance top.i2.n use #(.W(4));
    instance top.i3.n use inner2;
    instance top.d.f.n use #(.W(8));
    instance top.u use cfg_sub;
    cell leaf use leaf2;
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    for (auto& diag : diags)
        CHECK(diag.code == diag::VirtualIfaceConfigRule);

    // The flag that allows defparam targets also allows these.
    options.flags |= CompilationFlags::AllowVirtualIfaceWithOverride;
    Compilation compilation2(options);
    compilation2.addSyntaxTree(tree);
    CHECK(compilation2.getAllDiagnostics().empty());
}

TEST_CASE("Config cell rules don't apply to virtual interface types") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.i use J;
    cell I use J;
endconfig

interface I;
endinterface

interface J;
endinterface

module top;
    I i();
    virtual I vi = i;
endmodule
)");
    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::UnusedConfigCell);
    CHECK(diags[1].code == diag::BadAssignment);
}

TEST_CASE("Configs with instance caching") {
    auto tree = SyntaxTree::fromText(R"(
config cfg1;
    design top;
    instance top.i2.j.k use L#(.b(3));
endconfig

module I;
    J j();
endmodule

module J;
    K k();
endmodule

module K;
endmodule

module L #(parameter int b);
    if (b == 3) begin : blk
        $warning("b is 3");
    end
endmodule

module top;
    I i1();
    I i2();
endmodule
)");

    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::WarningTask);
}

TEST_CASE("Config cell override keeps subtree active for defparams") {
    auto tree = SyntaxTree::fromText(R"(
module leaf #(parameter int p = 0);
    if (p) begin : blk
        $info("Hello");
    end
endmodule

module b_alt;
    leaf l();
    defparam l.p = 1;
endmodule

module b;
endmodule

module a;
    b b1();
endmodule

module top;
    a a1();
endmodule

config cfg1;
    design top;
    cell b use b_alt;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("Config instance override keeps subtree active for defparams") {
    auto tree = SyntaxTree::fromText(R"(
module leaf #(parameter int p = 0);
    if (p) begin : blk
        $info("Hello");
    end
endmodule

module b_alt;
    leaf l();
    defparam l.p = 1;
endmodule

module b;
endmodule

module a;
    b b1();
endmodule

module top;
    a a1();
endmodule

config cfg1;
    design top;
    instance top.a1.b1 use b_alt;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::InfoTask);
}

TEST_CASE("Config library-specific cell rules without a use cell") {
    auto tree = SyntaxTree::fromText(R"(
module leaf #(parameter int P = 0);
endmodule

module sub;
endmodule

module top;
    leaf l();
    sub s();
endmodule

config cfg1;
    design top;
    cell work.leaf use #(.P(5));
    cell work.sub liblist work;
endconfig
)");

    CompilationOptions options;
    options.topModules.emplace("cfg1");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::ConfigSpecificCellLiblist);

    auto& p = compilation.getRoot().lookupName<ParameterSymbol>("top.l.P");
    CHECK(p.getValue().integer() == 5);
}

TEST_CASE("Config instance path with generate loop select") {
    auto tree = SyntaxTree::fromText(R"(
module leaf; endmodule
module alt; endmodule
module top;
    for (genvar i = 0; i < 2; i++) begin : g
        leaf u ();
    end
endmodule

config cfg;
    localparam int N = 1;
    design top;
    instance top.g[N].u use alt;
    instance top.g[5].u use alt;
    instance top.g[0:1].u use alt;
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 5);
    CHECK(diags[0].code == diag::NonstandardConfigInstanceSelect);
    CHECK(diags[1].code == diag::UnusedConfigInstance);
    CHECK(diags[2].code == diag::NonstandardConfigInstanceSelect);
    CHECK(diags[3].code == diag::NonstandardConfigInstanceSelect);
    CHECK(diags[4].code == diag::ConfigInstanceRangeSelect);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<InstanceSymbol>("top.g[0].u").getDefinition().name == "leaf");
    CHECK(root.lookupName<InstanceSymbol>("top.g[1].u").getDefinition().name == "alt");
}

TEST_CASE("Same-named packages in different libraries") {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 1);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 2);

    auto tree1 = SyntaxTree::fromText(R"(
package p;
    localparam int X = 1;
endpackage

module mod1;
    import p::*;
    localparam int V = X;
    localparam int W = p::X;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source1", "", {},
                                      lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
package p;
    localparam int X = 2;
endpackage

package q;
    import p::X;
    localparam int Y = X;
endpackage

module mod2;
    import p::X;
    localparam int V = X;
    localparam int W = q::Y;
endmodule
)",
                                      SyntaxTree::getDefaultSourceManager(), "source2", "", {},
                                      lib2.get());
    auto tree3 = SyntaxTree::fromText(R"(
package p;
    localparam int X = 3;
endpackage
)",
                                      SyntaxTree::getDefaultSourceManager(), "source3", "", {},
                                      lib2.get());
    auto tree4 = SyntaxTree::fromText(R"(
module top;
    mod1 m1();
    mod2 m2();
    localparam int V = p::X;
endmodule
)");

    CompilationOptions options;
    options.topModules.emplace("top");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);
    compilation.addSyntaxTree(tree3);
    compilation.addSyntaxTree(tree4);

    // Only the duplicate within lib2 is an error. The reference in top, whose library has
    // no such package, could mean either of the two, so it gets a warning that names both.
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 2);
    CHECK(diags[0].code == diag::DuplicateDefinition);
    CHECK(diags[1].code == diag::AmbiguousPackage);
    CHECK(diags[1].notes.size() == 2);

    // Each module sees the package from its own library, and the last definition
    // within a library wins. Others get the one from the highest priority library.
    auto& root = compilation.getRoot();
    auto getValue = [&](std::string_view name) {
        return root.lookupName<ParameterSymbol>(name).getValue().integer().as<int>();
    };
    CHECK(getValue("top.m1.V") == 1);
    CHECK(getValue("top.m1.W") == 1);
    CHECK(getValue("top.m2.V") == 3);
    CHECK(getValue("top.m2.W") == 3);
    CHECK(getValue("top.V") == 1);
}

TEST_CASE("Config parameter overrides cannot call user functions") {
    auto tree = SyntaxTree::fromText(R"(
package pk;
    function automatic int f(int x);
        return x + 1;
    endfunction
endpackage

module adder #(parameter W = 8) ();
endmodule

module top;
    function automatic int tf(int x);
        return x * 2;
    endfunction
    adder a1 ();
    adder a2 ();
    adder a3 ();
    adder a4 ();
endmodule

config cfg;
    localparam int L = 5;
    design top;
    instance top.a1 use #(.W(pk::f(3)));
    instance top.a2 use #(.W(top.tf(3)));
    instance top.a3 use #(.W($clog2(300)));
    instance top.a4 use #(.W(L));
endconfig
)");
    CompilationOptions options;
    options.topModules.emplace("cfg");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);

    auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
    REQUIRE(diags.size() == 2);
    for (auto& diag : diags)
        CHECK(diag.code == diag::ConstEvalConfigParamFunction);

    auto& root = compilation.getRoot();
    CHECK(root.lookupName<ParameterSymbol>("top.a3.W").getValue().integer() == 9);
    CHECK(root.lookupName<ParameterSymbol>("top.a4.W").getValue().integer() == 5);
}

// SVMake FRONT-D065 (K-1521): IEEE 1800-2023 33.3.1 -- "If multiple cells with the same name map
// to the same library, then the last cell encountered shall be written to the library ... a
// warning shall be issued." A library map's library takes the last definition, with a warning;
// a library no map declares keeps the 3.13 a) error.
namespace {

struct DupCellRun {
    std::unique_ptr<Driver> driver;
    std::unique_ptr<Compilation> compilation;
    bool reportOk = false;

    explicit DupCellRun(std::string_view argsTail) {
        driver = std::make_unique<Driver>();
        driver->addStandardArgs();
        auto args = fmt::format("testfoo {}", fmt::format(fmt::runtime(argsTail),
                                                         findTestDir() + "dupcell/"));
        CHECK(driver->parseCommandLine(args));
        CHECK(driver->processOptions());
        CHECK(driver->parseAllSources());
        compilation = driver->createCompilation();
        driver->reportCompilation(*compilation, false);
        reportOk = driver->reportDiagnostics(false);
    }

    std::vector<DiagCode> codes() const {
        std::vector<DiagCode> result;
        for (auto& d : compilation->getAllDiagnostics())
            result.push_back(d.code);
        return result;
    }

    std::string fileOf(std::string_view instPath) const {
        auto& inst = compilation->getRoot().lookupName<InstanceSymbol>(instPath);
        auto name = compilation->getSourceManager()->getFileName(
            inst.getDefinition().location);
        return std::string(std::filesystem::path(std::string(name)).filename().string());
    }
};

} // namespace

TEST_CASE("Duplicate cell in a library map's library: the last wins, with a warning (33.3.1)") {
    auto guard = OS::captureOutput();
    DupCellRun run("--libmap \"{0}one.map\" --top tb");
    CHECK(run.reportOk);
    auto codes = run.codes();
    REQUIRE(codes.size() == 1);
    CHECK(codes[0] == diag::DuplicateLibraryCell);
    CHECK(run.driver->diagEngine.getSeverity(diag::DuplicateLibraryCell, {}) ==
          DiagnosticSeverity::Warning);
    CHECK(run.fileOf("tb.h") == "second.sv");
}

TEST_CASE("Duplicate cell in a library map's library ignores --allow-lib-module-redef (33.3.1)") {
    auto guard = OS::captureOutput();
    DupCellRun run("--libmap \"{0}one.map\" --top tb --allow-lib-module-redef");
    CHECK(run.reportOk);
    auto codes = run.codes();
    REQUIRE(codes.size() == 1);
    CHECK(codes[0] == diag::DuplicateLibraryCell);
    CHECK(run.fileOf("tb.h") == "second.sv");
}

TEST_CASE("Duplicate cell across two library maps declaring one library (33.3.1)") {
    auto guard = OS::captureOutput();
    DupCellRun run("--libmap \"{0}a.map\" --libmap \"{0}b.map\" --top a_tb");
    CHECK(run.reportOk);
    auto codes = run.codes();
    REQUIRE(codes.size() == 1);
    CHECK(codes[0] == diag::DuplicateLibraryCell);
    CHECK(run.fileOf("a_tb.h") == "helper.sv");
    auto& inst = run.compilation->getRoot().lookupName<InstanceSymbol>("a_tb.h");
    auto name = std::string(
        run.compilation->getSourceManager()->getFileName(inst.getDefinition().location));
    CHECK(name.find("/b/helper.sv") != std::string::npos);
}

TEST_CASE("Duplicate module with no library map stays an error (3.13 a)") {
    auto guard = OS::captureOutput();
    DupCellRun run("\"{0}first.sv\" \"{0}second.sv\" \"{0}tb.sv\" --top tb");
    CHECK_FALSE(run.reportOk);
    auto codes = run.codes();
    REQUIRE(codes.size() == 1);
    CHECK(codes[0] == diag::DuplicateDefinition);
}

TEST_CASE("Cells of different kinds in a library map's library: the last wins (33.3.1)") {
    // A library holds one cell of a name (33.2.1), of whatever kind: the last one encountered,
    // with a warning (SVMake K-1554).
    for (auto args : {"--libmap \"{0}kinds.map\" --top tb",
                      "--libmap \"{0}kinds.map\" --top tb --allow-lib-module-redef"}) {
        auto guard = OS::captureOutput();
        INFO(args);
        DupCellRun run(args);
        CHECK(run.reportOk);
        auto codes = run.codes();
        REQUIRE(codes.size() == 1);
        CHECK(codes[0] == diag::DuplicateLibraryCell);
        CHECK(run.fileOf("tb.h") == "iface.sv");
    }
}

namespace {

// Compiles each text as one file of a library that a library map declares, in this order.
struct MapLibraryRun {
    SourceLibrary lib{"cells", 0};
    std::unique_ptr<Compilation> compilation;

    explicit MapLibraryRun(std::span<const std::string_view> files, bool isDefault = true,
                           std::string_view top = "") {
        lib.fromLibraryMap = true;
        lib.isDefault = isDefault;

        CompilationOptions options;
        if (!top.empty())
            options.topModules.emplace(top);
        compilation = std::make_unique<Compilation>(options, isDefault ? &lib : nullptr);
        for (auto file : files) {
            auto tree = SyntaxTree::fromText(file, SyntaxTree::getDefaultSourceManager(), "source",
                                             "", {}, &lib);
            compilation->addSyntaxTree(tree);
        }
    }

    size_t count(DiagCode code) const {
        size_t result = 0;
        for (auto& diag : compilation->getAllDiagnostics())
            result += diag.code == code ? 1 : 0;
        return result;
    }

    size_t errors() const {
        size_t result = 0;
        for (auto& diag : compilation->getAllDiagnostics())
            result += diag.isError() ? 1 : 0;
        return result;
    }

    std::string tops() const {
        std::string result;
        for (auto inst : compilation->getRoot().topInstances)
            result += std::string(inst->name) + " ";
        return result;
    }
};

} // namespace

TEST_CASE("SVMake K-1554: a replaced cell is no top and its body is not checked") {
    const std::string_view top = "module top; endmodule";
    const std::string_view shadowed = "module c; initial nosuch = 1; endmodule";
    const std::string_view winners[] = {
        "interface c; endinterface",
        "module c #(parameter P); endmodule",
        "primitive c(output o, input i); table 0 : 1; 1 : 0; endtable endprimitive",
    };

    for (auto winner : winners) {
        INFO(winner);
        std::string_view files[] = {shadowed, winner, top};

        // Found as a top by itself, and as code that nothing uses.
        MapLibraryRun open(files);
        CHECK(open.tops() == "top ");
        CHECK(open.errors() == 0);
        CHECK(open.count(diag::DuplicateLibraryCell) == 1);

        MapLibraryRun named(files, true, "top");
        CHECK(named.tops() == "top ");
        CHECK(named.errors() == 0);

        // The name asked for as the top is the later cell, which cannot be one.
        MapLibraryRun asked(files, true, "c");
        CHECK(asked.tops() == "");
        CHECK(asked.count(diag::InvalidTopModule) == 1);
        CHECK(asked.count(diag::UndeclaredIdentifier) == 0);

        // The same with the library named and from the design statement of a configuration.
        MapLibraryRun lib(files, false, "cells.c");
        CHECK(lib.tops() == "");
        CHECK(lib.count(diag::InvalidTopModule) == 1);

        std::string_view withConfig[] = {shadowed, winner, "config cfg; design c; endconfig"};
        MapLibraryRun config(withConfig, true, "cfg");
        CHECK(config.errors() > 0);
        CHECK(config.count(diag::UndeclaredIdentifier) == 0);
    }

    // The cell the library holds is checked like any other.
    std::string_view files[] = {"interface c; endinterface", shadowed, top};
    MapLibraryRun last(files);
    CHECK(last.tops() == "c top ");
    CHECK(last.count(diag::UndeclaredIdentifier) == 1);
}

TEST_CASE("SVMake K-1554: a cell that is not found is noted where its library holds it") {
    // The configuration does not search the library "other", which holds one cell c: the last.
    SourceLibrary other("other", 1), work("work", 0);
    other.fromLibraryMap = true;
    work.fromLibraryMap = work.isDefault = true;

    CompilationOptions options;
    options.topModules.emplace("cfg");
    Compilation compilation(options, &work);
    auto add = [&](std::string_view text, SourceLibrary& lib) {
        compilation.addSyntaxTree(SyntaxTree::fromText(
            text, SyntaxTree::getDefaultSourceManager(), "source", "", {}, &lib));
    };
    add("module c; endmodule", other);
    add("\n\ninterface c; endinterface", other);
    add("module top; c u(); endmodule\n"
        "config cfg; design top; default liblist work; endconfig",
        work);

    size_t found = 0;
    for (auto& diag : compilation.getAllDiagnostics()) {
        if (diag.code != diag::UnknownModule)
            continue;
        found++;
        REQUIRE(diag.notes.size() == 1);
        CHECK(diag.notes[0].code == diag::NoteDefInUnsearchedLib);
        CHECK(compilation.getSourceManager()->getLineNumber(diag.notes[0].location) == 3);
    }
    CHECK(found == 1);
}

TEST_CASE("SVMake K-5103: what only a replaced cell instantiates can be a top") {
    const std::string_view leaf = "module leaf; endmodule";
    std::string_view files[] = {"module x; leaf l(); endmodule", "module x; endmodule", leaf};
    CHECK(MapLibraryRun(files).tops() == "leaf x ");

    // The same as if the replaced cell were not there; and the later cell counts.
    std::string_view without[] = {files[1], leaf};
    CHECK(MapLibraryRun(without).tops() == "leaf x ");
    std::string_view later[] = {files[1], files[0], leaf};
    CHECK(MapLibraryRun(later).tops() == "x ");

    // A nested module and a bind in the replaced cell go with it. Other modules still count, and a
    // directive outside of a module.
    std::string_view nested[] = {"module x; module i; leaf l(); endmodule endmodule", files[1], leaf};
    CHECK(MapLibraryRun(nested).tops() == "leaf x ");
    std::string_view other[] = {files[0], files[1], leaf, "module y; leaf l(); endmodule"};
    CHECK(MapLibraryRun(other).tops() == "x y ");
    // With a bare parameter value it looks like a primitive.
    const std::string_view leafP = "module leaf #(int P = 0); endmodule";
    std::string_view bare[] = {"module x; leaf #1 l(); endmodule", files[1], leafP};
    CHECK(MapLibraryRun(bare).tops() == "leaf x ");
    std::string_view otherBare[] = {files[0], files[1], leafP, "module y; leaf #1 l(); endmodule"};
    CHECK(MapLibraryRun(otherBare).tops() == "x y ");
    std::string_view bind[] = {files[0], files[1], leaf, "bind x leaf b();"};
    CHECK(MapLibraryRun(bind).tops() == "x ");

    // Without a library map the duplicate is an error, and the last definition is the one used.
    auto plainTops = [](std::initializer_list<std::string_view> texts) {
        Compilation compilation;
        for (auto text : texts)
            compilation.addSyntaxTree(SyntaxTree::fromText(text));
        std::string result;
        for (auto top : compilation.getRoot().topInstances)
            result.append(top->name).append(" ");
        return result;
    };
    CHECK(plainTops({files[0], files[1], leaf}) == "leaf x ");
    CHECK(plainTops({files[0], files[0], files[1], leaf}) == "leaf x ");
    CHECK(plainTops({files[1], files[0], leaf}) == "x ");

    // A cell of another library replaces nothing.
    SourceLibrary libA{"la", 1}, libB{"lb", 2};
    Compilation two;
    for (auto [text, lib] : {std::pair{files[1], &libA}, std::pair{files[0], &libB}}) {
        two.addSyntaxTree(SyntaxTree::fromText(text, SyntaxTree::getDefaultSourceManager(),
                                               "source", "", {}, lib));
    }
    two.addSyntaxTree(SyntaxTree::fromText("module leaf; endmodule module y; endmodule"));
    REQUIRE(two.getRoot().topInstances.size() == 1);
    CHECK(two.getRoot().topInstances[0]->name == "y");
}

TEST_CASE("SVMake K-1554: the time scale of a replaced cell counts for nothing") {
    std::string_view without[] = {"module c; endmodule",
                                  "module c; timeunit 1ns; timeprecision 1ns; endmodule",
                                  "module top; timeunit 1ns; timeprecision 1ns; endmodule"};
    MapLibraryRun first(without);
    CHECK(first.count(diag::MissingTimeScale) == 0);

    std::string_view with[] = {"module c; timeunit 1ps; timeprecision 1fs; endmodule",
                               "module c; endmodule", "module top; endmodule"};
    MapLibraryRun second(with);
    CHECK(second.count(diag::MissingTimeScale) == 0);
    CHECK(second.compilation->getSimulationTimeUnit() == TimeScale().precision);

    std::string_view mixed[] = {"module c; endmodule", "module c; endmodule",
                                "module top; timeunit 1ns; endmodule"};
    MapLibraryRun third(mixed);
    CHECK(third.count(diag::MissingTimeScale) == 1);
}

TEST_CASE("Duplicate cells under one wildcard file spec: the lexically last wins (33.3.1)") {
    // "The last cell encountered" inside one wildcard file specification is the expansion's
    // order, which is sorted lexically: directory iteration order differs between file systems
    // (SVMake FRONT-D065 closing review MEDIUM-1). The files are created in an order unlike
    // their lexical one, so creation order (tmpfs) cannot pass this by chance either.
    auto guard = OS::captureOutput();

    std::error_code ec;
    auto root = fs::temp_directory_path(ec);
    REQUIRE(!ec);
    root /= fmt::format("slang-dupcell-glob-{}", OS::getpid());
    fs::remove_all(root, ec);
    fs::create_directories(root / "src", ec);
    REQUIRE(!ec);
    ScopeGuard cleanup([&] { fs::remove_all(root, ec); });

    auto writeFile = [](const fs::path& path, std::string_view text) {
        std::ofstream out(path);
        REQUIRE(out.good());
        out << text;
    };

    const char* names[] = {"h_m", "h_z", "h_c", "h_x", "h_a", "h_w", "h_e", "h_y", "h_b", "h_d"};
    for (auto name : names)
        writeFile(root / "src" / (std::string(name) + ".sv"), "module helper; endmodule\n");
    writeFile(root / "src" / "tb.sv", "module tb; helper h(); endmodule\n");
    writeFile(root / "lib.map", "library work \"src/*.sv\";\n");

    DupCellRun run(fmt::format("--libmap \"{}\" --top tb", getU8Str(root / "lib.map")));
    CHECK(run.reportOk);
    auto codes = run.codes();
    CHECK(codes.size() == 9);
    CHECK(std::ranges::count(codes, diag::DuplicateLibraryCell) == (std::ptrdiff_t)codes.size());
    CHECK(run.fileOf("tb.h") == "h_z.sv");
}

TEST_CASE("Duplicate primitive in a library map's library: the last wins, with a warning (33.3.1)") {
    auto guard = OS::captureOutput();
    DupCellRun run("--libmap \"{0}udps.map\" --top ut");
    CHECK(run.reportOk);
    auto codes = run.codes();
    REQUIRE(codes.size() == 1);
    CHECK(codes[0] == diag::DuplicateLibraryCell);
    // udp1.sv is a buffer and udp2.sv an inverter: the instance binds the second.
    auto& inst = run.compilation->getRoot().lookupName<PrimitiveInstanceSymbol>("ut.u");
    auto name = std::string(
        run.compilation->getSourceManager()->getFileName(inst.primitiveType.location));
    CHECK(std::filesystem::path(name).filename().string() == "udp2.sv");
}

// SVMake FIELD-d / FIELD-d2 (field report 0005, probe round 18): a virtual interface assignment
// in a config-elaborated design. A configuration does not restrict it (IEEE 1800-2023 25.9
// restricts only the defparam; clause 33 names nothing) and the virtual interface sees the
// instance's configured hierarchy: a virtual interface type's body is bound under the design's
// configuration. Refused by name: a rule that overrides parameters or rebinds to another cell on
// an instance nested in it (VirtualIfaceConfigRule), and a nested binding that differs from the
// virtual body's (VirtualIfaceConfigNested).
namespace {

struct VifConfigResult {
    size_t total = 0;
    size_t rule = 0;
    size_t nested = 0;
    size_t nestedBindingNotes = 0; // NoteVirtualIfaceConfigNested (R2b)
    size_t other = 0;              // anything that is not a VirtualIface* diagnostic
    std::vector<SourceRange> ruleNotes;
    std::vector<DiagCode> otherCodes;
};

VifConfigResult countVifDiags(const Diagnostics& diags) {
    VifConfigResult result;
    result.total = diags.size();
    for (auto& diag : diags) {
        if (diag.code == diag::VirtualIfaceConfigRule) {
            result.rule++;
            for (auto& note : diag.notes) {
                if (note.code == diag::NoteConfigRule && !note.ranges.empty())
                    result.ruleNotes.push_back(note.ranges[0]);
            }
        }
        else if (diag.code == diag::VirtualIfaceConfigNested) {
            result.nested++;
            for (auto& note : diag.notes) {
                if (note.code == diag::NoteVirtualIfaceConfigNested)
                    result.nestedBindingNotes++;
            }
        }
        else {
            result.other++;
            result.otherCodes.push_back(diag.code);
        }
    }
    return result;
}

VifConfigResult vifConfigCheck(std::string_view config, std::string_view source,
                               bitmask<CompilationFlags> flags = {}) {
    auto tree = SyntaxTree::fromText(std::string(config) + "\n" + std::string(source));
    CompilationOptions options;
    options.topModules.emplace("cfg");
    options.flags |= flags;

    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    return countVifDiags(compilation.getAllDiagnostics());
}

// Two libraries: lib1 (priority 2) holds the config and the design, lib2 (priority 1, so the
// higher priority) a J with `logic [W+2:0] a` (4 bits by default) and whatever else is given.
// If vifPath is set, the library of the nested `j` in that variable's virtual interface body is
// returned too.
std::pair<VifConfigResult, std::string> vifTwoLibraries(std::string_view config,
                                                        std::string_view source,
                                                        std::string_view lib2Extra = {},
                                                        std::string_view vifPath = {}) {
    auto lib1 = std::make_unique<SourceLibrary>("lib1", 2);
    auto lib2 = std::make_unique<SourceLibrary>("lib2", 1);
    auto& sm = SyntaxTree::getDefaultSourceManager();
    auto tree1 = SyntaxTree::fromText(std::string(config) + "\n" + std::string(source), sm,
                                      "source", "", {}, lib1.get());
    auto tree2 = SyntaxTree::fromText(R"(
interface J #(parameter int W = 1);
    logic [W+2:0] a;
endinterface
)" + std::string(lib2Extra),
                                      sm, "source", "", {}, lib2.get());
    CompilationOptions options;
    options.topModules.emplace("lib1.cfg:config");

    Compilation compilation(options);
    compilation.addSyntaxTree(tree1);
    compilation.addSyntaxTree(tree2);

    auto result = countVifDiags(compilation.getAllDiagnostics());
    std::string lib;
    if (!vifPath.empty()) {
        auto& var = compilation.getRoot().lookupName<VariableSymbol>(vifPath);
        auto& vit = var.getType().getCanonicalType().as<VirtualInterfaceType>();
        if (auto j = vit.iface.body.find("j"))
            lib = std::string(j->as<InstanceSymbol>().getDefinition().sourceLibrary.name);
    }
    return {result, lib};
}

// Source A: a flat interface; sites in top (three on i, one on ia[1]), in m (u_m.i) and in p
// (through the interface port, on top.i).
constexpr std::string_view vifSourceA = R"(
interface I #(parameter int W = 1);
    logic [W-1:0] a;
    modport mp(input a);
endinterface

module m;
    I i();
    virtual I vi;
    initial vi = i;
endmodule

module other;
endmodule

module p(I ip);
    virtual I v;
    initial v = ip;
endmodule

module top;
    I i();
    I ia[2]();
    m u_m();
    other u_o();
    p u_p(i);
    virtual I vi;
    virtual I.mp vmp;
    function automatic void put(virtual I v);
    endfunction
    initial begin
        vi = i;
        vmp = i.mp;
        put(i);
        vi = ia[1];
    end
endmodule
)";

// Source N: nested instances; vi = i reaches a directly nested J, vk = k a J in a generate
// block and an instance array.
constexpr std::string_view vifSourceN = R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface

interface I2;
    J j();
endinterface

interface I3;
    if (1) begin : g
        J ja[2]();
    end
endinterface

module top;
    I2 i();
    I3 k();
    virtual I2 vi;
    virtual I3 vk;
    initial begin
        vi = i;
        vk = k;
    end
endmodule
)";

// Source D: depth two, J in K in I4.
constexpr std::string_view vifSourceD = R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface K;
    J j();
endinterface
interface I4;
    K k();
endinterface
module top;
    I4 x();
    virtual I4 vx;
    initial vx = x;
endmodule
)";

} // namespace

TEST_CASE("Configs with virtual interfaces: rules that do not rebind (SVMake FIELD-d2)") {
    // D1 rule-less.
    auto r = vifConfigCheck("config cfg; design top; endconfig", vifSourceA);
    CHECK(r.total == 0);

    // D2 localparam (before the design statement) and a default liblist.
    r = vifConfigCheck("config cfg; localparam X = 1; design top; default liblist work; endconfig",
                       vifSourceA);
    CHECK(r.total == 0);

    // D3 a rule on an unrelated instance.
    r = vifConfigCheck("config cfg; design top; instance top.u_o liblist work; endconfig",
                       vifSourceA);
    CHECK(r.total == 0);

    // D4 a rule on the interface's ancestor.
    r = vifConfigCheck("config cfg; design top; instance top.u_m liblist work; endconfig",
                       vifSourceA);
    CHECK(r.total == 0);

    // D5 a hierarchical config with no rule of its own.
    r = vifConfigCheck("config cfgm; design m; endconfig\n"
                       "config cfg; design top; instance top.u_m use cfgm:config; endconfig",
                       vifSourceA);
    CHECK(r.total == 0);

    // D18 a flat interface under a default liblist.
    r = vifConfigCheck("config cfg; design top; default liblist work; endconfig",
                       "interface I; logic a; endinterface\n"
                       "module top; I i(); virtual I vi; initial vi = i; endmodule");
    CHECK(r.total == 0);

    // D6 an instance rule on top.i, the same cell (round 18 P2).
    r = vifConfigCheck("config cfg; design top; instance top.i use I; endconfig", vifSourceA);
    CHECK(r.total == 0);

    // D8 a cell rule, the same cell (P4).
    r = vifConfigCheck("config cfg; design top; cell I use I; endconfig", vifSourceA);
    CHECK(r.total == 0);

    // D9 an instance rule on an array, the same cell.
    r = vifConfigCheck("config cfg; design top; instance top.ia use I; endconfig", vifSourceA);
    CHECK(r.total == 0);

    // D10 a liblist-only rule on the instance (P3).
    r = vifConfigCheck("config cfg; design top; instance top.i liblist work; endconfig",
                       vifSourceA);
    CHECK(r.total == 0);
}

TEST_CASE("Configs with virtual interfaces: a rule on the instance itself (SVMake FIELD-d2)") {
    // A rule that overrides parameters of the interface instance itself changes its type, which the
    // assignment's own type check sees; nothing inside it changed.
    // D6b the same value: the types match.
    auto r = vifConfigCheck("config cfg; design top; instance top.i use #(.W(1)); endconfig",
                            vifSourceA);
    CHECK(r.total == 0);

    // D7 on u_m.i.
    r = vifConfigCheck("config cfg; design top; instance top.u_m.i use #(.W(1)); endconfig",
                       vifSourceA);
    CHECK(r.total == 0);

    // D8b a cell rule with a parameter override.
    r = vifConfigCheck("config cfg; design top; cell I use #(.W(1)); endconfig", vifSourceA);
    CHECK(r.total == 0);

    // D9b an instance rule with parameters on an array.
    r = vifConfigCheck("config cfg; design top; instance top.ia use #(.W(1)); endconfig",
                       vifSourceA);
    CHECK(r.total == 0);

    // D7b another value: the types differ.
    r = vifConfigCheck("config cfg; design top; instance top.u_m.i use #(.W(8)); endconfig",
                       vifSourceA);
    CHECK(r.rule == 0);
    CHECK(r.nested == 0);
    CHECK(r.total == 1);
    REQUIRE(r.otherCodes.size() == 1);
    CHECK(r.otherCodes[0] == diag::BadAssignment);
}

TEST_CASE("Configs with virtual interfaces: nested instances (SVMake FIELD-d2)") {
    // D11 a parameter override on the nested instance (round 18 P6, undecided): vi = i only.
    auto r = vifConfigCheck("config cfg; design top; instance top.i.j use #(.W(8)); endconfig",
                            vifSourceN);
    CHECK(r.rule == 1);
    CHECK(r.ruleNotes.size() == 1);
    CHECK(r.total == 1);

    // D11b the same through a generate block and an array: vk = k.
    r = vifConfigCheck("config cfg; design top; instance top.k.g.ja use #(.W(8)); endconfig",
                       vifSourceN);
    CHECK(r.rule == 1);
    CHECK(r.ruleNotes.size() == 1);
    CHECK(r.total == 1);

    // D11c the default value as the override: the bindings agree, only the rule refuses it.
    r = vifConfigCheck("config cfg; design top; instance top.k.g.ja use #(.W(1)); endconfig",
                       vifSourceN);
    CHECK(r.rule == 1);
    CHECK(r.ruleNotes.size() == 1);
    CHECK(r.total == 1);

    // D13 a cell rule on the nested cell, the same cell: it binds the virtual body's J too.
    r = vifConfigCheck("config cfg; design top; cell J use J; endconfig", vifSourceN);
    CHECK(r.total == 0);

    // D14 rule-less (round 18 P1).
    r = vifConfigCheck("config cfg; design top; endconfig", vifSourceN);
    CHECK(r.total == 0);

    // D19 no config at all.
    {
        auto tree = SyntaxTree::fromText(vifSourceN);
        Compilation compilation;
        compilation.addSyntaxTree(tree);
        NO_COMPILATION_ERRORS;
    }

    // D17 depth two.
    r = vifConfigCheck("config cfg; design top; instance top.x.k.j use #(.W(8)); endconfig",
                       vifSourceD);
    CHECK(r.rule == 1);
    CHECK(r.ruleNotes.size() == 1);
    CHECK(r.total == 1);

    // D17b depth two, the default value as the override.
    r = vifConfigCheck("config cfg; design top; instance top.x.k.j use #(.W(1)); endconfig",
                       vifSourceD);
    CHECK(r.rule == 1);
    CHECK(r.ruleNotes.size() == 1);
    CHECK(r.total == 1);

    // D22 (c3) an untaken generate block holding a nested J, with ElaborateUninstantiated.
    r = vifConfigCheck("config cfg; design top; instance top.i.g.j use #(.W(8)); endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I5 #(parameter bit G = 0);
    if (G) begin : g
        J j();
    end
endinterface
module top;
    I5 i();
    virtual I5 vi;
    initial vi = i;
endmodule
)",
                       CompilationFlags::ElaborateUninstantiated);
    CHECK(r.rule == 0);
    CHECK(r.nested == 0);
    CHECK(r.total == 0);

    // D26 an unassigned instance with a nested rule: only assignments are checked.
    r = vifConfigCheck("config cfg; design top; instance top.i2.j use #(.W(8)); endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module top;
    I2 i1();
    I2 i2();
    virtual I2 vi;
    initial vi = i1;
endmodule
)");
    CHECK(r.total == 0);
}

TEST_CASE("Configs with virtual interfaces: two libraries (SVMake FIELD-d2)") {
    // D12 a default liblist that binds the nested J from lib2 (round 18 P7): the virtual body too.
    auto [r12, lib12] = vifTwoLibraries(
        "config cfg; design top; default liblist lib2 lib1; endconfig", vifSourceN, {}, "top.vi");
    CHECK(r12.total == 0);
    CHECK(lib12 == "lib2");

    // D12b the other order: both bind lib1's J (without the configuration the virtual body
    // would take the higher-priority lib2).
    auto [r12b, lib12b] = vifTwoLibraries(
        "config cfg; design top; default liblist lib1 lib2; endconfig", vifSourceN, {}, "top.vi");
    CHECK(r12b.total == 0);
    CHECK(lib12b == "lib1");

    // D16 rule-less: both fall back to the parent's library, lib1, though lib2 has priority.
    constexpr std::string_view source16 = R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module top;
    I2 i();
    virtual I2 vi;
    initial vi = i;
endmodule
)";
    auto [r16, lib16] = vifTwoLibraries("config cfg; design top; endconfig", source16, {},
                                        "top.vi");
    CHECK(r16.total == 0);
    CHECK(lib16 == "lib1");

    // D20 a liblist rule on an ancestor: lists are inherited downward (33.4.1.5), and the types
    // stand in the same instance as u_m.i and u_m.k, so they all bind lib2's J. Refused before
    // SVMake K-4941.
    constexpr std::string_view source20 = R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
interface I3;
    if (1) begin : g
        J ja[2]();
    end
endinterface
module m;
    I2 i();
    I3 k();
    virtual I2 vi;
    virtual I3 vk;
    initial begin
        vi = i;
        vk = k;
    end
endmodule
module top;
    m u_m();
endmodule
)";
    auto [r20, lib20] = vifTwoLibraries(
        "config cfg; design top; instance top.u_m liblist lib2 lib1; endconfig", source20, {},
        "top.u_m.vi");
    CHECK(r20.total == 0);
    CHECK(lib20 == "lib2");

    // D20b the same at depth two: x.k is lib1's K on both sides, x.k.j lib2's J.
    auto [r20b, lib20b] = vifTwoLibraries(
        "config cfg; design top; instance top.u_m liblist lib2 lib1; endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface K;
    J j();
endinterface
interface I4;
    K k();
endinterface
module m;
    I4 x();
    virtual I4 vx;
    initial vx = x;
endmodule
module top;
    m u_m();
endmodule
)");
    CHECK(r20b.total == 0);

    // D21 a nested use of another library's same-named cell, on an instance named after its
    // definition: the clause selects the j of that instance (33.4.1.3), and the type holds nothing
    // else (25.9). Refused before SVMake K-4788.
    auto [r21, lib21] = vifTwoLibraries(
        "config cfg; design top; instance top.I2.j use lib2.J; endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module top;
    I2 I2();
    virtual I2 vi;
    initial vi = I2;
endmodule
)",
        {}, "top.vi");
    CHECK(r21.total == 0);
    CHECK(lib21 == "lib2");

    // D21b nothing is assigned to the type: its j has the path top.I2.j too, but an instance rule
    // is for an instance, so this is the j of the list.
    auto [r21b, lib21b] = vifTwoLibraries(
        "config cfg; design top; instance top.I2.j use lib2.J; endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module top;
    I2 I2();
    virtual I2 vi;
endmodule
)",
        {}, "top.vi");
    CHECK(r21b.total == 0);
    CHECK(lib21b == "lib1");

    // D23 a comparison is not an assignment: R2b does not apply.
    auto [r23, lib23] = vifTwoLibraries(
        "config cfg; design top; instance top.u_m liblist lib2 lib1; endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module m;
    I2 i();
    virtual I2 vi;
    initial if (vi == i) $display("same");
endmodule
module top;
    m u_m();
endmodule
)");
    CHECK(r23.total == 0);

    // D24 (plan review H2) a config type override on the top names a virtual interface type,
    // which is created while the top is: its body must still be bound under the configuration
    // (lib1's J by the liblist; without the configuration it would take the higher-priority lib2).
    auto [r24, lib24] = vifTwoLibraries(
        "config cfg; design top; instance top use #(.T(virtual I2)); "
        "default liblist lib1 lib2; endconfig",
        R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module top #(parameter type T = int);
    I2 i();
    T vt;
    virtual I2 vi;
    initial begin
        vi = i;
        vt = i;
    end
endmodule
)",
        {}, "top.vi");
    CHECK(r24.total == 0);
    CHECK(lib24 == "lib1");

    // D25 (plan review H3) a cell the design's configuration cannot resolve in the virtual body
    // (J is only in lib2, the top's liblist is lib1) is looked up as without a configuration:
    // no new error, and the bindings agree (lib2's J on both sides).
    auto [r25, lib25] = vifTwoLibraries(
        "config cfg; design top; default liblist lib1; instance top.u liblist lib1 lib2; "
        "endconfig",
        R"(
interface I2;
    J j();
endinterface
module m;
    I2 i();
    virtual I2 vi;
    initial vi = i;
endmodule
module top;
    m u();
endmodule
)",
        {}, "top.u.vi");
    CHECK(r25.other == 0);
    CHECK(r25.total == 0);
    CHECK(lib25 == "lib2");

    // Attack 4 (plan review): a use of another library's same-named cell on the interface
    // instance itself is not an undecided rule; slang's type check refuses it (both types print
    // as I), with no VirtualIface* diagnostic. Pinned as K-2028's companion.
    auto [ra4, liba4] = vifTwoLibraries(
        "config cfg; design top; instance top.i use lib2.I; endconfig", R"(
interface I;
    logic a;
endinterface
module top;
    I i();
    virtual I vi;
    initial vi = i;
endmodule
)",
        "interface I; logic [3:0] a; endinterface\n");
    CHECK(ra4.rule == 0);
    CHECK(ra4.nested == 0);
    CHECK(ra4.total == 1);
    REQUIRE(ra4.otherCodes.size() == 1);
    CHECK(ra4.otherCodes[0] == diag::BadAssignment);

    // D28 the interface itself is in both libraries: the type and the instance name the same one,
    // by the library list, or by the parent's library where there is none.
    constexpr std::string_view source28 = R"(
interface I;
    logic a;
endinterface
module top;
    I i();
    virtual I vi;
    initial vi = i;
endmodule
)";
    for (auto config : {"config cfg; design top; endconfig",
                        "config cfg; design top; default liblist lib1 lib2; endconfig",
                        "config cfg; design top; default liblist lib2 lib1; endconfig"}) {
        auto [r28, lib28] = vifTwoLibraries(config, source28,
                                            "interface I; logic [3:0] a; endinterface\n");
        CHECK(r28.total == 0);
    }

    // D27 (closing review C2) a liblist rule on the interface instance itself: i.j inherits the
    // list (33.4.1.5) and binds lib2's J, and so it does in the type that holds i. Refused before
    // SVMake K-4788.
    auto [r27, lib27] = vifTwoLibraries(
        "config cfg; design top; instance top.i liblist lib2 lib1; endconfig", R"(
interface J #(parameter int W = 1);
    logic [W-1:0] a;
endinterface
interface I2;
    J j();
endinterface
module top;
    I2 i();
    virtual I2 vi;
    initial vi = i;
endmodule
)",
        {}, "top.vi");
    CHECK(r27.rule == 0);
    CHECK(r27.nested == 0);
    CHECK(r27.total == 0);
    CHECK(lib27 == "lib2");
}

TEST_CASE("Configs with virtual interfaces: a bound instance (SVMake FIELD-d2)") {
    constexpr std::string_view source = R"(
interface I #(parameter int W = 4);
    logic [W-1:0] a;
endinterface
module m;
endmodule
module top;
    m u_m();
    virtual I vb;
    initial vb = u_m.bi;
    bind m I bi();
endmodule
)";

    // D15a a cell rule selects the bound instance, the same cell.
    auto r = vifConfigCheck("config cfg; design top; cell I use I; endconfig", source);
    CHECK(r.total == 0);

    // D15b rule-less.
    r = vifConfigCheck("config cfg; design top; endconfig", source);
    CHECK(r.total == 0);

    // D15c a cell rule with parameters: the same value, so the same type.
    r = vifConfigCheck("config cfg; design top; cell I use #(.W(4)); endconfig", source);
    CHECK(r.total == 0);
}

TEST_CASE("Configs with virtual interfaces: the fallback picks another cell (SVMake FIELD-d2t)") {
    // D25b (closing review C1) three libraries: c (highest priority) holds an 8-bit J, a the
    // design and the config, b a 4-bit J. The design's liblist (a) resolves no J, and the library
    // order would take c's. But the type stands in tb.u, whose own liblist (a b) binds b's J, as
    // it does for tb.u.i. Refused before SVMake K-4941.
    auto libC = std::make_unique<SourceLibrary>("c", 1);
    auto libA = std::make_unique<SourceLibrary>("a", 2);
    auto libB = std::make_unique<SourceLibrary>("b", 3);
    auto& sm = SyntaxTree::getDefaultSourceManager();
    auto treeA = SyntaxTree::fromText(R"(
config cfg;
    design a.tb;
    default liblist a;
    instance tb.u liblist a b;
endconfig
interface I;
    J j();
endinterface
module m;
    I i();
    virtual I vi;
    initial vi = i;
endmodule
module tb;
    m u();
endmodule
)",
                                      sm, "source", "", {}, libA.get());
    auto treeB = SyntaxTree::fromText("interface J; logic [3:0] a; endinterface\n", sm, "source",
                                      "", {}, libB.get());
    auto treeC = SyntaxTree::fromText("interface J; logic [7:0] a; endinterface\n", sm, "source",
                                      "", {}, libC.get());
    CompilationOptions options;
    options.topModules.emplace("a.cfg:config");

    Compilation compilation(options);
    compilation.addSyntaxTree(treeA);
    compilation.addSyntaxTree(treeB);
    compilation.addSyntaxTree(treeC);

    auto r = countVifDiags(compilation.getAllDiagnostics());
    CHECK(r.rule == 0);
    CHECK(r.nested == 0);
    CHECK(r.total == 0);

    auto& root = compilation.getRoot();
    auto& real = root.lookupName<InstanceSymbol>("tb.u.i.j");
    CHECK(real.getDefinition().sourceLibrary.name == "b");
    auto& var = root.lookupName<VariableSymbol>("tb.u.vi");
    auto& vit = var.getType().getCanonicalType().as<VirtualInterfaceType>();
    auto j = vit.iface.body.find("j");
    REQUIRE(j);
    CHECK(j->as<InstanceSymbol>().getDefinition().sourceLibrary.name == "b");
}

TEST_CASE("Copies of a bind in designs with different configs") {
    auto run = [](const char* hi, bool configs, size_t errors) {
        INFO(hi << " " << configs);
        auto tree = SyntaxTree::fromText(std::string(R"(
config c1; design t1; endconfig
config c2; design t2; endconfig
module m; endmodule
)") + hi);
        CompilationOptions options;
        options.topModules.emplace(configs ? "c1:config" : "t1");
        options.topModules.emplace(configs ? "c2:config" : "t2");
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);

        auto& diags = compilation.getAllDiagnostics();
        size_t count = 0;
        for (auto& diag : diags)
            count += getDefaultSeverity(diag.code) >= DiagnosticSeverity::Error;
        CHECK(count == errors);
        for (auto& diag : diags) {
            if (getDefaultSeverity(diag.code) >= DiagnosticSeverity::Error)
                CHECK(diag.code == diag::DuplicateBind);
        }
        if (!errors) {
            auto& root = compilation.getRoot();
            CHECK(root.lookupName("t1.c.b"));
            CHECK(root.lookupName("t2.c.b"));
        }
    };

    // One copy in each design: by the module's own name, which binds the instance around it if
    // there are several tops, and from another module, which is a duplicate (SVMake K-4782).
    const char* self = R"(
module hi; bind hi m b(); endmodule
module t1; hi c(); endmodule
module t2; hi c(); endmodule
)";
    const char* wrapper = R"(
module hi; endmodule
module w; bind hi m b(); endmodule
module t1; hi c(); w x(); endmodule
module t2; hi c(); w x(); endmodule
)";
    const char* selfTwice = R"(
module hi; bind hi m b(); endmodule
module t1; hi c(); hi d(); endmodule
module t2; hi c(); endmodule
)";
    const char* wrapperTwice = R"(
module hi; endmodule
module w; bind hi m b(); endmodule
module t1; hi c(); w x(); w y(); endmodule
module t2; hi c(); w x(); endmodule
)";
    run(self, true, 0);
    run(self, false, 0);
    run(wrapper, true, 1);
    run(wrapper, false, 1);
    run(selfTwice, true, 0);
    run(wrapperTwice, true, 1);
}

TEST_CASE("A bind to an enclosing module with one and with several tops") {
    // Lists the bound instances named b, each with its parameter Q, and the errors.
    auto run = [](std::string text, std::initializer_list<std::string_view> tops,
                  std::string_view first) {
        // The names of the tops must not matter, so t1 can come after t2.
        for (size_t pos = 0; (pos = text.find("t1", pos)) != std::string::npos; pos++)
            text.replace(pos, 2, first);
        std::vector<std::string> names;
        for (auto top : tops)
            names.push_back(top == "t1" ? std::string(first) : std::string(top));

        CompilationOptions options;
        for (auto& name : names)
            options.topModules.emplace(name);
        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(text));

        std::vector<std::string> found;
        compilation.getRoot().visit(makeVisitor([&](auto& visitor, const InstanceSymbol& inst) {
            if (inst.name == "b") {
                auto path = inst.getHierarchicalPath();
                if (path.starts_with(first))
                    path.replace(0, 2, "t1");
                if (auto q = inst.body.find("Q"))
                    path += "=" + q->as<ParameterSymbol>().getValue().toString();
                found.push_back(path);
            }
            visitor.visitDefault(inst);
        }));
        std::ranges::sort(found);
        for (auto& diag : compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings))
            found.push_back(std::string(toString(diag.code)));

        std::string result;
        for (auto& str : found)
            result += (result.empty() ? "" : " ") + str;
        return result;
    };

    const std::string ck = "module ck #(int Q = 0); endmodule\n"
                           "interface ick #(int Q = 0); int s; endinterface\n"
                           "config both; design t1 t2; endconfig\n"
                           "config one; design t1; endconfig\n"
                           "config two; design t2; endconfig\n"
                           "module t; t1 x(); t2 y(); endmodule\n";
    const std::string generate = ck + R"(
module hi #(int I = 1); if (I == 2) begin : g bind hi ck b(); end endmodule
module t1; hi #(1) c(); hi #(2) e(); endmodule
module t2; endmodule
)";
    const std::string child = ck + R"(
module lo; bind hi ck b(); endmodule
module hi #(int I = 1); if (I == 2) lo l(); endmodule
module t1; hi #(1) c(); hi #(2) e(); endmodule
module t2; endmodule
)";
    const std::string twice = ck + R"(
module hi; bind hi ck b(); endmodule
module t1; hi c(); hi e(); endmodule
module t2; endmodule
)";
    const std::string onlyFirst = ck + R"(
module hi #(int I = 1); if (I == 2) begin : g bind hi ck b(); end endmodule
module t1; hi #(2) c(); endmodule
module t2; hi #(1) c(); endmodule
)";
    // The other instance is several generate blocks down.
    const std::string late = ck + R"(
module hi #(int I = 1); if (I == 2) begin : g bind hi ck b(); end endmodule
module t1; hi #(2) c(); endmodule
module t2; if (1) begin : g if (1) begin : h localparam int L = 1; end end hi #(1) c(); endmodule
)";
    // Which instance holds the bind is decided by a defparam.
    const std::string byDefparam = ck + R"(
module hi #(int I = 1); if (I == 2) begin : g bind hi ck b(); end endmodule
module t1; hi c(); hi e(); defparam e.I = 2; endmodule
module t2; hi #(2) c(); defparam c.I = 1; endmodule
)";
    const std::string makesHolder = R"(
module ck #(int Q = 0); if (Q == 1) begin : k hi #(2) x(); end endmodule
module hi #(int I = 1); if (I == 2) begin : g bind hi ck #(I) b(); end endmodule
module t1; hi #(2) c(); endmodule
module t2; hi #(1) c(); endmodule
config both; design t1 t2; endconfig
)";
    const std::string eachModule = ck + R"(
module hi #(int I = 1); localparam int L = 10 * I; bind hi ck #(L) b(); endmodule
module t1; hi #(1) c(); endmodule
module t2; hi #(2) c(); endmodule
)";
    const std::string eachIface = ck + R"(
interface hi #(int I = 1); localparam int L = 10 * I; bind hi ick #(L) b(); endinterface
module t1; hi #(1) c(); endmodule
module t2; hi #(2) c(); endmodule
)";
    // The module around the bind is a top itself.
    const std::string isTop = ck + R"(
module t1 #(int I = 1); if (I == 1) begin : g bind t1 ck b(); end endmodule
module t2; t1 #(2) i(); endmodule
)";
    const std::string isTopTwice = ck + R"(
module t1; bind t1 ck b(); endmodule
module t2; t1 i(); endmodule
)";
    // Nothing uses the type's member that the bind brings.
    const std::string type = ck + R"(
interface hi; bind hi ick b(); endinterface
package p; class C; virtual hi v; endclass endpackage
module t1; hi c(); p::C o; endmodule
module t2; hi c(); p::C o; endmodule
)";

    for (auto first : {"t1"sv, "t9"sv}) {
        INFO(first);
        // One top: every instance is bound.
        CHECK(run(generate, {"t1"}, first) == "t1.c.b=0 t1.e.b=0");
        CHECK(run(child, {"t1"}, first) == "t1.c.b=0 t1.e.b=0");
        CHECK(run(twice, {"t1"}, first) == "t1.c.b=0 t1.e.b=0 DuplicateBind");
        CHECK(run(onlyFirst, {"t"}, first) == "t.x.c.b=0 t.y.c.b=0");
        CHECK(run(eachModule, {"t"}, first) == "t.x.c.b=10 t.y.c.b=20 DuplicateBind");
        CHECK(run(eachIface, {"t"}, first) == "t.x.c.b=10 t.y.c.b=20 DuplicateBind");
        CHECK(run(isTop, {"t1"}, first) == "t1.b=0");

        // Two tops, also if they come from one config. If only one of them holds the bind that is
        // the same, and the instances of the other one are bound too (SVMake K-4847).
        for (auto tops : {std::initializer_list<std::string_view>{"t1", "t2"}, {"both:config"}}) {
            CHECK(run(generate, tops, first) == "t1.c.b=0 t1.e.b=0");
            CHECK(run(child, tops, first) == "t1.c.b=0 t1.e.b=0");
            CHECK(run(twice, tops, first) == "t1.c.b=0 t1.e.b=0 DuplicateBind");
            CHECK(run(onlyFirst, tops, first) == "t1.c.b=0 t2.c.b=0");
            CHECK(run(late, tops, first) == "t1.c.b=0 t2.c.b=0");
            CHECK(run(byDefparam, tops, first) == "t1.c.b=0 t1.e.b=0 t2.c.b=0");
            // What the bind brings in holds a copy, and only then: there is no right answer.
            CHECK(run(makesHolder, tops, first) == "t1.c.b=2 DuplicateBind");
            // Held below each of them: only the instance around each copy is bound.
            CHECK(run(eachModule, tops, first) == "t1.c.b=10 t2.c.b=20");
            CHECK(run(eachIface, tops, first) == "t1.c.b=10 t2.c.b=20");
            CHECK(run(type, tops, first) == "t1.c.b=0 t2.c.b=0");
            // The name of a top stands for its definition.
            CHECK(run(isTop, tops, first) == "t1.b=0 t2.i.b=0");
            CHECK(run(isTopTwice, tops, first) == "t1.b=0 t2.i.b=0 DuplicateBind");
        }

        // Two configs: what is bound below the other top could be another cell.
        CHECK(run(onlyFirst, {"one:config", "two:config"}, first) == "t1.c.b=0");
        CHECK(run(onlyFirst, {"one:config", "t2"}, first) == "t1.c.b=0");

        // A module that nothing instantiates is a top if none is named.
        const std::string one = R"(
module ck; endmodule
module hi #(int I = 1); if (I == 2) begin : g bind hi ck b(); end endmodule
module t1; hi #(1) c(); hi #(2) e(); endmodule
)";
        CHECK(run(one, {}, first) == "t1.c.b t1.e.b");
        CHECK(run(one + "module spare; endmodule\n", {}, first) == "t1.c.b t1.e.b");
    }
}

// Two designs, each with a config that takes the bound cell from a library of its own.
static std::string runTwoLibraries(std::string_view work, bool swapTops = false) {
    SourceManager sm;
    SourceLibrary libA("la", 1), libB("lb", 2);
    auto cells = [](int l) {
        auto value = std::to_string(l);
        return "module m; localparam int L = " + value +
               "; endmodule\ninterface ck; localparam int L = " + value +
               "; logic s; endinterface\n";
    };
    auto treeA = SyntaxTree::fromText(cells(1), sm, "source", "", {}, &libA);
    auto treeB = SyntaxTree::fromText(cells(2), sm, "source", "", {}, &libB);
    auto tree = SyntaxTree::fromText(
        std::string("config c1; design ") + (swapTops ? "t2" : "t1") +
            "; default liblist " + (swapTops ? "lb" : "la") + " work; endconfig\nconfig c2; design " +
            (swapTops ? "t1" : "t2") + "; default liblist " + (swapTops ? "la" : "lb") +
            " work; endconfig\n" + std::string(work),
        sm);

    CompilationOptions options;
    options.topModules.emplace("c1:config");
    options.topModules.emplace("c2:config");
    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    compilation.addSyntaxTree(treeA);
    compilation.addSyntaxTree(treeB);
    NO_COMPILATION_ERRORS;

    std::string result;
    for (auto name : {"t1.c.b.L", "t1.e.b.L", "t2.c.b.L", "t2.e.b.L"}) {
        std::string_view path(name);
        auto inst = compilation.getRoot().lookupName(path.substr(0, 4));
        if (!inst)
            continue;
        result += (result.empty() ? "" : " ") + std::string(path.substr(0, 6)) + "=";
        auto b = inst->as<InstanceSymbol>().body.find("b");
        result += b ? b->as<InstanceSymbol>()
                          .body.find("L")
                          ->as<ParameterSymbol>()
                          .getValue()
                          .toString()
                    : "none";
    }
    return result;
}

TEST_CASE("The cell of a bind to an enclosing module with two configs") {
    const char* self = R"(
module hi; bind hi m b(); endmodule
module t1; hi c(); endmodule
module t2; hi c(); endmodule
)";
    const char* onlyOne = R"(
module hi; endmodule
module w; bind hi m b(); endmodule
module t1; hi c(); w x(); endmodule
module t2; hi c(); endmodule
)";
    for (bool swap : {false, true}) {
        CHECK(runTwoLibraries(self, swap) == "t1.c.b=1 t2.c.b=2");
        // Without a copy of its own a design gets that of the other one, with its cell.
        CHECK(runTwoLibraries(onlyOne, swap) == "t1.c.b=1 t2.c.b=1");
    }
}

TEST_CASE("The config of a bind to an enclosing module selects the target") {
    auto run = [](bool otherHi) {
        SourceManager sm;
        SourceLibrary libA("la", 1), libB("lb", 2);
        auto treeA = SyntaxTree::fromText("module hi; bind hi m b(); endmodule\n", sm, "source",
                                          "", {}, &libA);
        auto treeB = SyntaxTree::fromText(otherHi ? "module m; endmodule module hi; endmodule\n"
                                                  : "module m; endmodule module k; endmodule\n",
                                          sm, "source", "", {}, &libB);
        auto tree = SyntaxTree::fromText(std::string(R"(
config cfg; design t; default liblist lb; instance t.e use la.hi; endconfig
module t; )") + (otherHi ? "hi c(); " : "k c(); ") +
                                             "hi e(); endmodule\n",
                                         sm);
        CompilationOptions options;
        options.topModules.emplace("cfg:config");
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);
        compilation.addSyntaxTree(treeA);
        compilation.addSyntaxTree(treeB);
        NO_COMPILATION_ERRORS;

        auto has = [&](std::string_view path) {
            return compilation.getRoot().lookupName<InstanceSymbol>(path).body.find("b") != nullptr;
        };
        return std::pair{has("t.c"), has("t.e")};
    };

    // The bind stands in la.hi, and for its config the name hi means lb.hi.
    CHECK(run(true) == std::pair{true, false});
    // If the name means nothing there, it is the module around the bind.
    CHECK(run(false) == std::pair{false, true});
}

// The errors of designs t1 and t2, whose configs take the cells m and ck from libraries la and lb,
// and of more tops, given by the text of their configs.
static std::vector<DiagCode> errorsOfDesigns(std::string_view work,
                                             std::initializer_list<std::string_view> tops) {
    SourceManager sm;
    SourceLibrary libA("la", 1), libB("lb", 2);
    auto treeA = SyntaxTree::fromText("module m; endmodule interface ck; int z; endinterface\n",
                                      sm, "source", "", {}, &libA);
    auto treeB = SyntaxTree::fromText(
        "module m; endmodule interface ck; int z; int y; endinterface\n", sm, "source", "", {},
        &libB);
    auto tree = SyntaxTree::fromText(R"(
config c1; design t1; default liblist la work; endconfig
config c2; design t2; default liblist lb work; endconfig
config c3; design t3; default liblist work la; endconfig
config c9; design t9; default liblist la work; endconfig
)" + std::string(work),
                                     sm);
    CompilationOptions options;
    for (auto top : tops)
        options.topModules.emplace(top);
    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    compilation.addSyntaxTree(treeA);
    compilation.addSyntaxTree(treeB);

    std::vector<DiagCode> result;
    for (auto& diag : compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings))
        result.push_back(diag.code);
    return result;
}

TEST_CASE("A bind that two designs bring from outside of its target is refused") {
    // The configs take different cells from the same bind. The body behind a virtual interface
    // type and a class specialization are shared by the designs, so one of them would get the
    // cell of the other (SVMake K-4782).
    auto run = [](std::string_view decls, std::string_view members, size_t binds = 1) {
        std::string text = "interface hi; endinterface\nmodule w; bind hi ck b(); endmodule\n" +
                           std::string(decls) + "\n";
        for (auto top : {"t1", "t2", "t9"}) {
            text += "module " + std::string(top) + "; hi c(); w x(); int n; " +
                    std::string(members) + " endmodule\n";
        }

        // One error for each directive.
        const std::vector<DiagCode> duplicate(binds, diag::DuplicateBind);
        INFO(text);
        CHECK(errorsOfDesigns(text, {"c1:config", "c2:config"}) == duplicate);
        CHECK(errorsOfDesigns(text, {"c9:config", "c2:config"}) == duplicate);
        CHECK(errorsOfDesigns(text, {"c1:config"}).empty());
        CHECK(errorsOfDesigns(text, {"c2:config"}).empty());
        CHECK(errorsOfDesigns(text, {"c9:config"}).empty());
    };

    run("", "");
    run("", "virtual hi v; initial n = $bits(v.b.z);");
    run("module k; virtual hi v; int n; initial n = $bits(v.b.z); endmodule", "k y();");
    run("class Q #(type T = int); static function int f(); T v; return $bits(v.b.z); "
        "endfunction endclass",
        "initial n = Q#(virtual hi)::f();");
    run("interface hh; hi i(); endinterface", "virtual hh v; initial n = $bits(v.i.b.z);");

    // Types with a child of their own. Their cells are found without a config if the designs
    // differ in it, which is silent where no bind is refused (SVMake K-4788).
    const std::string hj = "interface hj; ck b(); endinterface\n";
    run(hj, "virtual hj v; initial n = $bits(v.b.z);");
    run(hj + "module w2; bind hi hj d(); endmodule",
        "w2 y(); virtual hj v; initial n = $bits(v.b.z) + $bits(c.d.b.z);", 2);
    run(hj + "module w2; bind hi hj d(); endmodule",
        "w2 y(); virtual hj v; initial n = $bits(v.b.z);", 2);
    run(hj + "module k; endmodule module mk; virtual hj v; int n; initial n = $bits(v.b.z); "
             "endmodule module w2; bind k mk d(); endmodule",
        "k y(); w2 z();", 2);
}

TEST_CASE("A virtual interface type in a package takes no bind that two designs bring") {
    // The type is never assigned, so nothing else tells that the designs differ in v.b.
    const char* outside = R"(
interface hi; endinterface
module w; bind hi ck b(); endmodule
package p; class C; virtual hi v; function int f(); return $bits(v.b.z); endfunction
endclass endpackage
module t1; hi c(); w x(); p::C o; endmodule
module t2; hi c(); w x(); p::C o; endmodule
module t9; hi c(); w x(); p::C o; endmodule
)";
    const std::vector<DiagCode> duplicate{diag::DuplicateBind};
    CHECK(errorsOfDesigns(outside, {"c1:config", "c2:config"}) == duplicate);
    CHECK(errorsOfDesigns(outside, {"c9:config", "c2:config"}) == duplicate);
    CHECK(errorsOfDesigns(outside, {"c1:config"}).empty());
    CHECK(errorsOfDesigns(outside, {"c2:config"}).empty());

    // A bind to an enclosing module is not in the type if there are several tops, so nothing
    // can be read there, and the type differs from the instances.
    auto self = [](std::string_view function, std::string_view assignment) {
        return "interface hi; bind hi ck b(); endinterface\npackage p; class C; virtual hi v; " +
               std::string(function) + " endclass endpackage\nmodule t1; hi c(); p::C o; " +
               std::string(assignment) + " endmodule\nmodule t2; hi c(); p::C o; " +
               std::string(assignment) + " endmodule\nmodule t9; hi c(); p::C o; endmodule\n";
    };
    auto unused = self("", "");
    auto read = self("function int f(); return v.b.z; endfunction", "");
    auto assigned = self("", "initial begin o = new; o.v = c; end");
    for (auto top : {"c1:config"sv, "c9:config"sv, "t1"sv, "t9"sv}) {
        CHECK(errorsOfDesigns(unused, {top, "c2:config"}).empty());
        CHECK(errorsOfDesigns(read, {top, "c2:config"}) ==
              std::vector<DiagCode>{diag::CouldNotResolveHierarchicalPath});
    }
    CHECK(errorsOfDesigns(assigned, {"c1:config", "c2:config"}) ==
          std::vector<DiagCode>{diag::VirtualIfaceConfigNested, diag::VirtualIfaceDefparam,
                                diag::VirtualIfaceConfigNested, diag::VirtualIfaceDefparam});
    CHECK(errorsOfDesigns(read, {"c1:config"}).empty());
    CHECK(errorsOfDesigns(assigned, {"c1:config"}).empty());
}

TEST_CASE("A bind to an enclosing module with a config for some of the tops") {
    const char* text = R"(
module hi; bind hi m b(); endmodule
module t1; hi c(); endmodule
module t2; hi c(); endmodule
module t3; hi c(); endmodule
)";
    CHECK(errorsOfDesigns(text, {"c1:config", "c2:config"}).empty());
    CHECK(errorsOfDesigns(text, {"c1:config", "t3"}).empty());
}

TEST_CASE("A virtual interface type in a package is compared but for the binds of one design") {
    const std::string iface = "interface hi #(int P = 1); ";
    const std::string bind = "if (P == 2) begin : g bind hi ck b(); end endinterface\n";
    const std::string tops = R"(
module t1; hi #(2) e(); endmodule
module t2; hi #(1) c(); p::C o; initial begin o = new; o.v = c; end endmodule
module t3; hi #(1) c(); hi #(2) e(); p::C o; initial begin o = new; o.v = c; end endmodule
)";
    const std::string package = "package p; class C; virtual hi v; endclass endpackage\n";

    // Runs right without the rule for binds to an enclosing module.
    CHECK(errorsOfDesigns(iface + bind + package + tops, {"c1:config", "c2:config"}).empty());
    CHECK(errorsOfDesigns(iface + bind + package + tops, {"c2:config", "c3:config"}).empty());

    // Another child that the configs bind differently: only t2.c arrives in the type, so this is
    // the child of t2 (25.9). Refused before SVMake K-4788.
    CHECK(errorsOfDesigns(iface + "ck k(); " + bind + package + tops, {"c1:config", "c2:config"})
              .empty());

    // The type has no member that only some of the designs have.
    const std::string reads = "package p; class C; virtual hi v; function int f(); "
                              "return v.b.z; endfunction endclass endpackage\n";
    CHECK(!errorsOfDesigns(iface + bind + reads + tops, {"c1:config", "c2:config"}).empty());
}

TEST_CASE("The config of the design governs binds in compilation units") {
    // SVMake K-4775. Each library has the cells m, mid and hi; the text is in library work.
    struct Case {
        const char* config;
        const char* text;
        const char* path;
        const char* due;
    };
    const Case cases[] = {
        // The list, a cell clause, an instance clause.
        {"design t; default liblist lb la;", "module t; endmodule bind t m b();", "t.b", "lb.m/1"},
        {"design t; default liblist la; cell m use #(.P(3));",
         "module t; endmodule bind t m b();", "t.b", "la.m/3"},
        {"design t; default liblist la; instance t.b use #(.P(7));",
         "module t; endmodule bind t m b();", "t.b", "la.m/7"},
        {"design t; default liblist la; cell la.m use lb.m;", "module t; endmodule bind t m b();",
         "t.b", "lb.m/1"},
        // The target by the name of its module, where each library has one.
        {"design t; default liblist lb la;", "module t; mid a(); endmodule bind mid m b();",
         "t.a.b", "lb.m/1"},
        // The list of the config and not the one that a clause gives the top.
        {"design t; default liblist la; instance t liblist lb;",
         "module t; m y(); endmodule bind t m b();", "t.b", "la.m/1"},
        // The top is the cell that the design statement names, also if the list finds another.
        {"design la.top; default liblist lb;", "bind top m b();", "top.b", "lb.m/1"},
        // No list: the library of the file that holds the bind.
        {"design t;", "module t; endmodule module m; localparam string W = \"work.m\"; "
                      "parameter int P = 1; endmodule bind t m b();",
         "t.b", "work.m/1"},
        // A cell that the list doesn't have is found as without a config.
        {"design t; default liblist la;",
         "module k; localparam string W = \"work.k\"; parameter int P = 1; endmodule "
         "module t; endmodule bind t k b();",
         "t.b", "work.k/1"},
        // An instance clause applies to such a cell too: another cell, a list, parameters.
        {"design t; default liblist la; instance t.b use lb.m #(.P(6));",
         "module k; endmodule module t; endmodule bind t k b();", "t.b", "lb.m/6"},
        {"design t; default liblist work; instance t.b liblist lb;",
         "module t; endmodule bind t m b();", "t.b", "lb.m/1"},
        {"design t; default liblist work; instance t.a.b liblist lb; instance t.a use la.mid;",
         "module t; mid a(); endmodule bind mid m b();", "t.a.b", "lb.m/1"},
        {"design t; default liblist la; instance t.b use #(.P(7));",
         "module k; localparam string W = \"work.k\"; parameter int P = 1; endmodule "
         "module t; endmodule bind t k b();",
         "t.b", "work.k/7"},
        // A bind in a module stays with the config of that module, and so does its target.
        {"design t; default liblist lb; instance t.n use work.c2:config;",
         "config c2; design n; default liblist la; endconfig "
         "module n; mid a(); bind mid m b(); endmodule module t; n n(); mid a(); endmodule",
         "t.n.a.b", "la.m/1"},
        // The instance form needs no name that the config selects.
        {"design t; default liblist lb; instance t.a use la.mid;",
         "module t; mid a(); endmodule bind mid : t.a m b();", "t.a.b", "lb.m/1"},
    };

    SourceLibrary libA("la", 1), libB("lb", 2);
    auto cells = [](std::string l) {
        return "module m; localparam string W = \"" + l +
               ".m\"; parameter int P = 1; endmodule module mid; endmodule "
               "module top; endmodule\n";
    };
    for (auto& c : cases) {
        INFO(c.config << " " << c.text);
        SourceManager sm;
        auto treeA = SyntaxTree::fromText(cells("la"), sm, "source", "", {}, &libA);
        auto treeB = SyntaxTree::fromText(cells("lb"), sm, "source", "", {}, &libB);
        auto tree = SyntaxTree::fromText("config cfg; " + std::string(c.config) + " endconfig " +
                                             c.text + "\n",
                                         sm);
        CompilationOptions options;
        options.topModules.emplace("cfg:config");
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);
        compilation.addSyntaxTree(treeA);
        compilation.addSyntaxTree(treeB);
        NO_COMPILATION_ERRORS;

        auto found = compilation.getRoot().lookupName(c.path);
        REQUIRE(found);
        auto& body = found->as<InstanceSymbol>().body;
        auto value = [&](const char* name) {
            return body.find(name)->as<ParameterSymbol>().getValue();
        };
        CHECK(value("W").convertToStr().str() + "/" + value("P").toString() == c.due);
    }
}

TEST_CASE("Several configs or a top without one leave binds in compilation units alone") {
    auto run = [](std::initializer_list<std::string_view> tops) {
        SourceManager sm;
        SourceLibrary libA("la", 1), libB("lb", 2);
        auto treeA = SyntaxTree::fromText("module m; localparam int L = 1; endmodule\n", sm,
                                          "source", "", {}, &libA);
        auto treeB = SyntaxTree::fromText("module m; localparam int L = 2; endmodule\n", sm,
                                          "source", "", {}, &libB);
        auto tree = SyntaxTree::fromText(R"(
config c1; design t1; default liblist lb; endconfig
config c2; design t2; default liblist lb; endconfig
module t1; endmodule
module t2; endmodule
bind t1 m b();
)",
                                         sm);
        CompilationOptions options;
        for (auto top : tops)
            options.topModules.emplace(top);
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);
        compilation.addSyntaxTree(treeA);
        compilation.addSyntaxTree(treeB);
        NO_COMPILATION_ERRORS;
        return compilation.getRoot()
            .lookupName<ParameterSymbol>("t1.b.L")
            .getValue()
            .integer()
            .as<int>();
    };
    CHECK(run({"c1:config"}) == 2);
    CHECK(run({"c1:config", "c2:config"}) == 1);
    CHECK(run({"c1:config", "t2"}) == 1);
    CHECK(run({"t1"}) == 1);
}

TEST_CASE("The library of a file with a bind outside of any module stands in for a parent's") {
    // For the name of the target in a clause that names no library, and for a config with no list.
    for (auto config : {"design lb.t; default liblist lb; cell mid use other;",
                        "design lb.t; cell mid use other;"}) {
        INFO(config);
        SourceManager sm;
        SourceLibrary libB("lb", 2);
        auto treeB = SyntaxTree::fromText(R"(
module m; localparam int L = 2; endmodule
module other; endmodule
module t; mid a(); endmodule
bind mid m b();
)",
                                          sm, "source", "", {}, &libB);
        auto tree = SyntaxTree::fromText("config cfg; " + std::string(config) + R"( endconfig
module m; localparam int L = 1; endmodule
module other; endmodule
)",
                                         sm);
        CompilationOptions options;
        options.topModules.emplace("cfg:config");
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);
        compilation.addSyntaxTree(treeB);
        NO_COMPILATION_ERRORS;

        auto found = compilation.getRoot().lookupName("t.a.b.L");
        REQUIRE(found);
        CHECK(found->as<ParameterSymbol>().getValue().integer() == 2);
    }
}

TEST_CASE("The module named with target instances is checked under a config too") {
    auto tree = SyntaxTree::fromText(R"(
config cfg; design t; endconfig
module m; endmodule
module mid; endmodule
module other; endmodule
module t; mid a(); endmodule
bind other : t.a m b();
)");
    CompilationOptions options;
    options.topModules.emplace("cfg:config");
    Compilation compilation(options);
    compilation.addSyntaxTree(tree);
    auto& diags = compilation.getAllDiagnostics();
    REQUIRE(diags.size() == 1);
    CHECK(diags[0].code == diag::WrongBindTargetDef);
}

TEST_CASE("The library list of the config holds below a cell that a bind brings from beyond it") {
    // SVMake K-4339, K-4783. m and its child s are only in library lx, which the default list
    // doesn't have. The bind finds m all the same, but s is searched in the list that m was bound
    // under [33.4.1.5].
    struct Case {
        const char* clause;
        bool runs;
    };
    const Case cases[] = {
        {"", false},
        // A use clause has no effect on the list [33.4.1.6].
        {"instance top.u.b use lx.m;", false},
        // The instance is named by its path from the top [33.4.1.3], and the list that its
        // clause selects is inherited by what is below it [33.4.1.5].
        {"instance top.u.b liblist lx work;", true},
    };
    for (auto& c : cases) {
        for (auto bind : {"bind d m b();", "bind top.u m b();"}) {
            INFO(c.clause << " " << bind);
            SourceManager sm;
            SourceLibrary libX("lx", 1);
            auto treeX = SyntaxTree::fromText(R"(
module s; localparam int L = 1; endmodule
module m; s s(); endmodule
)",
                                              sm, "source", "", {}, &libX);
            auto tree = SyntaxTree::fromText(
                "config cfg; design top; default liblist work; " + std::string(c.clause) +
                    " endconfig module d; endmodule module top; d u(); endmodule " + bind + "\n",
                sm);
            CompilationOptions options;
            options.topModules.emplace("cfg:config");
            Compilation compilation(options);
            compilation.addSyntaxTree(tree);
            compilation.addSyntaxTree(treeX);

            auto& diags = compilation.getAllDiagnostics();
            if (c.runs) {
                CHECK(diags.empty());
                auto found = compilation.getRoot().lookupName("top.u.b.s.L");
                REQUIRE(found);
                CHECK(found->as<ParameterSymbol>().getValue().integer() == 1);
            }
            else {
                REQUIRE(diags.size() == 1);
                CHECK(diags[0].code == diag::UnknownModule);
                REQUIRE(diags[0].args.size() == 1);
                CHECK(std::get<std::string>(diags[0].args[0]) == "s");
                REQUIRE(diags[0].notes.size() == 1);
                CHECK(diags[0].notes[0].code == diag::NoteDefInUnsearchedLib);
            }
        }
    }
}

TEST_CASE("A clause that names a missing cell for a bind in a compilation unit is an error") {
    auto errors = [](std::string_view clause, std::string_view bind = "bind t m b();") {
        auto tree = SyntaxTree::fromText("config cfg; design t; " + std::string(clause) +
                                         R"( endconfig
module m; endmodule
module mid; endmodule
module t; endmodule
)" + std::string(bind));
        CompilationOptions options;
        options.topModules.emplace("cfg:config");
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);
        size_t count = 0;
        for (auto& diag : compilation.getAllDiagnostics())
            count += diag.code == diag::UnknownModule;
        return count;
    };
    CHECK(errors("instance t.b use nosuch;") == 1);
    // As for an instance that is written in t, the cell that isn't found is named as well.
    CHECK(errors("cell m use nosuch;") == 2);
    // So is a clause for the name of the target's module.
    CHECK(errors("cell mid use nosuch;", "bind mid m b();") == 1);
    CHECK(errors("") == 0);
}

// What a virtual interface type in a package and one in a compilation unit mean, as library of
// the interface / library of its child, and the errors. Libraries la and lb have the interfaces
// hi and ck, with other members; the text is in library work. Both orders of la and lb have to
// give the same.
static std::string designOfVirtualIface(const std::string& text,
                                        std::initializer_list<std::string_view> tops,
                                        const std::string& inLibB = "") {
    std::string result;
    for (bool swap : {false, true}) {
        SourceManager sm;
        SourceLibrary libA("la", swap ? 2 : 1), libB("lb", swap ? 1 : 2);
        auto treeA = SyntaxTree::fromText(R"(
interface ck; logic [7:0] s; endinterface
interface hi; ck b(); logic [7:0] s; modport m(input s); endinterface
interface oa; endinterface
interface mi; endinterface
)",
                                          sm, "source", "", {}, &libA);
        auto treeB = SyntaxTree::fromText(inLibB + R"(
interface ck; logic [15:0] s; endinterface
interface hi; ck b(); logic [15:0] s; modport m(input s); endinterface
module mi; endmodule
)",
                                          sm, "source", "", {}, &libB);
        auto tree = SyntaxTree::fromText(text, sm);

        CompilationOptions options;
        for (auto top : tops)
            options.topModules.emplace(top);
        Compilation compilation(options);
        compilation.addSyntaxTree(tree);
        compilation.addSyntaxTree(treeA);
        compilation.addSyntaxTree(treeB);

        std::string found;
        auto describe = [&](const Symbol* symbol) {
            if (!symbol)
                return;
            auto& ct = symbol->as<Type>().getCanonicalType();
            if (!ct.isVirtualInterface()) {
                found += " error";
                return;
            }
            auto& body = ct.as<VirtualInterfaceType>().iface.body;
            found += " " + std::string(body.getDefinition().sourceLibrary.name);
            if (auto b = body.find("b")) {
                auto& def = b->as<InstanceSymbol>().getDefinition();
                found += "/" + std::string(def.sourceLibrary.name);
            }
        };

        auto diags = compilation.getAllDiagnostics().filter(DefaultIgnoreWarnings);
        for (auto name : {"p", "pb"}) {
            if (auto package = compilation.getPackage(name))
                describe(package->find("V"));
        }
        for (auto unit : compilation.getCompilationUnits())
            describe(unit->find("U"));
        for (auto& diag : diags) {
            if (getDefaultSeverity(diag.code) < DiagnosticSeverity::Error)
                continue;

            found += " " + std::string(toString(diag.code));
            for (auto& note : diag.notes) {
                if (note.code == diag::NoteVirtualIfaceLibraries ||
                    note.code == diag::NoteVirtualIfaceNoLiblist ||
                    note.code == diag::NoteVirtualIfaceNestedLibraries) {
                    for (auto& arg : note.args)
                        found += "," + std::get<std::string>(arg);
                }
            }
        }

        if (swap && found != result)
            return "la first:" + result + ", lb first:" + found;
        result = found;
    }
    return result.empty() ? result : result.substr(1);
}

TEST_CASE("The design's library list chooses the interface of a type outside any instance") {
    // SVMake K-4923. The type was taken in the order in which the libraries are declared.
    const std::string decls = R"(
package p; typedef virtual hi V;
class db #(type T = int); static T q; endclass
class Q; virtual hi v; virtual hi.m w; function void f(); v = db#(virtual hi)::q; endfunction
endclass endpackage
typedef virtual hi U;
)";
    const std::string top = R"(; hi c(); p::Q o; U u;
initial begin o = new; o.v = c; o.w = c; u = c; p::db#(virtual hi)::q = c; o.f(); end endmodule
)";
    const std::string t = decls + "module t" + top;

    struct Case {
        const char* config;
        const char* due;
    };
    const Case cases[] = {
        {"design t; default liblist la lb;", "la/la la/la"},
        {"design t; default liblist lb la;", "lb/lb lb/lb"},
        {"design t; default liblist work lb la;", "lb/lb lb/lb"},
        // The list that a clause gives the top comes before the default list.
        {"design t; default liblist la; instance t liblist lb work;", "lb/lb lb/lb"},
        // A clause for the child applies in the type as well, one for an instance doesn't.
        {"design t; default liblist la; cell ck use lb.ck;", "la/lb la/lb"},
        {"design t; default liblist la lb; instance t.n liblist lb;", "la/la la/la"},
    };
    for (auto& c : cases) {
        INFO(c.config);
        CHECK(designOfVirtualIface("config c; " + std::string(c.config) + " endconfig\n" + t,
                                   {"c:config"}) == c.due);
    }

    // No list: the library of the package or the compilation unit. If it has no such interface
    // the type is found as without a config.
    const std::string noList = "config c; design t; endconfig\n";
    const std::string own = "interface hi; ck b(); endinterface interface ck; endinterface\n";
    const std::string plain = "typedef virtual hi U; package p; typedef virtual hi V; endpackage ";
    CHECK(designOfVirtualIface(noList + own + plain + "module t; hi c(); U u = c; endmodule",
                               {"c:config"}) == "work/work work/work");
    CHECK(designOfVirtualIface(noList + "module t; endmodule", {"c:config"},
                               "package pb; typedef virtual hi V; endpackage ") == "lb/lb");
    CHECK(designOfVirtualIface("config c; design t; default liblist work; endconfig "
                               "typedef virtual oa U; module t; endmodule",
                               {"c:config"}) == "la");
    CHECK(designOfVirtualIface(noList + "typedef virtual oa U; module t; endmodule",
                               {"c:config"}) == "la");

    // A module of the same name in an earlier library of the list can't be meant.
    CHECK(designOfVirtualIface("config c; design t; default liblist lb la; endconfig "
                               "typedef virtual mi U; module t; endmodule",
                               {"c:config"}) == "la");

    // A nested module of that name elsewhere hides nothing here.
    CHECK(designOfVirtualIface("config c; design t; default liblist lb la work; endconfig "
                               "typedef virtual hi U; module t; "
                               "module hi; endmodule endmodule",
                               {"c:config"}) == "lb/lb");
}

TEST_CASE("Designs with one library list share the virtual interface types outside of them") {
    // SVMake K-4788. Each config block was taken for a design of its own, though all say the same.
    const std::string decls = "package p; typedef virtual hi V; class Q; virtual hi v; endclass "
                              "endpackage\ntypedef virtual hi U;\n";
    std::string text = decls;
    for (auto top : {"t1", "t2", "t9"}) {
        text += "module " + std::string(top) +
                "; hi c(); p::Q o; U u; virtual hi w; "
                "initial begin o = new; o.v = c; u = c; w = c; end endmodule\n";
    }

    auto run = [&](std::string_view first, std::string_view second) {
        const std::string configs = "config c1; design t1; " + std::string(first) +
                                    " endconfig\nconfig c9; design t9; " + std::string(first) +
                                    " endconfig\nconfig c2; design t2; " + std::string(second) +
                                    " endconfig\n";
        INFO(configs);
        auto result = designOfVirtualIface(configs + text, {"c1:config", "c2:config"});
        CHECK(designOfVirtualIface(configs + text, {"c9:config", "c2:config"}) == result);
        return result;
    };

    CHECK(run("default liblist la;", "default liblist la;") == "la/la la/la");
    CHECK(run("default liblist lb la;", "default liblist lb la;") == "lb/lb lb/lb");
    CHECK(run("default liblist lb;", "default liblist la; instance t2 liblist lb;") ==
          "lb/lb lb/lb");

    // Cell clauses count: what they name, and for which cell they are.
    const std::string la = "default liblist la; ";
    const std::string laLb = "la/lb la/lb";
    auto same = [&](std::string clauses) { return run(la + clauses, la + clauses); };
    CHECK(same("cell ck use lb.ck;") == laLb);
    CHECK(same("cell la.ck use lb.ck;") == laLb);
    CHECK(same("cell x use lb.ck; cell ck use lb.ck;") == laLb);

    // An instance clause never applies in the type, so it makes no other design. Nor does a
    // clause with the list that is in force anyway.
    CHECK(run("default liblist lb;", "default liblist lb; instance t2.n use la.ck;") ==
          "lb/lb lb/lb");
    CHECK(run("default liblist lb;", "default liblist lb; instance t2.n liblist lb;") ==
          "lb/lb lb/lb");
    CHECK(same("cell ck liblist la;") == "la/la la/la");

    // What is not the same has no answer as long as nothing is assigned, and then the types are as
    // they are without a config, in the order in which the libraries are declared. That is only for
    // what the designs do bind differently, here ck, or hi as well (SVMake K-4788).
    const std::string byOrder = "la first: la/la la/la, lb first: lb/lb lb/lb";
    const std::string ckByOrder = "la first: la/la la/la, lb first: la/lb la/lb";
    auto undecided = [&](std::string_view first, std::string_view second, std::string_view due) {
        const std::string configs = "config c1; design t1; " + std::string(first) +
                                    " endconfig\nconfig c2; design t2; " + std::string(second) +
                                    " endconfig\nconfig c3; design t1; endconfig "
                                    "module t1; endmodule module t2; endmodule\n";
        INFO(configs);
        CHECK(designOfVirtualIface(configs + decls, {"c1:config", "c2:config"}) == due);
    };
    undecided("default liblist la;", "default liblist lb;", byOrder);
    undecided("default liblist la;", "default liblist la lb;", "la/la la/la");
    undecided(la, la + "cell ck use lb.ck;", ckByOrder);
    undecided(la + "cell ck use lb.ck;", la, ckByOrder);
    undecided(la + "cell ck use lb.ck;", la + "cell ck use la.ck;", ckByOrder);
    undecided(la + "cell ck use lb.ck;", la + "cell ck use lb.hi;", ckByOrder);
    undecided(la + "cell ck use lb.ck;", la + "cell ck use lb.ck:config;", ckByOrder);
    undecided(la + "cell ck liblist lb;", la + "cell ck liblist la;", ckByOrder);
    undecided(la + "cell ck liblist lb;", la + "cell ck use lb.ck;", laLb);
    undecided(la + "cell la.ck use lb.ck;", la + "cell ck use lb.ck;", laLb);
    undecided(la + "cell la.ck use lb.ck;", la + "cell lb.ck use lb.ck;", ckByOrder);
    undecided(la + "cell ck use lb.ck;", la + "cell x use lb.ck;", ckByOrder);
    undecided(la + "cell x use #(.P(1));", la + "cell x use #(.P(1));", "la/la la/la");

    // Blocks that can give an instance another list. A type in there has the list of the instance
    // (SVMake K-4941), and those outside of the design are as both blocks say.
    CHECK(same("cell ck liblist lb;") == laLb);
    for (auto clause : {"cell x use c3:config;", "cell la.x use c3:config;", "cell x use work.c3;"})
        CHECK(same(clause) == "la/la la/la");
    for (std::string clause : {".n liblist lb;", ".n.g[1].m liblist lb;", ".n use c3:config;",
                               ".n use c3;"}) {
        undecided(la + "instance t1" + clause, la, "la/la la/la");
        undecided(la, la + "instance t2" + clause, "la/la la/la");
    }

    // So does a top without a config.
    CHECK(designOfVirtualIface("config c1; design t1; default liblist lb; endconfig "
                               "module t1; endmodule module t2; endmodule " +
                                   decls,
                               {"c1:config", "t2"}) ==
          "la first: la/la la/la, lb first: lb/lb lb/lb");
}

TEST_CASE("An interface from another library than the list and a type in a package") {
    // The type follows the list of the design, the instance its clauses. A type outside of the
    // design is what arrives in it, so this is right in both orders of the libraries; a type in a
    // module is in the design and keeps the interface of its list. Refused before SVMake K-4788.
    const std::string text = R"(
package p; class Q; virtual hi v; endclass endpackage
module k; hi c(); p::Q o; initial begin o = new; o.v = c; end endmodule
module t; k y(); endmodule
config n; design k; default liblist lb work; endconfig
)";
    for (auto clause : {"instance t.y liblist lb work;", "instance t.y.c liblist lb;",
                        "instance t.y.c use lb.hi;", "cell hi use lb.hi;", "cell hi liblist lb;",
                        "instance t.y use work.n:config;"}) {
        INFO(clause);
        CHECK(designOfVirtualIface("config c; design t; default liblist la work lb; " +
                                       std::string(clause) + " endconfig\n" + text,
                                   {"c:config"}) == "");
    }

    // Without a list the type has the interface of the library that it is written in, if nothing
    // else arrives.
    const std::string fromB = "package pb; class Q; virtual hi v; endclass endpackage ";
    const std::string assignB = "module t; hi c(); pb::Q o; initial o.v = c; endmodule "
                                "interface hi; endinterface";
    CHECK(designOfVirtualIface("config c; design t; endconfig " + assignB, {"c:config"},
                               fromB) == "");
    CHECK(designOfVirtualIface("config c; design t; default liblist work lb; endconfig " + assignB,
                               {"c:config"}, fromB) == "");
    CHECK(designOfVirtualIface("config c; design t; instance t.c use lb.hi; endconfig " + assignB,
                               {"c:config"}, fromB) == "");

    // A clause that changes only a child, with one config and with two: the type has the child that
    // is in the interface it is assigned (SVMake K-4788).
    std::string child = "package p; class Q; virtual hi v; endclass endpackage ";
    for (std::string n : {"1", "2"}) {
        child += "module t" + n + "; hi c(); p::Q o; initial o.v = c; endmodule config c" + n +
                 "; design t" + n + "; default liblist la work; instance t" + n +
                 ".c liblist la work; instance t" + n + ".c.b liblist lb; endconfig ";
    }
    CHECK(designOfVirtualIface(child, {"c1:config"}) == "");
    CHECK(designOfVirtualIface(child, {"c1:config", "c2:config"}) == "");

    // So it is for a type in a module, where the list always counted.
    CHECK(designOfVirtualIface("config c; design t; default liblist la work; "
                               "instance t.c use lb.hi; endconfig "
                               "module t; hi c(); virtual hi v; initial v = c; endmodule",
                               {"c:config"}) == "BadAssignment,hi,la,hi,lb");

    // Interfaces with other names need no such note, nor do those from one library.
    CHECK(designOfVirtualIface("config c; design t; default liblist la work; endconfig "
                               "package p; class Q; virtual oa v; endclass endpackage "
                               "module t; hi c(); p::Q o; initial o.v = c; endmodule",
                               {"c:config"}) == "BadAssignment");
    CHECK(designOfVirtualIface("config c; design t; default liblist la work; endconfig "
                               "interface pi #(int P = 1); endinterface "
                               "package p; class Q; virtual pi v; endclass endpackage "
                               "module t; pi #(2) c(); p::Q o; initial o.v = c; endmodule",
                               {"c:config"}) == "BadAssignment");

    // An array of them has one type for all elements.
    CHECK(designOfVirtualIface("config c; design t; default liblist la work; "
                               "instance t.c liblist lb; endconfig "
                               "package p; class Q; virtual hi v[2]; endclass endpackage "
                               "module t; hi c[2](); p::Q o; initial o.v = c; endmodule",
                               {"c:config"}) == "");
}

TEST_CASE("A type in an instance with a library list of its own, below two config blocks") {
    // Lists are inherited downward (33.4.1.5), and the type stands in the same instance as the
    // interface it is assigned (SVMake K-4941). This ran in one order of the libraries.
    auto run = [](std::string_view clause, bool swap) {
        SourceManager sm;
        SourceLibrary libA("la", swap ? 2 : 1), libB("lb", swap ? 1 : 2);
        auto source = [&](const char* width, SourceLibrary& lib) {
            return SyntaxTree::fromText("interface ck; logic [" + std::string(width) +
                                            ":0] s; endinterface interface hi; ck b(); "
                                            "endinterface",
                                        sm, "source", "", {}, &lib);
        };

        std::string text = "module k; hi c(); virtual hi v; initial v = c; "
                           "endmodule "
                           "config e; design k; default liblist lb work; endconfig ";
        for (std::string n : {"1", "2"}) {
            std::string rule(clause);
            if (auto pos = rule.find('@'); pos != std::string::npos)
                rule.replace(pos, 1, "t" + n);
            text += "module t" + n + "; k y(); endmodule config c" + n + "; design t" + n +
                    "; default liblist la work; " + rule + " endconfig ";
        }

        CompilationOptions options;
        options.topModules.emplace("c1:config");
        options.topModules.emplace("c2:config");
        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(text, sm));
        compilation.addSyntaxTree(source("7", libA));
        compilation.addSyntaxTree(source("15", libB));

        std::string result;
        for (auto& diag : compilation.getAllDiagnostics()) {
            if (getDefaultSeverity(diag.code) >= DiagnosticSeverity::Error)
                result += std::string(toString(diag.code)) + " ";
        }
        for (auto top : {"t1.y.v", "t2.y.v"}) {
            auto& type = compilation.getRoot().lookupName<VariableSymbol>(top).getType();
            auto& body = type.getCanonicalType().as<VirtualInterfaceType>().iface.body;
            auto& child = body.find("b")->as<InstanceSymbol>();
            result += std::string(body.getDefinition().sourceLibrary.name) + "/" +
                      std::string(child.getDefinition().sourceLibrary.name) + " ";
        }
        return result;
    };

    for (auto clause : {"instance @.y liblist lb work;", "cell k liblist lb work;",
                        "instance @.y use work.e:config;", "instance @.y use work.e;",
                        "cell k use work.e:config;"}) {
        INFO(clause);
        CHECK(run(clause, true) == "lb/lb lb/lb ");
        CHECK(run(clause, false) == "lb/lb lb/lb ");
    }

    // Without such a clause the order of the libraries has no say.
    for (bool swap : {false, true})
        CHECK(run("", swap) == "la/la la/la ");
}

TEST_CASE("A virtual interface type in a module outside of two designs that agree") {
    // The names in such a module are found without a config, and so are the cells in its types,
    // whichever type is seen first. Only the interfaces of lb have a member z.
    auto run = [](bool swap, std::string_view name, std::string_view second) {
        SourceManager sm;
        SourceLibrary libA("la", swap ? 2 : 1), libB("lb", swap ? 1 : 2);
        const std::string unused = "module " + std::string(name) +
                                   "; virtual lb_only y; virtual hi v; virtual hh w; class C; virtual hi x; "
                                   "function int f(); return x.b.z; endfunction endclass "
                                   "int n; initial n = v.b.z + w.i.b.z + y.b.z; endmodule ";
        const std::string text = unused + R"(
interface hh; hi i(); endinterface
package p; typedef virtual lb_only V; endpackage
module t1; p::V v; initial $display($bits(v.b.s)); endmodule
module t2; endmodule
config c1; design t1; default liblist la work; endconfig
config c2; design t2; default liblist la work; )" +
                                 std::string(second) + " endconfig";
        CompilationOptions options;
        options.topModules.emplace("c1:config");
        options.topModules.emplace("c2:config");
        Compilation compilation(options);
        compilation.addSyntaxTree(SyntaxTree::fromText(text, sm));
        compilation.addSyntaxTree(SyntaxTree::fromText(
            "interface ck; logic [7:0] s; endinterface interface hi; ck b(); endinterface", sm,
            "source", "", {}, &libA));
        compilation.addSyntaxTree(SyntaxTree::fromText(
            "interface ck; logic [15:0] s; int z; endinterface interface hi; ck b(); "
            "endinterface interface lb_only; ck b(); endinterface",
            sm, "source", "", {}, &libB));

        size_t errors = 0;
        for (auto& diag : compilation.getAllDiagnostics())
            errors += getDefaultSeverity(diag.code) >= DiagnosticSeverity::Error;

        auto& type = compilation.getPackage("p")->find("V")->as<Type>().getCanonicalType();
        auto& child = type.as<VirtualInterfaceType>().iface.body.find("b")->as<InstanceSymbol>();
        CHECK(child.getDefinition().sourceLibrary.name == "la");
        return errors;
    };

    for (auto name : {"a_unused", "z_unused"}) {
        CHECK(run(true, name, "") == 0);
        CHECK(run(true, name, "instance t2 liblist la work;") == 0);
        CHECK(run(false, name, "") > 0);
    }
}

TEST_CASE("The interface of a type in the parameter override of a config") {
    // The override of the design's config is under the list of the design, and that of a nested
    // config under the list there, `lb work`: lb.hi with its own child (SVMake K-4941).
    const std::string text = R"(
module k #(type T = int); hi c(); T v; initial v = c; endmodule
module m; k #(virtual hi) y(); endmodule
module t; k y(); m n(); endmodule
)";
    CHECK(designOfVirtualIface("config c; design t; default liblist lb work la; "
                               "instance t.y use #(.T(virtual hi)); endconfig " +
                                   text,
                               {"c:config"}) == "");
    CHECK(designOfVirtualIface("config e; design m; default liblist lb work; "
                               "instance m.y use #(.T(virtual hi)); endconfig "
                               "config c; design t; default liblist la work; "
                               "instance t.y use #(.T(virtual hi)); "
                               "instance t.n use work.e:config; endconfig " +
                                   text,
                               {"c:config"}) == "");
}
