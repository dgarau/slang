//------------------------------------------------------------------------------
//! @file ASTDiagMap.h
//! @brief AST Diagnostic Map
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include <tuple>
#include <vector>

#include "slang/diagnostics/Diagnostics.h"
#include "slang/util/FlatMap.h"

namespace slang::ast {

/// A helper class that maintains a map of issued diagnostics keyed by
/// their code and location to aid in deduplicating diagnostics across
/// an AST hierarchy.
class SLANG_EXPORT ASTDiagMap {
public:
    /// Adds a diagnostic to the map, deduplicating if needed.
    Diagnostic& add(Diagnostic diag, bool& isNew);

    /// Removes the diagnostics that the given function returns true for. Returns the number of
    /// errors that nothing is left of.
    template<typename F>
    size_t removeIf(F&& func) {
        size_t errors = 0;
        for (auto it = map.begin(); it != map.end();) {
            const bool isError = it->second.front().isError();
            std::erase_if(it->second, func);
            if (it->second.empty()) {
                errors += isError;
                it = map.erase(it);
            }
            else {
                ++it;
            }
        }
        return errors;
    }

    /// Coalesces all issued diagnostics into a set that is ready for presenting.
    /// If the @a sourceManager is provided it will be used to sort the diagnostics.
    Diagnostics coalesce(const SourceManager* sourceManager);

private:
    static void coalesceGroup(Diagnostics& results, DiagCode code,
                              std::vector<Diagnostic>& diagList);

    flat_hash_map<std::tuple<DiagCode, SourceLocation>, std::vector<Diagnostic>> map;
};

} // namespace slang::ast
