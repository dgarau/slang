//------------------------------------------------------------------------------
// VirtualIfaceTracking.cpp
// Which interface instances arrive in which virtual interface types
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "slang/ast/VirtualIfaceTracking.h"

#include "ElabVisitors.h"
#include <fmt/format.h>

#include "slang/ast/Compilation.h"
#include "slang/ast/types/AllTypes.h"
#include "slang/ast/symbols/ParameterSymbols.h"
#include "slang/diagnostics/ExpressionsDiags.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/syntax/SyntaxTree.h"
#include "slang/util/TimeTrace.h"

namespace slang::ast {

using namespace syntax;

static void mangleScope(std::string& out, const Scope* scope);

static void mangleType(std::string& out, const Type& type) {
    auto& ct = type.getCanonicalType();
    auto params = [&](auto&& range) {
        for (const Symbol* p : range) {
            out += ',';
            if (p->kind == SymbolKind::TypeParameter)
                mangleType(out, p->as<TypeParameterSymbol>().targetType.getType());
            else if (p->kind == SymbolKind::Parameter)
                out += p->as<ParameterSymbol>().getValue().toString();
        }
    };

    if (ct.isVirtualInterface()) {
        auto& vit = ct.as<VirtualInterfaceType>();
        auto& inst = vit.identity ? *vit.identity : vit.iface;
        out += fmt::format("v{}", (const void*)inst.getDefinition().getSyntax());
        for (auto p : inst.body.getParameters())
            params(std::initializer_list<const Symbol*>{&p->symbol});
        if (vit.modport)
            out += '.' + std::string(vit.modport->name);
    }
    else if (ct.isClass()) {
        // A specialization has no syntax of its own yet when it is first listed.
        auto generic = ct.as<ClassType>().genericClass;
        auto syntax = generic ? generic->getSyntax() : ct.getSyntax();
        out += fmt::format("c{}(", (const void*)syntax) + std::string(ct.name);
        params(ct.as<ClassType>().genericParameters);
        out += ')';
        mangleScope(out, ct.getParentScope());
    }
    else if (ct.isArray()) {
        out += ct.toString().substr(ct.getArrayElementType()->toString().size()) + "[";
        mangleType(out, *ct.getArrayElementType());
        out += ']';
    }
    else {
        out += ct.toString();
        if (ct.getSyntax()) {
            out += fmt::format("s{}", (const void*)ct.getSyntax());
            mangleScope(out, ct.getParentScope());
        }
    }
}

static void mangleScope(std::string& out, const Scope* scope) {
    for (; scope; scope = scope->asSymbol().getParentScope()) {
        auto& sym = scope->asSymbol();
        if (sym.kind == SymbolKind::GenerateBlock) {
            out += fmt::format("|g{}", sym.as<GenerateBlockSymbol>().constructIndex);
        }
        else if (sym.kind == SymbolKind::InstanceBody) {
            auto inst = sym.as<InstanceBodySymbol>().parentInstance;
            if (!inst)
                return;
            if (sym.as<InstanceBodySymbol>().flags.has(InstanceFlags::Virtual)) {
                out += fmt::format("|v{}", (const void*)inst->getDefinition().getSyntax());
                scope = inst->getParentScope();
                if (!scope)
                    return;
                continue;
            }
            out += "|" + inst->getHierarchicalPath();
            return;
        }
        else if (sym.kind == SymbolKind::ClassType && sym.as<ClassType>().genericClass) {
            out += '|';
            mangleType(out, sym.as<ClassType>());
            return;
        }
    }
}

VirtualIfaceNode& VirtualIfaceTracking::getNode(std::string key) {
    auto& ptr = nodes[key];
    if (!ptr) {
        ptr = std::make_unique<VirtualIfaceNode>();
        ptr->key = std::move(key);
        order.push_back(ptr.get());
    }
    return *ptr;
}

void VirtualIfaceTracking::addFlow(const Flow& flow) {
    if (seenFlows.emplace(flow.dst, flow.src, flow.inst).second)
        flows.push_back(flow);
}

VirtualIfaceNode& Compilation::getVirtualIfaceNode(const Scope& scope, const void* syntax,
                                                   char kind) {
    std::string key = fmt::format("{}{}", kind, syntax);
    mangleScope(key, &scope);
    return vifTracking->getNode(std::move(key));
}

static const VirtualInterfaceType* getVif(const Type& type) {
    auto t = &type.getCanonicalType();
    while (t->isUnpackedArray())
        t = &t->getArrayElementType()->getCanonicalType();
    return t->as_if<VirtualInterfaceType>();
}

static const InstanceSymbol* getVirtualRoot(const InstanceSymbol& inst) {
    for (auto curr = &inst; curr;) {
        if (curr->body.flags.has(InstanceFlags::Virtual))
            return curr;
        auto scope = curr->getParentScope();
        auto body = scope ? scope->getContainingInstance() : nullptr;
        curr = body ? body->parentInstance : nullptr;
    }
    return nullptr;
}

static const InstanceSymbol& getTopInstance(const InstanceSymbol& inst) {
    auto curr = &inst;
    while (auto scope = curr->getParentScope()) {
        auto body = scope->getContainingInstance();
        if (!body || !body->parentInstance)
            break;
        curr = body->parentInstance;
    }
    return *curr;
}

bool Compilation::isInVirtualIface(const InstanceSymbol& inst) {
    return getVirtualRoot(inst) != nullptr;
}

// The type of a child of an interface that is reached through a virtual one, `v.i`, has the
// node of `v` but no identity: nothing is assigned to it, and what it holds is a part of
// what arrives in `v`.
static bool isWholeType(const VirtualInterfaceType& type) {
    return type.node && type.identity;
}

void Compilation::noteVirtualIfaceFlowImpl(const Type& to, const Type& from, const Symbol* symbol,
                                           const Scope& scope, SourceRange range) {
    if (scope.isUninstantiated() || isFrozen())
        return;

    auto dst = getVif(to);
    auto src = getVif(from);
    if (!dst && !src)
        return;

    auto any = [&] { return &vifTracking->getNode("any"); };
    VirtualIfaceNode* dn = nullptr;
    if (dst)
        dn = isWholeType(*dst) ? dst->node : nullptr;
    else if (to.isUntypedType() || to.isVoid())
        dn = any();
    if (!dn)
        return;

    if (!src) {
        if (from.isUntypedType() || from.isVoid())
            vifTracking->addFlow({dn, any(), nullptr, &scope, range});
        return;
    }

    if (src->node) {
        const bool isWhole = isWholeType(*src);
        if (src->node != dn || !isWhole)
            vifTracking->addFlow({dn, src->node, isWhole ? nullptr : &src->iface, &scope, range});
        return;
    }

    // What the body of a virtual interface type hands on is no instance of the design.
    if (!src->isRealIface || getVirtualRoot(src->iface))
        return;

    auto add = [&](auto&& self, const Symbol& s) -> void {
        if (s.kind == SymbolKind::InstanceArray) {
            for (auto elem : s.as<InstanceArraySymbol>().elements)
                self(self, *elem);
        }
        else if (s.kind == SymbolKind::Instance) {
            vifTracking->addFlow({dn, nullptr, &s.as<InstanceSymbol>(), &scope, range});
        }
    };
    if (symbol && symbol->kind == SymbolKind::InstanceArray)
        add(add, *symbol);
    else
        add(add, src->iface);
}

bool Compilation::compareVirtualIfaceTypes(bool on) {
    return vifTracking && std::exchange(vifTracking->isComparingKeys, on);
}

void Compilation::noteVirtualIfaceMatch(const VirtualInterfaceType& a,
                                        const VirtualInterfaceType& b) {
    if (!vifTracking || vifTracking->isComparingKeys || isFrozen())
        return;

    auto note = [&](const VirtualInterfaceType& to, const VirtualInterfaceType& from) {
        const bool isWhole = isWholeType(from);
        if (isWholeType(to) && (to.node != from.node || !isWhole)) {
            vifTracking->addFlow(
                {to.node, from.node, isWhole ? nullptr : &from.iface, nullptr, {}});
        }
    };
    note(a, b);
    note(b, a);
}

// Finds in the body of an instance that arrived what a child is in the body of the type.
static const Symbol* findPeer(const Symbol& sym, const InstanceSymbol& root,
                              const InstanceSymbol& arrived) {
    if (&sym == &root)
        return &arrived;

    auto parentScope = sym.getParentScope();
    if (!parentScope)
        return nullptr;

    auto& parent = parentScope->asSymbol();
    const Symbol* peer;
    if (parent.kind == SymbolKind::InstanceBody) {
        peer = findPeer(*parent.as<InstanceBodySymbol>().parentInstance, root, arrived);
        if (peer && peer->kind == SymbolKind::Instance)
            peer = &peer->as<InstanceSymbol>().body;
    }
    else {
        peer = findPeer(parent, root, arrived);
    }
    if (!peer || !peer->isScope())
        return nullptr;

    size_t idx = 0;
    for (auto& m : parentScope->members()) {
        if (&m == &sym)
            break;
        if (m.name == sym.name)
            idx++;
    }
    for (auto& m : peer->as<Scope>().members()) {
        if (m.name == sym.name && idx-- == 0)
            return m.kind == sym.kind ? &m : nullptr;
    }
    return nullptr;
}

static bool isSameKind(const InstanceSymbol& a, const InstanceSymbol& b) {
    const InstanceSymbol* ignored = nullptr;
    return &a == &b ||
           (a.body.hasSameType(b.body) && !findBindingMismatch(a.body, b.body, ignored));
}

const InstanceSymbol& VirtualIfaceTracking::getKind(const InstanceSymbol& inst) {
    if (auto it = kindOf.find(&inst); it != kindOf.end())
        return *it->second;

    // The comparison can elaborate more, so nothing is held on to here.
    auto def = &inst.getDefinition();
    for (size_t i = 0; i < kinds[def].size(); i++) {
        auto kind = kinds[def][i];
        if (isSameKind(*kind, inst)) {
            kindOf.emplace(&inst, kind);
            return *kind;
        }
    }
    kinds[def].push_back(&inst);
    kindOf.emplace(&inst, &inst);
    return inst;
}

// Whether an instance can be in a type at all. If it can't, the assignment is an error, or is
// not done if it is a dynamic one (out of an untyped mailbox, for example).
static bool canArrive(const VirtualIfaceNode& node, const InstanceSymbol& inst) {
    if (!node.identity)
        return true;

    auto& def = node.identity->getDefinition();
    if (&def == &inst.getDefinition())
        return inst.body.hasSameType(node.identity->body);
    return def.name == inst.getDefinition().name;
}

void VirtualIfaceTracking::propagate() {
    std::vector<std::pair<VirtualIfaceNode*, size_t>> work;
    auto add = [&](VirtualIfaceNode& node, const InstanceSymbol& inst, const InstanceSymbol& top,
                   size_t flow) {
        if (!canArrive(node, inst))
            return;
        auto& kind = getKind(inst);
        for (auto& a : node.arrivals) {
            if (a.top == &top && &getKind(*a.inst) == &kind)
                return;
        }
        node.arrivals.push_back({&inst, &top, flow});
        work.push_back({&node, node.arrivals.size() - 1});
    };

    auto follow = [&](size_t index, VirtualIfaceNode::Arrival arrival) {
        auto flow = flows[index];
        auto inst = arrival.inst;
        if (flow.inst) {
            // The type of a child knows the child in the body of the type it is reached by.
            const InstanceSymbol* root = nullptr;
            for (auto curr = flow.inst; curr;) {
                if (curr == flow.src->root) {
                    root = curr;
                    break;
                }
                auto scope = curr->getParentScope();
                auto body = scope ? scope->getContainingInstance() : nullptr;
                curr = body ? body->parentInstance : nullptr;
            }
            if (!root)
                root = getVirtualRoot(*flow.inst);
            auto peer = root ? findPeer(*flow.inst, *root, *inst) : nullptr;
            inst = peer ? peer->as_if<InstanceSymbol>() : nullptr;
        }
        if (inst)
            add(*flow.dst, *inst, *arrival.top, flow.scope ? index : arrival.flow);
    };

    // Comparing two interfaces can elaborate more of them, which can add flows.
    while (flowsDone < flows.size() || !work.empty()) {
        if (flowsDone < flows.size()) {
            auto index = flowsDone++;
            auto flow = flows[index];
            if (!flow.src) {
                add(*flow.dst, *flow.inst, getTopInstance(*flow.inst), index);
                continue;
            }
            flow.src->flowsOut.push_back(index);
            for (size_t i = 0; i < flow.src->arrivals.size(); i++)
                follow(index, flow.src->arrivals[i]);
            continue;
        }

        auto [node, which] = work.back();
        work.pop_back();
        for (size_t i = 0; i < node->flowsOut.size(); i++)
            follow(node->flowsOut[i], node->arrivals[which]);
    }
}

static bool findNodePath(const flat_hash_map<std::string_view, ConfigBlockSymbol::InstanceOverride>&
                             nodes,
                         const ConfigBlockSymbol::InstanceOverride* target,
                         std::vector<std::string>& path) {
    for (auto& [name, node] : nodes) {
        path.emplace_back(name);
        if (&node == target || findNodePath(node.childNodes, target, path))
            return true;
        path.pop_back();
    }
    return false;
}

static VirtualIfaceChoice makeChoice(const InstanceSymbol& inst) {
    VirtualIfaceChoice choice;
    choice.def = inst.getDefinition().getSyntax();
    if (auto rc = inst.resolvedConfig) {
        choice.config = rc->useConfig.getSyntax();
        choice.liblist.assign(rc->liblist.begin(), rc->liblist.end());

        auto node = rc->isVirtualIface ? rc->instanceNode : nullptr;
        if (!rc->isVirtualIface && !rc->isOutsideRoot)
            node = rc->useConfig.findInstanceNode(rc->rootInstance, inst.body);
        if (node) {
            choice.hasPath = findNodePath(rc->useConfig.getInstanceOverrides(), node,
                                          choice.path);
        }
    }
    return choice;
}

// The members of the interface that are not bound alike, by name.
static void findDifferingMembers(const InstanceSymbol& a, const InstanceSymbol& b,
                                 std::vector<std::string>& names) {
    for (auto& m : a.body.members()) {
        const InstanceSymbol* ignored = nullptr;
        auto other = m.name.empty() ? nullptr : b.body.find(m.name);
        bool same = true;
        if (m.kind == SymbolKind::UninstantiatedDef) {
            same = false;
        }
        else if (m.kind == SymbolKind::Instance) {
            same = other && other->kind == m.kind &&
                   isSameKind(m.as<InstanceSymbol>(), other->as<InstanceSymbol>());
        }
        else if (m.kind == SymbolKind::InstanceArray || m.kind == SymbolKind::GenerateBlock ||
                 m.kind == SymbolKind::GenerateBlockArray) {
            same = other && other->kind == m.kind &&
                   !findBindingMismatch(m.as<Scope>(), other->as<Scope>(), ignored);
        }
        if (!same && std::ranges::find(names, m.name) == names.end())
            names.emplace_back(m.name);
    }
}

void Compilation::chooseVirtualIfaces(VirtualIfaceTracking& result) {
    auto& tracking = *vifTracking;
    auto choose = [&](const VirtualIfaceNode& node, const InstanceSymbol& inst) {
        // A body that is right already was chosen before, or needs no choice.
        if (isSameKind(inst, *node.root)) {
            if (auto it = tracking.choices.find(node.key); it != tracking.choices.end())
                result.choices[node.key] = it->second;
        }
        else {
            result.choices[node.key] = makeChoice(inst);
        }
    };

    // The interfaces that arrive in any of the types outside of the design, by the interface
    // these are written with. An entry is null if they are of several kinds.
    flat_hash_map<const InstanceSymbol*, const InstanceSymbol*> others;

    const auto numNodes = tracking.order.size();
    for (size_t i = 0; i < numNodes; i++) {
        auto& node = *tracking.order[i];
        if (!node.root)
            continue;

        const InstanceSymbol* only = nullptr;
        bool several = false;
        for (auto& arrival : node.arrivals) {
            if (node.isShared) {
                auto [it, inserted] = others.emplace(node.identity, arrival.inst);
                if (!inserted && it->second &&
                    &tracking.getKind(*it->second) != &tracking.getKind(*arrival.inst)) {
                    it->second = nullptr;
                }
            }
            if (node.canChangeDef ||
                &arrival.inst->getDefinition() == &node.identity->getDefinition()) {
                if (!only)
                    only = arrival.inst;
                else
                    several |= &tracking.getKind(*only) != &tracking.getKind(*arrival.inst);
            }
        }
        if (only && !several && node.type->syntax)
            choose(node, *only);
    }

    // Where nothing arrives there is no interface to read, but a package should not say two
    // things. A type that is written there is like the others for the same interface if these are
    // all alike, and otherwise as all designs have it if they agree.
    struct Common {
        const InstanceSymbol* inst = nullptr;
        std::vector<std::string> differing;
    };
    flat_hash_map<const InstanceSymbol*, Common> common;
    for (size_t i = 0; i < numNodes; i++) {
        auto& node = *tracking.order[i];
        if (!node.root || !node.isShared || !node.arrivals.empty() || !node.type->syntax)
            continue;

        // The argument of a class is what those who name the class have there.
        std::vector<std::string> differing;
        for (auto asker : node.askers)
            findDifferingMembers(*node.askers[0], *asker, differing);
        if (!node.askers.empty() && differing.empty()) {
            choose(node, *node.askers[0]);
            continue;
        }

        if (auto it = others.find(node.identity); it != others.end() && it->second) {
            auto inst = it->second;
            if (node.canChangeDef || &inst->getDefinition() == &node.identity->getDefinition())
                choose(node, *inst);
            continue;
        }

        auto [it, inserted] = common.try_emplace(node.identity);
        if (inserted) {
            Common entry;
            for (auto& design : tracking.designs) {
                auto inst = InstanceSymbol::createVirtual(
                    ASTContext(*node.type->scope, LookupLocation::max), node.type->location,
                    node.identity->getDefinition(), node.type->syntax->parameters, &design);
                if (!inst)
                    break;
                if (!entry.inst)
                    entry.inst = inst;
                else
                    findDifferingMembers(*entry.inst, *inst, entry.differing);
            }
            it = common.insert_or_assign(node.identity, std::move(entry)).first;
        }

        const bool isAgreed = it->second.inst && it->second.differing.empty();
        if (isAgreed) {
            choose(node, *it->second.inst);
        }
        else if (!differing.empty()) {
            // Neither those who name the class nor the designs agree, so it is as without a
            // config, like a type in a package.
            const VirtualIfaceContext none;
            if (auto inst = InstanceSymbol::createVirtual(
                    ASTContext(*node.type->scope, LookupLocation::max), node.type->location,
                    node.identity->getDefinition(), node.type->syntax->parameters, &none)) {
                choose(node, *inst);
            }
        }

        // Some of those who name the class would have read something else.
        if (!differing.empty())
            result.undecided[node.key] = std::move(differing);
        else if (!it->second.differing.empty())
            result.undecided[node.key] = it->second.differing;
    }
}

const InstanceSymbol& Compilation::getVirtualIfaceRepresentative(const InstanceSymbol& body) const {
    auto it = vifTracking->firstBody.find(&body);
    return it == vifTracking->firstBody.end() ? body : *it->second;
}

static const ModportSymbol* findModport(const InstanceSymbol& iface, std::string_view name) {
    auto sym = iface.body.find(name);
    return sym ? sym->as_if<ModportSymbol>() : nullptr;
}

const Type& Compilation::createTrackedVif(const VirtualInterfaceType& type, VirtualIfaceNode& node,
                                          bool isShared) {
    // The type as it is written says which interface is meant.
    auto& identity = type.identity ? *type.identity : type.iface;
    node.canChangeDef |= isShared;
    node.isShared |= isShared || node.key[0] == 'S';

    auto iface = &type.iface;
    if (auto it = vifTracking->choices.find(node.key); it != vifTracking->choices.end()) {
        auto& choice = it->second;
        auto def = getDefinition(*root, choice.def->as<ModuleDeclarationSyntax>());
        VirtualIfaceContext ctx;
        ctx.config = choice.config ? getConfigBlock(choice.config) : nullptr;
        ctx.liblist = choice.liblist;
        if (choice.hasPath && ctx.config) {
            auto nodes = &ctx.config->getInstanceOverrides();
            for (auto& name : choice.path) {
                auto nit = nodes->find(name);
                if (nit == nodes->end()) {
                    ctx.node = nullptr;
                    break;
                }
                ctx.node = &nit->second;
                nodes = &nit->second.childNodes;
            }
        }
        if (def && type.syntax) {
            auto inst = InstanceSymbol::createVirtual(
                ASTContext(*type.scope, LookupLocation::max), type.location, *def,
                type.syntax->parameters, &ctx);

            // The modport is a part of the type [25.9], so an interface without it is no choice.
            if (inst && (!type.modport || findModport(*inst, type.modport->name)))
                iface = inst;
        }
    }

    auto modport = type.modport;
    if (modport && iface != &type.iface)
        modport = findModport(*iface, modport->name);

    auto result = emplace<VirtualInterfaceType>(*iface, modport, type.isRealIface, type.location);
    result->isFromOwnLibrary = type.isFromOwnLibrary;
    result->identity = &identity;
    result->node = &node;
    result->syntax = type.syntax;
    result->scope = type.scope;
    node.type = result;
    node.root = iface;
    node.identity = &identity;
    return *result;
}

// The type with another virtual interface: the same unpacked arrays, of other elements.
static const Type& replaceVif(Compilation& comp, const Type& type, const Type& vif) {
    auto& array = type.getCanonicalType();
    if (!array.isUnpackedArray())
        return vif;

    auto& elem = replaceVif(comp, *array.getArrayElementType(), vif);
    switch (array.kind) {
        case SymbolKind::FixedSizeUnpackedArrayType: {
            auto& a = array.as<FixedSizeUnpackedArrayType>();
            return *comp.emplace<FixedSizeUnpackedArrayType>(elem, a.range, a.selectableWidth,
                                                             a.bitstreamWidth);
        }
        case SymbolKind::DynamicArrayType:
            return *comp.emplace<DynamicArrayType>(elem);
        case SymbolKind::QueueType:
            return *comp.emplace<QueueType>(elem, array.as<QueueType>().maxBound);
        case SymbolKind::AssociativeArrayType:
            return *comp.emplace<AssociativeArrayType>(elem, array.getAssociativeIndexType());
        default:
            return array;
    }
}

static std::string getSpecializationKey(const Type& type, const Type& spec, size_t index) {
    std::string key = "S";
    mangleType(key, spec);
    key += std::to_string(index);
    for (auto t = &type.getCanonicalType(); t->isUnpackedArray();
         t = &t->getArrayElementType()->getCanonicalType()) {
        key += "[]";
    }
    return key;
}

void Compilation::noteVifInSpecialization(const Type& type, const Type& spec, size_t index) {
    // Who names the class says what its argument is, if nothing is ever assigned.
    auto vit = getVif(type);
    if (!vit || !isWholeType(*vit))
        return;

    auto& askers = vifTracking->getNode(getSpecializationKey(type, spec, index)).askers;
    if (std::ranges::find(askers, &vit->iface) == askers.end())
        askers.push_back(&vit->iface);
}

const Type& Compilation::createVifForSpecialization(const Type& type, const Type& spec,
                                                    size_t index) {
    auto& ct = type.getCanonicalType();
    if (!getVif(ct))
        return type;

    auto& vit = *getVif(ct);
    if (!isWholeType(vit))
        return type;

    auto& node = vifTracking->getNode(getSpecializationKey(type, spec, index));
    return replaceVif(*this, ct, createTrackedVif(vit, node, vit.node->canChangeDef));
}

const Type* Compilation::createVifForConditional(const Type& result, const Type& left,
                                                 const Type& right, const SyntaxNode& syntax,
                                                 const Scope& scope, SourceRange range) {
    auto l = getVif(left);
    auto r = getVif(right);
    if (scope.isUninstantiated() || !l || !r || !getVif(result))
        return nullptr;

    // One of the two is taken as the type, whatever the other holds, so this is a place of its
    // own that both get into. It is the same for two children, `u.i` and `v.i`: their type can't
    // be chosen, but both have to be of the kind that the result is read as.
    auto base = l->syntax ? l : r->syntax ? r : getVif(result);
    if (!base->node)
        return nullptr;

    auto& node = getVirtualIfaceNode(scope, &syntax, 'C');
    const Type* type = &createTrackedVif(*base, node, base->node->canChangeDef && base->syntax);
    type = &replaceVif(*this, result, *type);

    noteVirtualIfaceFlow(*type, left, nullptr, scope, range);
    noteVirtualIfaceFlow(*type, right, nullptr, scope, range);
    return type;
}

void Compilation::noteVirtualIfaceRead(const VirtualInterfaceType& type, std::string_view member,
                                       const Scope& scope, SourceRange range) {
    if (!vifTracking || !type.node || scope.isUninstantiated())
        return;

    auto it = vifTracking->undecided.find(type.node->key);
    if (it != vifTracking->undecided.end() &&
        std::ranges::find(it->second, member) != it->second.end()) {
        scope.addDiag(diag::VirtualIfaceUndecided, range) << member;
    }
}

const SyntaxNode* Compilation::findVirtualIfaceArrivals(const OverrideState* overrides) {
    VirtualIfaceTracking next;
    const SyntaxNode* changed = nullptr;
    {
        Compilation c({}, defaultLibPtr);
        cloneInto(c, overrides);

        auto& cloneRoot = c.getRoot(/* skipDefParamsAndBinds */ true);
        DiagnosticVisitor visitor(c, c.numErrors, UINT32_MAX);
        cloneRoot.visit(visitor);
        if (!visitor.finishedEarly())
            visitor.finalize();
        auto methods = c.externInterfaceMethods;
        for (auto method : methods)
            method->connectExternInterfacePrototype();

        c.vifTracking->propagate();
        c.chooseVirtualIfaces(next);

        if (next.choices != vifTracking->choices) {
            for (auto node : c.vifTracking->order) {
                auto a = next.choices.find(node->key);
                auto b = vifTracking->choices.find(node->key);
                const bool hasA = a != next.choices.end();
                const bool hasB = b != vifTracking->choices.end();
                if (node->type && node->type->syntax &&
                    (hasA != hasB || (hasA && a->second != b->second))) {
                    changed = node->type->syntax;
                    break;
                }
            }
            if (!changed)
                changed = &syntaxTrees[0]->root();
        }
    }
    vifTracking->choices = std::move(next.choices);
    vifTracking->undecided = std::move(next.undecided);
    return changed;
}

void Compilation::resolveVirtualIfaceChoices(
    std::shared_ptr<const OverrideState>& overrides) {
    TimeTraceScope timeScope("resolveVirtualIfaceChoices"sv, ""sv);

    // The body of a type decides what is found in it, and that can decide what is assigned to
    // the type: names that were not found before, a parameter, a generate block, and by these
    // the defparams and binds. So this is repeated until nothing moves. If nothing is chosen the
    // first time, everything is as it was elaborated already.
    constexpr int MaxSteps = 8;
    for (int i = 0;; i++) {
        auto changed = findVirtualIfaceArrivals(overrides.get());
        if (!changed)
            break;

        if (i == MaxSteps) {
            root->addDiag(diag::VirtualIfaceUnsettled, changed->sourceRange());
            vifTracking->isUnsettled = true;
            break;
        }
        if (overrides) {
            overrides = resolveDefParamsAndBinds();
            if (sawFatalError)
                break;
        }
    }
}

// Finds an instance of another kind that gets into the same type, one below the same top if
// there is any. Where the kinds are only in different tops each design is right alone.
static const VirtualIfaceNode::Arrival* findOtherArrival(VirtualIfaceTracking& tracking,
                                                         const VirtualIfaceNode& node,
                                                         const InstanceSymbol& inst) {
    const VirtualIfaceNode::Arrival* other = nullptr;
    auto& top = getTopInstance(inst);
    for (auto& a : node.arrivals) {
        if (&tracking.getKind(*a.inst) == &tracking.getKind(inst))
            continue;
        if (a.top == &top)
            return &a;
        if (!other)
            other = &a;
    }
    return other;
}

void Compilation::noteVirtualIfaceArrivals(Diagnostic& diag, const VirtualIfaceNode& node,
                                           const InstanceSymbol& inst) {
    diag.addNote(diag::NoteDeclarationHere, node.type->location);

    // A tool that elaborates several designs together can tell by the note whether each of them
    // is right alone.
    auto& tracking = *vifTracking;
    auto other = findOtherArrival(tracking, node, inst);
    if (other && tracking.flows[other->flow].scope) {
        diag.addNote(other->top == &getTopInstance(inst) ? diag::NoteVirtualIfaceOtherArrival
                                                         : diag::NoteVirtualIfaceOtherDesign,
                     tracking.flows[other->flow].range)
            << other->inst->getHierarchicalPath() << inst.getHierarchicalPath();
    }
}

void Compilation::checkVirtualIfaceArrivals() {
    if (!vifTracking || vifTracking->isUnsettled)
        return;

    auto& tracking = *vifTracking;
    tracking.propagate();

    auto check = [&](const VirtualIfaceNode& node, const InstanceSymbol& inst, size_t flowIndex) {
        const InstanceSymbol* virt = nullptr;
        const Symbol* nested = nullptr;
        if (inst.body.hasSameType(node.root->body)) {
            nested = findBindingMismatch(inst.body, node.root->body, virt);
            if (!nested)
                return false;
        }

        auto flow = tracking.flows[flowIndex];
        SLANG_ASSERT(flow.scope);
        auto& diag = flow.scope->addDiag(diag::VirtualIfaceConfigNested, flow.range);
        if (nested) {
            addVirtualIfaceMismatch(diag, *nested, virt);
        }
        else {
            auto& real = inst.getDefinition();
            auto& type = node.root->getDefinition();
            diag.addNote(diag::NoteVirtualIfaceNestedLibraries, inst.location)
                << real.name << real.sourceLibrary.name << type.name << type.sourceLibrary.name;
        }
        noteVirtualIfaceArrivals(diag, node, inst);
        return true;
    };

    // Each place where an instance is assigned. One under a config is checked already where
    // that is noted, and one of another type is an error of its own.
    //
    // One error is enough for each kind, but one that only says that two designs don't go
    // together does not stand for a design that is wrong alone. Those are kept by their top.
    flat_hash_set<std::pair<const InstanceSymbol*, const InstanceSymbol*>> reported;
    auto getOwnTop = [&](const VirtualIfaceNode& node,
                         const InstanceSymbol& inst) -> const InstanceSymbol* {
        auto& top = getTopInstance(inst);
        auto other = findOtherArrival(tracking, node, inst);
        const bool isOtherDesign = other && other->top != &top &&
                                   tracking.flows[other->flow].scope;
        return isOtherDesign ? nullptr : &top;
    };
    auto setReported = [&](const VirtualIfaceNode& node, const InstanceSymbol& inst) {
        auto kind = &tracking.getKind(inst);
        reported.emplace(kind, nullptr);
        if (auto top = getOwnTop(node, inst))
            reported.emplace(kind, top);
    };

    for (size_t i = 0; i < tracking.flows.size(); i++) {
        auto flow = tracking.flows[i];
        if (flow.src || !flow.dst->root || !flow.inst->body.hasSameType(flow.dst->root->body))
            continue;
        if (tracking.checked.contains({&flow.inst->body, &flow.dst->root->body})) {
            if (!isSameKind(*flow.inst, *flow.dst->root))
                setReported(*flow.dst, *flow.inst);
        }
        else if (check(*flow.dst, *flow.inst, i)) {
            setReported(*flow.dst, *flow.inst);
        }
    }

    // Then where one gets into another type, once for each kind: all further types that it
    // reaches disagree as well. A type that is only like another one that gets it has no such
    // place, so these come last.
    for (bool isPlace : {true, false}) {
        for (size_t i = 0; i < tracking.order.size(); i++) {
            auto& node = *tracking.order[i];
            for (size_t j = 0; node.root && j < node.arrivals.size(); j++) {
                auto arrival = node.arrivals[j];
                auto& flow = tracking.flows[arrival.flow];
                if ((flow.dst == &node) != isPlace || (isPlace && !flow.src))
                    continue;
                std::pair key{&tracking.getKind(*arrival.inst), getOwnTop(node, *arrival.inst)};
                if (!reported.contains(key) && check(node, *arrival.inst, arrival.flow))
                    setReported(node, *arrival.inst);
            }
        }
    }
}

bool Compilation::canArriveInVirtualIface(const InstanceSymbol& inst,
                                          const InstanceBodySymbol& body) const {
    if (!vifTracking || vifTracking->isUnsettled)
        return true;

    // checkVirtualIfaceArrivals has reported every one that does and is not bound alike.
    const std::pair key{&inst.body, &body};
    if (auto it = vifTracking->boundAlike.find(key); it != vifTracking->boundAlike.end())
        return it->second;

    const InstanceSymbol* virt = nullptr;
    const bool result = !findBindingMismatch(inst.body, body, virt);
    vifTracking->boundAlike.emplace(key, result);
    return result;
}

} // namespace slang::ast
