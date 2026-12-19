#include "eval.h"
#include "ast.h"
#include "diagnostics.h"
#include "dict.h"
#include "eval_context.h"
#include "eval_helpers.h"
#include "fiber.h"
#include "format.h"
#include "gc_roots.h"
#include "package.h"
#include "pattern.h"
#include "refvalue.h"
#include "cycle.h"
#include "platform.h"
#include "repl.h"
#include "runtime_context.h"
#include "scopestack.h"
#include "structeval.h"
#include "structtype.h"
#include "symbol.h"
#include "valuetype.h"
#include "unicode.h"

#include <cstdlib>
#include <cstring>
#include <unordered_set>

#include "eval_internal.h"
#include "vm.h"

void free_args(std::vector<struct value_t *> &args) {
    for (size_t i = 0; i < args.size(); ++i)
        freeval(args[i]);
    args.clear();
}


/*
 * Function arguments are represented as a right-nested 'L' chain.  Evaluate
 * them left-to-right without using eval('L'), because eval('L') intentionally
 * frees intermediate statement values.
 */
static bool collect_args(struct ast *a, std::vector<struct value_t *> &out,
                         struct value_t *&control) {
    if (!a) return true;
    if (out.capacity() == 0)
        out.reserve(8);
    if (a->nodetype == 'L') {
        if (!collect_args(a->l, out, control)) return false;
        return collect_args(a->r, out, control);
    }
    if (a->nodetype == 'x') {
        struct value_t *v = eval(((struct spread_node *)a)->value);
        if (!v) return false;
        if (v->type == T_return || v->type == T_break ||
            v->type == T_continue) {
            control = v;
            return false;
        }
        if (v->type != T_list) {
            yyerror("spread expects a list, got %s", typename_of(v));
            freeval(v);
            return false;
        }
        struct list_value_t *list = (struct list_value_t *)v;
        for (size_t i = 0; i < list->payload->items.size(); ++i)
            out.push_back(dupval(list->payload->items[i]));
        freeval(v);
        return true;
    }
    struct value_t *v = eval(a);
    if (!v) return false;
    if (v->type == T_return || v->type == T_break || v->type == T_continue) {
        control = v;
        return false;
    }
    out.push_back(v);
    return true;
}

static struct value_t *invoke_value(
    struct value_t *callee, std::vector<struct value_t *> &args,
    struct value_t **out_self = nullptr,
    const call_type_args *type_args = nullptr);
struct value_t *call_value_args(
    struct value_t *callee, std::vector<struct value_t *> args);

static constexpr int DEFAULT_MAX_CALL_DEPTH = 1000;

static int max_call_depth() {
    static const int limit = []() {
        const char *configured = std::getenv("SKI_MAX_CALL_DEPTH");
        if (!configured || !*configured)
            return DEFAULT_MAX_CALL_DEPTH;
        char *end = NULL;
        long value = std::strtol(configured, &end, 10);
        if (end == configured || *end != '\0' || value < 1 ||
            value > 1000000)
            return DEFAULT_MAX_CALL_DEPTH;
        return static_cast<int>(value);
    }();
    return limit;
}

static thread_local int call_depth = 0;

namespace {
struct call_depth_guard {
    call_depth_guard() { ++call_depth; }
    ~call_depth_guard() { --call_depth; }
};
}

namespace {

const std::string *private_package_from_callee(const struct value_t *callee) {
    if (!callee)
        return nullptr;
    if (callee->type == T_method) {
        const struct method_value_t *method =
            (const struct method_value_t *)callee;
        if (method->method && method->method->code)
            return &method->method->code->package;
        return nullptr;
    }
    if (callee->type == T_func) {
        const struct func_value_t *fn = (const struct func_value_t *)callee;
        if (fn->def && fn->def->code)
            return &fn->def->code->package;
    }
    return nullptr;
}

struct function_package_guard {
    std::string previous_package;
    std::string previous_source;
    function_package_guard(const std::string &package,
                          const std::string &source)
        : previous_package(diag_current_package_name()),
          previous_source(diag_current_source_name()) {
        if (!package.empty())
            diag_set_package_name(package);
        if (!source.empty())
            diag_set_source_name(source);
    }
    ~function_package_guard() {
        diag_set_package_name(previous_package);
        diag_set_source_name(previous_source);
    }
};
} // namespace

static struct value_t *invoke_function_body(
    const std::shared_ptr<function_def> &def,
    std::vector<struct value_t *> &args,
    struct value_t **out_self = nullptr,
    const call_type_args *type_args = nullptr) {
    function_package_guard package_guard(def->code->package,
                                       def->code->source);
    private_package_guard private_guard(&def->code->package);
    const std::string *caller_source =
        diag_intern_source(package_guard.previous_source);
    int nparams = def->code->nparams;
    const char *frame_name =
        def->code->name.empty() ? "<anonymous>" : def->code->name.c_str();

    struct symlist *rest = NULL;
    for (struct symlist *sl = def->code->sl; sl; sl = sl->next) {
        if (sl->variadic) {
            rest = sl;
            break;
        }
    }

    int errors_before = eval_ctx().runtime_error_count;
    int frame_line = g_error_line;
    int frame_column = g_error_column;
    if (frame_line <= 0 && def->code->def_line > 0) {
        frame_line = def->code->def_line;
        frame_column = def->code->def_column;
    }
    call_stack_guard frame_guard(frame_name, caller_source,
                                 frame_line, frame_column);
    /* Type parameters of the callee (from a method receiver) are visible
     * while its parameters, body and return value are checked. */
    type_env_guard type_env_guard_(
        def->code->is_method && !args.empty() ? args[0] : nullptr,
        def->code.get(), type_args, &def->type_env);
    eval_push_closure_scope(def->closure);
    int i = 0;
    bool pattern_failed = false;
    for (struct symlist *sl = def->code->sl; sl && !sl->variadic;
         sl = sl->next, ++i) {
        struct symbol *sym = newsym(sl->sym->name);
        if (sl->type) {
            value_t *bound = coerce_store_value(sl->type, NULL, args[i]);
            args[i] = bound;
            if (!bound)
                return NULL;
        }
        sym->val = args[i];
        if (sl->type)
            type_constraint_assign(&sym->type, sl->type);
        if (i == 0 && def->code->is_method) {
            sym->is_const = !sl->inout_receiver;
        }
        savesym(sym);

        if (sl->has_pattern) {
            std::vector<pattern_binding> bindings;
            ParamPatternResult native = ski_vm_match_parameter_pattern(
                def, i, sym->val, bindings);
            bool matched = false;
            if (native == ParamPatternResult::Unsupported) {
                matched = match_pattern(symlist_pattern_ast(sl), sym->val,
                                        bindings);
            } else {
                matched = native == ParamPatternResult::Matched;
            }
            if (!matched) {
                free_pattern_bindings(bindings);
                yyerror("function parameter does not match its pattern");
                pattern_failed = true;
                break;
            }
            for (auto &binding : bindings) {
                struct symbol *target = newsym(binding.name.c_str());
                target->val = binding.value;
                binding.value = NULL;
                savesym(target);
            }
            bindings.clear();
        }
    }
    if (pattern_failed) {
        for (size_t k = (size_t)i + 1; k < args.size(); ++k)
            freeval(args[k]);
        args.clear();
        eval_popscope();
        return NULL;
    }
    if (rest) {
        struct list_value_t *list = newlistval();
        for (size_t k = (size_t)nparams; k < args.size(); ++k) {
            list->payload->items.push_back(args[k]);
            args[k] = NULL;
        }
        struct symbol *sym = newsym(rest->sym->name);
        sym->val = (struct value_t *)list;
        type_constraint_set_any(&sym->type);
        sym->type.kind = TYPE_LIST;
        savesym(sym);
    }
    const bool value_receiver =
        !args.empty() && !is_ref_value(args[0]);
    args.clear(); /* ownership transferred to the function scope */

    const bool wrapper_capture =
        def->code->suppress_inout_capture;
    const bool inout_receiver =
        def->code->sl && def->code->sl->inout_receiver;

    /*
     * When the body runs in the VM, its Return needs a destination for the
     * final receiver.  Give it a caller-owned token and harvest the published
     * value below, so the VM and AST backends share one write-back protocol.
     */
    std::shared_ptr<function_def> vm_def = def;
    std::shared_ptr<struct inout_token> call_token;
    if (out_self && inout_receiver && !wrapper_capture && value_receiver) {
        call_token = inout_token_make(true);
        vm_def = std::make_shared<function_def>(*def);
        vm_def->out_token = call_token;
    }

    int saved_handler_depth = eval_ctx().handler_depth;
    eval_ctx().handler_depth = 0;
    struct value_t *body_ret = NULL;
    const bool ran_in_vm = ski_vm_try_execute_function_body(vm_def, body_ret);
    if (!ran_in_vm) {
        if (ski_vm_function_had_semantic_error(def->code.get())) {
            body_ret = NULL;
        } else {
            struct ast *body_ast = function_body_ast(def->code.get());
            if (!body_ast) {
                yyerror("function body is unavailable");
                body_ret = NULL;
            } else {
                body_ret = eval(body_ast);
            }
        }
    }
    eval_ctx().handler_depth = saved_handler_depth;
    struct value_t *result = topscope()->ret;
    topscope()->ret = NULL;

    if (ran_in_vm && call_token && inout_top_is(call_token)) {
        value_t *published = inout_take_for_store_back();
        if (published) {
            freeval(*out_self);
            *out_self = published;
        }
    }

    const bool receiver_errored =
        eval_ctx().runtime_error_count != errors_before;
    if (inout_receiver && !ran_in_vm && !receiver_errored &&
        eval_ctx().control == EVAL_CONTROL_NONE) {
        struct symbol *self_sym = lookupsym("self");
        value_t *self_value = self_sym ? self_sym->val : nullptr;
        if (!is_ref_value(self_value)) {
            value_t *final_self = dupval(self_value);
            if (def->out_token) {
                /* The token carries the value to StoreBack. */
                inout_token_store(def->out_token, final_self);
                freeval(final_self);
            } else if (wrapper_capture) {
                /* The hidden body publishes into the wrapper's destination;
                 * the wrapper itself never captures its own self. */
                freeval(final_self);
            } else if (out_self) {
                freeval(*out_self);
                *out_self = final_self;
            } else {
                /* No caller destination (for example a protocol call on a
                 * temporary): the updated receiver is discarded. */
                freeval(final_self);
            }
        }
    }

    if (body_ret) {
        if (body_ret->type == T_break) {
            diag_set_location(g_flow_line, g_flow_column);
            yyerror("break outside loop in function");
        } else if (body_ret->type == T_continue) {
            diag_set_location(g_flow_line, g_flow_column);
            yyerror("continue outside loop in function");
        } else if (body_ret->type == T_goto) {
            const char *label =
                ((struct control_value_t *)body_ret)->label;
            yyerror("goto target %s not found in this block",
                    label ? label : "");
        }
        freeval(body_ret);
    }

    eval_popscope();

    if (eval_ctx().control != EVAL_CONTROL_NONE) {
        freeval(result);
        return NULL;
    }

    bool errored = eval_ctx().runtime_error_count != errors_before;
    if (g_interrupted || errored) {
        freeval(result);
        return NULL;
    }
    if (result && def->code) {
        result = coerce_return_ref(def->code->ret_type.get(), result);
        if (!result)
            return NULL;
    }
    if (result && result->type != T_null && def->code &&
        def->code->ret_type &&
        (def->code->ret_type->kind == TYPE_BYTE ||
         def->code->ret_type->kind == TYPE_INT ||
         def->code->ret_type->kind == TYPE_CHAR ||
         def->code->ret_type->kind == TYPE_FLOAT ||
         def->code->ret_type->kind == TYPE_VAR)) {
        result = coerce_store_value(def->code->ret_type.get(), NULL, result);
        if (!result)
            return NULL;
    }
    return result ? result : newnull();
}

/*
 * Fill trailing parameters from their default expressions.  Defaults are
 * evaluated in a temporary scope parented to the function's defining scope,
 * with earlier parameters already bound so expressions such as `b = a + 1`
 * work.  Later parameters are pre-bound as uninitialized symbols so a
 * forward reference cannot silently resolve an outer variable.
 */
static bool fill_default_arguments(
    const std::shared_ptr<function_def> &def,
    const std::string &frame_name,
    std::vector<struct value_t *> &args) {
    int nparams = def->code->nparams;
    size_t provided = args.size();

    eval_push_closure_scope(def->closure);
    struct default_scope_guard {
        ~default_scope_guard() { eval_popscope(); }
    } scope_guard;

    std::vector<struct symbol *> temp_syms;
    temp_syms.reserve((size_t)nparams + 1);
    for (struct symlist *sl = def->code->sl; sl; sl = sl->next) {
        struct symbol *s = newsym(sl->sym->name);
        s->val = NULL;
        s->is_uninitialized = true;
        s->is_const = true;
        if (sl->variadic) {
            type_constraint_set_any(&s->type);
            s->type.kind = TYPE_LIST;
        } else if (sl->type) {
            type_constraint_assign(&s->type, sl->type);
        }
        savesym(s);
        temp_syms.push_back(s);
        if (sl->variadic)
            break;
    }

    int i = 0;
    for (struct symlist *sl = def->code->sl; sl && !sl->variadic;
         sl = sl->next, ++i) {
        struct value_t *v = NULL;
        bool from_default = false;
        if ((size_t)i < provided) {
            v = args[(size_t)i];
        } else {
            from_default = true;
            if (!sl->has_default) {
                yyerror("function %s is missing required argument %s",
                        frame_name.c_str(), sl->sym->name);
                free_args(args);
                return false;
            }
            if (!ski_vm_try_eval_default(def, i, v)) {
                struct ast *default_ast = symlist_default_ast(sl);
                if (!default_ast) {
                    yyerror("function %s cannot evaluate default "
                            "parameter %s", frame_name.c_str(),
                            sl->sym->name);
                    free_args(args);
                    return false;
                }
                v = eval(default_ast);
            }
            if (!v) {
                free_args(args);
                return false;
            }
            if (v->type == T_return || v->type == T_break ||
                v->type == T_continue) {
                yyerror("default value for parameter %s cannot return "
                        "control flow", sl->sym->name);
                freeval(v);
                free_args(args);
                return false;
            }
            if (sl->type) {
                v = coerce_store_value(sl->type, NULL, v);
                if (!v) {
                    free_args(args);
                    return false;
                }
            }
        }

        if (!type_constraint_matches(sl->type, v)) {
            if (from_default) {
                yyerror("function %s parameter %s default expects %s, got %s",
                        frame_name.c_str(), sl->sym->name,
                        type_constraint_name(sl->type), typename_of(v));
                freeval(v);
            } else {
                yyerror("function %s argument %d (%s) expects %s, got %s",
                        frame_name.c_str(), i + 1, sl->sym->name,
                        type_constraint_name(sl->type), typename_of(v));
            }
            free_args(args);
            return false;
        }

        temp_syms[(size_t)i]->val = dupval(v);
        temp_syms[(size_t)i]->is_uninitialized = false;
        if (from_default)
            args.push_back(v);
    }
    return true;
}

static struct value_t *invoke_value(
    struct value_t *callee, std::vector<struct value_t *> &args,
    struct value_t **out_self, const call_type_args *type_args) {
    if (!callee) {
        free_args(args);
        return NULL;
    }

    /* A ref to a callable target is callable; keep the unwrapped target
     * alive for the duration of the call. */
    std::unique_ptr<struct value_t, decltype(&freeval)> ref_target(
        nullptr, freeval);
    if (is_ref_value(callee)) {
        ref_target.reset(ref_iteration_target(callee));
        if (!ref_target) {
            free_args(args);
            return NULL;
        }
        callee = ref_target.get();
    }

    if (callee->type == T_builtin) {
        struct ski_context *ctx = ski_context_current();
        struct value_t *ret = NULL;
        if (!ctx || !ctx->call_builtin) {
            yyerror("runtime is not initialized");
        } else {
            try {
                ret = ctx->call_builtin(
                    ((struct builtin_value_t *)callee)->functype, args);
            } catch (...) {
                /* Host callbacks (for example FFI) may throw through eval. */
                free_args(args);
                throw;
            }
        }
        free_args(args);
        return ret;
    }

    if (callee->type == T_native) {
        struct native_function_value *fn =
            (struct native_function_value *)callee;
        struct value_t *ret = NULL;
        try {
            ret = fn->call ? fn->call(args) : NULL;
        } catch (...) {
            free_args(args);
            throw;
        }
        free_args(args);
        return ret;
    }

#ifdef SKI_ENABLE_JIT
    /*
     * The generic evaluator path (builtin callbacks, map/filter/sort/compose,
     * task bodies) bypasses the VM fast-call bridge.  Try the JIT first so
     * eligible callbacks do not run interpreted for their whole lifetime.
     */
    /* A caller-owned write-back destination cannot cross the JIT call
     * bridge yet; keep those calls on the interpreter path that carries the
     * inout token. */
    if (!out_self &&
        (callee->type == T_func || callee->type == T_method)) {
        private_package_guard private_guard(
            private_package_from_callee(callee));
        /* The JIT call bridge runs the body outside the AST frame, so scope
         * its type-parameter environment explicitly. */
        std::shared_ptr<function_def> jit_def =
            callee->type == T_func
                ? ((struct func_value_t *)callee)->def
                : ((struct method_value_t *)callee)->method;
        const struct value_t *jit_receiver = nullptr;
        if (callee->type == T_method)
            jit_receiver = ((struct method_value_t *)callee)->receiver;
        else if (jit_def && jit_def->code && jit_def->code->is_method &&
                 !args.empty())
            jit_receiver = args[0];
        type_env_guard jit_env(
            jit_receiver, jit_def ? jit_def->code.get() : nullptr,
            type_args, jit_def ? &jit_def->type_env : nullptr);
        value_t *jit_result = nullptr;
        if (ski_vm_try_jit_call_args(callee, args, &jit_result, type_args))
            return jit_result;
    }
#endif

    if (callee->type == T_method) {
        private_package_guard private_guard(
            private_package_from_callee(callee));
        struct method_value_t *method = (struct method_value_t *)callee;
        std::vector<struct value_t *> all_args;
        all_args.reserve(args.size() + 1);
        all_args.push_back(method->receiver ? dupval(method->receiver)
                                             : newnull());
        for (size_t i = 0; i < args.size(); ++i)
            all_args.push_back(args[i]);
        args.clear();
        struct func_value_t function;
        function.type = T_func;
        function.def = method->method;
        try {
            return invoke_value((struct value_t *)&function, all_args,
                                 out_self, type_args);
        } catch (...) {
            free_args(all_args);
            throw;
        }
    }

    if (callee->type != T_func) {
        yyerror("cannot call %s", typename_of(callee));
        free_args(args);
        return NULL;
    }

    struct func_value_t *fv = (struct func_value_t *)callee;
    /*
     * Keep the function definition alive for the whole call.  The body can
     * reassign/free the variable that holds this function value.
     */
    std::shared_ptr<function_def> def = fv->def;
    int nparams = def->code->nparams;
    int required = def->code->required_params;
    bool variadic = def->code->variadic;
    bool has_defaults = required != nparams;
    std::string frame_name =
        def->code->name.empty() ? "<anonymous>" : def->code->name;
    if ((int)args.size() < required) {
        if (variadic || has_defaults)
            yyerror("function %s expects at least %d argument(s), got %d",
                    frame_name.c_str(), required, (int)args.size());
        else
            yyerror("function expects %d argument(s), got %d",
                    nparams, (int)args.size());
        free_args(args);
        return NULL;
    }
    if (!variadic && (int)args.size() > nparams) {
        if (has_defaults)
            yyerror("function %s expects at most %d argument(s), got %d",
                    frame_name.c_str(), nparams, (int)args.size());
        else
            yyerror("function expects %d argument(s), got %d",
                    nparams, (int)args.size());
        free_args(args);
        return NULL;
    }
    if ((int)args.size() < nparams) {
        if (!fill_default_arguments(def, frame_name, args))
            return NULL;
    }

    struct symlist *rest = NULL;
    int i = 0;
    for (struct symlist *sl = def->code->sl; sl; sl = sl->next, ++i) {
        if (sl->variadic) {
            rest = sl;
            break;
        }
        if (sl->type) {
            value_t *coerced = coerce_store_value(sl->type, NULL, args[i]);
            args[i] = coerced;
            if (!coerced) {
                free_args(args);
                return NULL;
            }
        }
        if (!type_constraint_matches(sl->type, args[i])) {
            yyerror("function %s argument %d (%s) expects %s, got %s",
                    frame_name.c_str(), i + 1, sl->sym->name,
                    type_constraint_name(sl->type), typename_of(args[i]));
            free_args(args);
            return NULL;
        }
    }
    if (rest) {
        for (size_t k = (size_t)nparams; k < args.size(); ++k) {
            if (rest->type) {
                value_t *coerced =
                    coerce_store_value(rest->type, NULL, args[k]);
                args[k] = coerced;
                if (!coerced) {
                    free_args(args);
                    return NULL;
                }
            }
            if (!type_constraint_matches(rest->type, args[k])) {
                yyerror("function %s rest argument %d expects %s, got %s",
                        frame_name.c_str(), (int)(k - (size_t)nparams + 1),
                        type_constraint_name(rest->type),
                        typename_of(args[k]));
                free_args(args);
                return NULL;
            }
        }
    }

    if (def->code->is_generator) {
        if (!ski_vm_prepare_generator_body(def)) {
            free_args(args);
            return NULL;
        }
        std::shared_ptr<std::vector<value_t *>> owned(
            new std::vector<value_t *>(std::move(args)),
            [](std::vector<value_t *> *values) {
                free_args(*values);
                delete values;
            });
        std::shared_ptr<const call_type_args> captured_type_args =
            type_args ? std::make_shared<const call_type_args>(*type_args)
                      : nullptr;
        generator_ptr generator = generator_create(
            [def, owned, captured_type_args]() {
                return invoke_function_body(def, *owned, nullptr,
                                            captured_type_args.get());
            });
        if (!generator) {
            return NULL;
        }
        /* Parameters stay in `owned` until the body binds them; keep them
         * reachable if the generator is stepped after a collection. */
        generator_attach_roots(generator, *owned);
        return new_generator_value(std::move(generator));
    }

    return invoke_function_body(def, args, out_self, type_args);
}

static struct value_t *invoke_value_raw(
    struct value_t *callee, std::vector<struct value_t *> &args,
    const call_type_args *type_args = nullptr) {
    if (callee && callee->type == T_builtin) {
        struct ski_context *ctx = ski_context_current();
        struct value_t *ret = NULL;
        if (!ctx || !ctx->call_builtin_raw) {
            yyerror("runtime is not initialized");
        } else {
            try {
                ret = ctx->call_builtin_raw(
                    ((struct builtin_value_t *)callee)->functype, args);
            } catch (...) {
                free_args(args);
                throw;
            }
        }
        free_args(args);
        return ret;
    }
    return invoke_value(callee, args, nullptr, type_args);
}

static struct value_t *call_value_args_impl(
    struct value_t *callee, std::vector<struct value_t *> args, bool raw,
    const call_type_args *type_args = nullptr) {
    if (!callee) {
        free_args(args);
        return NULL;
    }
    if (call_depth >= max_call_depth()) {
        yyerror("maximum recursion depth (%d) exceeded", max_call_depth());
        free_args(args);
        return NULL;
    }
    /*
     * Builtins call back into the interpreter with values that only live in
     * C++ locals (composed callables, mapped results, pending tail calls).
     * Root the callee and arguments for the duration of the call so cycle
     * collection cannot clear their captured scopes.
     */
    gc_root_scope roots(active_scope_context());
    roots.add(callee);
    /* Track the live vector: invoke_value consumes entries as it binds
     * parameters, so a snapshot would keep dangling pointers. */
    roots.add_vector(&args);
    call_depth_guard depth_guard;
    try {
        struct value_t *result =
            raw ? invoke_value_raw(callee, args, type_args)
                : invoke_value(callee, args, nullptr, type_args);
        if (raw && result && is_task_value(result)) {
            task_ptr task;
            if (get_task_value(result, task))
                task_add_child(fiber_current_task(), task);
        }
        return result;
    } catch (...) {
        roots.reset();
        free_args(args);
        throw;
    }
}

struct value_t *call_value_args(
    struct value_t *callee, std::vector<struct value_t *> args) {
    return call_value_args_impl(callee, std::move(args), false);
}

struct value_t *call_value_args_typed(
    struct value_t *callee, std::vector<struct value_t *> args,
    call_type_args type_args) {
    return call_value_args_impl(callee, std::move(args), false, &type_args);
}

struct value_t *call_value_args_raw(
    struct value_t *callee, std::vector<struct value_t *> args) {
    return call_value_args_impl(callee, std::move(args), true);
}

struct value_t *call_value_args_raw_typed(
    struct value_t *callee, std::vector<struct value_t *> args,
    call_type_args type_args) {
    return call_value_args_impl(callee, std::move(args), true, &type_args);
}


struct value_t *callvalue(struct value_t *callee, struct ast *args_ast,
                          const call_type_args *type_args) {
    if (!callee)
        return NULL;

    /*
     * Keep the call-depth guard before argument evaluation so deeply nested
     * call expressions cannot exhaust the C++ stack.
     */
    if (call_depth >= max_call_depth()) {
        yyerror("maximum recursion depth (%d) exceeded", max_call_depth());
        return NULL;
    }
    call_depth_guard depth_guard;

    /*
     * Argument evaluation can enter the VM/JIT and trigger cycle collection.
     * The callee and the growing argument vector live only in C++ locals, so
     * register them for the whole call.
     */
    gc_root_scope roots(active_scope_context());
    roots.add(callee);

    std::vector<struct value_t *> args;
    roots.add_vector(&args);
    struct value_t *control = NULL;
    try {
        if (!collect_args(args_ast, args, control)) {
            roots.add(control);
            free_args(args);
            return control;
        }
    } catch (...) {
        free_args(args);
        throw;
    }

    return invoke_value(callee, args, nullptr, type_args);
}

struct value_t *launch_value(struct value_t *callee, struct ast *args_ast,
                             bool observed,
                             const call_type_args *type_args) {
    if (!callee)
        return NULL;

    gc_root_scope roots(active_scope_context());
    roots.add(callee);

    std::vector<struct value_t *> args;
    roots.add_vector(&args);
    struct value_t *control = NULL;
    try {
        if (!collect_args(args_ast, args, control)) {
            roots.add(control);
            free_args(args);
            return control;
        }
    } catch (...) {
        free_args(args);
        throw;
    }
    return fiber_launch_value(callee, std::move(args), observed,
                              type_args ? *type_args : call_type_args());
}

struct value_t *raw_async_value(struct value_t *callee, struct ast *args_ast,
                                const call_type_args *type_args) {
    if (!callee)
        return NULL;

    gc_root_scope roots(active_scope_context());
    roots.add(callee);

    std::vector<struct value_t *> args;
    roots.add_vector(&args);
    struct value_t *control = NULL;
    try {
        if (!collect_args(args_ast, args, control)) {
            roots.add(control);
            free_args(args);
            return control;
        }
    } catch (...) {
        free_args(args);
        throw;
    }
    return call_value_args_raw_typed(
        callee, std::move(args),
        type_args ? *type_args : call_type_args());
}

struct value_t *call_builtin_method_value(struct value_t *receiver,
                                          int functype,
                                          struct ast *args_ast) {
    if (call_depth >= max_call_depth()) {
        yyerror("maximum recursion depth (%d) exceeded", max_call_depth());
        return NULL;
    }
    call_depth_guard depth_guard;

    gc_root_scope roots(active_scope_context());
    std::vector<struct value_t *> args;
    args.reserve(8);
    args.push_back(dupval(receiver));
    roots.add_vector(&args);
    struct value_t *control = NULL;
    try {
        if (!collect_args(args_ast, args, control)) {
            roots.add(control);
            free_args(args);
            return control;
        }
    } catch (...) {
        free_args(args);
        throw;
    }

    struct value_t *callee = newbuiltinval(functype);
    if (!callee) {
        free_args(args);
        return NULL;
    }
    struct value_t *result = call_value_args(callee, std::move(args));
    freeval(callee);
    return result;
}

struct value_t *call_method_value(struct value_t *receiver,
                                         std::shared_ptr<function_def> def,
                                         struct ast *args_ast,
                                         struct value_t **out_self) {
    if (call_depth >= max_call_depth()) {
        yyerror("maximum recursion depth (%d) exceeded", max_call_depth());
        return NULL;
    }
    call_depth_guard depth_guard;

    struct func_value_t callee;
    callee.type = T_func;
    callee.def = std::move(def);

    gc_root_scope roots(active_scope_context());
    roots.add((struct value_t *)&callee);

    std::vector<struct value_t *> args;
    args.reserve(8);
    args.push_back(dupval(receiver));
    roots.add_vector(&args);
    struct value_t *control = NULL;
    try {
        if (!collect_args(args_ast, args, control)) {
            roots.add(control);
            free_args(args);
            return control;
        }
    } catch (...) {
        free_args(args);
        throw;
    }

    private_package_guard private_guard(
        callee.def && callee.def->code ? &callee.def->code->package : nullptr);
    return invoke_value((struct value_t *)&callee, args, out_self);
}
