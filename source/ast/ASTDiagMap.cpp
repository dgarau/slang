//------------------------------------------------------------------------------
// ASTDiagMap.cpp
// AST Diagnostic Map
//
// SPDX-FileCopyrightText: Michael Popoloski
// SPDX-License-Identifier: MIT
//------------------------------------------------------------------------------
#include "slang/ast/ASTDiagMap.h"

#include "slang/ast/Compilation.h"
#include "slang/ast/symbols/CheckerSymbols.h"
#include "slang/ast/symbols/CompilationUnitSymbols.h"
#include "slang/ast/symbols/InstanceSymbols.h"
#include "slang/ast/symbols/MemberSymbols.h"
#include "slang/diagnostics/DeclarationsDiags.h"
#include "slang/diagnostics/GeneralDiags.h"
#include "slang/diagnostics/StatementsDiags.h"
#include "slang/syntax/AllSyntax.h"
#include "slang/text/CharInfo.h"
#include "slang/util/SmallVector.h"

namespace slang::ast {

// Orders names so that v[2] comes before v[10].
static bool naturalLess(std::string_view a, std::string_view b) {
    size_t i = 0, j = 0;
    while (i < a.size() && j < b.size()) {
        if (!isDecimalDigit(a[i]) || !isDecimalDigit(b[j])) {
            if (a[i] != b[j])
                return a[i] < b[j];
            i++;
            j++;
            continue;
        }

        // Of two numbers without leading zeros the longer one is larger.
        auto number = [](std::string_view str, size_t& pos) {
            while (pos + 1 < str.size() && str[pos] == '0' && isDecimalDigit(str[pos + 1]))
                pos++;
            auto start = pos;
            while (pos < str.size() && isDecimalDigit(str[pos]))
                pos++;
            return str.substr(start, pos - start);
        };
        auto left = number(a, i);
        auto right = number(b, j);
        if (left.size() != right.size())
            return left.size() < right.size();
        if (left != right)
            return left < right;
    }

    // Names that differ only in leading zeros still need an order.
    if (i < a.size() || j < b.size())
        return i == a.size();
    return a < b;
}

// One diagnostic stands for all of a group whose arguments may differ. If the first argument is
// a name, say for which others it stands (SVMake K-3006).
static void noteOtherNames(Diagnostic& diag, const std::vector<Diagnostic>& diagList) {
    auto getName = [](const Diagnostic& d) -> const std::string* {
        return d.args.empty() ? nullptr : std::get_if<std::string>(&d.args[0]);
    };

    auto name = getName(diag);
    if (!name)
        return;

    std::vector<std::string_view> others;
    for (auto& d : diagList) {
        if (auto other = getName(d); other && *other != *name)
            others.push_back(*other);
    }
    if (others.empty())
        return;

    std::ranges::sort(others, naturalLess);
    others.erase(std::ranges::unique(others).begin(), others.end());

    constexpr size_t MaxNames = 4;
    std::string text;
    for (size_t i = 0; i < std::min(others.size(), MaxNames); i++) {
        if (i)
            text += ", ";
        text += "'";
        text += others[i];
        text += "'";
    }
    if (others.size() > MaxNames)
        text += " and " + std::to_string(others.size() - MaxNames) + " more";

    diag.addNote(diag::NoteAlsoReportedFor, diag.location) << text;
}

Diagnostic& ASTDiagMap::add(Diagnostic diag, bool& isNew) {
    auto [it, inserted] = map.try_emplace({diag.code, diag.location}, std::vector<Diagnostic>{});
    isNew = inserted;
    it->second.emplace_back(std::move(diag));
    return it->second.back();
}

Diagnostics ASTDiagMap::coalesce(const SourceManager* sourceManager) {
    Diagnostics results;
    for (auto& [key, diagList] : map) {
        // If the location is NoLocation, just issue each diagnostic.
        if (std::get<1>(key) == SourceLocation::NoLocation) {
            for (auto& diag : diagList)
                results.emplace_back(diag);
            continue;
        }

        // Diagnostics issued from within sequence / property / let expansions
        // can share a location (e.g. the formal argument reference within the
        // declaration body) even though they come from different instantiations
        // with different actual arguments, so split them up by expansion chain.
        // A diagnostic whose chain extends a shorter one we've already seen
        // is folded into that group, since it means the problem exists in the
        // shared outer declaration regardless of how it's instantiated.
        auto isExpansionNote = [](const Diagnostic& note) {
            return note.code == diag::NoteWhileExpanding || note.code == diag::NoteExpandedHere;
        };

        if (diagList.size() == 1 || std::ranges::none_of(diagList, [&](auto& diag) {
                return std::ranges::any_of(diag.notes, isExpansionNote);
            })) {
            // Common case: no splitting needed.
            coalesceGroup(results, std::get<0>(key), diagList);
            continue;
        }

        std::vector<std::pair<SmallVector<SourceLocation>, const Diagnostic*>> chains;
        for (auto& diag : diagList) {
            auto& [chain, _] = chains.emplace_back(SmallVector<SourceLocation>{}, &diag);
            for (auto& note : diag.notes) {
                if (isExpansionNote(note))
                    chain.push_back(note.location);
            }
        }

        std::ranges::stable_sort(chains, {}, [](auto& c) { return c.first.size(); });

        SmallVector<std::pair<std::span<const SourceLocation>, SmallVector<const Diagnostic*>>>
            groups;
        for (auto& [chain, diag] : chains) {
            auto it = std::ranges::find_if(groups, [&](auto& g) {
                return std::ranges::equal(g.first, std::span(chain).first(g.first.size()));
            });

            if (it == groups.end())
                it = &groups.emplace_back(chain, SmallVector<const Diagnostic*>{});
            it->second.push_back(diag);
        }

        if (groups.size() == 1) {
            coalesceGroup(results, std::get<0>(key), diagList);
        }
        else {
            for (auto& [_, group] : groups) {
                std::vector<Diagnostic> groupDiags;
                groupDiags.reserve(group.size());
                for (auto diag : group)
                    groupDiags.push_back(*diag);
                coalesceGroup(results, std::get<0>(key), groupDiags);
            }
        }
    }

    if (sourceManager)
        results.sort(*sourceManager);

    return results;
}

// The closest instance or checker instance that contains the symbol, or null.
static const InstanceSymbolBase* findParentInstance(const Symbol* symbol) {
    while (symbol) {
        if (symbol->kind == SymbolKind::InstanceBody)
            return symbol->as<InstanceBodySymbol>().parentInstance;
        if (symbol->kind == SymbolKind::CheckerInstanceBody)
            return symbol->as<CheckerInstanceBodySymbol>().parentInstance;

        auto scope = symbol->getParentScope();
        symbol = scope ? &scope->asSymbol() : nullptr;
    }
    return nullptr;
}

static bool isFromBind(const InstanceSymbolBase& inst) {
    if (inst.kind == SymbolKind::Instance)
        return inst.as<InstanceSymbol>().body.flags.has(InstanceFlags::FromBind);
    return inst.as<CheckerInstanceSymbol>().body.flags.has(InstanceFlags::FromBind);
}

static const Symbol* getParentSymbol(const Symbol& symbol) {
    auto scope = symbol.getParentScope();
    return scope ? &scope->asSymbol() : nullptr;
}

// The closest bound instance that is or contains the given one, or null.
static const InstanceSymbolBase* findBoundInstance(const InstanceSymbolBase* inst) {
    while (inst && !isFromBind(*inst))
        inst = findParentInstance(getParentSymbol(*inst));
    return inst;
}

static std::string_view getBoundName(const syntax::BindDirectiveSyntax& syntax) {
    auto nameOf = [](auto& instantiation) -> std::string_view {
        for (auto inst : instantiation.instances) {
            if (inst->decl)
                return inst->decl->name.valueText();
        }
        return "the instance"sv;
    };

    if (syntax.instantiation->kind == syntax::SyntaxKind::HierarchyInstantiation)
        return nameOf(syntax.instantiation->as<syntax::HierarchyInstantiationSyntax>());
    return nameOf(syntax.instantiation->as<syntax::CheckerInstantiationSyntax>());
}

// A bind directive that names the module around it also reaches the other instances of that
// module [23.11], where the reader may not expect it. If that is how the diagnostic came
// about, adds a note that tells where the directive stands and which instance it reaches.
static bool addBindNote(Diagnostic& diag, const Symbol* symbol) {
    for (auto& note : diag.notes) {
        if (note.code == diag::NoteBindReaches)
            return true;
    }

    auto inst = findParentInstance(symbol);
    while (inst && inst->kind != SymbolKind::Instance)
        inst = findParentInstance(getParentSymbol(*inst));

    // The error can be about something in the text of the directive.
    if (inst) {
        auto& body = inst->as<InstanceSymbol>().body;
        auto info = BindDirectiveInfo::findFromOtherInstance(body, diag.location);
        if (!info) {
            for (auto& note : diag.notes) {
                if (note.code == diag::NotePreviousDefinition)
                    info = BindDirectiveInfo::findFromOtherInstance(body, note.location);
            }
        }

        if (info) {
            auto name = body.getDefinition().name;
            auto path = inst->getHierarchicalPath();
            if (diag.code == diag::DuplicateBind) {
                const BindDirectiveInfo* first = nullptr;
                for (auto& other : body.getDefinition().bindDirectives) {
                    if (!other.enclosingTarget || other.bindSyntax != info->bindSyntax)
                        continue;

                    if (!first) {
                        first = &other;
                        continue;
                    }

                    diag.addNote(diag::NoteBindCopies, diag.location)
                        << first->enclosingTarget->scopePath << other.enclosingTarget->scopePath
                        << path << getBoundName(*info->bindSyntax);
                    return true;
                }
            }

            if (diag.code == diag::BindUnderBind) {
                auto bound = findBoundInstance(inst);
                if (bound == inst) {
                    diag.addNote(diag::NoteBindReachesSelf, info->bindSyntax->sourceRange())
                        << info->enclosingTarget->scopePath << name << path;
                    return true;
                }

                if (bound) {
                    diag.addNote(diag::NoteBindReachesBound, info->bindSyntax->sourceRange())
                        << info->enclosingTarget->scopePath << name << path
                        << bound->getHierarchicalPath();
                    return true;
                }
            }

            diag.addNote(diag::NoteBindReaches, info->bindSyntax->sourceRange())
                << info->enclosingTarget->scopePath << name << path;
            return true;
        }
    }

    // Or it can be about something in the instance that the directive adds.
    if (auto bound = findBoundInstance(findParentInstance(symbol))) {
        auto target = findParentInstance(getParentSymbol(*bound));
        if (target && target->kind == SymbolKind::Instance) {
            auto& body = target->as<InstanceSymbol>().body;
            if (auto info = BindDirectiveInfo::findFromOtherInstance(body, bound->location)) {
                diag.addNote(diag::NoteBindAdds, info->bindSyntax->sourceRange())
                    << bound->getHierarchicalPath() << info->enclosingTarget->scopePath
                    << body.getDefinition().name << target->getHierarchicalPath();
                return true;
            }
        }
    }
    return false;
}

void ASTDiagMap::coalesceGroup(Diagnostics& results, DiagCode code,
                               std::vector<Diagnostic>& diagList) {
    // Try to find a diagnostic in an instance that isn't at the top-level
    // (printing such a path seems silly).
    const Diagnostic* found = nullptr;
    const Symbol* inst = nullptr;
    size_t count = 0;
    flat_hash_set<const InstanceBodySymbol*> countedBodies;
    bool differingArgs = false;
    const bool checkDifferentArgs = !code.coalesceWithDifferingArgs();

    for (auto& diag : diagList) {
        if (found && checkDifferentArgs && *found != diag) {
            differingArgs = true;
            break;
        }

        auto symbol = diag.symbol;
        while (symbol && symbol->kind != SymbolKind::InstanceBody) {
            const Scope* scope;
            if (symbol->kind == SymbolKind::CheckerInstanceBody) {
                auto& checkerBody = symbol->as<CheckerInstanceBodySymbol>();
                SLANG_ASSERT(checkerBody.parentInstance);
                scope = checkerBody.parentInstance->getParentScope();

                // Add an expansion note to the diagnostic since
                // we won't have added it yet for the checker.
                if (!checkerBody.flags.has(InstanceFlags::Uninstantiated)) {
                    diag.addNote(diag::NoteWhileExpanding, checkerBody.parentInstance->location)
                        << "checker"sv << checkerBody.checker.name;
                }
            }
            else {
                scope = symbol->getParentScope();
            }

            symbol = scope ? &scope->asSymbol() : nullptr;
        }

        if (!symbol)
            continue;

        auto& body = symbol->as<InstanceBodySymbol>();
        auto parent = body.parentInstance;
        SLANG_ASSERT(parent);

        // Instances that reused this body from the instance cache
        // also have this diagnostic. A body can have several at one place, one
        // per iteration of a loop generate, and is still one instance.
        if (countedBodies.insert(&body).second)
            count += 1 + body.getNumCachedReuses();
        if (auto scope = parent->getParentScope()) {
            auto& sym = scope->asSymbol();
            if (sym.kind != SymbolKind::Root && sym.kind != SymbolKind::CompilationUnit) {
                found = &diag;
                inst = parent;
            }
        }
    }

    // One of the diagnostics is enough to explain the group, and it is
    // best explained by an instance that a bind reached from elsewhere.
    // Many warnings are errors for the driver, so they get the note too.
    const size_t firstResult = results.size();
    auto addBindNotes = [&] {
        if (getDefaultSeverity(code) < DiagnosticSeverity::Warning)
            return;

        if (results.size() == firstResult + 1) {
            for (auto& diag : diagList) {
                if (addBindNote(results.back(), diag.symbol))
                    break;
            }
        }
        else {
            for (size_t i = firstResult; i < results.size(); i++)
                addBindNote(results[i], results[i].symbol);
        }
    };

    if (!differingArgs && found &&
        inst->as<InstanceSymbol>().getDefinition().getInstanceCount() > count) {
        // The diagnostic is present only in some instances, so include the coalescing
        // information to point the user towards the right ones.
        Diagnostic diag = *found;
        diag.symbol = inst;
        diag.coalesceCount = count;
        if (!checkDifferentArgs)
            noteOtherNames(diag, diagList);
        results.emplace_back(std::move(diag));
        addBindNotes();
    }
    else {
        // Otherwise no coalescing. If we had differing arguments then set each
        // diagnostic's coalesce count to 1 (as opposed to letting it stay nullopt)
        // so that we get the instance path to it printed automatically.
        auto it = diagList.begin();
        SLANG_ASSERT(it != diagList.end());

        {
            Diagnostic d = *it;
            if (differingArgs)
                d.coalesceCount = 1;
            if (!checkDifferentArgs)
                noteOtherNames(d, diagList);
            results.emplace_back(std::move(d));
        }

        for (++it; it != diagList.end(); ++it) {
            Diagnostic d = *it;
            if (checkDifferentArgs && d != results.back()) {
                if (differingArgs)
                    d.coalesceCount = 1;
                results.emplace_back(std::move(d));
            }
        }
        addBindNotes();
    }
}

} // namespace slang::ast
