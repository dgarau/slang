//------------------------------------------------------------------------------
//! @file DFAResults.h
//! @brief Results of running data flow analysis
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include <map>

#include "slang/util/Function.h"
#include "slang/util/IntervalMap.h"
#include "slang/util/SmallMap.h"
#include "slang/util/SmallVector.h"
#include "slang/util/Util.h"

namespace slang::ast {

class CallExpression;
class EvalContext;
class Expression;
class Statement;
class Symbol;
class TimingControl;
class ValuePath;
class ValueSymbol;

} // namespace slang::ast

namespace slang::analysis {

/// Why the data flow analysis treats a point in a procedure as unreachable (SVMake K-3000..K-3002).
/// 9.2.2.2 / 6.5 are syntactic, so a write at such a point is still a driver; the cause says
/// whether the write can run at all. CaseCoverage4 is the only one that can: a four-state
/// selector whose items cover every two-state value still takes the default on x or z (12.5).
/// LoopDependent writes are dead only for some iterations of an unrolled loop and are not drivers;
/// AfterLoopExit marks the iterations after an earlier one left the loop.
#define UNREACHABLE_CAUSE(x) \
    x(None) x(CaseCoverage4) x(CaseCoverage) x(CaseKnown) x(Constant) x(Jump) x(ZeroTrip) \
        x(AfterForever) x(LoopDependent) x(AfterLoopExit)
SLANG_ENUM_SIZED(UnreachableCause, uint8_t, UNREACHABLE_CAUSE)
#undef UNREACHABLE_CAUSE

class AnalysisContext;
class AnalyzedProcedure;

using SymbolBitMap = IntervalMap<uint64_t, std::monostate, 3>;
using SymbolLSPMap = IntervalMap<uint64_t, const ast::Expression*, 5>;

/// Contains the results of running data flow analysis on a procedure.
///
/// Derived classes must perform the walking of the procedure body and
/// fill out various bits of information that is then queried during
/// creation of AnalyzedProcedures.
class SLANG_EXPORT DFAResults {
public:
    /// Set to true if the procedure has any return statements.
    bool hasReturnStatements = false;

    /// Set to true if the end of the procedure is reachable by at
    /// least one control flow path.
    bool endIsReachable = false;

    /// Gets all of the analyzed statements that have timing controls
    /// associated with them.
    std::span<const ast::Statement* const> getTimedStatements() const { return timedStatements; }

    /// Gets all of the concurrent assertions, procedural checkers, and assertion
    /// instance expressions in the procedure.
    std::span<std::variant<const ast::Statement*, const ast::Expression*> const> getAssertions()
        const {
        return concurrentAssertions;
    }

    /// Gets all of the subroutine calls in the procedure.
    std::span<const ast::CallExpression* const> getCallExpressions() const {
        return callExpressions;
    }

    /// Determines whether the given symbol is referenced anywhere in
    /// the procedure, either as an lvalue or an rvalue.
    bool isReferenced(const ast::ValueSymbol& symbol) const {
        return symbolToSlot.contains(&symbol) || rvalues.contains(&symbol) ||
               overrideTargets.contains(&symbol);
    }

    /// Determines whether the given subset of the symbol (via the provided
    /// value path) is referenced anywhere in the procedure, either as an
    /// lvalue or an rvalue.
    bool isReferenced(const ast::ValuePath& path) const;

    /// Gets the inferred clock for the procedure, if one exists.
    const ast::TimingControl* inferClock(AnalysisContext& context, const ast::Symbol& symbol,
                                         ast::EvalContext& evalContext,
                                         const AnalyzedProcedure* parentProcedure) const;

    /// Returns true if the given symbol is definitely assigned at the current point.
    bool isDefinitelyAssigned(const ast::ValueSymbol& symbol) const;

    using AssignedSymbolCB = function_ref<void(const ast::Symbol&, const ast::Expression&)>;

    /// Visits all of the symbols that are assigned anywhere in the procedure
    /// and aren't definitely assigned by the end of the procedure.
    void visitPartiallyAssigned(bool skipAutomatic, AssignedSymbolCB cb) const;

    /// Visits all of the symbols (and LSP ranges) that are definitely assigned at
    /// the current point in the procedure.
    void visitDefinitelyAssigned(bool skipAutomatic, AssignedSymbolCB cb) const;

    /// Tracks assigned ranges of symbols used as lvalues in the procedure.
    struct LValueSymbol {
        /// The symbol used as an lvalue.
        not_null<const ast::ValueSymbol*> symbol;

        /// The assigned bit ranges of the symbol.
        SymbolLSPMap assigned;

        /// Set to true if the symbol is declared locally to the procedure,
        /// is static, and has assignments to it.
        bool isLocallyDeclared = false;

        LValueSymbol(const ast::ValueSymbol& symbol) : symbol(&symbol) {}
    };

    /// Gets all of the lvalues used in the procedure.
    std::span<const LValueSymbol> getLValues() const { return lvalues; }

    /// An lvalue written only at a point the analysis treats as unreachable (SVMake K-3000):
    /// the expression to evaluate for its path, and why the point is unreachable.
    struct UnreachableLValue {
        not_null<const ast::ValueSymbol*> symbol;
        not_null<const ast::Expression*> expr;
        UnreachableCause cause;

        /// True if the write is a procedural continuous `assign`.
        bool isProceduralAssign = false;
    };

    /// Gets the lvalues written in code the analysis treats as unreachable. They take no part in
    /// the flow state; AnalyzedProcedure turns them into drivers flagged DriverFlags::Unreachable.
    std::span<const UnreachableLValue> getUnreachableLValues() const { return unreachableLValues; }

    /// Gets lvalue state for the given symbol, or a nullptr if no state is tracked.
    const LValueSymbol* getLValue(const ast::ValueSymbol& symbol) const;

    using ReadSet = SmallMap<const ast::ValueSymbol*, SymbolBitMap, 2>;

    /// Gets all of the nets and variables that were read in the procedure,
    /// along with their accessed bit ranges.
    /// For procedures that can have an inferred clock (always, always_ff,
    /// and initial) this doesn't include reads that occur only within
    /// immediate assertion conditions [16.14.6].
    const ReadSet& getRValues() const { return rvalues; }

    /// Gets all of the nets and variables that were named as the target of a force,
    /// release or deassign statement. They are neither read nor driven there.
    const ReadSet& getOverrideTargets() const { return overrideTargets; }

    /// Gets all of the nets and variables that were written in the procedure by anything
    /// other than a procedural continuous `assign`, along with the written bit ranges.
    const ReadSet& getOrdinaryWrites() const { return ordinaryWrites; }

    /// Gets the per-region read sets for all @* timing controls in the procedure.
    const std::map<const ast::Statement*, ReadSet>& getImplicitEventRValues() const {
        return implicitEventRVals;
    }

    /// Gets the allocator used to create symbol bit maps.
    SymbolBitMap::allocator_type& getBitMapAllocator() { return bitMapAllocator; }

protected:
    DFAResults(AnalysisContext& context, const SmallVectorBase<SymbolBitMap>& stateRef);

    /// An allocator for assigned symbol bit ranges.
    SymbolBitMap::allocator_type bitMapAllocator;

    /// An allocator for assigned symbol LSP ranges.
    SymbolLSPMap::allocator_type lspMapAllocator;

    /// Maps visited symbols to slots in assigned vectors.
    SmallMap<const ast::ValueSymbol*, uint32_t, 4> symbolToSlot;

    /// Tracks the assigned ranges of each variable across the entire procedure,
    /// even if not all branches assign to it.
    SmallVector<LValueSymbol> lvalues;

    /// Lvalues written in code the analysis treats as unreachable (SVMake K-3000).
    SmallVector<UnreachableLValue> unreachableLValues;

    /// All of the nets and variables that have been read in the procedure.
    ReadSet rvalues;

    /// The targets of force, release and deassign statements (SVMake K-3857, K-3858).
    ReadSet overrideTargets;

    /// Everything written other than by a procedural continuous `assign` (SVMake K-3859).
    ReadSet ordinaryWrites;

    /// For locally declared static variables only, the assigned ranges at
    /// end of their declaring scope.
    ReadSet localLValStates;

    /// Per-@*-region read sets, accumulated during DFA. This is a std::map because
    /// the ReadSet is a SmallMap which is not relocatable.
    std::map<const ast::Statement*, ReadSet> implicitEventRVals;

    /// All statements that have timing controls associated with them.
    SmallVector<const ast::Statement*> timedStatements;

    /// All concurrent assertions, checkers, and assertion instance expressions in the procedure.
    SmallVector<std::variant<const ast::Statement*, const ast::Expression*>> concurrentAssertions;

    /// All call expressions in the procedure.
    SmallVector<const ast::CallExpression*> callExpressions;

    /// The currently assigned state of symbols.
    not_null<const SmallVectorBase<SymbolBitMap>*> stateRef;
};

} // namespace slang::analysis
