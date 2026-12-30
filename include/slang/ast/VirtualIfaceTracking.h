//------------------------------------------------------------------------------
//! @file VirtualIfaceTracking.h
//! @brief Which interface instances arrive in which virtual interface types
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/util/Hash.h"

namespace slang::ast {

class VirtualInterfaceType;

/// The configuration that the body of a virtual interface type is bound under.
struct VirtualIfaceContext {
    const ConfigBlockSymbol* config = nullptr;
    std::span<const SourceLibrary* const> liblist;
    const ConfigBlockSymbol::InstanceOverride* node = nullptr;
};

/// One virtual interface type: each place where it is written and each argument of a class
/// specialization is a type of its own here, in every design that has it.
struct VirtualIfaceNode {
    /// An instance that gets into the type, by the entry of the list of flows that brought it.
    /// Instances with the same definitions, parameters and children are one kind, and one of
    /// them stands for all that are below the same top-level instance. Designs are kept apart
    /// because one that is wrong alone has to be told from two that are only wrong together.
    struct Arrival {
        const InstanceSymbol* inst;
        const InstanceSymbol* top;
        size_t flow;
    };

    std::string key;
    const VirtualInterfaceType* type = nullptr;
    const InstanceSymbol* root = nullptr;     // the body that the type has
    const InstanceSymbol* identity = nullptr; // the interface that it is written with
    bool canChangeDef = false;
    bool isShared = false;

    /// For the argument of a class specialization, the bodies that the type has where the class
    /// is named.
    std::vector<const InstanceSymbol*> askers;

    std::vector<Arrival> arrivals;
    std::vector<size_t> flowsOut;
};

/// What the body of a type has to be like, in terms that hold in every compilation.
struct VirtualIfaceChoice {
    const syntax::SyntaxNode* def = nullptr;
    const syntax::SyntaxNode* config = nullptr;
    std::vector<const SourceLibrary*> liblist;
    std::vector<std::string> path; // of the instance rules, from the root of the config
    bool hasPath = false;
    bool operator==(const VirtualIfaceChoice&) const = default;
};

struct VirtualIfaceTracking {
    struct Flow {
        VirtualIfaceNode* dst;
        VirtualIfaceNode* src;      // null if a real instance arrives
        const InstanceSymbol* inst; // the instance, or the child of the source's body
        const Scope* scope;         // null if two types were only found to match
        SourceRange range;
    };
    using Choices = std::map<std::string, VirtualIfaceChoice, std::less<>>;

    /// What was found before this elaboration. Where nothing arrives and the designs differ,
    /// the names of the members that do.
    Choices choices;
    std::map<std::string, std::vector<std::string>, std::less<>> undecided;

    /// Set if no choice agrees with itself, which is an error already.
    bool isUnsettled = false;

    /// The configuration of each top.
    std::vector<VirtualIfaceContext> designs;

    std::map<std::string, std::unique_ptr<VirtualIfaceNode>, std::less<>> nodes;
    std::vector<VirtualIfaceNode*> order;
    std::deque<Flow> flows;
    flat_hash_set<std::tuple<const VirtualIfaceNode*, const VirtualIfaceNode*, const Symbol*>>
        seenFlows;

    /// The assignments of instances under a config that were compared already.
    flat_hash_set<std::pair<const InstanceBodySymbol*, const InstanceBodySymbol*>> checked;

    /// Whether an instance is bound like the body of a type, by the two bodies. A simulator asks
    /// this for each instance at each access.
    flat_hash_map<std::pair<const InstanceBodySymbol*, const InstanceBodySymbol*>, bool> boundAlike;

    bool isComparingKeys = false; // of class specializations, which moves no values

    /// The bodies of each type that is written, one for each configuration, by the first one,
    /// and the first one of each.
    flat_hash_map<const InstanceSymbol*, std::vector<const InstanceSymbol*>> bodies;
    flat_hash_map<const InstanceSymbol*, const InstanceSymbol*> firstBody;

    VirtualIfaceNode& getNode(std::string key);
    void addFlow(const Flow& flow);

    /// Follows all flows until every type has all kinds of instances that get into it.
    void propagate();

    /// Finds the instance that stands for all of the kind of the given one.
    const InstanceSymbol& getKind(const InstanceSymbol& inst);

private:
    size_t flowsDone = 0;
    flat_hash_map<const InstanceSymbol*, const InstanceSymbol*> kindOf;
    flat_hash_map<const DefinitionSymbol*, std::vector<const InstanceSymbol*>> kinds;
};

/// Returns true if the scope lies in the body of a virtual interface type.
bool isInsideVirtualIface(const Scope& scope);

/// Walks the bodies of a real interface and of a virtual one, of the same type, and returns the
/// first member of the real one that is not bound alike, or null.
const Symbol* findBindingMismatch(const Scope& real, const Scope& virt,
                                  const InstanceSymbol*& virtInst);

/// Adds notes that say where the two differ, as it was found by the above.
void addVirtualIfaceMismatch(Diagnostic& diag, const Symbol& real, const InstanceSymbol* virtInst);

} // namespace slang::ast
