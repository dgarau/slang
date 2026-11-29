//------------------------------------------------------------------------------
//! @file InstanceCacheKey.h
//! @brief Hash key for instance symbols
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include <vector>

#include "slang/ast/types/Type.h"
#include "slang/util/SmallMap.h"
#include "slang/util/Util.h"

namespace slang {
class ConstantValue;
}

namespace slang::ast {

class InstanceSymbol;
class ModportSymbol;

/// A key type used for hashing instance symbols.
class InstanceCacheKey {
public:
    /// With `strict`, two keys match only through types that match or that are copies declared
    /// in each key's own body (the virtual interface cache, SVMake K-2475): a copy another
    /// elaboration declared, or an identical struct from elsewhere, is a different type there
    /// (6.22, 25.9).
    InstanceCacheKey(const InstanceSymbol& symbol, bool& valid,
                     SmallSet<const InstanceSymbol*, 2>& visitedInstances, bool strict = false);

    bool operator==(const InstanceCacheKey& other) const;
    bool operator!=(const InstanceCacheKey& other) const { return !(*this == other); }

    size_t hash() const { return savedHash; }

    static bool isEligibleForCaching(const InstanceSymbol& symbol);

private:
    not_null<const InstanceSymbol*> symbol;
    std::vector<std::pair<InstanceCacheKey, const ModportSymbol*>> ifaceKeys;

    // The default member values reachable from the parameters' types (Type::appendMemberDefaults),
    // evaluated here, outside the cache, so that comparing two keys binds nothing (SVMake K-2445).
    std::vector<MemberDefault> memberDefaults;
    size_t savedHash;
    bool strict = false;
};

} // namespace slang::ast

namespace slang {

template<>
struct hash<ast::InstanceCacheKey> {
    size_t operator()(const ast::InstanceCacheKey& key) const noexcept { return key.hash(); }
};

} // namespace slang
