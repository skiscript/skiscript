#include "tool_analysis.h"

#include <cstdio>
#include <string>
#include <unordered_set>
#include <vector>

#include "analysis_mode.h"
#include "ast.h"
#include "diag_collect.h"
#include "diagnostics.h"
#include "eval_context.h"
#include "event_loop.h"
#include "fiber.h"
#include "http.h"
#ifdef SKI_ENABLE_HTTP2
#include "http2.h"
#endif
#include "net.h"
#include "package.h"
#include "platform.h"
#include "process_spawn.h"
#include "refvalue.h"
#include "repl.h"
#include "runtime_state.h"
#include "scopestack.h"
#include "source_encoding.h"
#include "static_type.h"
#include "structtype.h"
#include "symbol.h"
#include "task.h"
#include "typecheck.h"
#include "typecheck_state.h"
#include "user_macros.h"
#include "vm.h"

extern FILE *yyin;
extern int yyparse();

namespace {

void collect_scope_symbols(scope_t *scope,
                           std::unordered_set<std::string> &seen,
                           std::vector<analysis_symbol> &symbols) {
    if (!scope)
        return;
    for (struct symbol *sym : scope->syms.small) {
        if (!sym || !sym->name || !sym->name[0])
            continue;
        const std::string name(sym->name);
        if (!seen.insert(name).second)
            continue;
        analysis_symbol info;
        info.name = name;
        if (sym->type.display)
            info.type = sym->type.display;
        info.callable = sym->val &&
                        (sym->val->type == T_func ||
                         sym->val->type == T_builtin ||
                         sym->val->type == T_method ||
                         sym->val->type == T_native);
        symbols.push_back(std::move(info));
    }
}

void collect_typecheck_symbols(const std::string &source,
                               std::unordered_set<std::string> &seen,
                               std::vector<analysis_symbol> &symbols) {
    const auto it =
        ski::typecheck::detail::g_persistent_bindings.find(source);
    if (it == ski::typecheck::detail::g_persistent_bindings.end())
        return;
    for (const auto &entry : it->second) {
        if (entry.first.empty() || !seen.insert(entry.first).second)
            continue;
        analysis_symbol info;
        info.name = entry.first;
        const ski::typecheck::TypeNode *type = entry.second.type;
        if (type) {
            info.type = type->display;
            info.callable = ski::typecheck::type_is_function_signature(type);
        }
        symbols.push_back(std::move(info));
    }
}

void collect_visible_symbols(const std::string &source, scope_context &scopes,
                             std::vector<analysis_symbol> &symbols) {
    std::unordered_set<std::string> seen;
    for (const auto &weak : scopes.all_scopes) {
        if (std::shared_ptr<scope_t> scope = weak.lock())
            collect_scope_symbols(scope.get(), seen, symbols);
    }
    for (std::shared_ptr<scope_t> scope = scopes.current;
         scope; scope = scope->parent)
        collect_scope_symbols(scope.get(), seen, symbols);
    collect_typecheck_symbols(source, seen, symbols);
    for (const user_macro_info &macro : user_macros_snapshot()) {
        if (macro.name.empty() || macro.imported ||
            !seen.insert(macro.name).second)
            continue;
        analysis_symbol info;
        info.name = macro.name;
        info.is_macro = true;
        info.signature = macro.signature;
        symbols.push_back(std::move(info));
    }
}

void shutdown_analysis_runtime() {
    task_shutdown();
    fiber_shutdown();
#ifdef SKI_ENABLE_HTTP
    http_shutdown();
#endif
#ifdef SKI_ENABLE_HTTP2
    http2_shutdown();
#endif
#ifdef SKI_ENABLE_NET
    net_shutdown();
#endif
    donescope();
    package_clear_import_seeds();
    ref_shutdown();
    ast_thread_shutdown();
    process_spawn_shutdown();
    ski_vm_shutdown();
    structtype_shutdown();
    event_loop_shutdown();
    process_spawn_finish();
}

} // namespace

analysis_result analyze_source_text(const std::string &source,
                                    const analysis_options &options) {
    analysis_result result;

    std::string executable = platform_executable_path();
    if (executable.empty())
        executable = "ski";
    sys_invocation_set({}, options.source_name, executable);

    source_encoding_set(options.encoding);
    package_configure(options.source_name, options.package_dirs);
    ski::typecheck::set_mode(options.typecheck_mode);

    g_interactive = false;
    g_show_prompt = false;
    g_keep_going = options.keep_going;
    g_script_stop = false;
    g_statement_invalid = false;

    diag_reset_errors();
    diag_start_source();
    diag_set_source_name(options.source_name);
    diag_set_package_name("main");
    diag_set_module_name("");
    ski::typecheck::forget_source(options.source_name);
    /* Check this file after it is fully parsed so forward references and
     * mutual recursion see every declaration. */
    ski::typecheck::enable_deferred_checks(options.source_name);

    eval_context context;
    set_active_eval_context(&context);
    initscope();
    reset_scanner_state_memory(source.data(), source.size());
    user_macros_reset();
    user_macros_clear_exports();
    user_macros_set_template_mode(false);
    const bool saved_resolve_macros = g_resolve_imported_macros;
    g_resolve_imported_macros = options.resolve_macros;

    diag_collect_begin(options.suppress_text);
    {
        check_only_guard check_only;
        package_install_default_std();
        yyparse();
        ski::typecheck::run_deferred_checks();
    }
    result.diagnostics = diag_collect_end();
    g_resolve_imported_macros = saved_resolve_macros;
    result.error_count = diag_error_count() > 0 ? 1 : 0;
    collect_visible_symbols(options.source_name, context.scopes,
                            result.symbols);

    shutdown_analysis_runtime();
    set_active_eval_context(NULL);
    drain_finish();
    value_runtime_thread_shutdown();
    return result;
}
