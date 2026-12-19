#include "vm.h"
#include "vm_internal.h"

#include "ast.h"
#include "compiler.h"
#include "cycle.h"
#include "diagnostics.h"
#include "dict.h"
#include "eval.h"
#include "eval_context.h"
#include "eval_internal.h"
#include "gc_roots.h"
#include "pattern.h"
#include "refvalue.h"
#include "scopestack.h"
#include "structtype.h"
#include "symbol.h"
#include "typecheck_types.h"
#include "valuetype.h"
#include "platform.h"
#include "runtime_context.h"
#include "runtime_state.h"
#include "vm_host.h"

#ifdef SKI_ENABLE_JIT
#include "jit.h"
#endif

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

struct default_cache_entry {
    std::vector<ski::bc::ProtoPtr> protos;
};

/*
 * Bytecode compilation has two failure modes:
 *  - Fallback: the compiler declined (unsupported construct or a rejection
 *    that still needs the AST backend to diagnose), so the caller may run AST.
 *  - Semantic: the compiler already reported a source error; running AST would
 *    execute part of an invalid function or duplicate the diagnostic.
 */
enum class CompileFailure { None, Fallback, Semantic };

struct function_vm_cache {
    function_code *code = nullptr;
    /*
     * A cached code may be shared with other threads (transferred entry
     * functions).  Keep it alive while this cache exists so freeing the
     * last external reference cannot leave a dangling cache entry.
     */
    std::shared_ptr<function_code> keepalive;
    ski::bc::ProtoPtr proto;
    std::shared_ptr<const compiled_pattern_set> param_patterns;
    struct ParamPatternPlan {
        enum class Kind { None, List, Dict };
        Kind kind = Kind::None;
        bool checked = false;
        bool valid = false;
        std::vector<uint32_t> slots;
        std::vector<std::string> keys;
    };
    std::vector<ParamPatternPlan> param_plans;
#ifdef SKI_ENABLE_JIT
    ski::jit::JitCode *jit = nullptr;
    uint32_t jit_hits = 0;
    bool jit_failed = false;
    /* -1 unknown, 0 no loop, 1 body contains a backward branch. */
    int8_t jit_loops = -1;
    /* Whether the compiled entry takes a destructuring parameter frame. */
    bool jit_pattern_frame = false;
#endif
    CompileFailure failure = CompileFailure::None;
};

thread_local std::unordered_map<function_code *, default_cache_entry> default_cache;
/*
 * Registry used only for lifecycle management.  The hot path reaches the
 * cache through function_code::vm_cache, so no hash lookup happens per call.
 */
thread_local std::unordered_map<function_code *, std::unique_ptr<function_vm_cache>>
    vm_caches;
/* Protects the shared function_code::vm_cache handoff between threads. */
std::mutex cache_transfer_mutex;

void release_jit_code(function_vm_cache *cache) {
#ifdef SKI_ENABLE_JIT
    if (cache && cache->jit) {
        ski::jit::release(cache->jit);
        cache->jit = nullptr;
    }
#else
    (void)cache;
#endif
}

thread_local function_code *last_cache_code = nullptr;
thread_local function_vm_cache *last_cache = nullptr;

function_vm_cache *cache_for(function_code *code) {
    if (last_cache_code == code && last_cache)
        return last_cache;
    auto existing = vm_caches.find(code);
    if (existing != vm_caches.end()) {
        last_cache_code = code;
        last_cache = existing->second.get();
        return last_cache;
    }

    /*
     * Code transferred from another thread may carry a cache with a compiled
     * proto.  Clone the proto so each thread owns its mutable inline caches;
     * never share the cache object itself across threads.
     */
    std::unique_ptr<function_vm_cache> entry(new function_vm_cache());
    entry->code = code;
    entry->keepalive = code->shared_from_this();
    {
        std::lock_guard<std::mutex> lock(cache_transfer_mutex);
        function_vm_cache *source = code->vm_cache
            ? static_cast<function_vm_cache *>(code->vm_cache)
            : nullptr;
        if (source && source->proto) {
            entry->proto = std::make_shared<ski::bc::Proto>(*source->proto);
            entry->proto->name_ic.clear();
            entry->proto->member_ic.clear();
            entry->proto->index_read_ic.clear();
            entry->proto->call_method_ic.clear();
            entry->param_patterns = source->param_patterns;
            entry->failure = source->failure;
        }
    }
    function_vm_cache *raw = entry.get();
    vm_caches.emplace(code, std::move(entry));
    if (!code->vm_cache)
        code->vm_cache = raw;
    last_cache_code = code;
    last_cache = raw;
    return raw;
}

void release_vm_cache(function_vm_cache *cache) {
    if (!cache)
        return;
    release_jit_code(cache);
    {
        std::lock_guard<std::mutex> lock(cache_transfer_mutex);
        if (cache->code && cache->code->vm_cache == cache)
            cache->code->vm_cache = nullptr;
    }
    if (last_cache == cache) {
        last_cache = nullptr;
        last_cache_code = nullptr;
    }
}

bool read_bool_env(const char *name, bool fallback) {
    const char *value = std::getenv(name);
    if (!value || !*value)
        return fallback;
    if (std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0 ||
        std::strcmp(value, "off") == 0 || std::strcmp(value, "no") == 0)
        return false;
    return true;
}

bool keep_function_ast() {
    return read_bool_env("SKI_KEEP_AST", false);
}

#ifdef SKI_ENABLE_JIT
int read_int_env(const char *name, int fallback) {
    const char *value = std::getenv(name);
    if (!value || !*value)
        return fallback;
    int parsed = std::atoi(value);
    return parsed >= 0 ? parsed : fallback;
}
#endif

uint64_t elapsed_ns(std::chrono::steady_clock::time_point start) {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start)
            .count());
}

void record_fallback_reason(const std::string &reason,
                            const std::string &context = std::string()) {
    std::string path;
    if (platform_get_env("SKI_VM_FALLBACK_FILE", path) && !path.empty()) {
        FILE *out = platform_open_file(path, "a");
        if (out) {
            std::fprintf(out, "%s\t%s\n",
                         reason.empty() ? "unknown" : reason.c_str(),
                         context.c_str());
            std::fclose(out);
        }
    }
    if (!vm_stats_enabled)
        return;
    std::string key = reason.empty() ? "unknown" : reason;
    if (key.size() > 120)
        key.resize(120);
    ++vm_stats.fallback_reasons[key];
}

ski::bc::ProtoPtr prepare_function_body(
    const std::shared_ptr<function_def> &def) {
    if (!def || !def->code)
        return nullptr;
    function_code *code = def->code.get();
    function_vm_cache &cache = *cache_for(code);
    if (cache.failure != CompileFailure::None)
        return nullptr;
    if (cache.proto)
        return cache.proto;

    ski_vm_ensure_stats_flags();
    const auto compile_start = std::chrono::steady_clock::now();
    std::string error;
    int errors_before = active_eval_context().runtime_error_count;
    ski::bc::ProtoPtr proto =
        ski_compile_function_body(code, code->package, error);
    if (vm_stats_enabled)
        vm_stats.compile_ns += elapsed_ns(compile_start);
    if (!proto) {
        bool semantic =
            active_eval_context().runtime_error_count != errors_before;
        cache.failure = semantic ? CompileFailure::Semantic
                                 : CompileFailure::Fallback;
        if (semantic) {
            if (read_bool_env("SKI_VM_DEBUG", false) && !error.empty())
                std::fprintf(stderr, "[vm] compile error function %s: %s\n",
                             code->name.c_str(), error.c_str());
            return nullptr;
        }
        if (vm_stats_enabled)
            ++vm_stats.functions_fallback;
        record_fallback_reason(
            error, "function " + code->name + " @" +
                       std::to_string(code->def_line) + ":" +
                       std::to_string(code->def_column));
        if (read_bool_env("SKI_VM_DEBUG", false) && !error.empty())
            std::fprintf(stderr, "[vm] fallback function %s: %s\n",
                         code->name.c_str(), error.c_str());
        return nullptr;
    }
    cache.proto = proto;
    if (vm_stats_enabled)
        ++vm_stats.functions_compiled;
    if (!keep_function_ast())
        clear_function_body_ast(code);
    return proto;
}

struct bridge_depth_guard {
    eval_context &context;
    explicit bridge_depth_guard(eval_context &ctx) : context(ctx) {
        ++context.vm_call_depth;
    }
    ~bridge_depth_guard() { --context.vm_call_depth; }
};

#ifdef SKI_ENABLE_JIT
void jit_debug_proto(const char *what, const ski::bc::Proto &proto) {
    if (!read_bool_env("SKI_JIT_DEBUG", false))
        return;
    std::fprintf(stderr,
                 "[jit] %s %s params_direct=%d names=%d slots=%zu "
                 "closures=%d defers=%d handlers=%d method=%d gen=%d "
                 "variadic=%d nparams=%u required=%u stack_depth=%zu\n",
                 what, proto.name.empty() ? "<anonymous>" : proto.name.c_str(),
                 proto.params_direct ? 1 : 0, proto.uses_names ? 1 : 0,
                 proto.slots.size(), proto.has_closures ? 1 : 0,
                 proto.uses_defers ? 1 : 0, proto.uses_handlers ? 1 : 0,
                 proto.is_method ? 1 : 0, proto.is_generator ? 1 : 0,
                 proto.variadic ? 1 : 0,
                 proto.nparams, proto.required_params,
                 proto.stack_depth.size());
}

bool jit_code_may_suspend(function_code *code) {
    /* Generators own their suspend/resume opcodes.  Ordinary functions may
     * suspend inside native task.wait() calls; JIT slots stay in memory and
     * are visited as fiber GC roots, so those frames are JIT-safe. */
    return code && code->is_generator;
}

void jit_debug_suspendable(function_code *code) {
    if (!read_bool_env("SKI_JIT_DEBUG", false))
        return;
    std::fprintf(stderr, "[jit] suspendable %s\n",
                 !code || code->name.empty() ? "<anonymous>"
                                             : code->name.c_str());
}

/* Short reason string for stats: why can_compile declined this proto. */
const char *jit_decline_reason(const ski::bc::Proto &proto) {
    if (proto.uses_handlers)
        return "handlers";
    if (proto.uses_defers)
        return "defers";
    if (proto.has_closures)
        return "closures";
    if (ski::bc::proto_may_suspend(proto))
        return "suspend";
    if (proto.variadic)
        return "variadic";
    if (!proto.upvalues.empty())
        return "upvalues";
    if (!proto.params_direct)
        return "params";
    if (proto.uses_names)
        return "names";
    if (proto.nparams != proto.required_params)
        return "defaults";
    return "other";
}

bool jit_function_eligible(function_code *code) {
    return code && !code->is_generator &&
           !code->variadic && code->required_params == code->nparams;
}

bool jit_args_match(function_code *code, value_t **args, uint32_t argc,
                    bool pattern_frame) {
    if ((int)argc != code->nparams)
        return false;
    int index = 0;
    for (struct symlist *sl = code->sl; sl; sl = sl->next, ++index) {
        if (sl->variadic || (sl->has_pattern && !pattern_frame))
            return false;
        if (!type_constraint_matches(sl->type, args[(size_t)index]))
            return false;
    }
    return true;
}

bool jit_params_have_patterns(function_code *code) {
    for (struct symlist *sl = code->sl; sl; sl = sl->next)
        if (sl->has_pattern)
            return true;
    return false;
}

bool jit_patterns_ready(function_code *code) {
    function_vm_cache *cache = cache_for(code);
    if (cache->param_patterns)
        return !cache->param_patterns->failed;
    std::string error;
    std::shared_ptr<const compiled_pattern_set> compiled =
        ski_compile_parameter_patterns(code, code->package, error);
    if (!compiled) {
        std::shared_ptr<compiled_pattern_set> failed =
            std::make_shared<compiled_pattern_set>();
        failed->failed = true;
        cache->param_patterns = failed;
        return false;
    }
    cache->param_patterns = compiled;
    /* Keep the parameter pattern ASTs: the function body proto binds
     * destructuring parameters into slots at frame entry, so it still needs
     * them after the AST fallback has compiled its own pattern set. */
    return true;
}

uint32_t jit_threshold() {
    static int threshold = 100;
    static std::once_flag once;
    std::call_once(once, [] {
        threshold = read_int_env("SKI_JIT_THRESHOLD", 100);
    });
    return (uint32_t)threshold;
}

bool jit_loop_entry_enabled() {
    static int enabled = 1;
    static std::once_flag once;
    std::call_once(once, [] {
        enabled = read_bool_env("SKI_JIT_LOOPS", true) ? 1 : 0;
    });
    return enabled != 0;
}

/*
 * A function whose body contains a backward branch can spend a long time in
 * a single call, so waiting for SKI_JIT_THRESHOLD calls can miss the whole
 * hot region (a helper called once with a million-iteration loop is never
 * "hot" by call count).  Compile such bodies on their first call.  A tail
 * call is included because recursive tail calls must enter the JIT: a
 * standalone VM frame cannot reuse itself for a tail call.
 */
bool proto_has_loop(const ski::bc::Proto &proto) {
    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::TailCall:
                return true;
            case ski::bc::Op::Jump:
            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue:
            case ski::bc::Op::CmpJump:
                if (ins.b <= pc)
                    return true;
                break;
            default:
                break;
        }
    }
    return false;
}

bool function_has_loop(const std::shared_ptr<function_def> &def,
                       function_vm_cache *cache) {
    if (cache->jit_loops >= 0)
        return cache->jit_loops != 0;
    ski::bc::ProtoPtr proto = prepare_function_body(def);
    cache->jit_loops = proto && proto_has_loop(*proto) ? 1 : 0;
    return cache->jit_loops != 0;
}

/*
 * Try a direct JIT call.  Returns true when the JIT handled the call and
 * consumed the argument pointers; `out` is then the result (or null on
 * error).  Returns false when the caller should continue with the normal VM
 * fast-call path; arguments are untouched in that case.  The callee value is
 * always borrowed.
 */
bool jit_resolve_and_enter(value_t *callee, value_t **args,
                           uint32_t argc, ski::jit::thread_state *ts,
                           value_t **out) {
    *out = nullptr;
    if (!callee || !ts)
        return false;

    std::shared_ptr<function_def> def;
    function_code *code = nullptr;
    struct method_value_t *method = nullptr;
    std::array<value_t *, 8> inline_args;
    std::vector<value_t *> heap_args;
    value_t **call_args = args;
    uint32_t call_argc = argc;

    if (callee->type == T_func) {
        struct func_value_t *fv = (struct func_value_t *)callee;
        if (!fv->def || !fv->def->code || fv->def->code->is_method)
            return false;
        def = fv->def;
        code = def->code.get();
    } else if (callee->type == T_method) {
        method = (struct method_value_t *)callee;
        if (!method->method || !method->method->code)
            return false;
        def = method->method;
        code = def->code.get();
        if (!code->is_method)
            return false;
    } else {
        return false;
    }

    /*
     * Hot path: only touch the per-function cache until the callee is
     * compiled or hot enough to attempt compilation.  Argument and
     * eligibility checks must not run on every call of functions that will
     * never be compiled.
     */
    function_vm_cache *cache = cache_for(code);
    if (cache->jit_failed)
        return false;
    if (!cache->jit) {
        const bool hot = cache->jit_hits++ >= jit_threshold();
        if (!hot &&
            !(jit_loop_entry_enabled() && function_has_loop(def, cache)))
            return false;
    }

    bool pattern_frame = cache->jit_pattern_frame;
    if (method) {
        call_argc = argc + 1;
        if ((int)call_argc != code->nparams)
            return false;
        if (call_argc <= inline_args.size()) {
            call_args = inline_args.data();
        } else {
            heap_args.resize(call_argc);
            call_args = heap_args.data();
        }
        call_args[0] = method->receiver ? method->receiver : newnull();
        for (uint32_t i = 0; i < argc; ++i)
            call_args[i + 1] = args[i];
    }

    if (!cache->jit) {
        if (!ski_vm_enabled())
            return false;
        if (jit_code_may_suspend(code)) {
            jit_debug_suspendable(code);
            cache->jit_failed = true;
            if (vm_stats_enabled) {
                ++vm_stats.jit_functions_declined;
                ++vm_stats.jit_decline_reasons["suspend"];
            }
            return false;
        }
        pattern_frame = jit_params_have_patterns(code);
        if (!jit_function_eligible(code) || (method && pattern_frame)) {
            cache->jit_failed = true;
            if (vm_stats_enabled) {
                ++vm_stats.jit_functions_declined;
                ++vm_stats.jit_decline_reasons["other"];
            }
            return false;
        }
        if (pattern_frame && !jit_patterns_ready(code))
            return false;
        if (!jit_args_match(code, call_args, call_argc, pattern_frame))
            return false;
        ski::bc::ProtoPtr proto = prepare_function_body(def);
        if (proto)
            jit_debug_proto("try", *proto);
        if (proto && ski::bc::proto_may_suspend(*proto)) {
            if (read_bool_env("SKI_JIT_DEBUG", false))
                std::fprintf(stderr, "[jit] suspendable %s\n",
                             code->name.empty() ? "<anonymous>"
                                                : code->name.c_str());
            cache->jit_failed = true;
            if (vm_stats_enabled) {
                ++vm_stats.jit_functions_declined;
                ++vm_stats.jit_decline_reasons["suspend"];
            }
            return false;
        }
        if (!proto ||
            !ski::jit::can_compile(*proto, false, pattern_frame)) {
            if (read_bool_env("SKI_JIT_DEBUG", false))
                std::fprintf(stderr, "[jit] cannot compile %s\n",
                             code->name.empty() ? "<anonymous>"
                                                 : code->name.c_str());
            cache->jit_failed = true;
            if (vm_stats_enabled) {
                ++vm_stats.jit_functions_declined;
                ++vm_stats.jit_decline_reasons[proto
                                                   ? jit_decline_reason(*proto)
                                                   : "no-proto"];
            }
            return false;
        }
        cache->jit = ski::jit::compile(*proto, false, pattern_frame);
        if (!cache->jit) {
            cache->jit_failed = true;
            if (vm_stats_enabled)
                ++vm_stats.jit_compile_failures;
            return false;
        }
        cache->jit_pattern_frame = pattern_frame;
        if (vm_stats_enabled)
            ++vm_stats.jit_functions_compiled;
    } else if (!jit_args_match(code, call_args, call_argc, pattern_frame)) {
        return false;
    }

    if (method)
        method->receiver = nullptr;
    private_package_guard private_guard(
        def && def->code ? &def->code->package : nullptr);
    /*
     * Root the callee and arguments only now: this is the first point where
     * the JIT will run user code and a collection could happen.  Doing it
     * earlier would charge every declined call for a root frame.
     */
    gc_root_scope roots(active_eval_context().scopes);
    roots.add(callee);
    for (uint32_t i = 0; i < call_argc; ++i)
        roots.add(call_args[i]);
    if (!ts->root_set) {
        ts->root_module = diag_current_package_name();
        ts->root_source = diag_current_source_name();
        ts->root_set = true;
    }
    *out = ski::jit::enter(cache->jit, ts, def.get(), call_args,
                             call_argc);
    /* Protos that validate their own result in the epilogue must not be
     * coerced twice. */
    if (!(cache->proto && cache->proto->checks_return_type)) {
        if (*out && def && def->code)
            *out = coerce_return_ref(def->code->ret_type.get(), *out);
        if (*out && def && def->code && def->code->ret_type &&
            (def->code->ret_type->kind == TYPE_BYTE ||
             def->code->ret_type->kind == TYPE_INT ||
             def->code->ret_type->kind == TYPE_CHAR ||
             def->code->ret_type->kind == TYPE_FLOAT ||
             def->code->ret_type->kind == TYPE_VAR)) {
            *out = coerce_store_value(def->code->ret_type.get(), nullptr,
                                      *out);
            if (!*out) {
                if (vm_stats_enabled)
                    ++vm_stats.jit_calls;
                return true;
            }
        }
    }
    if (vm_stats_enabled)
        ++vm_stats.jit_calls;
    return true;
}

bool ski_vm_try_jit_call_impl(value_t *callee, value_t **args,
                                uint32_t argc, value_t **out,
                                bool tail_call,
                                const std::vector<std::shared_ptr<
                                    const struct type_constraint>>
                                    *type_args = nullptr) {
    *out = nullptr;
    if (!ski::jit::available() || !callee)
        return false;

    /* A callee value may carry its own type arguments (`let g = f[int];
     * g(...)`); the call site's win. */
    if ((!type_args || type_args->empty()) && callee->type == T_func) {
        const auto &bound = ((const struct func_value_t *)callee)->type_args;
        if (!bound.empty())
            type_args = &bound;
    } else if ((!type_args || type_args->empty()) &&
               callee->type == T_method) {
        const auto &bound =
            ((const struct method_value_t *)callee)->type_args;
        if (!bound.empty())
            type_args = &bound;
    }

    ski::jit::thread_state ts;
    ts.ctx = &active_eval_context();
    ts.max_depth = ski_vm_max_depth();
    ts.tail_call = tail_call;
    ts.pending_type_args = type_args;

    value_t *result = nullptr;
    if (!jit_resolve_and_enter(callee, args, argc, &ts, &result))
        return false;

    while (ts.tail_pending) {
        value_t *next_callee = ts.tail_callee;
        std::vector<value_t *> next_args = std::move(ts.tail_args);
        uint32_t next_argc = ts.tail_argc;
        ts.tail_pending = false;
        ts.tail_callee = nullptr;
        ts.tail_argc = 0;
        ts.tail_call = false;

        value_t *next_out = nullptr;
        bool entered = false;
        {
            gc_root_scope roots(active_eval_context().scopes);
            roots.add(next_callee);
            for (value_t *arg : next_args)
                roots.add(arg);
            entered = jit_resolve_and_enter(next_callee, next_args.data(),
                                            next_argc, &ts, &next_out);
        }
        if (!entered) {
            value_t *vm_result = ski_vm_call_value_args(
                next_callee, std::move(next_args));
            freeval(next_callee);
            result = vm_result;
            break;
        }
        freeval(next_callee);
        result = next_out;
        if (!ts.tail_pending)
            break;
    }

    *out = result;
    diag_set_package_name(ts.root_module);
    diag_set_source_name(ts.root_source);
    for (int i = 0; i < ts.retained_diag_frames; ++i)
        diag_pop_call();
    return true;
}

static bool find_param_binding_slot(
    const std::vector<ski::bc::PatternSlotDesc> &slots,
    const std::string &name, uint32_t &slot) {
    for (const auto &entry : slots) {
        if (entry.name == name && entry.slot != UINT32_MAX) {
            slot = entry.slot;
            return true;
        }
    }
    return false;
}

static bool build_param_pattern_plan(
    const ski::bc::Proto &proto, uint32_t root,
    function_vm_cache::ParamPatternPlan &plan) {
    plan.checked = true;
    plan.valid = false;
    plan.kind = function_vm_cache::ParamPatternPlan::Kind::None;
    plan.slots.clear();
    plan.keys.clear();
    if (root == UINT32_MAX || root >= proto.patterns.size())
        return false;
    const ski::bc::PatternDesc &pattern = proto.patterns[root];

    if (pattern.kind == ski::bc::PatternDesc::Kind::List) {
        for (uint32_t item_index : pattern.items) {
            if (item_index >= proto.patterns.size())
                return false;
            const ski::bc::PatternDesc &item = proto.patterns[item_index];
            if (item.kind != ski::bc::PatternDesc::Kind::Binding)
                return false;
            uint32_t slot = UINT32_MAX;
            if (!find_param_binding_slot(pattern.binding_slots, item.name,
                                         slot))
                return false;
            plan.slots.push_back(slot);
        }
        plan.kind = function_vm_cache::ParamPatternPlan::Kind::List;
        plan.valid = true;
        return true;
    }

    if (pattern.kind == ski::bc::PatternDesc::Kind::Container &&
        pattern.is_dict && pattern.variant.empty() &&
        pattern.type_name.empty()) {
        for (const auto &field : pattern.fields) {
            if (field.rest || field.pattern >= proto.patterns.size())
                return false;
            const ski::bc::PatternDesc &item =
                proto.patterns[field.pattern];
            if (item.kind != ski::bc::PatternDesc::Kind::Binding)
                return false;
            uint32_t slot = UINT32_MAX;
            if (!find_param_binding_slot(pattern.binding_slots, item.name,
                                         slot))
                return false;
            plan.keys.push_back(field.key);
            plan.slots.push_back(slot);
        }
        plan.kind = function_vm_cache::ParamPatternPlan::Kind::Dict;
        plan.valid = true;
        return true;
    }
    return false;
}

static bool bind_param_pattern_plan(
    value_t *arg, const function_vm_cache::ParamPatternPlan &plan,
    value_t **values, size_t slot_base) {
    if (plan.kind == function_vm_cache::ParamPatternPlan::Kind::List) {
        if (!arg || arg->type != T_list)
            return false;
        struct list_value_t *list = (struct list_value_t *)arg;
        if (list->payload->items.size() != plan.slots.size())
            return false;
        for (size_t i = 0; i < plan.slots.size(); ++i)
            values[slot_base + plan.slots[i]] =
                dupval(list->payload->items[i]);
        freeval(arg);
        return true;
    }
    if (plan.kind == function_vm_cache::ParamPatternPlan::Kind::Dict) {
        if (!arg || arg->type != T_dict)
            return false;
        struct dict_value_t *dict = (struct dict_value_t *)arg;
        for (const std::string &key : plan.keys) {
            struct string_value_t probe;
            probe.type = T_string;
            probe.value = const_cast<char *>(key.c_str());
            if (dict_find_index(dict, (struct value_t *)&probe) < 0)
                return false;
        }
        for (size_t i = 0; i < plan.keys.size(); ++i) {
            struct string_value_t probe;
            probe.type = T_string;
            probe.value = const_cast<char *>(plan.keys[i].c_str());
            int index = dict_find_index(dict, (struct value_t *)&probe);
            if (index < 0)
                return false;
            values[slot_base + plan.slots[i]] =
                dupval(dict->payload->items[(size_t)index].second);
        }
        freeval(arg);
        return true;
    }
    return false;
}

int ski_vm_bind_pattern_frame(function_def *def, value_t **values,
                                uint32_t argc) {
    if (!def || !def->code)
        return 0;
    ski_vm_eval_push_closure_scope(def->closure);

    std::shared_ptr<function_def> def_ref(def, [](function_def *) {});
    /* When the compiled body binds destructuring parameters into slots, the
     * JIT frame stores those slots directly after the parameters and the body
     * reads them from there.  Otherwise the body resolves the bound names
     * through scope symbols. */
    ski::bc::ProtoPtr proto = prepare_function_body(def_ref);
    const bool slot_mode = proto && proto->param_patterns_bound;
    const size_t slot_base = proto ? (size_t)proto->nparams : 0;
    function_vm_cache *cache = slot_mode ? cache_for(def->code.get()) : nullptr;

    int index = 0;
    for (struct symlist *sl = def->code->sl;
         sl && !sl->variadic; sl = sl->next, ++index) {
        if (index >= (int)argc)
            break;
        if (sl->has_pattern) {
            if (slot_mode && cache) {
                uint32_t root =
                    (size_t)index < proto->param_patterns.size()
                        ? proto->param_patterns[(size_t)index]
                        : UINT32_MAX;
                if (root != UINT32_MAX && root < proto->patterns.size()) {
                    if (cache->param_plans.size() <= (size_t)index)
                        cache->param_plans.resize((size_t)index + 1);
                    function_vm_cache::ParamPatternPlan &plan =
                        cache->param_plans[(size_t)index];
                    if (!plan.checked)
                        build_param_pattern_plan(*proto, root, plan);
                    if (plan.valid &&
                        bind_param_pattern_plan(values[(size_t)index], plan,
                                                values, slot_base)) {
                        values[(size_t)index] = NULL;
                        continue;
                    }
                }
            }
            std::vector<pattern_binding> bindings;
            ParamPatternResult native = ski_vm_match_parameter_pattern(
                def_ref, index, values[(size_t)index], bindings);
            if (native != ParamPatternResult::Matched) {
                free_pattern_bindings(bindings);
                int call_line = 0;
                int call_column = 0;
                if (diag_current_call_site(call_line, call_column))
                    diag_set_location(call_line, call_column);
                yyerror("function parameter does not match its pattern");
                return 0;
            }
            if (slot_mode) {
                uint32_t root =
                    (size_t)index < proto->param_patterns.size()
                        ? proto->param_patterns[(size_t)index]
                        : UINT32_MAX;
                if (root == UINT32_MAX || root >= proto->patterns.size()) {
                    free_pattern_bindings(bindings);
                    yyerror("function parameter pattern is not compiled");
                    return 0;
                }
                const std::vector<ski::bc::PatternSlotDesc> &slots =
                    proto->patterns[root].binding_slots;
                for (auto &binding : bindings) {
                    bool bound = false;
                    for (const auto &slot : slots) {
                        if (slot.name != binding.name ||
                            slot.slot == UINT32_MAX)
                            continue;
                        values[slot_base + (size_t)slot.slot] =
                            binding.value;
                        binding.value = NULL;
                        bound = true;
                        break;
                    }
                    if (!bound) {
                        freeval(binding.value);
                        binding.value = NULL;
                    }
                }
            } else {
                for (auto &binding : bindings) {
                    struct symbol *target = newsym(binding.name.c_str());
                    target->val = binding.value;
                    binding.value = NULL;
                    savesym(target);
                }
            }
            bindings.clear();
            freeval(values[(size_t)index]);
            values[(size_t)index] = NULL;
        } else {
            struct symbol *sym = newsym(sl->sym->name);
            sym->val = values[(size_t)index];
            values[(size_t)index] = NULL;
            if (sl->type)
                type_constraint_assign(&sym->type, sl->type);
            savesym(sym);
        }
    }
    return 1;
}

value_t *ski_vm_build_enum(const ski::bc::ConstructDesc &desc,
                            value_t **fields) {
    std::vector<std::pair<std::string, value_t *>> entries;
    entries.reserve(desc.fields.size());
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        entries.emplace_back(desc.fields[i], fields[i]);
        fields[i] = nullptr;
    }
    std::vector<std::shared_ptr<const struct type_constraint>> type_args =
        ski::typecheck::resolve_runtime_type_args(desc.type_args);
    value_t *built = build_enum_value(desc.source.c_str(), desc.name.c_str(),
                            desc.variant.c_str(), entries, desc.spread,
                            type_args);
    attach_type_instance(built, type_args);
    return built;
}

value_t *ski_vm_build_struct(const ski::bc::ConstructDesc &desc,
                               value_t **fields) {
    std::vector<std::pair<std::string, value_t *>> entries;
    entries.reserve(desc.fields.size());
    for (size_t i = 0; i < desc.fields.size(); ++i) {
        entries.emplace_back(desc.fields[i], fields[i]);
        fields[i] = nullptr;
    }
    auto fn = ski_vm_host().fn_build_struct_value;
    if (!fn) {
        for (auto &entry : entries)
            freeval(entry.second);
        yyerror("JIT struct service is not installed");
        return nullptr;
    }
    std::vector<std::shared_ptr<const struct type_constraint>> type_args =
        ski::typecheck::resolve_runtime_type_args(desc.type_args);
    value_t *built = fn(desc.source.c_str(), desc.name.c_str(), entries,
                        desc.spread, desc.is_ref, type_args);
    attach_type_instance(built, type_args);
    return built;
}

static bool jit_generator_step(value_t *value, value_t *&out, bool &done) {
    generator_ptr generator;
    if (!get_generator_value(value, generator))
        return false;
    return generator_next_value(generator, nullptr, out, done);
}

/*
 * Mirrors Executor::run_defer_scope for JIT frames.  Deferred bodies run as
 * regular bytecode functions with the captured cells as upvalues.
 */
static void jit_run_defer_scope(
    std::vector<ski::jit::thread_state::defer_record> &records) {
    if (records.empty())
        return;
    eval_context &context = active_eval_context();
    std::vector<ski::jit::thread_state::defer_record> defers =
        std::move(records);
    records.clear();

    eval_control_kind saved_control = context.control;
    value_t *saved_value = context.control_value;
    context.control = EVAL_CONTROL_NONE;
    context.control_value = NULL;

    bool saved_capture = context.capture_errors;
    if (saved_control != EVAL_CONTROL_NONE)
        context.capture_errors = false;

    eval_control_kind pending_control = EVAL_CONTROL_NONE;
    value_t *pending_value = NULL;

    for (size_t i = defers.size(); i > 0; --i) {
        value_t *result = nullptr;
        if (defers[i - 1].proto) {
            std::shared_ptr<function_def> def =
                std::make_shared<function_def>();
            def->upvalues = defers[i - 1].upvalues;
            result = ski_vm_execute_proto(*defers[i - 1].proto, def);
        }
        freeval(result);
        if (context.control == EVAL_CONTROL_NONE)
            continue;

        if (pending_control != EVAL_CONTROL_NONE ||
            (saved_control != EVAL_CONTROL_NONE &&
             saved_control != EVAL_CONTROL_CLOSE)) {
            if (context.control == EVAL_CONTROL_FAIL) {
                yyerror("error in defer: %s",
                        error_message_of(context.control_value).c_str());
            } else {
                yyerror("error in defer: recover outside error handler");
            }
            freeval(context.control_value);
            context.control_value = NULL;
            context.control = EVAL_CONTROL_NONE;
            continue;
        }

        pending_control = context.control;
        pending_value = context.control_value;
        context.control = EVAL_CONTROL_NONE;
        context.control_value = NULL;
        context.capture_errors = false;
    }

    if (saved_control == EVAL_CONTROL_CLOSE &&
        pending_control == EVAL_CONTROL_FAIL) {
        freeval(saved_value);
        context.control = pending_control;
        context.control_value = pending_value;
    } else if (saved_control != EVAL_CONTROL_NONE) {
        freeval(pending_value);
        context.control = saved_control;
        context.control_value = saved_value;
    } else if (pending_control != EVAL_CONTROL_NONE) {
        context.control = pending_control;
        context.control_value = pending_value;
    }

    context.capture_errors = saved_capture;
}

/* CALL helper used by generated code.  Always consumes callee and args. */
value_t *ski_vm_jit_invoke(value_t *callee, value_t **args, uint32_t argc) {
    value_t *out = nullptr;
    if (ski_vm_try_jit_call_impl(callee, args, argc, &out, false)) {
        freeval(callee);
        return out;
    }

    std::vector<value_t *> fallback(args, args + argc);
    value_t *result = ski_vm_call_value_args(callee, std::move(fallback));
    freeval(callee);
    return result;
}

/* Typed variant used by generated code when the call site has explicit
 * generic arguments.  The direct JIT entry already had its chance; this goes
 * straight to the evaluator with the type arguments attached. */
value_t *ski_vm_jit_invoke_typed(
    value_t *callee, value_t **args, uint32_t argc,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *type_args) {
    std::vector<value_t *> fallback(args, args + argc);
    value_t *result =
        type_args && !type_args->empty()
            ? call_value_args_typed(callee, std::move(fallback), *type_args)
            : ski_vm_call_value_args(callee, std::move(fallback));
    freeval(callee);
    return result;
}

value_t *ski_vm_jit_invoke_raw(value_t *callee, value_t **args,
                                 uint32_t argc) {
    std::vector<value_t *> fallback(args, args + argc);
    value_t *result = ski_vm_call_value_args_raw(callee, std::move(fallback));
    freeval(callee);
    return result;
}

bool ski_vm_try_jit_call(
    value_t *callee, value_t **args, uint32_t argc, value_t **out,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *type_args) {
    return ski_vm_try_jit_call_impl(callee, args, argc, out, false,
                                    type_args);
}

value_t *ski_vm_jit_tail_invoke(value_t *callee, value_t **args,
                                  uint32_t argc) {
    value_t *out = nullptr;
    if (ski_vm_try_jit_call_impl(callee, args, argc, &out, true)) {
        freeval(callee);
        return out;
    }

    std::vector<value_t *> fallback(args, args + argc);
    value_t *result = ski_vm_call_value_args(callee, std::move(fallback));
    freeval(callee);
    return result;
}
#endif

} // namespace

bool ski_vm_try_jit_call_args(
    value_t *callee, std::vector<value_t *> &args, value_t **out,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *type_args) {
#ifdef SKI_ENABLE_JIT
    if (!ski_vm_enabled())
        return false;
    if (args.empty()) {
        if (!ski_vm_try_jit_call_impl(callee, nullptr, 0, out, false,
                                      type_args))
            return false;
        return true;
    }
    if (!ski_vm_try_jit_call_impl(callee, args.data(),
                                    static_cast<uint32_t>(args.size()), out,
                                    false, type_args))
        return false;
    args.clear();
    return true;
#else
    (void)callee;
    (void)args;
    (void)out;
    (void)type_args;
    return false;
#endif
}

#ifdef SKI_ENABLE_JIT
/*
 * Cached method dispatch used by generated CALL_METHOD sites.  The cache is
 * per Proto call site and is cleared whenever a Proto crosses threads.
 */
static int vm_match_op(const ski::bc::Proto *proto, int op,
                       uint32_t index, value_t *subject, value_t **values,
                       int flags) {
    using ski::bc::Op;
    (void)flags;
    if (!proto || !subject)
        return -1;
    if (static_cast<Op>(op) == Op::MatchBegin)
        return ski_vm_match_exhaustive(*proto, index, subject) ? 1 : 0;

    const int errors_before = diag_error_count();
    std::vector<pattern_binding> bindings;
    const bool matched =
        ski_vm_match_pattern(*proto, index, subject, bindings);
    if (diag_error_count() != errors_before) {
        free_pattern_bindings(bindings);
        return -1;
    }
    if (!matched) {
        free_pattern_bindings(bindings);
        if (static_cast<Op>(op) == Op::MatchBind) {
            yyerror("destructuring pattern did not match %s",
                    typename_of(subject));
            return -1;
        }
        return 0;
    }
    const bool is_test = static_cast<Op>(op) == Op::MatchTest;
    if (!is_test) {
        for (const pattern_binding &binding : bindings) {
            if (isrepeated(binding.name.c_str())) {
                yyerror("symbol repeated %s", binding.name.c_str());
                free_pattern_bindings(bindings);
                return -1;
            }
        }
    }
    bool created_symbols = false;
    for (pattern_binding &binding : bindings) {
        uint32_t slot = UINT32_MAX;
        if (index < proto->patterns.size()) {
            for (const auto &entry : proto->patterns[index].binding_slots) {
                if (entry.name == binding.name) {
                    slot = entry.slot;
                    break;
                }
            }
        }
        if (slot != UINT32_MAX && values && slot < proto->slots.size()) {
            freeval(values[slot]);
            values[slot] = binding.value;
            binding.value = nullptr;
            continue;
        }
        /* Name-mode frames have no pattern slots: bind scope symbols like
         * the interpreter does. */
        struct symbol *sym = newsym(binding.name.c_str());
        sym->val = binding.value;
        binding.value = nullptr;
        sym->is_const = is_test ? true : (flags & 1) != 0;
        savesym(sym);
        created_symbols = true;
    }
    if (created_symbols)
        proto->name_ic.clear();
    return 1;
}

value_t *ski_vm_jit_invoke_method_cached(
    value_t *receiver, const char *name, value_t **args, uint32_t argc,
    ski::bc::MethodCallCacheEntry *cache,
    ski::jit::thread_state *ts) {
    auto fallback = []() {
        return ski::jit::method_fallback_marker();
    };
    if (!cache || !ts || !receiver || !name)
        return fallback();
    if (cache->valid && cache->argc != argc)
        cache->valid = false;

    const void *owner = nullptr;
    if (receiver->type == T_struct) {
        struct struct_value_t *sv = (struct struct_value_t *)receiver;
        if (sv->def)
            owner = sv->def;
    } else if (receiver->type == T_enum) {
        struct enum_value_t *ev = (struct enum_value_t *)receiver;
        if (ev->def)
            owner = ev->def;
    }
    if (!owner)
        return fallback();
    const struct type_def *owner_def = (const struct type_def *)owner;
    if (!private_member_access_allowed(name, owner_def->package.c_str()))
        return fallback();

    const uint64_t generation = structtype_method_generation();
    std::shared_ptr<function_def> method;
    if (cache->valid && cache->owner == owner && cache->argc == argc &&
        cache->method_generation == generation && cache->method) {
        method = cache->method;
        if (structtype_is_constructor(method.get())) {
            cache->valid = false;
            method.reset();
        }
    }
    if (!method) {
        method = structtype_method((const type_def *)owner, name);
        if (method && structtype_is_constructor(method.get()))
            method.reset();
        if (method) {
            cache->owner = owner;
            cache->method = method;
            cache->argc = argc;
            cache->method_generation = generation;
            cache->valid = true;
        }
    }
    if (!method)
        return fallback();
    if (structtype_method_self_is_inout(method.get()) &&
        !ts->store_back_expected) {
        yyerror("&self method %s requires a writable variable, field or "
            "index; use ref(value) or std.inplace for shared targets", name);
        /* The JIT clears its operand slots without freeing them, so the
         * fast path owns the receiver and arguments it just refused. */
        freeval(receiver);
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        return nullptr;
    }

    function_code *code = method->code.get();
    if (!code || !code->is_method || !jit_function_eligible(code) ||
        code->is_generator || code->variadic ||
        code->required_params != code->nparams ||
        (uint32_t)code->nparams != argc + 1) {
        return fallback();
    }
    /* A value receiver's &self body needs a caller-owned token: its Return
     * publishes it and the StoreBack after this call consumes it.  Ref
     * receivers share their target, and wrapper bodies get their token
     * from _inout.token. */
    std::shared_ptr<function_def> call_def = method;
    if (structtype_method_self_is_inout(method.get()) &&
        !code->suppress_inout_capture && !is_ref_value(receiver)) {
        call_def = std::make_shared<function_def>(*method);
        call_def->out_token = inout_token_make(true);
    }
    function_vm_cache *vm = cache_for(code);
    if (!vm->jit || !vm->proto || vm->jit_pattern_frame)
        return fallback();
    if (cache->tail_calls < 0) {
        cache->tail_calls = 0;
        for (const ski::bc::Instr &ins : vm->proto->code) {
            if (static_cast<ski::bc::Op>(ins.op) ==
                ski::bc::Op::TailCall) {
                cache->tail_calls = 1;
                break;
            }
        }
    }
    if (cache->tail_calls != 0)
        return fallback();

    value_t **method_args = args - 1;
    if (!jit_args_match(code, method_args, argc + 1, false))
        return fallback();

    using raw_entry = value_t *(*)(ski::jit::thread_state *, function_def *,
                                   value_t **, uint32_t);
    raw_entry entry =
        reinterpret_cast<raw_entry>(ski::jit::entry(vm->jit));
    value_t *result = entry(ts, call_def.get(), method_args, argc + 1);
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

/*
 * Fast-path resolver called from generated CALL code.  It only returns an
 * entry when the callee is already compiled and its arguments match; the
 * generic invoke path remains responsible for compiling, methods, builtins,
 * and VM fallbacks.  Pattern-frame entries bind their parameters in the
 * callee prologue, so they can use the direct path once compiled.
 */
static void *jit_resolve_direct_target(value_t *callee, value_t **args,
                                       uint32_t argc,
                                       ski::jit::thread_state *ts,
                                       function_def **def_out) {
    if (def_out)
        *def_out = nullptr;
    if (!callee || callee->type != T_func || !ts)
        return nullptr;
    /*
     * Tail calls and pending trampolines rely on per-call thread_state
     * ownership; keep those on the generic invoke path.
     */
    if (ts->tail_call || ts->tail_pending)
        return nullptr;
    struct func_value_t *fn = (struct func_value_t *)callee;
    if (!fn->def || !fn->def->code)
        return nullptr;
    function_code *code = fn->def->code.get();
    if (code->is_method || !jit_function_eligible(code))
        return nullptr;
    if ((uint32_t)code->nparams != argc)
        return nullptr;
    const bool pattern_frame = jit_params_have_patterns(code);
    if (!jit_args_match(code, args, argc, pattern_frame))
        return nullptr;
    function_vm_cache *cache = cache_for(code);
    if (!cache->jit || !cache->proto)
        return nullptr;
    if (cache->jit_pattern_frame != pattern_frame)
        return nullptr;
    for (const ski::bc::Instr &ins : cache->proto->code) {
        if (static_cast<ski::bc::Op>(ins.op) == ski::bc::Op::TailCall)
            return nullptr;
    }
    if (def_out)
        *def_out = fn->def.get();
    return ski::jit::entry(cache->jit);
}
#endif

static void ensure_vm_host() {
    static const bool installed = []() {
        vm_host &host = ski_vm_host();
        host.fn_bind_pattern_value = &bind_pattern_value;
        host.fn_free_pattern_bindings = &free_pattern_bindings;
        host.fn_resolve_qualified_literal_type =
            &resolve_qualified_literal_type;
        host.fn_build_struct_value = &build_struct_value;
        host.fn_build_enum_value = &build_enum_value;
        host.fn_declare_struct_meta = &declare_struct_meta;
        host.fn_declare_enum_meta = &declare_enum_meta;
        host.fn_declare_protocol_meta = &declare_protocol_meta;
        host.fn_declare_impl_meta = &declare_impl_meta;
        host.fn_fiber_await_task = &fiber_await_task;
        host.fn_fiber_launch_value = &fiber_launch_value;
        host.fn_fiber_is_generator = &fiber_is_generator;
        host.fn_fiber_yield_value = &fiber_yield_value;
        host.fn_generator_next_value = &generator_next_value;
        host.fn_get_generator_value = &get_generator_value;
        host.fn_get_task_value = &get_task_value;
        host.fn_package_build_namespace = &package_build_namespace;
        host.fn_package_import = &package_import;
        host.fn_package_is_loading = &package_is_loading;
        host.fn_package_publish = &package_publish;
        host.fn_ski_vm_call_value_args = &ski_vm_call_value_args;
        host.fn_ski_vm_call_value_args_typed =
            &ski_vm_call_value_args_typed;
        host.fn_ski_vm_call_value_args_raw =
            &ski_vm_call_value_args_raw;
        host.fn_ski_vm_call_value_args_raw_typed =
            &ski_vm_call_value_args_raw_typed;
        host.fn_ski_vm_prepare_function_body =
            &ski_vm_prepare_function_body;
#ifdef SKI_ENABLE_JIT
        host.fn_ski_vm_try_jit_call = &ski_vm_try_jit_call;
        host.fn_ski_vm_jit_invoke = &ski_vm_jit_invoke;
        ski::jit::set_invoke(&ski_vm_jit_invoke);
        ski::jit::set_invoke_typed(&ski_vm_jit_invoke_typed);
        ski::jit::set_raw_invoke(&ski_vm_jit_invoke_raw);
        ski::jit::set_direct(&jit_resolve_direct_target);
        ski::jit::set_tail_invoke(&ski_vm_jit_tail_invoke);
        ski::jit::set_invoke_method_cached(
            &ski_vm_jit_invoke_method_cached);
        ski::jit::set_construct(&ski_vm_build_struct);
        ski::jit::set_enum_construct(&ski_vm_build_enum);
        ski::jit::set_bind_frame(&ski_vm_bind_pattern_frame);
        ski::jit::set_match_op(&vm_match_op);
        ski::jit::set_generator_test(&fiber_is_generator);
        ski::jit::set_generator_step(&jit_generator_step);
        ski::jit::set_build_enum(&build_enum_value);
        ski::jit::set_run_defer_scope(&jit_run_defer_scope);
        ski::jit::set_import(&package_import);
#endif
        return true;
    }();
    (void)installed;
}

struct value_t *ski_vm_call_value_args(
    struct value_t *callee, std::vector<struct value_t *> args) {
    return call_value_args(callee, std::move(args));
}

struct value_t *ski_vm_call_value_args_typed(
    struct value_t *callee, std::vector<struct value_t *> args,
    std::vector<std::shared_ptr<const struct type_constraint>> type_args) {
    return call_value_args_typed(callee, std::move(args),
                                 std::move(type_args));
}

struct value_t *ski_vm_call_value_args_raw(
    struct value_t *callee, std::vector<struct value_t *> args) {
    return call_value_args_raw(callee, std::move(args));
}

struct value_t *ski_vm_call_value_args_raw_typed(
    struct value_t *callee, std::vector<struct value_t *> args,
    std::vector<std::shared_ptr<const struct type_constraint>> type_args) {
    return call_value_args_raw_typed(callee, std::move(args),
                                     std::move(type_args));
}

ski::bc::ProtoPtr ski_vm_prepare_function_body(
    const std::shared_ptr<function_def> &def) {
    ensure_vm_host();
    return prepare_function_body(def);
}

bool ski_vm_prepare_generator_body(
    const std::shared_ptr<function_def> &def) {
    if (!def || !def->code || !ski_vm_enabled())
        return true;
    prepare_function_body(def);
    return !ski_vm_function_had_semantic_error(def->code.get());
}

static void populate_ast_upvalues(const std::shared_ptr<function_def> &def) {
    if (!def || !def->code || !def->code->upvalues.empty() || !def->closure)
        return;
    /* The AST backend does not pre-populate function_code::upvalues.
     * Recover the visible non-global names before compiling so the body
     * binds them as upvalues and captured locals shadow globals. */
    std::unordered_set<std::string> seen;
    for (scope_t *scope = def->closure.get();
         scope && !scope->is_global; scope = scope->parent.get()) {
        for (struct symbol *sym : scope->syms.small) {
            if (!sym || !sym->name || !*sym->name)
                continue;
            if (seen.insert(sym->name).second)
                def->code->upvalues.emplace_back(sym->name);
        }
    }
}

static void recover_ast_proto_upvalues(
    const std::shared_ptr<function_def> &def, ski::bc::Proto &copy) {
    if (!copy.upvalues.empty() || !def->closure)
        return;
    /* A cached Proto may have been compiled before the AST backend
     * populated function_code::upvalues.  Recover the free names referenced
     * by the body so the child can rebuild a closure scope for them. */
    auto find_closure_symbol = [&](const std::string &name) {
        std::string_view key(name);
        for (scope_t *scope = def->closure.get();
             scope && !scope->is_global; scope = scope->parent.get()) {
            if (struct symbol *sym = scope->syms.find(key))
                return sym;
        }
        return (struct symbol *)nullptr;
    };
    std::unordered_set<std::string> seen;
    auto add_upvalue = [&](const std::string &name) {
        if (name.empty() || name == "std")
            return;
        if (!seen.insert(name).second)
            return;
        if (!find_closure_symbol(name))
            return;
        copy.upvalues.push_back(name);
    };
    for (const ski::bc::Instr &ins : copy.code) {
        switch ((ski::bc::Op)ins.op) {
            case ski::bc::Op::LoadName:
            case ski::bc::Op::StoreName:
            case ski::bc::Op::CompoundName:
            case ski::bc::Op::IncDecName:
                if (ins.b < copy.consts.size()) {
                    const ski::bc::Constant &constant = copy.consts[ins.b];
                    if (constant.kind == ski::bc::ConstantKind::Name)
                        add_upvalue(constant.name);
                }
                break;
            default:
                break;
        }
    }
    for (const ski::bc::IndexDesc &index : copy.index_ops) {
        if (index.base_kind == ski::bc::IndexBaseKind::Name)
            add_upvalue(index.base_name);
    }
}

static std::shared_ptr<ski::bc::Proto> clone_thread_proto(
    const ski::bc::ProtoPtr &source) {
    std::shared_ptr<ski::bc::Proto> copy =
        std::make_shared<ski::bc::Proto>(*source);
    copy->name_ic.clear();
    copy->member_ic.clear();
    copy->index_read_ic.clear();
    return copy;
}

/*
 * Nested function bodies are stored in a thread-local AST map on the sender.
 * A worker thread creating such a closure has neither the AST nor a compiled
 * proto, so compile nested function constants on the sender and cache their
 * protos before the transfer.  cache_for() then clones those protos in the
 * worker thread.
 */
static void prepare_nested_thread_function_protos(
    const ski::bc::Proto &proto,
    std::unordered_set<const function_code *> &visiting) {
    for (const ski::bc::Constant &constant : proto.consts) {
        if (constant.kind != ski::bc::ConstantKind::Function ||
            !constant.function)
            continue;
        const function_code *raw = constant.function.get();
        if (!visiting.insert(raw).second)
            continue;
        std::shared_ptr<function_def> nested = std::make_shared<function_def>();
        nested->code = constant.function;
        ski::bc::ProtoPtr compiled = prepare_function_body(nested);
        if (compiled)
            prepare_nested_thread_function_protos(*compiled, visiting);
        visiting.erase(raw);
    }
}

static bool validate_transferable_body(
    const ski::bc::ProtoPtr &source, const char *what,
    std::string &error) {
    (void)source;
    (void)what;
    (void)error;
    return true;
}

bool ski_vm_prepare_thread_proto(
    const struct value_t *function, ski::bc::ProtoPtr &proto,
    std::string &error) {
    if (!function || function->type != T_func) {
        error = "entry must be a function";
        return false;
    }
    const func_value_t *value = (const func_value_t *)function;
    if (!value->def || !value->def->code) {
        error = "thread entry has no function code";
        return false;
    }
    const std::shared_ptr<function_def> &def = value->def;
    if (def->code->nparams != 1 ||
        def->code->required_params != 1 ||
        def->code->variadic ||
        def->code->is_generator ||
        def->code->is_method) {
        error = "entry must be a non-generator function with one parameter";
        return false;
    }
    populate_ast_upvalues(def);
    ski::bc::ProtoPtr source = ski_vm_prepare_function_body(def);
    if (!source) {
        error = "cannot compile thread entry";
        return false;
    }
    if (!validate_transferable_body(source, "thread entry", error))
        return false;
    {
        std::unordered_set<const function_code *> visiting;
        prepare_nested_thread_function_protos(*source, visiting);
    }
    std::shared_ptr<ski::bc::Proto> copy = clone_thread_proto(source);
    recover_ast_proto_upvalues(def, *copy);
    proto = std::move(copy);
    return true;
}

bool ski_vm_prepare_thread_helper(
    const struct value_t *function, ski::bc::ProtoPtr &proto,
    std::string &error) {
    if (!function || function->type != T_func) {
        error = "entry function value is not callable";
        return false;
    }
    const func_value_t *value = (const func_value_t *)function;
    if (!value->def || !value->def->code) {
        error = "entry function value has no function code";
        return false;
    }
    const std::shared_ptr<function_def> &def = value->def;
    if (def->code->is_method) {
        error = "cannot transfer a method value";
        return false;
    }
    if (def->code->variadic) {
        error = "cannot transfer a variadic function";
        return false;
    }
    for (struct symlist *param = def->code->sl; param; param = param->next) {
        if (param->has_pattern) {
            error = "cannot transfer a function with pattern parameters";
            return false;
        }
    }
    populate_ast_upvalues(def);
    ski::bc::ProtoPtr source = ski_vm_prepare_function_body(def);
    if (!source) {
        error = "cannot compile entry function value";
        return false;
    }
    if (!validate_transferable_body(source, "entry function value", error))
        return false;
    {
        std::unordered_set<const function_code *> visiting;
        prepare_nested_thread_function_protos(*source, visiting);
    }
    std::shared_ptr<ski::bc::Proto> copy = clone_thread_proto(source);
    recover_ast_proto_upvalues(def, *copy);
    proto = std::move(copy);
    return true;
}

struct thread_transfer_context {
    std::unordered_map<const thread_transfer_function *, struct value_t *>
        functions;

    ~thread_transfer_context() {
        /* Break capture cycles before dropping the materialized functions. */
        for (auto &entry : functions) {
            struct func_value_t *function = (struct func_value_t *)entry.second;
            if (!function->def)
                continue;
            for (const std::shared_ptr<upvalue_cell> &cell :
                 function->def->upvalues) {
                if (cell && cell->value) {
                    freeval(cell->value);
                    cell->value = nullptr;
                }
            }
        }
        for (auto &entry : functions)
            freeval(entry.second);
    }
};

namespace {

void free_transferred_def(struct function_def *def) {
    if (!def)
        return;
    for (const std::shared_ptr<upvalue_cell> &cell : def->upvalues) {
        if (cell && cell->value) {
            freeval(cell->value);
            cell->value = nullptr;
        }
    }
    delete def;
}

std::shared_ptr<function_code> make_transfer_code(
    const thread_transfer_function &payload) {
    const ski::bc::Proto &proto = *payload.proto;
    std::shared_ptr<function_code> code(
        new function_code(), free_function_code);
    code->nparams = (int)proto.nparams;
    code->required_params = (int)proto.required_params;
    code->name = proto.name.empty() ? payload.name : proto.name;
    code->package = proto.package;
    code->is_generator = proto.is_generator;
    code->is_method = proto.is_method;
    code->variadic = proto.variadic;
    code->def_line = proto.def_line;
    code->def_column = proto.def_column;
    code->upvalues = proto.upvalues;
    code->upvalue_slots = payload.upvalue_slots;
    code->generic_params = proto.generic_params;
    code->generic_constraints = proto.generic_constraints;

    struct symlist *head = nullptr;
    struct symlist *tail = nullptr;
    for (uint32_t i = 0; i < proto.param_names.size(); ++i) {
        std::string name = proto.param_names[i];
        struct symbol *sym = newsym(name.empty() ? "arg" : name.c_str());
        struct symlist *node = newsymlist(sym, nullptr, nullptr);
        if (proto.variadic && i + 1 == proto.param_names.size())
            node->variadic = true;
        if (i < payload.pattern_roots.size() &&
            payload.pattern_roots[i] != UINT32_MAX)
            node->has_pattern = true;
        if (tail)
            tail->next = node;
        else
            head = node;
        tail = node;
    }
    code->sl = head;

    function_vm_cache &cache = *cache_for(code.get());
    cache.proto = payload.proto;
    cache.failure = CompileFailure::None;
    if (payload.pattern_proto && !payload.pattern_roots.empty()) {
        std::shared_ptr<compiled_pattern_set> compiled =
            std::make_shared<compiled_pattern_set>();
        compiled->proto = payload.pattern_proto;
        compiled->roots = payload.pattern_roots;
        cache.param_patterns = compiled;
    }
    return code;
}

bool materialize_thread_function(
    const std::shared_ptr<thread_transfer_context> &context,
    const std::shared_ptr<thread_transfer_function> &payload,
    struct value_t *&out, std::string &error);

bool materialize_thread_value(
    const std::shared_ptr<thread_transfer_context> &context,
    const thread_transfer_value &value, struct value_t *&out,
    std::string &error) {
    switch (value.kind) {
        case thread_transfer_value::Kind::Null:
            out = newnull();
            return true;
        case thread_transfer_value::Kind::Data:
            if (!value.data) {
                error = "invalid transferred data value";
                return false;
            }
            out = dupval(value.data.get());
            return true;
        case thread_transfer_value::Kind::Namespace: {
            struct dict_value_t *dict = newdictval();
            dict->payload->is_namespace = true;
            for (const auto &field : value.fields) {
                if (!field.value) {
                    error = "thread payload namespace field is null";
                    freeval((struct value_t *)dict);
                    return false;
                }
                struct value_t *field_value = nullptr;
                if (!materialize_thread_value(context, *field.value,
                                              field_value, error)) {
                    freeval((struct value_t *)dict);
                    return false;
                }
                dict_append_item(dict, newstrval(field.name.c_str()),
                                 field_value);
            }
            out = (struct value_t *)dict;
            return true;
        }
        case thread_transfer_value::Kind::Heap: {
            if (!value.heap) {
                error = "invalid transferred heap";
                return false;
            }
            struct value_t *less = nullptr;
            if (!materialize_thread_value(context, value.heap->less, less,
                                          error))
                return false;
            struct heap_less_deleter {
                void operator()(struct value_t *item) const {
                    freeval(item);
                }
            };
            std::unique_ptr<struct value_t, heap_less_deleter> less_owner(
                less);
            std::vector<std::shared_ptr<heap_node>> nodes;            nodes.reserve(value.heap->nodes.size());
            for (const thread_transfer_heap_node &record :
                 value.heap->nodes) {
                std::shared_ptr<heap_node> node = std::make_shared<heap_node>();
                node->rank = (int)record.rank;
                if (!materialize_thread_value(context, record.value,
                                              node->value, error))
                    return false;
                nodes.push_back(std::move(node));
            }
            if (nodes.empty()) {
                if (value.heap->root != UINT32_MAX) {
                    error = "transferred heap root is out of range";
                    return false;
                }
            } else if (value.heap->root >= nodes.size()) {
                error = "transferred heap root is out of range";
                return false;
            }
            for (std::size_t i = 0; i < nodes.size(); ++i) {
                const thread_transfer_heap_node &record =
                    value.heap->nodes[i];
                if (record.left != UINT32_MAX) {
                    if (record.left >= nodes.size()) {
                        error = "transferred heap child is out of range";
                        return false;
                    }
                    nodes[i]->left = nodes[record.left];
                }
                if (record.right != UINT32_MAX) {
                    if (record.right >= nodes.size()) {
                        error = "transferred heap child is out of range";
                        return false;
                    }
                    nodes[i]->right = nodes[record.right];
                }
            }
            struct heap_value_t *heap =
                newheapval(less_owner.release());
            if (!nodes.empty())
                heap->payload->root = nodes[value.heap->root];
            heap->payload->size = (std::size_t)value.heap->size;
            out = (struct value_t *)heap;
            return true;
        }
        case thread_transfer_value::Kind::Container: {
            if (!value.container) {
                error = "invalid transferred container";
                return false;
            }
            const thread_transfer_container &source = *value.container;
            switch (source.kind) {
            case thread_transfer_container::Kind::List: {
                struct list_value_t *list = newlistval();
                for (const thread_transfer_value &item : source.items) {
                    struct value_t *child = nullptr;
                    if (!materialize_thread_value(context, item, child,
                                                  error)) {
                        freeval((struct value_t *)list);
                        return false;
                    }
                    list->payload->items.push_back(child);
                }
                out = (struct value_t *)list;
                return true;
            }
            case thread_transfer_container::Kind::Dict: {
                struct dict_value_t *dict = newdictval();
                for (const auto &entry : source.entries) {
                    struct value_t *key = nullptr;
                    struct value_t *item = nullptr;
                    if (!materialize_thread_value(context, entry.first, key,
                                                  error)) {
                        freeval((struct value_t *)dict);
                        return false;
                    }
                    if (!materialize_thread_value(context, entry.second, item,
                                                  error)) {
                        freeval(key);
                        freeval((struct value_t *)dict);
                        return false;
                    }
                    dict_append_item(dict, key, item);
                }
                out = (struct value_t *)dict;
                return true;
            }
            case thread_transfer_container::Kind::Set: {
                struct set_value_t *set = newsetval();
                for (const thread_transfer_value &item : source.items) {
                    struct value_t *key = nullptr;
                    if (!materialize_thread_value(context, item, key,
                                                  error)) {
                        freeval((struct value_t *)set);
                        return false;
                    }
                    bool added = false;
                    std::shared_ptr<set_node> root =
                        set_insert(set->payload->root, key, added);
                    if (added) {
                        set->payload->root = std::move(root);
                        set->payload->order = deque_push_back_payload(
                            set->payload->order, key);
                        ++set->payload->size;
                    }
                    freeval(key);
                }
                out = (struct value_t *)set;
                return true;
            }
            case thread_transfer_container::Kind::Deque: {
                struct deque_value_t *deque = newdequeval();
                for (const thread_transfer_value &item : source.items) {
                    struct value_t *child = nullptr;
                    if (!materialize_thread_value(context, item, child,
                                                  error)) {
                        freeval((struct value_t *)deque);
                        return false;
                    }
                    deque->payload = deque_push_back_payload(
                        deque->payload, child);
                    freeval(child);
                }
                out = (struct value_t *)deque;
                return true;
            }
            }
            error = "invalid transferred container kind";
            return false;
        }
        case thread_transfer_value::Kind::Function:
            if (!value.function) {
                error = "invalid transferred function value";
                return false;
            }
            return materialize_thread_function(context, value.function, out,
                                                error);
    }
    error = "invalid transferred value";
    return false;
}

bool materialize_thread_function(
    const std::shared_ptr<thread_transfer_context> &context,
    const std::shared_ptr<thread_transfer_function> &payload,
    struct value_t *&out, std::string &error) {
    if (!payload || !payload->proto) {
        error = "invalid transferred function";
        return false;
    }
    auto found = context->functions.find(payload.get());
    if (found != context->functions.end()) {
        out = dupval(found->second);
        return true;
    }

    ensure_vm_host();
    std::shared_ptr<function_code> code = make_transfer_code(*payload);
    std::shared_ptr<function_def> def(
        new function_def(), free_transferred_def);
    def->code = code;
    def->upvalues.assign(payload->proto->upvalues.size(), nullptr);
    struct func_value_t *function =
        (struct func_value_t *)newfuncval(code, nullptr, {});
    function->def = std::move(def);
    context->functions.emplace(payload.get(), (struct value_t *)function);

    for (std::size_t i = 0;
         i < payload->captures.size() && i < function->def->upvalues.size();
         ++i) {
        const bool bind_std =
            payload->captures[i].kind == thread_transfer_value::Kind::Null &&
            i < payload->proto->upvalues.size() &&
            payload->proto->upvalues[i] == "std";
        if (bind_std) {
            /*
             * AST-compiled packages capture `std` as an upvalue.  The worker
             * VM installs its own std namespace; leaving the cell unset lets
             * upvalue lookup fall back to the worker global instead of
             * transferring the whole namespace (which can contain cycles and
             * live stream handles).
             */
            continue;
        }
        struct value_t *capture = nullptr;
        if (!materialize_thread_value(context, payload->captures[i], capture,
                                      error)) {
            return false;
        }
        std::shared_ptr<upvalue_cell> cell = std::make_shared<upvalue_cell>();
        cell->value = capture;
        if (i < payload->proto->upvalues.size())
            cell->name = payload->proto->upvalues[i];
        function->def->upvalues[i] = std::move(cell);
    }

    struct symlist *param = code->sl;
    for (std::size_t i = 0;
         i < payload->defaults.size() && param &&
         (int)i < code->nparams;
         ++i, param = param->next) {
        if (payload->defaults[i].kind == thread_transfer_value::Kind::Null)
            continue;
        struct value_t *value = nullptr;
        if (!materialize_thread_value(context, payload->defaults[i], value,
                                      error)) {
            return false;
        }
        param->has_default = true;
        set_symlist_default_ast(param, newvalnode(value));
    }
    out = dupval((struct value_t *)function);
    return true;
}

} // namespace

std::shared_ptr<function_code> ski_vm_make_transferred_function_code(
    const struct thread_transfer_function &payload, std::string &error) {
    ensure_vm_host();
    if (!payload.proto) {
        error = "invalid transferred declaration function";
        return nullptr;
    }
    std::shared_ptr<function_code> code = make_transfer_code(payload);
    std::shared_ptr<thread_transfer_context> context =
        std::make_shared<thread_transfer_context>();
    struct symlist *param = code->sl;
    for (std::size_t i = 0;
         i < payload.defaults.size() && param &&
         (int)i < code->nparams;
         ++i, param = param->next) {
        if (payload.defaults[i].kind == thread_transfer_value::Kind::Null)
            continue;
        struct value_t *value = nullptr;
        if (!materialize_thread_value(context, payload.defaults[i], value,
                                      error))
            return nullptr;
        param->has_default = true;
        set_symlist_default_ast(param, newvalnode(value));
    }
    return code;
}

std::shared_ptr<thread_transfer_context>
ski_vm_thread_transfer_context_create() {
    return std::make_shared<thread_transfer_context>();
}

bool ski_vm_materialize_thread_value(
    const std::shared_ptr<thread_transfer_context> &context,
    const struct thread_transfer_value &value, struct value_t *&out,
    std::string &error) {
    if (!context) {
        error = "missing thread transfer context";
        out = nullptr;
        return false;
    }
    out = nullptr;
    return materialize_thread_value(context, value, out, error);
}

bool ski_vm_apply_thread_types(
    const std::shared_ptr<thread_transfer_context> &context,
    const std::vector<struct thread_transfer_type> &types,
    std::string &error) {
    if (!context) {
        error = "missing thread transfer context";
        return false;
    }
    for (const thread_transfer_type &type : types) {
        struct struct_def *structure = nullptr;
        struct enum_def *enumeration = nullptr;
        if (type.is_enum)
            enumeration =
                structtype_find_enum(type.source.c_str(), type.name.c_str());
        else
            structure =
                structtype_find_struct(type.source.c_str(), type.name.c_str());
        if (!structure && !enumeration) {
            error = "thread payload type is not registered: " + type.source +
                    "." + type.name;
            return false;
        }
        struct type_def *definition =
            structure ? (struct type_def *)structure
                      : (struct type_def *)enumeration;
        for (const auto &method : type.methods) {
            if (!method.second) {
                error = "thread payload method is missing: " + method.first;
                return false;
            }
            struct value_t *function_value = nullptr;
            thread_transfer_value transfer;
            transfer.kind = thread_transfer_value::Kind::Function;
            transfer.function = method.second;
            if (!materialize_thread_value(context, transfer, function_value,
                                          error))
                return false;
            if (!function_value || function_value->type != T_func) {
                freeval(function_value);
                error = "thread payload method is not callable";
                return false;
            }
            const func_value_t *function =
                (const func_value_t *)function_value;
            std::shared_ptr<function_def> method_def = function->def;
            freeval(function_value);
            if (!method_def) {
                error = "thread payload method has no function definition";
                return false;
            }
            structtype_set_thread_method(definition, method.first,
                                         std::move(method_def));
        }
        auto attach_default = [&](struct field_def &field,
                                  const thread_transfer_type_field &source) {
            if (!source.has_default || !source.default_function)
                return true;
            if (field.has_default)
                return true;
            struct value_t *function_value = nullptr;
            thread_transfer_value transfer;
            transfer.kind = thread_transfer_value::Kind::Function;
            transfer.function = source.default_function;
            if (!materialize_thread_value(context, transfer, function_value,
                                          error))
                return false;
            if (!function_value || function_value->type != T_func) {
                freeval(function_value);
                error = "thread payload field default is not callable";
                return false;
            }
            const func_value_t *function =
                (const func_value_t *)function_value;
            field.default_value = function->def;
            field.has_default = true;
            freeval(function_value);
            return true;
        };
        if (structure) {
            for (const thread_transfer_type_field &field : type.fields) {
                for (struct field_def &declared : structure->fields) {
                    if (declared.name == field.name) {
                        if (!attach_default(declared, field))
                            return false;
                        break;
                    }
                }
            }
        } else {
            for (const thread_transfer_type_variant &variant : type.variants) {
                for (struct variant_def &declared : enumeration->variants) {
                    if (declared.name != variant.name)
                        continue;
                    for (const thread_transfer_type_field &field :
                         variant.fields) {
                        for (struct field_def &declared_field :
                             declared.fields) {
                            if (declared_field.name == field.name) {
                                if (!attach_default(declared_field, field))
                                    return false;
                                break;
                            }
                        }
                    }
                    break;
                }
            }
        }
    }
    return true;
}

static thread_local bool cache_clearing = false;
static thread_local bool vm_bridge_teardown = false;

void ski_vm_forget_function_code(function_code *code) {
    if (!code || cache_clearing || vm_bridge_teardown)
        return;
    default_cache.erase(code);
    auto it = vm_caches.find(code);
    if (it != vm_caches.end()) {
        release_vm_cache(it->second.get());
        vm_caches.erase(it);
    }
}

void ski_vm_shutdown() {
    if (cache_clearing)
        return;
    cache_clearing = true;
    vm_bridge_teardown = true;
    default_cache.clear();
    for (auto &entry : vm_caches) {
        release_vm_cache(entry.second.get());
    }
    vm_caches.clear();
    cache_clearing = false;
}

struct value_t *ski_vm_eval_statement(struct ast *statement) {
    ensure_vm_host();
    if (statement && statement->nodetype == NODE_INCLUDE)
        return eval(statement);
    if (statement && statement->nodetype == 'K') {
        const struct ast *body = ((const struct package_node *)statement)->body;
        std::vector<const struct ast *> pending;
        pending.push_back(body);
        while (!pending.empty()) {
            const struct ast *node = pending.back();
            pending.pop_back();
            if (!node)
                continue;
            if (node->nodetype == NODE_INCLUDE)
                return eval(statement);
            if (node->nodetype == 'L') {
                pending.push_back(node->l);
                pending.push_back(node->r);
            }
        }
    }
    std::string defer_error;
    int defer_line = 0;
    int defer_column = 0;
    if (!ski_validate_defer_references(statement, defer_error,
                                         &defer_line, &defer_column)) {
        if (defer_line > 0)
            diag_set_location(defer_line, defer_column);
        yyerror("%s", defer_error.c_str());
        return NULL;
    }
    if (!ski_vm_enabled())
        return eval(statement);

    ski_vm_ensure_stats_flags();
    const auto compile_start = std::chrono::steady_clock::now();
    std::string error;
    int errors_before = active_eval_context().runtime_error_count;
    ski::bc::ProtoPtr proto = ski_compile_statement(
        statement, diag_current_package_name(), error);
    if (vm_stats_enabled)
        vm_stats.compile_ns += elapsed_ns(compile_start);
    if (!proto) {
        if (active_eval_context().runtime_error_count != errors_before) {
            /* The compiler already reported a source error.  Falling back
             * would execute part of an invalid statement and can emit a
             * second, less precise diagnostic. */
            if (read_bool_env("SKI_VM_DEBUG", false) && !error.empty())
                std::fprintf(stderr, "[vm] compile error statement: %s\n",
                             error.c_str());
            return NULL;
        }
        if (vm_stats_enabled)
            ++vm_stats.statements_fallback;
        record_fallback_reason(
            error, "statement @" +
                       std::to_string(statement ? statement->line : 0) + ":" +
                       std::to_string(statement ? statement->column : 0));
        if (read_bool_env("SKI_VM_DEBUG", false) && !error.empty())
            std::fprintf(stderr, "[vm] fallback statement: %s\n",
                         error.c_str());
        return eval(statement);
    }
    if (vm_stats_enabled)
        ++vm_stats.statements_compiled;
#ifdef SKI_ENABLE_JIT
    static const bool top_level_jit =
        read_bool_env("SKI_JIT_TOP_LEVEL", true);
    if (top_level_jit && ski::jit::available() &&
        ski::jit::can_compile(*proto, true)) {
        ski::jit::JitCode *code = ski::jit::compile(*proto, true);
        if (code) {
            if (read_bool_env("SKI_JIT_DEBUG", false))
                std::fprintf(stderr, "[jit] top-level\n");
            const auto jit_start = std::chrono::steady_clock::now();
            ski::jit::thread_state ts;
            ts.ctx = &active_eval_context();
            ts.max_depth = ski_vm_max_depth();
            ts.top_level = true;
            value_t *result =
                ski::jit::enter(code, &ts, nullptr, nullptr, 0);
            ski::jit::release(code);
            if (vm_stats_enabled)
                vm_stats.execute_ns += elapsed_ns(jit_start);
            if (active_eval_context().control != EVAL_CONTROL_NONE)
                diag_set_location(0, 0);
            return result;
        }
    }
#endif
    const auto execute_start = std::chrono::steady_clock::now();
    value_t *result = ski_vm_execute_proto(*proto);
    if (vm_stats_enabled)
        vm_stats.execute_ns += elapsed_ns(execute_start);
    if (active_eval_context().control != EVAL_CONTROL_NONE)
        diag_set_location(0, 0);
    return result;
}

bool ski_vm_try_eval_default(const std::shared_ptr<function_def> &def,
                               int index, struct value_t *&out) {
    ensure_vm_host();
    out = NULL;
    if (!def || !def->code || index < 0)
        return false;

    function_code *code = def->code.get();
    auto it = default_cache.find(code);
    if (it == default_cache.end()) {
        if (!ski_vm_enabled())
            return false;
        default_cache_entry entry;
        entry.protos.resize(code->nparams);
        int i = 0;
        for (struct symlist *param = code->sl;
             param && i < code->nparams; param = param->next, ++i) {
            struct ast *default_ast = symlist_default_ast(param);
            if (!param->has_default || !default_ast)
                continue;
            std::string error;
            ski::bc::ProtoPtr proto = ski_compile_default_expression(
                code, default_ast, i, code->package, error);
            if (!proto) {
                if (read_bool_env("SKI_VM_DEBUG", false) &&
                    !error.empty()) {
                    std::fprintf(stderr,
                                 "[vm] fallback default %s[%d]: %s\n",
                                 code->name.c_str(), i, error.c_str());
                }
                continue;
            }
            entry.protos[(size_t)i] = std::move(proto);
            if (!keep_function_ast())
                set_symlist_default_ast(param, NULL);
        }
        it = default_cache.emplace(code, std::move(entry)).first;
    }

    if ((size_t)index >= it->second.protos.size() ||
        !it->second.protos[(size_t)index])
        return false;

    out = ski_vm_execute_proto(*it->second.protos[(size_t)index]);
    return true;
}

ParamPatternResult ski_vm_match_parameter_pattern(
    const std::shared_ptr<function_def> &def, int index,
    struct value_t *value, std::vector<pattern_binding> &bindings) {
    ensure_vm_host();
    if (!def || !def->code || index < 0 || !value)
        return ParamPatternResult::Unsupported;
    if (!ski_vm_enabled())
        return ParamPatternResult::Unsupported;

    function_code *code = def->code.get();
    function_vm_cache &cache = *cache_for(code);
    if (!cache.param_patterns) {
        if (!ski_vm_enabled())
            return ParamPatternResult::Unsupported;
        std::string error;
        std::shared_ptr<const compiled_pattern_set> compiled =
            ski_compile_parameter_patterns(code, code->package, error);
        if (!compiled) {
            std::shared_ptr<compiled_pattern_set> failed =
                std::make_shared<compiled_pattern_set>();
            failed->failed = true;
            cache.param_patterns = failed;
            if (read_bool_env("SKI_VM_DEBUG", false) && !error.empty()) {
                std::fprintf(stderr,
                             "[vm] fallback parameter pattern %s: %s\n",
                             code->name.c_str(), error.c_str());
            }
            return ParamPatternResult::Unsupported;
        }
        cache.param_patterns = compiled;
        if (read_bool_env("SKI_VM_DEBUG", false)) {
            std::fprintf(stderr,
                         "[vm] compiled parameter patterns for %s\n",
                         code->name.empty() ? "<anonymous>"
                                            : code->name.c_str());
        }
        /* Keep the parameter pattern ASTs: the function body proto binds
         * destructuring parameters into slots at frame entry, so it still
         * needs them after this pattern set has been compiled. */
    }

    std::shared_ptr<const compiled_pattern_set> compiled =
        cache.param_patterns;
    if (compiled->failed || !compiled->proto ||
        (size_t)index >= compiled->roots.size())
        return ParamPatternResult::Unsupported;

    uint32_t root = compiled->roots[(size_t)index];
    if (root == UINT32_MAX)
        return ParamPatternResult::Unsupported;

    bool matched = ski_vm_match_pattern_proto(
        *compiled->proto, root, value, bindings);
    return matched ? ParamPatternResult::Matched
                   : ParamPatternResult::NotMatched;
}

static bool prepare_value_methods_inner(
    const struct value_t *value, std::unordered_set<const type_def *> &types,
    std::unordered_set<const void *> &visiting) {
    if (!value)
        return true;
    const struct type_def *def = nullptr;
    if (value->type == T_struct)
        def = ((const struct struct_value_t *)value)->def;
    else if (value->type == T_enum)
        def = ((const struct enum_value_t *)value)->def;
    if (def && types.insert(def).second) {
        for (const std::string &name : structtype_method_names(def)) {
            std::shared_ptr<function_def> method =
                structtype_method(def, name);
            if (!method)
                continue;
            bool prepared = prepare_function_body(method) != nullptr;
            if (!prepared && (name == "dict_hash" || name == "key_eq"))
                return false;
        }
    }

    const void *identity = value_payload(value);
    if (identity && !visiting.insert(identity).second)
        return true;
    bool ok = true;
    for_each_value_child(value, [&](const struct value_t *child) {
        if (ok)
            ok = prepare_value_methods_inner(child, types, visiting);
    });
    return ok;
}

bool ski_vm_prepare_value_methods(const struct value_t *value) {
    std::unordered_set<const type_def *> types;
    std::unordered_set<const void *> visiting;
    return prepare_value_methods_inner(value, types, visiting);
}

bool ski_vm_try_execute_function_body(
    const std::shared_ptr<function_def> &def, struct value_t *&out) {
    ensure_vm_host();
    out = NULL;
    if (!def || !def->code)
        return false;

    function_code *code = def->code.get();
    function_vm_cache *cached = cache_for(code);
    /*
     * Transferred functions carry precompiled bytecode instead of an AST.
     * They must remain executable even when the surrounding worker uses the
     * AST backend, otherwise transferred methods and callbacks fail with
     * "function body is unavailable".
     */
    if (!ski_vm_enabled() && !cached->proto)
        return false;

    ski::bc::ProtoPtr proto = prepare_function_body(def);
    if (!proto)
        return false;

    eval_context &context = active_eval_context();
    int limit = ski_vm_max_depth();
    if (context.vm_call_depth >= limit) {
        yyerror("maximum recursion depth (%d) exceeded", limit);
        out = NULL;
        return true;
    }

    bridge_depth_guard guard(context);
    if (vm_stats_enabled &&
        (uint64_t)context.vm_call_depth > vm_stats.max_depth)
        vm_stats.max_depth = context.vm_call_depth;
    out = ski_vm_execute_proto(*proto, def);
    return true;
}

bool ski_vm_function_had_semantic_error(const function_code *code) {
    if (!code)
        return false;
    function_vm_cache *cache = cache_for(const_cast<function_code *>(code));
    return cache && cache->failure == CompileFailure::Semantic;
}

static void collect_nested_upvalue_names_inner(
    const std::shared_ptr<function_code> &code,
    std::vector<std::string> &names,
    std::unordered_set<const function_code *> &seen) {
    if (!code || !seen.insert(code.get()).second)
        return;
    std::shared_ptr<function_def> def = std::make_shared<function_def>();
    def->code = code;
    ski::bc::ProtoPtr proto = prepare_function_body(def);
    if (!proto)
        return;
    for (const ski::bc::Instr &ins : proto->code) {
        switch ((ski::bc::Op)ins.op) {
            case ski::bc::Op::LoadUpvalue:
            case ski::bc::Op::StoreUpvalue:
            case ski::bc::Op::CompoundUpvalue:
            case ski::bc::Op::IncDecUpvalue:
                if (ins.b < proto->upvalues.size())
                    names.push_back(proto->upvalues[ins.b]);
                break;
            default:
                break;
        }
    }
    for (const ski::bc::IndexDesc &index : proto->index_ops) {
        if (index.base_kind == ski::bc::IndexBaseKind::Upvalue &&
            index.base_index < proto->upvalues.size())
            names.push_back(proto->upvalues[index.base_index]);
    }
    for (const ski::bc::Constant &constant : proto->consts) {
        if (constant.kind == ski::bc::ConstantKind::Function &&
            constant.function)
            collect_nested_upvalue_names_inner(constant.function, names, seen);
    }
}

void ski_vm_collect_nested_upvalue_names(
    const std::shared_ptr<struct function_code> &code,
    std::vector<std::string> &names) {
    std::unordered_set<const function_code *> seen;
    collect_nested_upvalue_names_inner(code, names, seen);
}
