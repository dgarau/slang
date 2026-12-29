// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT

#include "AnalysisTests.h"

// Owns a Compilation + AnalysisManager pair, runs analysis on the supplied code
// snippet, asserts no diagnostics, and exposes the resulting procedures.
struct SensitivityHarness {
    Compilation compilation;
    AnalysisManager analysisManager;
    std::vector<const AnalyzedProcedure*> procs;

    SensitivityHarness(std::string_view code, AnalysisOptions options = {}) :
        analysisManager(options) {
        analysisManager.addListener([this](const AnalyzedProcedure& proc) {
            if (proc.analyzedSymbol->kind != SymbolKind::Subroutine)
                procs.push_back(&proc);
        });
        auto diags = analyze(std::string(code), compilation, analysisManager);
        CHECK_DIAGS_EMPTY;
    }

    SensitivityList sensitivity(size_t idx = 0) const {
        REQUIRE(procs.size() > idx);
        return procs[idx]->getSensitivityList();
    }
};

// Checks that the read-set of a sensitivity list contains exactly the supplied
// signal names (order-insensitive).
static void checkSensitivityNames(const SensitivityList& sensit,
                                  std::initializer_list<std::string_view> expected) {
    std::set<std::string_view> names;
    for (auto& rr : sensit.reads)
        names.insert(rr.symbol->name);
    CHECK(names == std::set<std::string_view>(expected));
}

using SLK = SensitivityList::Kind;

TEST_CASE("Sensitivity list - always_comb") {
    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    always_comb begin
        y = a & b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always_latch") {
    SensitivityHarness h(R"(
module m;
    logic en, d, q;
    always_latch begin
        if (en)
            q = d;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"en", "d"});
}

TEST_CASE("Sensitivity list - always_ff explicit") {
    SensitivityHarness h(R"(
module m(input logic clk);
    logic [7:0] count;
    always_ff @(posedge clk) begin
        count <= count + 1;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Explicit);
    REQUIRE(sensit.timingControl != nullptr);
    CHECK(sensit.timingControl->kind == TimingControlKind::SignalEvent);
    checkSensitivityNames(sensit, {"clk"});
}

TEST_CASE("Sensitivity list - always with explicit event list") {
    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    always @(a or b) begin
        y = a & b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Explicit);
    REQUIRE(sensit.timingControl != nullptr);
    CHECK(sensit.timingControl->kind == TimingControlKind::EventList);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always @*") {
    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    always @(*) begin
        y = a & b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always @* lvalue-only signal excluded") {
    SensitivityHarness h(R"(
module m;
    logic a, y;
    always @(*) begin
        y = a;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

TEST_CASE("Sensitivity list - always @* read-write signal stays in sensitivity") {
    SensitivityHarness h(R"(
module m;
    logic a, y;
    always @(*) y = y ^ a;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    // y is read on the RHS, so it IS in the sensitivity list.
    // (always_comb would exclude y because it is also driven; @* does not.)
    checkSensitivityNames(sensit, {"a", "y"});
}

TEST_CASE("Sensitivity list - always @* timing-control identifier excluded") {
    SensitivityHarness h(R"(
module m;
    logic clk, a, b, y;
    always @(*) begin
        y = a;
        @(posedge clk)
            y = b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always @* vs always_comb function body reads") {
    auto& combCode = R"(
module m;
    logic a, b, y;
    function logic f(input logic x);
        return x & b;
    endfunction
    always_comb y = f(a);
endmodule
)";

    auto& starCode = R"(
module m;
    logic a, b, y;
    function logic f(input logic x);
        return x & b;
    endfunction
    always @(*) y = f(a);
endmodule
)";

    // --- always_comb: should see both a and b ---
    {
        SensitivityHarness h(combCode);
        auto sensit = h.sensitivity();
        CHECK(sensit.kind == SLK::Implicit);
        checkSensitivityNames(sensit, {"a", "b"});
    }

    // --- always @*: should see only a, not b ---
    {
        SensitivityHarness h(starCode);
        auto sensit = h.sensitivity();
        CHECK(sensit.kind == SLK::Implicit);
        checkSensitivityNames(sensit, {"a"});
    }
}

TEST_CASE("Sensitivity list - initial block has no sensitivity") {
    SensitivityHarness h(R"(
module m;
    logic a;
    initial begin
        a = 1;
    end
endmodule
)");
    CHECK(h.sensitivity().kind == SLK::None);
}

TEST_CASE("Sensitivity list - locals excluded from always_comb") {
    // 'temp' is a static local variable; it must not appear in the sensitivity
    // list even though it is read on the RHS. Only the external input 'a'
    // should be present.
    SensitivityHarness h(R"(
module m;
    logic a, y;
    always_comb begin
        static logic temp = 0;
        y = a | temp;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

TEST_CASE("Sensitivity list - always @* static local excluded") {
    SensitivityHarness h(R"(
module m;
    logic a, y;
    always @(*) begin
        static logic temp;
        temp = a;       // reads 'a' (external), writes 'temp' (local)
        y = temp;       // reads 'temp' (local, must be excluded)
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

TEST_CASE("Sensitivity list - continuous assignment") {
    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    assign y = a & b;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always_comb written signal excluded") {
    SensitivityHarness h(R"(
module m;
    logic a, y;
    always_comb y = y ^ a;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

TEST_CASE("Sensitivity list - always_comb partially driven vector") {
    // vec[3:0] is written; vec[7:4] is only read.
    // Only the undriven half should appear in the sensitivity list.
    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic [3:0] y;
    always_comb begin
        vec[3:0] = 4'h0;         // drives bits [3:0]
        y = vec[7:4];            // reads bits [7:4]
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 4);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - always_comb function-driven signal excluded") {
    SensitivityHarness h(R"(
module m;
    logic a, y, tmp;
    function void compute(input logic x);
        tmp = x;
    endfunction
    always_comb begin
        compute(a);
        y = tmp;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

TEST_CASE("Sensitivity list - always_comb partial select (LSP)") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic y;
    always_comb begin
        y = vec[3:1];
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 1);
    CHECK(sensit.reads[0].bitRange.second == 3);
}

TEST_CASE("Sensitivity list - always_comb nets (wires)") {
    SensitivityHarness h(R"(
module m(input wire a, input wire b, output logic y);
    always_comb begin
        y = a & b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always_comb class instance method body not inlined") {
    SensitivityHarness h(R"(
module m;
    class MyClass;
        logic x;
        function logic get(logic v);
            return v & x;
        endfunction
    endclass
    MyClass obj = new;
    logic a, result;
    always_comb begin
        result = obj.get(a);
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "obj"});
}

TEST_CASE("Sensitivity list - always_comb static class method inlines body reads") {
    // A static class method referenced via the scope-resolution operator
    // behaves like a plain function: its body reads are inlined into the
    // caller's implicit sensitivity list.
    SensitivityHarness h(R"(
module m;
    logic ext_sig;
    class MyClass;
        static function logic compute(logic v);
            return v & ext_sig;
        endfunction
    endclass
    logic a, result;
    always_comb begin
        result = MyClass::compute(a);
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "ext_sig"});
}

TEST_CASE("Sensitivity list - always @* delay expression excluded") {
    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    logic [7:0] dly;
    always @(*) begin
        y = a;
        #dly
        y = b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always_comb immediate assertion condition contributes") {
    SensitivityHarness h(R"(
module m;
    logic b, c, e, disable_error;
    logic a;
    always_comb begin
        a = b & c;
        A1: assert (a != e) else if (!disable_error) $error("failed");
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"b", "c", "e"});
}

TEST_CASE("Sensitivity list - immediate assertion conditions in functions and @* contribute") {
    SensitivityHarness h1(R"(
module m;
    logic a, b, y;
    function automatic void check();
        assert (b);
    endfunction
    always_comb begin
        y = a;
        check();
    end
endmodule
)");
    auto sensit = h1.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});

    SensitivityHarness h2(R"(
module m;
    logic c, d, z;
    always @* begin
        z = c;
        assert (d);
    end
endmodule
)");
    sensit = h2.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"c", "d"});
}

// ---------------------------------------------------------------------------
// Wait-statement timing-control expressions (LRM 9.4.2.5)
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - always @* wait condition excluded") {
    SensitivityHarness h(R"(
module m;
    logic done, a, b, y;
    always @(*) begin
        y = a;
        wait (done)
            y = b;
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

TEST_CASE("Sensitivity list - always @* wait_order events excluded") {
    SensitivityHarness h(R"(
module m;
    event e1, e2;
    logic a, y;
    always @(*) begin
        y = a;
        wait_order (e1, e2);
    end
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

// ---------------------------------------------------------------------------
// Continuous-assign function-body inlining
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - continuous assign default") {
    // Default behaviour (flag not set): the sensitivity of an assign covers only
    // signals directly visible in the assignment expression. Function-body reads
    // are NOT expanded, consistent with always @* semantics.
    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    function logic f(input logic x);
        return x & b;   // b is an upward reference inside the function
    endfunction
    assign y = f(a);
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a"});
}

TEST_CASE("Sensitivity list - continuous assign with flag") {
    AnalysisOptions opts;
    opts.flags |= AnalysisFlags::InlineContAssignFunctionReads;

    SensitivityHarness h(R"(
module m;
    logic a, b, y;
    function logic f(input logic x);
        return x & b;
    endfunction
    assign y = f(a);
endmodule
)",
                         opts);
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"a", "b"});
}

// ---------------------------------------------------------------------------
// Struct / union member partial-select sensitivity
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - always_comb packed struct member read") {
    SensitivityHarness h(R"(
module m;
    typedef struct packed {
        logic [3:0] hi;
        logic [3:0] lo;
    } packed_t;
    packed_t s;
    logic [3:0] y;
    always_comb y = s.hi;   // only the upper nibble is read
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 4);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - always_comb packed struct two members read") {
    SensitivityHarness h(R"(
module m;
    typedef struct packed {
        logic [3:0] hi;
        logic [3:0] lo;
    } packed_t;
    packed_t s;
    logic [7:0] y;
    always_comb y = {s.hi, s.lo};
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - always_comb union member read") {
    SensitivityHarness h(R"(
module m;
    typedef union packed {
        logic [7:0] bytes;
        struct packed { logic [3:0] hi; logic [3:0] lo; } nibbles;
    } union_t;
    union_t u;
    logic [7:0] y;
    always_comb y = u.bytes;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"u"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

// ---------------------------------------------------------------------------
// Array element-select sensitivity
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - assign array constant index") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] arr [0:3];
    logic [7:0] y;
    assign y = arr[2];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"arr"});
}

TEST_CASE("Sensitivity list - assign array variable index") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] arr [0:3];
    logic [1:0] idx;
    logic [7:0] y;
    assign y = arr[idx];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"arr", "idx"});
}

TEST_CASE("Sensitivity list - always_comb array constant index") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] arr [0:3];
    logic [7:0] y;
    always_comb y = arr[1];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"arr"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 8);
    CHECK(sensit.reads[0].bitRange.second == 15);
}

TEST_CASE("Sensitivity list - always_comb static class prop function call") {
    SensitivityHarness h(R"(
class C;
    static int i = 4;
endclass

function automatic C foo(int q);
    C c = new;
    return c;
endfunction

module m;
    int j;
    always_comb foo(j).i = 1;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"j"});
}

TEST_CASE("Sensitivity list - always_comb array variable index") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] arr [0:3];
    logic [1:0] idx;
    logic [7:0] y;
    always_comb y = arr[idx];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"arr", "idx"});
}

TEST_CASE("Sensitivity list - always @* array variable index") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] arr [0:3];
    logic [1:0] idx;
    logic [7:0] y;
    always @(*) y = arr[idx];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"arr", "idx"});
}

// ---------------------------------------------------------------------------
// always @* identifier vs LSP sensitivity
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - always @* constant bit-select default") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic out;
    always @(*) out = vec[5];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - always @* constant bit-select with flag") {
    AnalysisOptions opts;
    opts.flags = AnalysisFlags::AlwaysStarUsesLSPs;

    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic out;
    always @(*) out = vec[5];
endmodule
)",
                         opts);
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 5);
    CHECK(sensit.reads[0].bitRange.second == 5);
}

TEST_CASE("Sensitivity list - always @* multiple selects collapse") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic [1:0] out;
    always @(*) out = {vec[5], vec[2]};
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    CHECK(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

// ---------------------------------------------------------------------------
// assign identifier vs LSP sensitivity
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - assign constant bit-select default") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic out;
    assign out = vec[5];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - assign constant bit-select with flag") {
    AnalysisOptions opts;
    opts.flags = AnalysisFlags::ContAssignUsesLSPs;

    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic out;
    assign out = vec[5];
endmodule
)",
                         opts);
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 5);
    CHECK(sensit.reads[0].bitRange.second == 5);
}

TEST_CASE("Sensitivity list - always_comb bit-select still uses LSP") {
    SensitivityHarness h(R"(
module m;
    logic [7:0] vec;
    logic out;
    always_comb out = vec[5];
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"vec"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 5);
    CHECK(sensit.reads[0].bitRange.second == 5);
}

// ---------------------------------------------------------------------------
// Unpacked struct / union sensitivity
// ---------------------------------------------------------------------------

TEST_CASE("Sensitivity list - always_comb unpacked struct member read") {
    SensitivityHarness h(R"(
module m;
    typedef struct {
        logic [3:0] a;
        logic [3:0] b;
    } unpacked_t;
    unpacked_t s;
    logic [3:0] y;
    always_comb y = s.b;   // only field 'b' is read
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 4);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - always_comb unpacked struct first member read") {
    SensitivityHarness h(R"(
module m;
    typedef struct {
        logic [3:0] a;
        logic [3:0] b;
    } unpacked_t;
    unpacked_t s;
    logic [3:0] y;
    always_comb y = s.a;   // only field 'a' is read
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 3);
}

TEST_CASE("Sensitivity list - always_comb unpacked struct two members read") {
    SensitivityHarness h(R"(
module m;
    typedef struct {
        logic [3:0] a;
        logic [3:0] b;
    } unpacked_t;
    unpacked_t s;
    logic [7:0] y;
    always_comb y = {s.b, s.a};
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
}

TEST_CASE("Sensitivity list - always_comb unpacked union member read") {
    SensitivityHarness h(R"(
module m;
    typedef union {
        logic [3:0] x;
        logic [7:0] y;
    } union_t;
    union_t u;
    logic [3:0] z;
    always_comb z = u.x;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"u"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 3);
}

TEST_CASE("Sensitivity list - assign unpacked struct member read") {
    SensitivityHarness h(R"(
module m;
    typedef struct {
        logic [3:0] a;
        logic [3:0] b;
    } unpacked_t;
    unpacked_t s;
    logic [3:0] y;
    assign y = s.b;
endmodule
)");
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 0);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

TEST_CASE("Sensitivity list - assign unpacked struct member read with flag") {
    AnalysisOptions opts;
    opts.flags = AnalysisFlags::ContAssignUsesLSPs;

    SensitivityHarness h(R"(
module m;
    typedef struct {
        logic [3:0] a;
        logic [3:0] b;
    } unpacked_t;
    unpacked_t s;
    logic [3:0] y;
    assign y = s.b;
endmodule
)",
                         opts);
    auto sensit = h.sensitivity();
    CHECK(sensit.kind == SLK::Implicit);
    checkSensitivityNames(sensit, {"s"});
    REQUIRE(sensit.reads.size() == 1);
    CHECK(sensit.reads[0].bitRange.first == 4);
    CHECK(sensit.reads[0].bitRange.second == 7);
}

// What every procedure of a module answers, copied while it is analyzed: the pointers that
// SensitivityHarness keeps do not outlive the analysis of a scope with many procedures.
struct AllProcedures {
    struct Proc {
        SensitivityList list;
        std::vector<ReadRange> reads;
        size_t drivers;
    };
    Compilation compilation;
    AnalysisManager analysisManager;
    std::vector<Proc> procs;

    AllProcedures(std::string_view code) {
        analysisManager.addListener([this](const AnalyzedProcedure& proc) {
            if (proc.analyzedSymbol->kind == SymbolKind::Subroutine)
                return;
            auto reads = proc.getReadSet();
            procs.push_back({proc.getSensitivityList(),
                             {reads.begin(), reads.end()},
                             proc.getDrivers().size()});
        });
        // An inferred latch is no concern here.
        auto diags = analyze(std::string(code), compilation, analysisManager);
        for (auto& diag : diags)
            CHECK(!diag.isError());
    }

    const SensitivityList& sensitivity(size_t idx) const {
        REQUIRE(procs.size() > idx);
        return procs[idx].list;
    }
};

// The procedures' listed names, in order of the blocks (SVMake K-3857, K-3858).
static void checkAllSensitivity(const AllProcedures& h,
                                std::initializer_list<std::initializer_list<std::string_view>> expected) {
    REQUIRE(h.procs.size() == expected.size());
    size_t index = 0;
    for (auto& names : expected) {
        INFO("procedure " << index);
        checkSensitivityNames(h.sensitivity(index++), names);
    }
}

TEST_CASE("Sensitivity list - force, release and deassign targets are not listed (SVMake K-3857, K-3858)") {
    AllProcedures h(R"(
module m;
    logic g, d;
    logic q0, q1, q2, q3, q4, q5, q6, qa, qb;
    wire [3:0] w;
    wire n;
    assign w = {4{d}};
    assign n = d;
    always @* if (g) force q0 = d;
    always @* if (g) release q1;
    always @* if (g) deassign q2;
    always_comb if (g) force q3 = d;
    always_comb if (g) release q4;
    always_latch if (g) deassign q5;
    always_comb if (g) force {qa, qb} = {d, d};
    always_comb if (g) release w[2];
    always @* if (g) force n = 1'b1;
    always @* release q6;
endmodule
)");
    // The two continuous assignments come first.
    checkAllSensitivity(h, {{"d"}, {"d"}, {"g", "d"}, {"g"}, {"g"}, {"g", "d"}, {"g"}, {"g"},
                            {"g", "d"}, {"g"}, {"g"}, {}});
    CHECK(h.sensitivity(11).kind == SLK::None);

    // The target is in the read set, flagged.
    for (size_t i = 2; i < h.procs.size(); i++) {
        size_t targets = 0;
        for (auto& rr : h.procs[i].reads)
            targets += rr.isOverrideTarget;
        CHECK(targets == (i == 8 ? 2 : 1));
    }
}

TEST_CASE("Sensitivity list - an override target that is also read is listed (SVMake K-3857, K-3858)") {
    AllProcedures h(R"(
module m;
    logic g;
    logic [3:0] q0, q1, q2;
    logic y0, y1, y2, y3;
    wire [3:0] w;
    assign w = {4{g}};
    always @* begin if (g) release q0; y0 = q0[0]; end
    always_comb begin if (g) deassign q1; y1 = q1[2]; end
    always_comb begin if (g) force q2 = {3'b0, ~y3}; y2 = q2[1]; end
    always_comb begin if (g) release w[3]; y3 = w[0]; end
endmodule
)");
    checkAllSensitivity(h, {{"g"}, {"g", "q0"}, {"g", "q1"}, {"g", "q2", "y3"}, {"g", "w"}});

    // In an always_comb only the bits that are read.
    auto rangeOf = [&](size_t index, std::string_view name) {
        std::pair<uint64_t, uint64_t> result{99, 99};
        size_t count = 0;
        for (auto& rr : h.sensitivity(index).reads) {
            if (rr.symbol->name == name) {
                result = rr.bitRange;
                count++;
            }
        }
        CHECK(count == 1);
        return result;
    };
    CHECK(rangeOf(2, "q1") == std::pair<uint64_t, uint64_t>{2, 2});
    CHECK(rangeOf(3, "q2") == std::pair<uint64_t, uint64_t>{1, 1});
    CHECK(rangeOf(4, "w") == std::pair<uint64_t, uint64_t>{0, 0});
}

TEST_CASE("Sensitivity list - override targets in a called function (SVMake K-3857, K-3858)") {
    AllProcedures h(R"(
module m;
    logic g, q, r, y;
    function void f(); if (g) release q; endfunction
    function void k(); if (g) force r = 1'b1; y = r; endfunction
    always_comb f();
    always_comb k();
endmodule
)");
    checkAllSensitivity(h, {{"g"}, {"g", "r"}});
}

TEST_CASE("Clock inference - a force, release or deassign target is an appearance of the clock "
          "(SVMake K-3857)") {
    // 16.14.6: no term of the event expression may appear anywhere else in the body.
    for (auto stmt : {"release clk;", "deassign clk;", "force clk = 1'b0;"}) {
        auto code = R"(
module m;
    logic clk, a, b;
    always @(posedge clk) begin
        if (b) )" + std::string(stmt) +
                    R"(
        assert property (a);
    end
endmodule
)";
        Compilation compilation;
        AnalysisManager analysisManager;
        auto diags = analyze(code, compilation, analysisManager);
        INFO(stmt);
        REQUIRE(diags.size() == 1);
        CHECK(diags[0].code == diag::AssertionNoClock);
    }
}

TEST_CASE("Sensitivity list - a procedural assign is no write of an always_comb (SVMake K-3859)") {
    AllProcedures h(R"(
module m;
    logic g, d, e;
    logic [3:0] q0, q1, q2, q3, q4, q5, q6, q7;
    logic y0, y1, y2, y3, y4, y5, y6, y7;
    always_comb begin if (g) assign q0 = {4{d}}; y0 = q0[1]; end
    always_latch begin if (g) assign q1 = {4{d}}; y1 = q1[1]; end
    always_comb begin if (g) q2 = {4{d}}; y2 = q2[1]; end
    always_comb begin if (g) assign q3 = {4{d}}; else q3 = {4{e}}; y3 = q3[1]; end
    always_comb begin if (g) assign q4 = {4{d}}; else q4[1:0] = {2{e}}; y4 = q4[3] & q4[0]; end
    always_comb begin if (g) assign q5 = {4{d}}; q6[0] = e; y5 = q5[0] & q6[0]; end
    function void f(); if (g) assign q7 = {4{d}}; endfunction
    always_comb begin f(); y6 = q7[2]; end
endmodule
)");
    checkAllSensitivity(h, {{"g", "d", "q0"}, {"g", "d", "q1"}, {"g", "d"}, {"g", "d", "e"},
                            {"g", "d", "e", "q4"}, {"g", "d", "e", "q5"}, {"g", "d", "q7"}});
    for (auto& rr : h.sensitivity(4).reads) {
        if (rr.symbol->name == "q4")
            CHECK(rr.bitRange == std::pair<uint64_t, uint64_t>{3, 3});
    }

    // It is a driver as before.
    CHECK(h.procs[0].drivers == 2);
    CHECK(h.procs[6].drivers == 2);
}

TEST_CASE("Sensitivity list - an ordinary write in a called function (SVMake K-3859)") {
    AllProcedures h(R"(
module m;
    logic g, d, q, r, y, z;
    function void f(); q = d; endfunction
    function void k(); if (g) assign r = d; r = d; endfunction
    always_comb begin f(); if (g) assign q = d; y = q; end
    always_comb begin k(); z = r; end
endmodule
)");
    checkAllSensitivity(h, {{"d", "g"}, {"g", "d"}});
}

TEST_CASE("Sensitivity list - a default setter that is an untyped pattern (SVMake K-5258)") {
    // The setter itself is an invalid expression; what it was bound to is analyzed.
    AllProcedures h(R"(
module m;
    typedef struct packed { int a; logic [1:0][3:0] b; } P;
    typedef struct { int a[2]; int b[2]; } S;
    int k, l, x0, x1;
    int a[2][3], b[2][3], c[2][2][2], e[2][3];
    P p[2];
    S s;
    always_comb begin a = '{default: '{default: 7}}; x0 = k; end
    always_comb b = '{default: '{default: k}};
    always_comb c = '{default: ('{default: '{default: k + l}})};
    always_comb p = '{int: k, default: '{default: l[0]}};
    always_comb s = '{default: '{default: k}};
    always_comb begin e = '{0: '{1, 2, 3}, 1: '{4, 5, 6}, default: '{default: l}}; x1 = k; end
endmodule
)");
    // The last one's default covers nothing and is never evaluated.
    checkAllSensitivity(h, {{"k"}, {"k"}, {"k", "l"}, {"k", "l"}, {"k"}, {"k"}});
    CHECK(h.procs[0].drivers == 2);
    CHECK(h.procs[1].drivers == 1);
    CHECK(h.procs[5].drivers == 2);
}

TEST_CASE("A default setter that is an untyped pattern - each expression is visited once (SVMake K-5258)") {
    auto& code = R"(
module m;
    typedef struct packed { int a; logic [1:0][3:0] b; } P;
    int k;
    int a[2][3], b[2][3];
    P p[2];
    function int f(int v); return v; endfunction
    always @(k) a = '{default: '{default: f(k)}};
    always @(k) b = '{0: '{f(k), f(k), f(k)}, default: '{default: f(k)}};
    always @(k) p = '{int: f(k), default: '{default: 1'b1}};
endmodule
)";

    Compilation compilation;
    AnalysisManager analysisManager;
    std::vector<size_t> calls;
    analysisManager.addListener([&](const AnalyzedProcedure& proc) {
        if (proc.analyzedSymbol->kind != SymbolKind::Subroutine)
            calls.push_back(proc.getCallExpressions().size());
    });

    auto diags = analyze(code, compilation, analysisManager);
    CHECK_DIAGS_EMPTY;
    CHECK(calls == std::vector<size_t>{1, 4, 1});
}
