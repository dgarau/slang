//------------------------------------------------------------------------------
// ElabVisitors.h
// Internal visitors of the AST to support elaboration
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#pragma once

#include "slang/ast/ASTVisitor.h"
#include "slang/ast/EvalContext.h"
#include "slang/diagnostics/CompilationDiags.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/TypesDiags.h"
#include "slang/util/TimeTrace.h"

namespace slang::ast {

using namespace syntax;

// This visitor is used to touch every node in the AST to ensure that all lazily
// evaluated members have been realized and we have recorded every diagnostic.
struct DiagnosticVisitor : public ASTVisitor<DiagnosticVisitor> {
    DiagnosticVisitor(Compilation& compilation, const size_t& numErrors, uint32_t errorLimit) :
        compilation(compilation), numErrors(numErrors), errorLimit(errorLimit) {}

    bool finishedEarly() const { return numErrors > errorLimit || hierarchyProblem; }

    template<typename T>
    void handle(const T& symbol) {
        handleDefault(symbol);
    }

    template<typename T>
    bool handleDefault(const T& symbol) {
        if (finishedEarly())
            return false;

        if constexpr (std::is_base_of_v<Symbol, T>) {
            auto declaredType = symbol.getDeclaredType();
            if (declaredType) {
                declaredType->getType();
                declaredType->getInitializer();
            }

            if constexpr (std::is_same_v<EnumValueSymbol, T> ||
                          std::is_same_v<SpecparamSymbol, T>) {
                symbol.getValue();
            }
        }

        if constexpr (requires { symbol.getBody().bad(); }) {
            auto& body = symbol.getBody();
            if (!body.bad())
                body.visit(*this);
        }

        visitDefault(symbol);
        return true;
    }

    void handle(const ExplicitImportSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.importedSymbol();
    }

    void handle(const WildcardImportSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getPackage();
    }

    void handle(const PackageSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.resolveExports();
    }

    void handle(const InterfacePortSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getDeclaredRange();

        if (symbol.interfaceDef)
            usedIfacePorts.emplace(symbol.interfaceDef);

        if (symbol.interfaceDef || symbol.isGeneric) {
            // If this interface port is connected to a modport that has
            // export methods, store it in a list for later processing and
            // checking. The modport can come from either the port declaration
            // or the connection [25.7].
            auto [_, modport] = symbol.getConnection();
            if (modport) {
                for (auto& method : modport->membersOfType<MethodPrototypeSymbol>()) {
                    if (method.flags.has(MethodFlags::ModportExport)) {
                        modportsWithExports.push_back({&symbol, modport});
                        break;
                    }
                }
            }
        }
    }

    void handle(const PortSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getType();
        symbol.getInitializer();
    }

    void handle(const MultiPortSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getType();
    }

    void handle(const ParameterSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getValue();
        if (symbol.isOverridden())
            symbol.checkDefaultExpression();
    }

    void handle(const TypeParameterSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.checkTypeRestriction();
        if (symbol.isOverridden())
            symbol.checkDefaultExpression();
    }

    void handle(const ContinuousAssignSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getAssignment();
        symbol.getDelay();
        symbol.getDriveStrength();
    }

    void handle(const NetAliasSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getNetReferences();
    }

    void handle(const ElabSystemTaskSymbol& symbol) {
        // The body of a virtual interface type isn't part of the elaborated model, so its
        // elaboration tasks aren't executed (1800-2023 20.10.1, 25.9). Upstream does execute them
        // where the type is known before finalize(), and that stays (SVMake K-5203).
        if ((visitingVirtualIfaceExample && inLateRound) || !handleDefault(symbol))
            return;
        symbol.issueDiagnostic();
    }

    void handle(const MethodPrototypeSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        if (symbol.flags.has(MethodFlags::InterfaceExtern)) {
            // The synthetic example instance of a virtual interface type is never connected to a
            // modport's implementer, so it has no implementation to check (1800-2023 25.7: the
            // implementation is required in the instance a modport is connected to). Neither has
            // the body of an interface that nothing instantiates (SVMake K-4426).
            auto scope = symbol.getParentScope();
            SLANG_ASSERT(scope);
            if (!visitingVirtualIfaceExample && !scope->isUninstantiated())
                externIfaceProtos.push_back(&symbol);

            compilation.noteCannotCache(*scope);
        }
    }

    void handle(const GenericClassDefSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        // Save this for later; we need to revist all generic classes
        // once we've finished checking everything else.
        genericClasses.push_back(&symbol);
    }

    void handle(const NetType& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getDataType();
        symbol.getResolutionFunction();
    }

    void handle(const ClassType& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getBaseConstructorCall();
        symbol.getBitstreamWidth();
    }

    void handle(const CovergroupType& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getCoverageEvent();
        for (auto& option : symbol.getBody().options)
            option.getExpression();
    }

    void handle(const CoverpointSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getIffExpr();
        symbol.checkBins();
        for (auto& option : symbol.options)
            option.getExpression();
    }

    void handle(const CoverCrossSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getIffExpr();
        for (auto& option : symbol.options)
            option.getExpression();
    }

    void handle(const CoverageBinSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getValues();
    }

    // SVMake VAMS P0.1
    void handle(const BranchSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getDiscipline();
    }

    void handle(const NetSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getDelay();
        symbol.checkInitializer();
    }

    void handle(const VariableSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.checkInitializer();
    }

    void handle(const FormalArgumentSymbol& symbol) {
        if (!handleDefault(symbol))
            return;
        symbol.getDefaultValue();
    }

    void handle(const ConstraintBlockSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getConstraints();
    }

    void handle(const UninstantiatedDefSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getPortConnections();
    }

    void handle(const PrimitiveInstanceSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getPortConnections();
        symbol.getDelay();
    }

    void handle(const CheckerInstanceSymbol& symbol) {
        if (finishedEarly())
            return;

        visit(symbol.body);

        if (!finishedEarly()) {
            for (auto& conn : symbol.getPortConnections())
                conn.getOutputInitialExpr();

            symbol.verifyMembers();
        }
    }

    void handle(const CheckerInstanceBodySymbol& symbol) {
        if (!visitInstances || finishedEarly())
            return;

        if (symbol.instanceDepth > compilation.getOptions().maxCheckerInstanceDepth) {
            compilation.noteEndlessHierarchy(symbol);
            hierarchyProblem = true;
            return;
        }

        visitDefault(symbol);
    }

    void handle(const ClockingBlockSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getEvent();
        symbol.getDefaultInputSkew();
        symbol.getDefaultOutputSkew();
    }

    void handle(const InstanceSymbol& symbol) {
        if (finishedEarly())
            return;

        // If we're not visiting instances and this instance came from a bind directive
        // we don't even want to look at its port connections right now. This is because
        // we are probably doing a force elaborate due to a wildcard package import and
        // bind directive connections don't contribute to the set of imported symbols
        // from wildcard imports, and if we visit connections anyway we can get into a
        // recursive loop when trying to resolve bind port connections. We will come back
        // and visit this instance later during the normal elaboration process.
        if (!visitInstances && symbol.body.flags.has(InstanceFlags::FromBind))
            return;

        TimeTraceScope timeScope("AST Instance", [&] { return symbol.getHierarchicalPath(); });

        for (auto conn : symbol.getPortConnections())
            conn->getExpression();

        if (!visitInstances)
            return;

        // In order to avoid "effectively infinite" recursions, where parameter values
        // are changing but the numbers are so huge that we would run for almost forever,
        // check the depth and bail out after a certain configurable point.
        auto guard = ScopeGuard([this, &symbol] { activeInstanceBodies.erase(&symbol.body); });
        activeInstanceBodies.emplace(&symbol.body);
        if (activeInstanceBodies.size() > compilation.getOptions().maxInstanceDepth) {
            auto& diag = symbol.getParentScope()->addDiag(diag::MaxInstanceDepthExceeded,
                                                          symbol.location);
            diag << symbol.getDefinition().getKindString();
            diag << compilation.getOptions().maxInstanceDepth;
            compilation.noteEndlessHierarchy(symbol);
            hierarchyProblem = true;
            return;
        }

        // If we have already visited an identical instance body we don't have to do
        // it again, because all possible diagnostics have already been collected.
        // Otherwise descend into the body and visit everything.
        if (!tryApplyFromCache(symbol)) {
            visit(symbol.body);
        }
        else if (activeInstanceBodies.contains(symbol.getCanonicalBody())) {
            // Detect infinite recursion that we missed earlier because of caching.
            auto name = symbol.name.empty() ? "<unnamed instance>"sv : symbol.name;
            symbol.getParentScope()->addDiag(diag::InfinitelyRecursiveHierarchy, symbol.location)
                << name;
            compilation.noteEndlessHierarchy(symbol);
            hierarchyProblem = true;
        }
    }

    void handle(const SubroutineSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        if (symbol.flags.has(MethodFlags::DPIImport))
            dpiImports.push_back(&symbol);
    }

    void handle(const DefParamSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getTarget();
        symbol.getValue();
    }

    void handle(const SequenceSymbol& symbol) {
        if (!visitInstances || !handleDefault(symbol))
            return;

        symbol.getDefaultInstance();
    }

    void handle(const PropertySymbol& symbol) {
        if (!visitInstances || !handleDefault(symbol))
            return;

        symbol.getDefaultInstance();
    }

    void handle(const LetDeclSymbol& symbol) {
        if (!visitInstances || !handleDefault(symbol))
            return;

        symbol.makeDefaultInstance();
    }

    void handle(const CheckerSymbol& symbol) {
        if (!visitInstances || !handleDefault(symbol))
            return;

        auto& result = CheckerInstanceSymbol::createInvalid(symbol, 0);
        result.visit(*this);
    }

    void handle(const TimingPathSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.checkDuplicatePaths(timingPathMap);
    }

    void handle(const PulseStyleSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.checkPreviouslyUsed(timingPathMap);
    }

    void handle(const SystemTimingCheckSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getArguments();
    }

    void handle(const SpecparamSymbol& symbol) {
        if (!handleDefault(symbol))
            return;

        symbol.getPathSource();
    }

    void finalize() {
        // Once everything has been visited, go back over and check things that might
        // have been influenced by visiting later symbols.

        // SVMake K-2473 (plan review HIGH-1): a class specialization first bound here can mark a
        // body uncacheable after another instance already reused it, so those instances are
        // visited on their own and everything below runs again until nothing changes.
        //
        // The loop also runs again for hierarchical assignments and method calls found late,
        // for example in a generic class's methods (SVMake K-4501).
        SmallSet<const GenericClassDefSymbol*, 8> visitedInvalid;
        do {
            // For all hierarchical assignments, make sure we actually visited their
            // target instances and didn't skip them due to caching.
            while (!compilation.hierarchicalAssignments.empty()) {
                auto hierarchicalAssignments = std::move(compilation.hierarchicalAssignments);
                compilation.hierarchicalAssignments.clear();

                for (auto hierRef : hierarchicalAssignments) {
                    // Walk the path and visit all instances we find that were previously cached.
                    for (auto& [sym, _] : hierRef->path) {
                        if (sym->kind == SymbolKind::Instance) {
                            // If this instance has a canonical pointer it means we previously
                            // determined we could cache it, so we need to visit it here.
                            // Additionally we will unset the canonical pointer so that
                            // we don't try to cache it again in the future.
                            auto& inst = sym->as<InstanceSymbol>();
                            if (inst.getCanonicalBody() != nullptr)
                                visitOnItsOwn(inst);
                        }
                    }
                }
            }

            // The same goes for an instance that declares a class whose method is called from
            // another instance: the path to the object need not name the instance as a target,
            // and analysis looks into the method for what it assigns (SVMake K-4501).
            while (!compilation.methodCallTargets.empty()) {
                auto targets = std::move(compilation.methodCallTargets);
                compilation.methodCallTargets.clear();

                for (auto body : targets) {
                    SmallVector<const InstanceSymbol*> instances;
                    while (body && body->parentInstance) {
                        instances.push_back(body->parentInstance);
                        auto scope = body->parentInstance->getParentScope();
                        body = scope ? scope->getContainingInstance() : nullptr;
                    }

                    // The bodies of interfaces have been visited in any case.
                    for (auto inst : std::views::reverse(instances)) {
                        if (inst->getCanonicalBody() && !inst->isInterface())
                            visitOnItsOwn(*inst);
                    }
                }
            }

            // Check the validity of virtual interface assignments.
            if (!inLateRound) {
                collectVirtualIfaces(0);
                visitVirtualIfaces();

                // Whatever else is named by now, only a specialization or an attribute named first.
                compilation.virtualIfacesNamedLate = true;
            }

            // We also go back over and find generic classes that were never instantiated
            // and force an empty one to make sure we collect all diagnostics that
            // don't depend on parameter values (unless the user asked us to skip
            // uninstantiated code). Visiting one of those can itself create
            // new specializations (e.g. a nested class that extends a specialization of
            // its enclosing class) so those need to be part of the same loop.
            bool didSomething;
            do {
                didSomething = visitSpecializations(0);
                if (!didSomething && !compilation.hasFlag(CompilationFlags::IgnoreUnusedCode)) {
                    for (size_t i = 0; i < genericClasses.size(); i++) {
                        auto symbol = genericClasses[i];
                        if (symbol->numSpecializations() == 0 &&
                            visitedInvalid.emplace(symbol).second) {
                            symbol->getInvalidSpecialization().visit(*this);
                            didSomething = true;
                        }
                    }
                }
            } while (didSomething);

            // What the specializations were the first to name.
            inLateRound = true;
            collectVirtualIfaces(0);
        } while (visitVirtualIfaces() || revisitUncacheable() ||
                 !compilation.hierarchicalAssignments.empty() ||
                 !compilation.methodCallTargets.empty() || resolveNextAttributes());

        // Everything has been created by now, so we can see which interface
        // instances assigned to virtual interfaces have config rules inside them.
        compilation.checkConfiguredVirtualIfaceAssignments();
    }

    // SVMake K-5203: virtual interface types can nest without an end, through classes, class
    // specializations and attributes, and branch while doing so. The max instance depth stops the
    // nesting, but that only helps if it is met before the number of types explodes. So their
    // bodies are visited depth first: whatever visiting one brings in is visited before anything
    // that has been waiting. Each type that was named elsewhere is the root of a walk of its own,
    // which is over once it meets the limit; an error has been reported then.
    struct PendingIface {
        const InstanceSymbol* inst;
        uint32_t walk; // Zero if this is the root of a new one.
    };

    struct PendingAttributes {
        std::vector<const void*> keys;
        uint32_t walk;
    };

    // Takes note of the virtual interface types and attributes that visiting something in the
    // given walk has brought in.
    void collectVirtualIfaces(uint32_t walk) {
        // The oldest one goes on top.
        auto instances = std::exchange(compilation.virtualIfaceInstances, {});
        for (auto inst : std::views::reverse(instances)) {
            // Those that a specialization was the first to name are visited only if the design
            // names them. The others wait, since that can still change.
            if (inLateRound && !compilation.isVirtualIfaceNamedInDesign(*inst))
                waitingIfaces.push_back({inst, walk});
            else if (!walk || countNested(walk, *inst))
                pendingIfaces.push_back({inst, walk});
        }

        if (!compilation.newAttributeKeys.empty())
            pendingAttributes.push_back({std::exchange(compilation.newAttributeKeys, {}), walk});
    }

    // Visits virtual interface types until none is left that needs it. Once in the late rounds this
    // includes the specializations they bring in. Returns true if there were any.
    bool visitVirtualIfaces() {
        bool any = false;
        while (!finishedEarly()) {
            if (pendingIfaces.empty()) {
                std::erase_if(waitingIfaces, [&](auto& waiting) {
                    if (!compilation.isVirtualIfaceNamedInDesign(*waiting.inst))
                        return false;
                    if (!waiting.walk || countNested(waiting.walk, *waiting.inst))
                        pendingIfaces.push_back(waiting);
                    return true;
                });
                if (pendingIfaces.empty())
                    break;
            }

            auto [inst, walk] = pendingIfaces.back();
            pendingIfaces.pop_back();
            if (walk) {
                if (compilation.endlessVirtualIfaces.contains(&inst->getDefinition()))
                    walks[walk].ended = true;
                if (walks[walk].ended)
                    continue;
            }
            else {
                walk = startWalk();
            }

            any = true;
            visitingVirtualIfaceExample = true;
            inst->visit(*this);
            visitingVirtualIfaceExample = false;
            compilation.checkVirtualIfaceInstance(*inst);
            finishStep(walk);
        }
        return any;
    }

    // Visits the specializations that a step of the given walk has made, and collects the rest.
    void finishStep(uint32_t walk) {
        if (inLateRound)
            visitSpecializations(walk);
        collectVirtualIfaces(walk);
        if (std::exchange(compilation.metEndlessVirtualIface, false) && walk)
            walks[walk].ended = true;
    }

    // Visiting a specialization can trigger more specializations to be made for the
    // same or other generic classes, so keep going until nothing new shows up.
    // Returns true if there were any.
    //
    // Note: genericClasses and the specializations of each can grow while we iterate
    // (from nested generic classes) so iterate by index.
    bool visitSpecializations(uint32_t walk) {
        bool any = false;
        bool didSomething;
        do {
            didSomething = false;
            for (size_t i = 0; i < genericClasses.size(); i++) {
                auto generic = genericClasses[i];
                while (numVisitedSpecs[generic] < generic->numSpecializations()) {
                    auto& spec = generic->getSpecialization(numVisitedSpecs[generic]++);
                    if (walk && !countNested(walk, spec))
                        return any;
                    spec.visit(*this);
                    any = didSomething = true;
                }
            }
        } while (didSomething);
        return any;
    }

    struct Walk {
        uint64_t numNested = 0;
        bool ended = false;
    };

    uint32_t startWalk() {
        walks.emplace_back();
        return uint32_t(walks.size() - 1);
    }

    // Counts something that the given walk has brought in. Returns false if the walk is over. Types
    // that nest finitely can be too many as well, 2**100 for example, so there is a limit in the
    // late rounds; nothing that is visited there was before SVMake K-5203. The factor makes it
    // 16384 by default, some seconds and up to a gigabyte or two, and the option for the max
    // instance depth moves it.
    bool countNested(uint32_t walk, const Symbol& symbol) {
        const uint64_t limit = uint64_t(compilation.getOptions().maxInstanceDepth) * 128;
        if (hierarchyProblem || walks[walk].ended)
            return false;
        if (!inLateRound || walks[walk].numNested++ < limit)
            return true;

        hierarchyProblem = true;
        symbol.getParentScope()->addDiag(diag::TooManyVirtualInterfaces, symbol.location) << limit;
        return false;
    }

    // Evaluates attributes, since such a value can be the first to name a specialization. That can
    // go on without an end too, so it is depth first as well. Returns true if there were any.
    bool resolveNextAttributes() {
        collectVirtualIfaces(0);

        // Types that could be visited come before older attributes.
        bool any = false;
        while (!pendingAttributes.empty() && pendingIfaces.empty() && !finishedEarly()) {
            auto& next = pendingAttributes.back();
            const uint32_t walk = next.walk;
            std::vector<const void*> keys;
            if (!walk) {
                keys = std::move(next.keys);
            }
            else if (!walks[walk].ended) {
                keys.push_back(next.keys.back());
                next.keys.pop_back();
            }
            if (keys.empty() || next.keys.empty())
                pendingAttributes.pop_back();

            any |= !keys.empty();
            for (auto key : keys) {
                for (auto attr : compilation.getAttributes(key))
                    attr->getValue();
            }

            const size_t numWaiting = pendingAttributes.size();
            finishStep(walk);

            // Attributes that these have brought in are nested, though the types aren't.
            if (!walk && pendingAttributes.size() > numWaiting)
                pendingAttributes.back().walk = startWalk();
        }
        return any;
    }

    // Takes the canonical body away from the given instance and visits its own. Only this
    // instance must skip the cache; instances below it can still share a cached body.
    void visitOnItsOwn(const InstanceSymbol& inst) {
        inst.setCanonicalBody(nullptr);
        forceVisit = &inst;
        inst.visit(*this);
        forceVisit = nullptr;
    }

    static bool isWithinInterface(const InstanceSymbol& symbol) {
        auto scope = symbol.getParentScope();
        while (scope) {
            auto container = scope->getContainingInstance();
            if (!container || !container->parentInstance)
                return false;

            if (container->parentInstance->isInterface())
                return true;

            scope = container->parentInstance->getParentScope();
        }
        return false;
    }

    // Returns true if the body of the given instance is visited even when the instance has
    // a canonical body. This is the case for an interface or an instance instantiated within
    // an interface, because we're very likely going to be connected to a module port and need
    // all types resolved before we freeze the compilation and move on to the multithreaded
    // analysis phase.
    bool alwaysVisitBody(const InstanceSymbol& symbol) const {
        auto defKind = symbol.getDefinition().definitionKind;
        return compilation.hasFlag(CompilationFlags::DisableInstanceCaching) ||
               defKind == DefinitionKind::Interface ||
               (defKind == DefinitionKind::Program && isWithinInterface(symbol));
    }

    bool tryApplyFromCache(const InstanceSymbol& symbol) {
        if (disableCache || &symbol == forceVisit)
            return false;

        // An instance that already has a canonical body can be reached again only if its
        // body is visited anyway: finalize() visits an enclosing instance a second time when
        // something assigns to it by a hierarchical name. The decision made the first time
        // still holds, so keep it and go on into the body (SVMake K-4500).
        if (symbol.getCanonicalBody()) {
            SLANG_ASSERT(alwaysVisitBody(symbol));
            return false;
        }

        // We can use a cached version of this instance's body if we have already
        // visited an identical body elsewhere, with some caveats explained below.

        // Instances that are targeted by defparams, bind directives, or configuration rules,
        // or that are themselves created by a bind directive, cannot participate in caching.
        if (!InstanceCacheKey::isEligibleForCaching(symbol))
            return false;

        // "Identical" needs to take into account parameter values and interface ports,
        // since the types of members and expression can vary based on those. This is
        // computed in the InstanceCacheKey.
        //
        // Interface ports must be connected to instances that themselves follow the
        // restrictions on defparams, bind directives, and config rules. This is checked
        // in the InstanceCacheKey constructor and returned in the 'valid' parameter.
        bool valid = true;
        SmallSet<const InstanceSymbol*, 2> visitedInstances;
        InstanceCacheKey key(symbol, valid, visitedInstances);
        if (!valid)
            return false;

        auto [it, inserted] = instanceCache.try_emplace(std::move(key), symbol.body);
        if (inserted)
            return false;

        // If we haven't resolved the side effects entry yet do that now.
        // We do this opportunistically here because we know we have a cache hit.
        auto& entry = it->second;
        if (!entry.sideEffects) {
            if (auto sideEffectIt = compilation.instanceSideEffectMap.find(entry.canonicalBody);
                sideEffectIt != compilation.instanceSideEffectMap.end()) {
                entry.sideEffects = sideEffectIt->second.get();
            }
            else {
                entry.sideEffects = nullptr;
            }
        }

        // If any hierarchical names extend upward out of the instance we won't consider
        // it for caching, since the names could be different based on the context.
        // This could be optimized in the future by having another layer of caching based
        // on what the name resolves to for each instance.
        auto sideEffects = entry.sideEffects.value();

        // SVMake K-2473: a class-key mark can land after the first hit (the entry above is
        // resolved once), so it is looked up on every hit.
        if (auto ckIt = compilation.instanceSideEffectMap.find(entry.canonicalBody);
            ckIt != compilation.instanceSideEffectMap.end() && ckIt->second->classKeyUncacheable) {
            return false;
        }
        if (sideEffects && (sideEffects->cannotCache || !sideEffects->upwardNames.empty())) {
            return false;
        }

        // Assuming we find an appropriately cached instance, we will store a pointer to it
        // in other instances to facilitate downstream consumers in not needing to recreate
        // this duplication detection logic again.
        symbol.setCanonicalBody(entry.canonicalBody);
        reusingInstances.push_back(&symbol);

        if (alwaysVisitBody(symbol))
            return false;

        // Diagnostics in the canonical body apply to this instance as well.
        entry.canonicalBody->noteCachedReuse();
        return true;
    }

    // Visits on their own the instances given a canonical body that a class specialization
    // bound since has marked uncacheable (SVMake K-2473). Other late marks (an extern interface
    // method met while visiting a virtual interface example, say) keep upstream's behaviour.
    // Returns true if it visited any.
    bool revisitUncacheable() {
        bool any = false;
        for (size_t i = 0; i < reusingInstances.size(); i++) {
            auto inst = reusingInstances[i];
            auto canonical = inst->getCanonicalBody();
            if (!canonical)
                continue;

            auto it = compilation.instanceSideEffectMap.find(canonical);
            if (it == compilation.instanceSideEffectMap.end() || !it->second->classKeyUncacheable)
                continue;

            inst->setCanonicalBody(nullptr);
            auto savedDisable = std::exchange(disableCache, true);
            inst->visit(*this);
            disableCache = savedDisable;
            numRevisited++;
            any = true;
        }
        return any;
    }

    struct InstanceCacheEntry {
        not_null<const InstanceBodySymbol*> canonicalBody;
        std::optional<const Compilation::InstanceSideEffects*> sideEffects;

        explicit InstanceCacheEntry(const InstanceBodySymbol& canonicalBody) :
            canonicalBody(&canonicalBody) {}
    };

    Compilation& compilation;
    const size_t& numErrors;
    uint32_t errorLimit;
    bool visitInstances = true;
    bool hierarchyProblem = false;
    const InstanceSymbol* forceVisit = nullptr;
    bool disableCache = false;
    bool visitingVirtualIfaceExample = false;

    /// Set in finalize() once the class specializations have been visited (SVMake K-5203).
    bool inLateRound = false;

    // See PendingIface.
    std::vector<PendingIface> pendingIfaces;
    std::vector<PendingIface> waitingIfaces;
    std::vector<PendingAttributes> pendingAttributes;
    std::vector<Walk> walks = std::vector<Walk>(1);
    flat_hash_map<const GenericClassDefSymbol*, size_t> numVisitedSpecs;
    flat_hash_map<InstanceCacheKey, InstanceCacheEntry> instanceCache;
    SmallVector<const InstanceSymbol*> reusingInstances;

    /// Instances visited on their own by revisitUncacheable (SVMake K-2473).
    size_t numRevisited = 0;
    flat_hash_set<const InstanceBodySymbol*> activeInstanceBodies;
    flat_hash_set<const DefinitionSymbol*> usedIfacePorts;
    SmallVector<const GenericClassDefSymbol*> genericClasses;
    SmallVector<const SubroutineSymbol*> dpiImports;
    SmallVector<const MethodPrototypeSymbol*> externIfaceProtos;
    SmallVector<std::pair<const InterfacePortSymbol*, const ModportSymbol*>> modportsWithExports;
    TimingPathMap timingPathMap;
};

} // namespace slang::ast
