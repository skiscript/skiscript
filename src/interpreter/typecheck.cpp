#include "typecheck.h"

#include "ast.h"
#include "diagnostics.h"
#include "typecheck_builtins.h"
#include "typecheck_state.h"
#include "typecheck_generic.h"
#include "typecheck_mode.h"
#include "typecheck_narrow.h"
#include "typecheck_facts.h"
#include "typecheck_compound.h"
#include "typecheck_fields.h"
#include "typecheck_types.h"

#include "ast.h"
#include "ast_analysis.h"
#include "builtin_ids.h"
#include "diagnostics.h"
#include "scopestack.h"
#include "static_type.h"
#include "structeval.h"
#include "structtype.h"
#include "valuetype.h"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "typecheck_checker.h"

namespace ski {
namespace typecheck {

using namespace detail;

bool check_statement(struct ast *statement) {
    if (suppressed() || mode() == Mode::Off || !statement)
        return true;
    Checker checker(diag_current_source_name(),
                    diag_current_package_name());
    Env env;
    auto saved = g_persistent_bindings.find(checker.source);
    if (saved != g_persistent_bindings.end())
        env.vars = saved->second;
    bool ok = checker.check_stmt(statement, env);
    if (ok && !checker.error_) {
        g_persistent_bindings[checker.source] = env.vars;
    }
    return ok && !checker.error_;
}

void forget_source(const std::string &source_name) {
    g_import_aliases.erase(source_name);
    g_selective_imports.erase(source_name);
    g_selective_import_names.erase(source_name);
    g_persistent_bindings.erase(source_name);
    g_exported_types.erase(source_name);
}

namespace {

struct deferred_statement {
    struct ast *node = nullptr;
    std::string source;
    std::string package;
};

thread_local std::string g_deferred_source;
thread_local std::vector<deferred_statement> g_deferred_statements;

struct diag_source_guard {
    std::string source = diag_current_source_name();
    std::string package = diag_current_package_name();
    ~diag_source_guard() {
        diag_set_source_name(source);
        diag_set_package_name(package);
    }
};

} // namespace

void enable_deferred_checks(const std::string &source_name) {
    g_deferred_source = source_name;
}

bool check_statement_deferred(struct ast *statement) {
    if (!statement || g_deferred_source.empty() ||
        g_deferred_source != diag_current_source_name())
        return false;
    g_deferred_statements.push_back({statement,
                                     diag_current_source_name(),
                                     diag_current_package_name()});
    return true;
}

void run_deferred_checks() {
    std::vector<deferred_statement> pending;
    pending.swap(g_deferred_statements);
    /* Annotated top-level bindings are registered before the ordered check,
     * so a statement that precedes the declaration can still see its type.
     * Unannotated bindings keep their initializer-dependent order. */
    for (const deferred_statement &item : pending) {
        if (!item.node || item.node->nodetype != 'D')
            continue;
        const struct symdef *def = (const struct symdef *)item.node;
        if (!def->name || !def->type)
            continue;
        VarInfo info;
        info.type = type_from_constraint(def->type);
        info.fixed = true;
        g_persistent_bindings[item.source][def->name] = info;
    }
    for (deferred_statement &item : pending) {
        diag_source_guard guard;
        diag_set_source_name(item.source);
        diag_set_package_name(item.package);
        check_statement(item.node);
        treefree(item.node);
    }
    g_deferred_source.clear();
}

} // namespace typecheck
} // namespace ski
