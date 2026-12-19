#include "jit.h"

#include "jit_internal.h"

#include "diagnostics.h"
#include "dict.h"
#include "control_runtime.h"
#include "import_runtime.h"
#include "eval_context.h"
#include "typecheck_types.h"
#include "gc.h"
#include "gc_roots.h"
#include "list_grow.h"
#include "string_grow.h"
#include "builtin_ids.h"
#include "runtime_state.h"
#include "scopestack.h"
#include "structtype.h"
#include "symbol.h"
#include "unicode.h"
#include "value_ops.h"
#include "refvalue.h"
#include "value_runtime.h"
#include "vm_eval.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#define SKI_JIT_SYSV __attribute__((sysv_abi))
#else
#define SKI_JIT_SYSV
#endif

extern "C" SKI_JIT_SYSV void ski_jit_pop_scope(
    ski::jit::thread_state *ts);

namespace import_runtime = ski::import_runtime;

namespace {

using ski::jit::internal::read_bool_env;
using ski::jit::internal::resolve_global_symbol;
using ski::jit::internal::unpack_loc;

} // namespace

extern "C" SKI_JIT_SYSV int ski_jit_check_interrupt() {
    return g_interrupted ? 1 : 0;
}

/*
 * C helpers called from generated code.  They must not throw C++ exceptions
 * across the JIT frame.
 */

extern "C" SKI_JIT_SYSV value_t *ski_jit_null() { return newnull(); }

extern "C" SKI_JIT_SYSV value_t *ski_jit_int(long long value) {
    return newintval(value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_dup(value_t *value) { return dupval(value); }

extern "C" SKI_JIT_SYSV void ski_jit_free(value_t *value) { freeval(value); }

extern "C" SKI_JIT_SYSV value_t *ski_jit_take_inout_self() {
    return inout_take_for_store_back();
}

extern "C" SKI_JIT_SYSV void ski_jit_capture_inout_self(
    function_def *def, value_t *self, value_t *result) {
    if (!self || is_ref_value(self) || !result)
        return;
    if (result->type == T_return || result->type == T_break ||
        result->type == T_continue)
        return;
    if (def && def->out_token)
        inout_token_store(def->out_token, self);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_binary(value_t *left, value_t *right, int op,
                                    int line, int column) {
    diag_set_location(line, column);
    if (!left || !right) {
        freeval(left);
        freeval(right);
        return nullptr;
    }
    value_t *result = apply_binary_value(op, left, right);
    freeval(left);
    freeval(right);
    return result;
}

extern "C" SKI_JIT_SYSV int ski_jit_compare(int op, value_t *left, value_t *right,
                                 int *valid, int line, int column) {
    diag_set_location(line, column);
    if (valid)
        *valid = 0;
    if (!left || !right) {
        freeval(left);
        freeval(right);
        return 0;
    }

    bool result = false;
    if (left->type == T_int && right->type == T_int) {
        const long long x = ((int_value_t *)left)->value;
        const long long y = ((int_value_t *)right)->value;
        const int cmp = x < y ? -1 : (x > y ? 1 : 0);
        switch (op) {
            case 1: result = cmp > 0; break;
            case 2: result = cmp < 0; break;
            case 3: result = cmp != 0; break;
            case 4: result = cmp == 0; break;
            case 5: result = cmp >= 0; break;
            case 6: result = cmp <= 0; break;
            default: break;
        }
        if (valid)
            *valid = 1;
    } else {
        value_t *compared = ski_vm_do_compare(op, left, right);
        if (compared) {
            result = truthy(compared);
            freeval(compared);
            if (valid)
                *valid = 1;
        }
    }

    freeval(left);
    freeval(right);
    return result ? 1 : 0;
}

extern "C" SKI_JIT_SYSV int ski_jit_truthy(value_t *value) {
    int result = truthy(value) ? 1 : 0;
    freeval(value);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_load_slot(value_t *value, int line,
                                        int column) {
    diag_set_location(line, column);
    if (!value) {
        yyerror("symbol not found");
        return nullptr;
    }
    return dupval(value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_define_slot(const ski::bc::SlotDesc *desc,
                                          value_t *value, value_t **dest,
                                          int line, int column) {
    diag_set_location(line, column);
    if (!desc || !dest || !value) {
        freeval(value);
        yyerror("invalid bytecode slot");
        return nullptr;
    }
    if (!validate_type_constraint(&desc->type)) {
        freeval(value);
        return nullptr;
    }
    value = coerce_store_value(&desc->type, *dest, value);
    if (!value)
        return nullptr;
    if (!type_constraint_matches(&desc->type, value)) {
        yyerror("variable %s expects %s, got %s", desc->name.c_str(),
                type_constraint_name(&desc->type), typename_of(value));
        freeval(value);
        return nullptr;
    }
    freeval(*dest);
    *dest = value;
    return newnull();
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_store_slot(const ski::bc::SlotDesc *desc,
                                         value_t *value, value_t **dest,
                                         int line, int column) {
    diag_set_location(line, column);
    if (!desc || !dest || !value) {
        freeval(value);
        yyerror("invalid bytecode slot");
        return nullptr;
    }
    string_refresh_cache(*dest, value);
    if (desc->is_const) {
        yyerror("cannot assign to constant %s", desc->name.c_str());
        freeval(value);
        return nullptr;
    }
    if (!validate_type_constraint(&desc->type)) {
        freeval(value);
        return nullptr;
    }
    value = coerce_store_value(&desc->type, *dest, value);
    if (!value)
        return nullptr;
    if (!type_constraint_matches(&desc->type, value)) {
        yyerror("variable %s expects %s, got %s", desc->name.c_str(),
                type_constraint_name(&desc->type), typename_of(value));
        freeval(value);
        return nullptr;
    }
    freeval(*dest);
    *dest = value;
    return dupval(value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_call_spread(
    const ski::bc::CallDesc *desc, value_t **args, uint32_t argc,
    value_t *callee) {
    std::vector<value_t *> expanded;
    expanded.reserve(argc);
    for (uint32_t i = 0; i < argc; ++i) {
        const bool spread =
            desc && i < desc->spread.size() && desc->spread[i];
        value_t *value = args[i];
        args[i] = nullptr;
        if (!spread) {
            expanded.push_back(value);
            continue;
        }
        if (!value || value->type != T_list) {
            yyerror("spread expects a list, got %s", typename_of(value));
            freeval(value);
            for (value_t *item : expanded)
                freeval(item);
            freeval(callee);
            return nullptr;
        }
        struct list_value_t *list = (struct list_value_t *)value;
        for (value_t *item : list->payload->items)
            expanded.push_back(dupval(item));
        freeval(value);
    }
    if (desc && !desc->type_args.empty()) {
        ski::jit::invoke_typed_fn typed = ski::jit::invoke_typed();
        if (typed) {
            return typed(callee, expanded.data(),
                         (uint32_t)expanded.size(), &desc->type_args);
        }
    }
    ski::jit::invoke_fn fn = ski::jit::invoke();
    if (!fn) {
        for (value_t *item : expanded)
            freeval(item);
        freeval(callee);
        yyerror("JIT call spread is not installed");
        return nullptr;
    }
    return fn(callee, expanded.data(), (uint32_t)expanded.size());
}

extern "C" SKI_JIT_SYSV int ski_jit_switch_check(value_t *subject) {
    if (!subject)
        return 0;
    if (!switch_value_supported(subject)) {
        yyerror("switch does not support %s", typename_of(subject));
        return 0;
    }
    return 1;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_case_match(value_t *subject,
                                                   value_t *values) {
    if (!values || values->type != T_list) {
        yyerror("switch case values must be a list");
        freeval(values);
        return nullptr;
    }
    if (!subject) {
        freeval(values);
        return nullptr;
    }
    struct list_value_t *list = (struct list_value_t *)values;
    for (value_t *item : list->payload->items) {
        if (!switch_value_supported(item)) {
            yyerror("switch does not support %s case value",
                    typename_of(item));
            freeval(values);
            return nullptr;
        }
    }
    bool matched = false;
    for (value_t *item : list->payload->items) {
        if (value_equals(subject, item)) {
            matched = true;
            break;
        }
    }
    freeval(values);
    return newboolval(matched);
}

extern "C" SKI_JIT_SYSV int ski_jit_match_begin(
    const ski::bc::Proto *proto, uint32_t index, value_t *subject) {
    ski::jit::match_op_fn fn = ski::jit::match_op();
    if (!fn) {
        yyerror("match support is not available");
        return -1;
    }
    return fn(proto, static_cast<int>(ski::bc::Op::MatchBegin), index,
              subject, nullptr, 0);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_match_test(
    const ski::bc::Proto *proto, uint32_t index, value_t *subject,
    value_t **values, int flags) {
    ski::jit::match_op_fn fn = ski::jit::match_op();
    if (!fn) {
        freeval(subject);
        yyerror("match support is not available");
        return nullptr;
    }
    const int result =
        fn(proto, static_cast<int>(ski::bc::Op::MatchTest), index, subject,
           values, flags);
    freeval(subject);
    if (result < 0)
        return nullptr;
    return newboolval(result != 0);
}

extern "C" SKI_JIT_SYSV int ski_jit_match_bind(
    const ski::bc::Proto *proto, uint32_t index, value_t *subject,
    value_t **values, int flags) {
    ski::jit::match_op_fn fn = ski::jit::match_op();
    if (!fn) {
        freeval(subject);
        yyerror("match support is not available");
        return -1;
    }
    const int result =
        fn(proto, static_cast<int>(ski::bc::Op::MatchBind), index, subject,
           values, flags);
    freeval(subject);
    return result < 0 ? -1 : 0;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_store_param(
    const ski::bc::Proto *proto, uint32_t index, value_t **dest,
    value_t *value, int is_const, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!dest || !value) {
        freeval(value);
        yyerror("invalid bytecode parameter slot");
        return nullptr;
    }
    if (is_const) {
        yyerror("cannot assign to constant self");
        freeval(value);
        return nullptr;
    }
    const struct type_constraint *type =
        proto && index < proto->param_types.size()
            ? &proto->param_types[index]
            : nullptr;
    if (type) {
        string_refresh_cache(*dest, value);
        if (!validate_type_constraint(type)) {
            freeval(value);
            return nullptr;
        }
        value = coerce_store_value(type, *dest, value);
        if (!value)
            return nullptr;
        if (!type_constraint_matches(type, value)) {
            yyerror("parameter %u expects %s, got %s", index,
                    type_constraint_name(type), typename_of(value));
            freeval(value);
            return nullptr;
        }
    }
    freeval(*dest);
    *dest = value;
    return dupval(value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compound_slot(
    const ski::bc::SlotDesc *desc, value_t *value, value_t **dest,
    int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!desc || !dest || !value || !*dest) {
        freeval(value);
        yyerror("invalid bytecode slot");
        return nullptr;
    }
    if (desc->is_const) {
        yyerror("cannot assign to constant %s", desc->name.c_str());
        freeval(value);
        return nullptr;
    }
    if (op == 'P' &&
        power_rejects_negative_target(&desc->type, desc->name.c_str(), value)) {
        freeval(value);
        return nullptr;
    }
    value_t *result = apply_compound_value(op, *dest, value);
    freeval(value);
    if (!result)
        return nullptr;
    if (!validate_type_constraint(&desc->type)) {
        freeval(result);
        return nullptr;
    }
    result = coerce_store_value(&desc->type, *dest, result);
    if (!result)
        return nullptr;
    if (!type_constraint_matches(&desc->type, result)) {
        yyerror("variable %s expects %s, got %s", desc->name.c_str(),
                type_constraint_name(&desc->type), typename_of(result));
        freeval(result);
        return nullptr;
    }
    freeval(*dest);
    *dest = result;
    return dupval(result);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_incdec_slot(
    const ski::bc::SlotDesc *desc, value_t **dest, int delta, int prefix,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!desc || !dest || !*dest) {
        yyerror("invalid bytecode slot");
        return nullptr;
    }
    if (desc->is_const) {
        yyerror("cannot assign to constant %s", desc->name.c_str());
        return nullptr;
    }
    value_t *result = apply_increment(*dest, delta);
    if (!result)
        return nullptr;
    if (!validate_type_constraint(&desc->type)) {
        freeval(result);
        return nullptr;
    }
    if (!type_constraint_matches(&desc->type, result)) {
        yyerror("variable %s expects %s, got %s", desc->name.c_str(),
                type_constraint_name(&desc->type), typename_of(result));
        freeval(result);
        return nullptr;
    }
    value_t *ret = prefix ? dupval(result) : dupval(*dest);
    freeval(*dest);
    *dest = result;
    return ret;
}

static struct symlist *jit_param_meta(function_def *def, uint32_t index) {
    if (!def || !def->code)
        return nullptr;
    uint32_t current = 0;
    for (struct symlist *sl = def->code->sl; sl; sl = sl->next, ++current)
        if (current == index)
            return sl;
    return nullptr;
}

static const char *jit_param_name(struct symlist *meta) {
    if (meta && meta->sym && meta->sym->name && *meta->sym->name)
        return meta->sym->name;
    return "parameter";
}

static bool jit_check_param_type(struct symlist *meta, value_t *value) {
    if (!meta || !meta->type)
        return true;
    if (!validate_type_constraint(meta->type))
        return false;
    if (type_constraint_matches(meta->type, value))
        return true;
    yyerror("variable %s expects %s, got %s", jit_param_name(meta),
            type_constraint_name(meta->type), typename_of(value));
    return false;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compound_param(
    function_def *def, uint32_t index, value_t *value, value_t **dest,
    int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    struct symlist *meta = jit_param_meta(def, index);
    if (!def || !def->code || !dest || !*dest || !value) {
        freeval(value);
        yyerror("invalid bytecode parameter slot");
        return nullptr;
    }
    if (index == 0 && def->code->is_method) {
        freeval(value);
        yyerror("cannot assign to constant self");
        return nullptr;
    }
    if (op == 'P' && meta && meta->type &&
        power_rejects_negative_target(meta->type, jit_param_name(meta),
                                      value)) {
        freeval(value);
        return nullptr;
    }
    string_refresh_cache(*dest, value);
    value_t *result = apply_compound_value(op, *dest, value);
    freeval(value);
    if (!result)
        return nullptr;
    if (meta && meta->type) {
        if (!validate_type_constraint(meta->type)) {
            freeval(result);
            return nullptr;
        }
        result = coerce_store_value(meta->type, *dest, result);
        if (!result)
            return nullptr;
    }
    if (!jit_check_param_type(meta, result)) {
        freeval(result);
        return nullptr;
    }
    freeval(*dest);
    *dest = result;
    return dupval(result);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_incdec_param(
    function_def *def, uint32_t index, int delta, int prefix,
    value_t **dest, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    struct symlist *meta = jit_param_meta(def, index);
    if (!def || !def->code || !dest || !*dest) {
        yyerror("invalid bytecode parameter slot");
        return nullptr;
    }
    if (index == 0 && def->code->is_method) {
        yyerror("cannot assign to constant self");
        return nullptr;
    }
    value_t *result = apply_increment(*dest, delta);
    if (!result)
        return nullptr;
    if (!jit_check_param_type(meta, result)) {
        freeval(result);
        return nullptr;
    }
    value_t *ret = prefix ? dupval(result) : dupval(*dest);
    freeval(*dest);
    *dest = result;
    return ret;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_slot_binary(value_t *left, value_t *right,
                                          value_t **dest,
                                          const ski::bc::SlotDesc *desc,
                                          int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!left || !right || !dest || !desc) {
        yyerror("symbol not found");
        return nullptr;
    }

    value_t *left_copy = dupval(left);
    value_t *right_copy = dupval(right);
    value_t *result = apply_binary_value(op, left_copy, right_copy);
    freeval(left_copy);
    freeval(right_copy);
    if (!result)
        return nullptr;

    if (desc->is_const) {
        yyerror("cannot assign to constant %s", desc->name.c_str());
        freeval(result);
        return nullptr;
    }
    if (!validate_type_constraint(&desc->type)) {
        freeval(result);
        return nullptr;
    }
    if (!type_constraint_matches(&desc->type, result)) {
        yyerror("variable %s expects %s, got %s", desc->name.c_str(),
                type_constraint_name(&desc->type), typename_of(result));
        freeval(result);
        return nullptr;
    }
    freeval(*dest);
    *dest = result;
    return dupval(result);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_slot_binary_const(
    value_t *left, const value_t *constant, value_t **dest,
    const ski::bc::SlotDesc *desc, int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!left || !dest || !desc) {
        yyerror("symbol not found");
        return nullptr;
    }

    value_t *left_copy = dupval(left);
    value_t *right_copy = constant ? dupval(const_cast<value_t *>(constant))
                                   : newnull();
    value_t *result = apply_binary_value(op, left_copy, right_copy);
    freeval(left_copy);
    freeval(right_copy);
    if (!result)
        return nullptr;

    if (desc->is_const) {
        yyerror("cannot assign to constant %s", desc->name.c_str());
        freeval(result);
        return nullptr;
    }
    if (!validate_type_constraint(&desc->type)) {
        freeval(result);
        return nullptr;
    }
    if (!type_constraint_matches(&desc->type, result)) {
        yyerror("variable %s expects %s, got %s", desc->name.c_str(),
                type_constraint_name(&desc->type), typename_of(result));
        freeval(result);
        return nullptr;
    }
    freeval(*dest);
    *dest = result;
    return dupval(result);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_load_global(const ski::bc::Proto *proto,
                                          uint32_t slot,
                                          uint32_t name_index,
                                          int line, int column) {
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        return nullptr;
    }
    const char *name = proto->consts[name_index].name.c_str();
    symbol *sym = resolve_global_symbol(proto, slot, name_index);
    if (!sym) {
        yyerror("symbol not found %s", name);
        return nullptr;
    }
    if (sym->is_uninitialized) {
        yyerror("parameter %s is used before it is initialized", name);
        return nullptr;
    }
    return dupval(sym->val);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_store_global(const ski::bc::Proto *proto,
                                           uint32_t slot,
                                           uint32_t name_index,
                                           value_t *value, int line,
                                           int column) {
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        freeval(value);
        return nullptr;
    }
    const char *name = proto->consts[name_index].name.c_str();
    symbol *sym = resolve_global_symbol(proto, slot, name_index);
    if (!sym) {
        yyerror("symbol not found %s", name);
        freeval(value);
        return nullptr;
    }
    return assign_symbol_direct(sym, value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_tail_request(
    ski::jit::thread_state *ts, value_t *callee, value_t **args,
    uint32_t argc) {
    if (!ts) {
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        freeval(callee);
        yyerror("JIT tail request without state");
        return nullptr;
    }
    ts->tail_callee = callee;
    ts->tail_args.assign(args, args + argc);
    for (uint32_t i = 0; i < argc; ++i)
        args[i] = nullptr;
    ts->tail_argc = argc;
    ts->tail_pending = true;
    return nullptr;
}

extern "C" SKI_JIT_SYSV size_t ski_jit_push_roots(
    ski::jit::thread_state *ts, value_t **values, uint32_t count) {
    if (!ts || !ts->ctx || !values)
        return SIZE_MAX;
    const size_t mark = gc_roots_push_array(
        ts->ctx->scopes, values, static_cast<size_t>(count));
    /*
     * Package loading keeps freshly built namespaces in C++ locals before
     * they are published; a collection triggered from a JIT prologue could
     * clear their package scopes.  Leave stress collections to the VM while
     * a package is loading.
     */
    if (gc_stress_enabled() && g_package_loading == 0)
        collect_cycles(ts->ctx->scopes);
    return mark;
}

extern "C" SKI_JIT_SYSV void ski_jit_pop_roots(
    ski::jit::thread_state *ts, size_t mark) {
    if (!ts || !ts->ctx || mark == SIZE_MAX)
        return;
    gc_roots_pop(ts->ctx->scopes, mark);
}

extern "C" SKI_JIT_SYSV void ski_jit_gc_safepoint(
    ski::jit::thread_state *ts) {
    if (!ts || !ts->ctx || g_package_loading)
        return;
    gc_safepoint(ts->ctx->scopes);
}

extern "C" SKI_JIT_SYSV int ski_jit_tail_self(ski::jit::thread_state *ts,
                                   function_def *current_def,
                                   value_t *callee, value_t **params,
                                   value_t **args, uint32_t argc) {
    if (!ts || !ts->ctx || !current_def || !current_def->code ||
        !callee || callee->type != T_func || !params || !args)
        return 0;
    struct func_value_t *fv = (struct func_value_t *)callee;
    if (!fv->def || !fv->def->code ||
        fv->def->code.get() != current_def->code.get())
        return 0;
    if (current_def->code->is_method ||
        argc != (uint32_t)current_def->code->nparams)
        return 0;

    int index = 0;
    for (struct symlist *sl = current_def->code->sl; sl;
         sl = sl->next, ++index) {
        if (sl->has_pattern || sl->variadic)
            return 0;
        if (!type_constraint_matches(sl->type, args[(size_t)index]))
            return 0;
    }

    /*
     * A reused frame cannot run defers: refuse the fast path when any scope
     * still has pending deferred work (the generic tail path exits cleanly).
     */
    for (size_t i = ts->frame_defer_mark; i < ts->defer_scopes.size(); ++i) {
        if (!ts->defer_scopes[i].empty())
            return 0;
    }

    while (ts->ctx->scopes.restore_stack.size() > ts->frame_scope_mark)
        ski_jit_pop_scope(ts);
    while (ts->defer_scopes.size() > ts->frame_defer_mark)
        ts->defer_scopes.pop_back();
    for (uint32_t i = 0; i < argc; ++i) {
        freeval(params[i]);
        params[i] = args[i];
        args[i] = nullptr;
    }
    freeval(callee);
    return 1;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_tail_invoke(value_t *callee, value_t **args,
                                          uint32_t argc, int line,
                                          int column) {
    diag_set_location(line, column);
    ski::jit::invoke_fn fn = ski::jit::tail_invoke();
    if (!fn) {
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        freeval(callee);
        yyerror("JIT tail call target is not installed");
        return nullptr;
    }
    value_t *result = fn(callee, args, argc);
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_new_enum(
    const ski::bc::ConstructDesc *desc, value_t **fields) {
    if (!desc || !fields) {
        yyerror("invalid bytecode constructor");
        return nullptr;
    }
    ski::jit::enum_construct_fn fn = ski::jit::enum_construct();
    if (!fn) {
        for (size_t i = 0; i < desc->fields.size(); ++i)
            freeval(fields[i]);
        yyerror("JIT enum construction is not installed");
        return nullptr;
    }
    return fn(*desc, fields);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_new_struct(
    const ski::bc::ConstructDesc *desc, value_t **fields) {
    if (!desc || !fields) {
        yyerror("invalid bytecode constructor");
        return nullptr;
    }
    ski::jit::construct_fn fn = ski::jit::construct();
    if (!fn) {
        for (size_t i = 0; i < desc->fields.size(); ++i)
            freeval(fields[i]);
        yyerror("JIT struct construction is not installed");
        return nullptr;
    }
    return fn(*desc, fields);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_get_field(value_t *container,
                                        const char *name, int line,
                                        int column) {
    diag_set_location(line, column);
    if (!container || !name) {
        freeval(container);
        return nullptr;
    }

    if (container->type == T_struct) {
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (!sv->def) {
            yyerror("invalid struct value");
            freeval(container);
            return nullptr;
        }
        if (!private_member_access_allowed(name,
                                           sv->def->package.c_str())) {
            yyerror("private member %s", name);
            freeval(container);
            return nullptr;
        }
        const int field = structtype_field_index(sv->def, name);
        if (field >= 0 && sv->payload &&
            (size_t)field < sv->payload->fields.size()) {
            value_t *result = dupval(sv->payload->fields[(size_t)field]);
            freeval(container);
            return result;
        }
        std::shared_ptr<function_def> method =
            structtype_method(sv->def, name);
        if (method && !structtype_is_constructor(method.get())) {
            if (structtype_method_self_is_inout(method.get())) {
                yyerror("&self method %s cannot be used as a value", name);
                freeval(container);
                return nullptr;
            }
            value_t *result =
                newmethodval(dupval(container), method);
            freeval(container);
            return result;
        }
        yyerror("field %s not found in %s", name, sv->def->name.c_str());
        freeval(container);
        return nullptr;
    }

    if (container->type == T_enum) {
        struct enum_value_t *ev = (struct enum_value_t *)container;
        if (!ev->def || ev->variant < 0 ||
            (size_t)ev->variant >= ev->def->variants.size()) {
            yyerror("invalid enum value");
            freeval(container);
            return nullptr;
        }
        const struct variant_def &variant =
            ev->def->variants[(size_t)ev->variant];
        if (!private_member_access_allowed(name,
                                           ev->def->package.c_str())) {
            yyerror("private member %s", name);
            freeval(container);
            return nullptr;
        }
        const int field = structtype_variant_field_index(&variant, name);
        if (field >= 0 && ev->payload &&
            (size_t)field < ev->payload->fields.size()) {
            value_t *result = dupval(ev->payload->fields[(size_t)field]);
            freeval(container);
            return result;
        }
        std::shared_ptr<function_def> method =
            structtype_method(ev->def, name);
        if (method && !structtype_is_constructor(method.get())) {
            value_t *result =
                newmethodval(dupval(container), method);
            freeval(container);
            return result;
        }
        yyerror("field %s not found in %s.%s", name,
                ev->def->name.c_str(), variant.name.c_str());
        freeval(container);
        return nullptr;
    }

    struct string_value_t key;
    key.type = T_string;
    key.value = const_cast<char *>(name);
    value_t *result = ski_vm_read_member_value(
        container, (value_t *)&key, true);
    freeval(container);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_neg(value_t *value, int line, int column) {
    diag_set_location(line, column);
    if (!value)
        return nullptr;
    value_t *result = nullptr;
    if (value->type == T_int) {
        result = new_int_checked(
            -(__int128)((struct int_value_t *)value)->value);
    } else if (value->type == T_byte) {
        unsigned int n = ((struct byte_value_t *)value)->value;
        result = newbyteval((unsigned int)(0u - n) & 0xFFu);
    } else if (value->type == T_float) {
        result = newfloatval(-((struct float_value_t *)value)->value);
    } else {
        yyerror("cannot negate %s", typename_of(value));
    }
    freeval(value);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_not(value_t *value, int line, int column) {
    diag_set_location(line, column);
    if (!value)
        return nullptr;
    value_t *result = newboolval(!truthy(value));
    freeval(value);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compare_value(
    int op, value_t *left, value_t *right, int line, int column) {
    diag_set_location(line, column);
    if (!left || !right) {
        freeval(left);
        freeval(right);
        yyerror("symbol not found");
        return nullptr;
    }
    value_t *result = ski_vm_do_compare(op, left, right);
    freeval(left);
    freeval(right);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_bitnot(value_t *value, int line, int column) {
    diag_set_location(line, column);
    if (!value)
        return nullptr;
    value_t *result = nullptr;
    if (value->type == T_byte) {
        unsigned int n = ((struct byte_value_t *)value)->value;
        result = newbyteval((~n) & 0xFFu);
    } else if (value->type != T_int) {
        yyerror("bitwise not expects an int, got %s", typename_of(value));
    } else {
        result = newintval(~((struct int_value_t *)value)->value);
    }
    freeval(value);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compound_global(
    const ski::bc::Proto *proto, uint32_t slot, uint32_t name_index,
    value_t *value, int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        freeval(value);
        return nullptr;
    }
    symbol *sym = resolve_global_symbol(proto, slot, name_index);
    if (!sym) {
        yyerror("symbol not found %s",
                proto->consts[name_index].name.c_str());
        freeval(value);
        return nullptr;
    }
    return compound_symbol_direct(sym, op, value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_incdec_global(
    const ski::bc::Proto *proto, uint32_t slot, uint32_t name_index,
    int delta, int prefix, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        return nullptr;
    }
    symbol *sym = resolve_global_symbol(proto, slot, name_index);
    if (!sym) {
        yyerror("symbol not found %s",
                proto->consts[name_index].name.c_str());
        return nullptr;
    }
    return increment_symbol_direct(sym, delta, prefix != 0);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_get_field_or_enum(
    const ski::bc::FieldOrEnumDesc *desc, int line, int column) {
    diag_set_location(line, column);
    if (!desc) {
        yyerror("invalid field-or-enum descriptor");
        return nullptr;
    }

    struct symbol *base = lookupsym(desc->base.c_str());
    if (base) {
        if (base->is_uninitialized) {
            yyerror("parameter %s is used before it is initialized",
                    desc->base.c_str());
            return nullptr;
        }
        value_t *container = dupval(base->val);
        if (!container)
            return nullptr;
        struct string_value_t key;
        key.type = T_string;
        key.value = const_cast<char *>(desc->field.c_str());
        value_t *result =
            ski_vm_read_member_value(container, (value_t *)&key, true);
        freeval(container);
        return result;
    }

    structtype_lookup_result lookup;
    std::string error;
    structtype_lookup_status status = structtype_lookup_type_fallback(
        desc->source.c_str(), diag_current_source_name().c_str(),
        diag_current_package_name().c_str(), desc->base.c_str(), lookup,
        error);
    if (status == STRUCTTYPE_LOOKUP_FOUND &&
        lookup.kind == STRUCTTYPE_LOOKUP_ENUM && lookup.enumeration) {
        ski::jit::build_enum_fn build = ski::jit::build_enum();
        if (!build) {
            yyerror("enum construction is not installed");
            return nullptr;
        }
        std::vector<std::pair<std::string, value_t *>> fields;
        std::vector<bool> spread;
        const std::vector<std::shared_ptr<const struct type_constraint>>
            type_args;
        return build(lookup.enumeration->source.c_str(),
                     lookup.enumeration->name.c_str(), desc->field.c_str(),
                     fields, spread, type_args);
    }
    if (status == STRUCTTYPE_LOOKUP_FOUND &&
        lookup.kind == STRUCTTYPE_LOOKUP_STRUCT &&
        desc->field == "new" && lookup.structure) {
        value_t *constructor =
            structtype_constructor_value(lookup.structure);
        if (!constructor) {
            yyerror("type %s has no constructor", desc->base.c_str());
            return nullptr;
        }
        return constructor;
    }
    if (status == STRUCTTYPE_LOOKUP_AMBIGUOUS ||
        status == STRUCTTYPE_LOOKUP_NOT_VISIBLE ||
        status == STRUCTTYPE_LOOKUP_ERROR) {
        yyerror("%s", error.c_str());
    } else {
        yyerror("symbol not found %s", desc->base.c_str());
    }
    return nullptr;
}

extern "C" SKI_JIT_SYSV void ski_jit_fail(value_t *value,
                                              uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!value) {
        yyerror("fail value is missing");
        return;
    }
    ski_vm_eval_raise(value);
}

extern "C" SKI_JIT_SYSV void ski_jit_runtime_error(
    const char *message, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    yyerror("%s", message ? message : "runtime error");
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_load_name(const ski::bc::Proto *proto,
                                        uint32_t name_index, int line,
                                        int column) {
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        return nullptr;
    }
    const char *name = proto->consts[name_index].name.c_str();
    symbol *sym = lookupsym(name);
    if (!sym) {
        if (!report_type_name_as_value(
                diag_current_package_name().c_str(), name))
            yyerror("symbol not found %s", name);
        return nullptr;
    }
    if (sym->is_uninitialized) {
        yyerror("parameter %s is used before it is initialized", name);
        return nullptr;
    }
    return dupval(sym->val);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_store_name(const ski::bc::Proto *proto,
                                         uint32_t name_index,
                                         value_t *value, int line,
                                         int column) {
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        freeval(value);
        return nullptr;
    }
    return assign_symbol_value(proto->consts[name_index].name.c_str(), value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compound_name(
    const ski::bc::Proto *proto, uint32_t name_index, value_t *value,
    int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size() || !value) {
        freeval(value);
        yyerror("invalid bytecode constant");
        return nullptr;
    }
    const char *name = proto->consts[name_index].name.c_str();
    symbol *sym = lookupsym(name);
    if (!sym) {
        if (!report_type_name_as_value(
                diag_current_package_name().c_str(), name))
            yyerror("symbol not found %s", name);
        freeval(value);
        return nullptr;
    }
    return compound_symbol_direct(sym, op, value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_incdec_name(
    const ski::bc::Proto *proto, uint32_t name_index, int delta, int prefix,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        return nullptr;
    }
    const char *name = proto->consts[name_index].name.c_str();
    symbol *sym = lookupsym(name);
    if (!sym) {
        if (!report_type_name_as_value(
                diag_current_package_name().c_str(), name))
            yyerror("symbol not found %s", name);
        return nullptr;
    }
    return increment_symbol_direct(sym, delta, prefix != 0);
}

extern "C" SKI_JIT_SYSV int ski_jit_check_redefine(
    const ski::bc::Proto *proto, uint32_t name_index, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || name_index >= proto->consts.size()) {
        yyerror("invalid bytecode constant");
        return 0;
    }
    const char *name = proto->consts[name_index].name.c_str();
    if (isrepeated(name)) {
        yyerror("symbol repeated %s", name ? name : "");
        return 0;
    }
    return 1;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_define_name(
    const ski::bc::Proto *proto, uint32_t decl_index, value_t *value,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || decl_index >= proto->decls.size() || !value) {
        freeval(value);
        yyerror("invalid bytecode declaration");
        return nullptr;
    }
    const ski::bc::DeclDesc &decl = proto->decls[decl_index];
    if (isrepeated(decl.name.c_str())) {
        yyerror("symbol repeated %s", decl.name.c_str());
        freeval(value);
        return nullptr;
    }
    if (!validate_type_constraint(&decl.type)) {
        freeval(value);
        return nullptr;
    }
    value = coerce_store_value(&decl.type, NULL, value);
    if (!value)
        return nullptr;
    if (!type_constraint_matches(&decl.type, value)) {
        yyerror("variable %s expects %s, got %s", decl.name.c_str(),
                type_constraint_name(&decl.type), typename_of(value));
        freeval(value);
        return nullptr;
    }
    symbol *sym = newsym(decl.name.c_str());
    sym->val = value;
    type_constraint_assign(&sym->type, &decl.type);
    if (decl.type.kind == TYPE_ANY)
        type_constraint_set_from_ref(&sym->type, value);
    sym->exported = decl.exported;
    sym->is_const = decl.is_const;
    savesym(sym);
    return newnull();
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_load_upvalue(
    function_def *def, uint32_t index, int line, int column) {
    diag_set_location(line, column);
    upvalue_cell *cell =
        def && index < def->upvalues.size() ? def->upvalues[index].get()
                                            : nullptr;
    if (!cell) {
        yyerror("invalid bytecode upvalue");
        return nullptr;
    }
    value_t *value = upvalue_load(cell);
    if (!value) {
        yyerror("invalid bytecode upvalue");
        return nullptr;
    }
    return value;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_store_upvalue(
    function_def *def, uint32_t index, value_t *value, int line,
    int column) {
    diag_set_location(line, column);
    upvalue_cell *cell =
        def && index < def->upvalues.size() ? def->upvalues[index].get()
                                            : nullptr;
    if (!cell) {
        freeval(value);
        yyerror("invalid bytecode upvalue");
        return nullptr;
    }
    return upvalue_store(cell, value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compound_upvalue(
    function_def *def, uint32_t index, int op, value_t *value, int line,
    int column) {
    diag_set_location(line, column);
    upvalue_cell *cell =
        def && index < def->upvalues.size() ? def->upvalues[index].get()
                                            : nullptr;
    if (!cell) {
        freeval(value);
        yyerror("invalid bytecode upvalue");
        return nullptr;
    }
    return upvalue_compound(cell, op, value);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_incdec_upvalue(
    function_def *def, uint32_t index, int delta, int prefix, int line,
    int column) {
    diag_set_location(line, column);
    upvalue_cell *cell =
        def && index < def->upvalues.size() ? def->upvalues[index].get()
                                            : nullptr;
    if (!cell) {
        yyerror("invalid bytecode upvalue");
        return nullptr;
    }
    return upvalue_incdec(cell, delta, prefix != 0);
}

extern "C" SKI_JIT_SYSV size_t ski_jit_push_cell_mark(
    ski::jit::thread_state *ts) {
    return ts ? ts->open_cells.size() : SIZE_MAX;
}

extern "C" SKI_JIT_SYSV void ski_jit_close_cells(
    ski::jit::thread_state *ts, size_t mark) {
    if (!ts || mark == SIZE_MAX || mark > ts->open_cells.size())
        return;
    for (size_t i = ts->open_cells.size(); i > mark; --i)
        close_upvalue_cell(*ts->open_cells[i - 1]);
    ts->open_cells.resize(mark);
}
extern "C" SKI_JIT_SYSV void ski_jit_push_frame_scope(
    function_def *def) {
    ski_vm_eval_push_closure_scope(def ? def->closure : nullptr);
}

namespace {

std::shared_ptr<upvalue_cell> jit_open_cell(
    ski::jit::thread_state *ts, value_t **storage,
    const struct type_constraint *type, const std::string &name, bool is_const) {
    if (ts) {
        for (const auto &cell : ts->open_cells)
            if (cell->slot == storage)
                return cell;
    }
    std::shared_ptr<upvalue_cell> cell = std::make_shared<upvalue_cell>();
    cell->slot = storage;
    cell->type = type;
    cell->owner = &active_scope_context();
    cell->name = name;
    cell->is_const = is_const;
    if (ts)
        ts->open_cells.push_back(cell);
    return cell;
}

const struct type_constraint *jit_param_type(function_def *def, uint32_t index) {
    if (!def || !def->code)
        return nullptr;
    uint32_t current = 0;
    for (struct symlist *sl = def->code->sl; sl; sl = sl->next, ++current) {
        if (current == index)
            return sl->type;
    }
    return nullptr;
}

std::shared_ptr<upvalue_cell> jit_capture_slot(
    ski::jit::thread_state *ts, function_def *def,
    const ski::bc::Proto *proto, value_t **frame_values,
    uint32_t slot, const std::string &name) {
    (void)def;
    if (!proto || slot >= proto->slots.size())
        return nullptr;
    const ski::bc::SlotDesc &desc = proto->slots[slot];
    return jit_open_cell(ts, &frame_values[proto->nparams + slot],
                         &desc.type, name, desc.is_const);
}

std::shared_ptr<upvalue_cell> jit_capture_upvalue(
    ski::jit::thread_state *ts, function_def *def,
    const ski::bc::Proto *proto, value_t **frame_values,
    const std::string &name) {
    for (uint32_t i = 0; i < proto->param_names.size(); ++i) {
        if (proto->param_names[i] != name)
            continue;
        return jit_open_cell(ts, &frame_values[i],
                             jit_param_type(def, i), name, false);
    }
    for (uint32_t i = 0; i < proto->slots.size(); ++i) {
        const ski::bc::SlotDesc &slot = proto->slots[i];
        if (slot.name != name)
            continue;
        return jit_open_cell(ts, &frame_values[proto->nparams + i],
                             &slot.type, name, slot.is_const);
    }
    /*
     * Name-based locals live in this function's block scopes.  Walk only up
     * to the function boundary: the closure parent belongs to another
     * function, and inherited captures are resolved below through
     * `def->upvalues`.
     */
    for (scope_t *s = active_scope_context().current.get(); s;
         s = s->parent.get()) {
        if (s->is_global)
            break;
        if (struct symbol *local = s->syms.find(std::string_view(name)))
            return jit_open_cell(ts, &local->val, &local->type, name,
                                 local->is_const);
        if (s->is_function)
            break;
    }
    if (def) {
        for (size_t i = 0; i < proto->upvalues.size() &&
                           i < def->upvalues.size();
             ++i) {
            if (proto->upvalues[i] == name)
                return def->upvalues[i];
        }
    }
    /* The VM stores a null cell for names that cannot be captured; leave
     * the runtime error to the first LOAD_UPVALUE, matching its behavior. */
    return nullptr;
}

} // namespace

extern "C" SKI_JIT_SYSV value_t *ski_jit_closure(
    ski::jit::thread_state *ts, function_def *def,
    const ski::bc::Proto *proto, uint32_t const_index,
    value_t **frame_values, uint64_t loc) {
    int line = 0;
    int column = 0;
    ski::jit::internal::unpack_loc(loc, line, column);
    diag_set_location(line, column);
    if (!proto || const_index >= proto->consts.size() || !frame_values) {
        yyerror("invalid bytecode function");
        return nullptr;
    }
    const ski::bc::Constant &constant = proto->consts[const_index];
    if (constant.kind != ski::bc::ConstantKind::Function ||
        !constant.function) {
        yyerror("invalid bytecode function");
        return nullptr;
    }
    if (!validate_function_params(constant.function->name.c_str(),
                                  constant.function->sl))
        return nullptr;
    std::shared_ptr<scope_t> closure = current_scope();
    if (closure && closure->is_global)
        closure.reset();
    std::vector<std::shared_ptr<upvalue_cell>> upvalues;
    upvalues.reserve(constant.function->upvalues.size());
    for (std::size_t i = 0; i < constant.function->upvalues.size(); ++i) {
        const std::string &name = constant.function->upvalues[i];
        const uint32_t slot =
            i < constant.function->upvalue_slots.size()
                ? constant.function->upvalue_slots[i]
                : UINT32_MAX;
        if (slot != UINT32_MAX) {
            upvalues.push_back(
                jit_capture_slot(ts, def, proto, frame_values, slot, name));
        } else {
            upvalues.push_back(
                jit_capture_upvalue(ts, def, proto, frame_values, name));
        }
    }
    value_t *result =
        newfuncval(constant.function, closure, std::move(upvalues));
    type_env_capture(((struct func_value_t *)result)->def.get());
    return result;
}

extern "C" SKI_JIT_SYSV void ski_jit_push_scope() { ski_vm_eval_pushscope(); }

extern "C" SKI_JIT_SYSV void ski_jit_frame_scope_pushed(
    ski::jit::thread_state *ts) {
    if (ts && ts->ctx)
        ts->frame_scope_mark = ts->ctx->scopes.restore_stack.size();
}

namespace {

int jit_handler_index(ski::jit::thread_state *ts, size_t mark, int kind) {
    if (!ts)
        return -1;
    for (size_t i = ts->handlers.size(); i > mark; --i) {
        if (ts->handlers[i - 1].kind == kind)
            return static_cast<int>(i - 1);
    }
    return -1;
}

value_t *jit_end_handler_capture(ski::jit::thread_state::handler_state &h) {
    if (!h.capture)
        return nullptr;
    h.capture = false;
    eval_capture_result result = ski_vm_eval_capture_end(h.snapshot);
    return result.error;
}

} // namespace

extern "C" SKI_JIT_SYSV size_t ski_jit_push_handler_mark(
    ski::jit::thread_state *ts) {
    if (!ts)
        return SIZE_MAX;
    ts->frame_handler_mark = ts->handlers.size();
    return ts->frame_handler_mark;
}

extern "C" SKI_JIT_SYSV void ski_jit_discard_handlers(
    ski::jit::thread_state *ts, size_t mark) {
    if (!ts || mark > ts->handlers.size())
        return;
    while (ts->handlers.size() > mark) {
        value_t *error = jit_end_handler_capture(ts->handlers.back());
        freeval(error);
        ts->handlers.pop_back();
    }
}

extern "C" SKI_JIT_SYSV int ski_jit_push_handler(
    ski::jit::thread_state *ts, int kind, int32_t target,
    int32_t stack_depth, int flags, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!ts || !ts->ctx) {
        yyerror("handler state is not installed");
        return 0;
    }
    ski::jit::thread_state::handler_state handler;
    handler.kind = kind;
    handler.target = target;
    handler.stack_depth = stack_depth;
    handler.scope_depth = ts->ctx->scopes.restore_stack.size();
    if (kind == 1 && (flags & 1) != 0 && handler.scope_depth > 0)
        --handler.scope_depth;
    handler.body_depth = ts->handler_body_depth;
    handler.eval_handler_depth = ts->ctx->handler_depth;
    handler.capture = kind == 0 && (flags & 1) != 0;
    if (handler.capture)
        ski_vm_eval_capture_begin(handler.snapshot);
    ts->handlers.push_back(std::move(handler));
    return 1;
}

extern "C" SKI_JIT_SYSV int ski_jit_control_needs_unwind(
    ski::jit::thread_state *ts) {
    if (!ts || !ts->ctx)
        return 0;
    const enum eval_control_kind control = ts->ctx->control;
    return control == EVAL_CONTROL_FAIL ||
                   control == EVAL_CONTROL_RECOVER
               ? 1
               : 0;
}

extern "C" SKI_JIT_SYSV void ski_jit_pop_handler(
    ski::jit::thread_state *ts, size_t mark) {
    if (!ts || ts->handlers.size() <= mark) {
        yyerror("internal bytecode handler underflow");
        return;
    }
    value_t *error = jit_end_handler_capture(ts->handlers.back());
    freeval(error);
    ts->handlers.pop_back();
}

extern "C" SKI_JIT_SYSV void ski_jit_pop_handlers(
    ski::jit::thread_state *ts, size_t target, int body_depth) {
    if (!ts)
        return;
    if (ts->handlers.size() < target) {
        yyerror("internal bytecode handler underflow");
        return;
    }
    while (ts->handlers.size() > target) {
        value_t *error = jit_end_handler_capture(ts->handlers.back());
        freeval(error);
        ts->handlers.pop_back();
    }
    ts->handler_body_depth = body_depth;
    if (ts->ctx)
        ts->ctx->handler_depth = ts->saved_handler_depth + body_depth;
}

extern "C" SKI_JIT_SYSV void ski_jit_enter_handler_body(
    ski::jit::thread_state *ts) {
    if (!ts || !ts->ctx)
        return;
    ++ts->handler_body_depth;
    ++ts->ctx->handler_depth;
}

extern "C" SKI_JIT_SYSV void ski_jit_leave_handler_body(
    ski::jit::thread_state *ts) {
    if (!ts || !ts->ctx)
        return;
    if (ts->handler_body_depth > 0)
        --ts->handler_body_depth;
    if (ts->ctx->handler_depth > ts->saved_handler_depth)
        --ts->ctx->handler_depth;
}

extern "C" SKI_JIT_SYSV int ski_jit_check_result(
    ski::jit::thread_state *ts, value_t **slot, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!slot || !*slot) {
        yyerror("internal bytecode stack underflow");
        return -1;
    }
    value_t *value = *slot;
    *slot = nullptr;
    if (value->type != T_result) {
        *slot = value;
        return 0;
    }
    struct result_value_t *result = (struct result_value_t *)value;
    if (result->ok) {
        value_t *inner = dupval(result->value);
        freeval(value);
        *slot = inner ? inner : newnull();
        return 0;
    }
    value_t *error = dupval(result->error);
    freeval(value);
    if (!error)
        error = newerrorval("fail", "");
    set_eval_control(EVAL_CONTROL_FAIL, error);
    (void)ts;
    return 1;
}

extern "C" SKI_JIT_SYSV int ski_jit_bind_name(
    ski::jit::thread_state *ts, value_t *value, value_t **slot,
    const char *name, int is_const, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    (void)ts;
    if (!value) {
        yyerror("symbol not found %s", name ? name : "");
        return 0;
    }
    if (slot) {
        freeval(*slot);
        *slot = value;
        return 1;
    }
    if (!name) {
        yyerror("invalid bytecode name");
        freeval(value);
        return 0;
    }
    if (isrepeated(name)) {
        yyerror("symbol repeated %s", name);
        freeval(value);
        return 0;
    }
    struct symbol *sym = newsym(name);
    sym->val = value;
    sym->is_const = is_const != 0;
    savesym(sym);
    return 1;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_bind_func(
    ski::jit::thread_state *ts, value_t *value,
    const ski::bc::Proto *proto, uint32_t name_index, int exported,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    (void)ts;
    if (!value || !proto || name_index >= proto->consts.size()) {
        freeval(value);
        yyerror("invalid bytecode function binding");
        return nullptr;
    }
    const char *name = proto->consts[name_index].name.c_str();
    if (isrepeated(name)) {
        yyerror("symbol repeated %s", name);
        freeval(value);
        return nullptr;
    }
    struct symbol *sym = newsym(name);
    sym->val = value;
    sym->exported = exported != 0;
    savesym(sym);
    return newnull();
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_bind_type_args(
    value_t *value,
    const std::vector<std::shared_ptr<const struct type_constraint>> *args) {
    if (!value || !args || args->empty())
        return value;
    if (value->type == T_func)
        ((struct func_value_t *)value)->type_args = *args;
    else if (value->type == T_method)
        ((struct method_value_t *)value)->type_args = *args;
    return value;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_import(
    const ski::bc::Proto *proto, uint32_t index, value_t **slots,
    uint32_t slot_index, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!proto || index >= proto->imports.size()) {
        yyerror("invalid bytecode import descriptor");
        return nullptr;
    }
    const ski::bc::ImportDesc &desc = proto->imports[index];
    import_runtime::request request;
    request.path = desc.path;
    request.base = desc.base;
    request.alias = desc.alias;
    for (const ski::bc::ImportSelectionDesc &sel : desc.selections) {
        import_runtime::selection item;
        item.name = sel.name;
        item.alias = sel.alias;
        item.slot = sel.slot == UINT32_MAX
                        ? -1
                        : static_cast<int32_t>(sel.slot);
        request.selections.push_back(std::move(item));
    }

    import_runtime::result resolved;
    if (!import_runtime::prepare(request, ski::jit::import(), resolved))
        return nullptr;
    value_t *import_namespace = resolved.ns;

    if (!resolved.bindings.empty()) {
        bool ok = true;
        for (import_runtime::binding &bound : resolved.bindings) {
            if (bound.slot >= 0 && slots &&
                (size_t)bound.slot < proto->slots.size()) {
                freeval(slots[(size_t)bound.slot]);
                slots[(size_t)bound.slot] = bound.value;
                bound.value = nullptr;
            } else if (isrepeated(bound.name.c_str())) {
                yyerror("import name already exists: %s",
                        bound.name.c_str());
                freeval(bound.value);
                bound.value = nullptr;
                ok = false;
                break;
            } else if (!bound.type_only) {
                struct symbol *sym = newsym(bound.name.c_str());
                sym->val = bound.value;
                bound.value = nullptr;
                savesym(sym);
            } else {
                freeval(bound.value);
                bound.value = nullptr;
            }
        }
        if (!ok) {
            import_runtime::release(resolved);
            diag_mark_script_failure();
            return nullptr;
        }
        import_runtime::register_selection_aliases(resolved);
        import_runtime::release(resolved);
        return newnull();
    }

    const char *name = resolved.package_binding.c_str();
    if (slots && slot_index != UINT32_MAX &&
        slot_index < proto->slots.size()) {
        freeval(slots[slot_index]);
        slots[slot_index] = resolved.ns;
        resolved.ns = nullptr;
    } else if (isrepeated(name)) {
        struct symbol *existing = lookupsym(name);
        bool same_namespace =
            existing && existing->val && resolved.ns &&
            existing->val->type == T_dict && resolved.ns->type == T_dict &&
            ((struct dict_value_t *)existing->val)->payload ==
                ((struct dict_value_t *)resolved.ns)->payload;
        if (!same_namespace) {
            yyerror("import name already exists: %s", name);
            import_runtime::release(resolved);
            return nullptr;
        }
    } else {
        struct symbol *sym = newsym(name);
        sym->val = resolved.ns;
        resolved.ns = nullptr;
        savesym(sym);
    }

    import_runtime::register_package_alias(request, resolved,
                                           import_namespace);
    import_runtime::release(resolved);
    return newnull();
}

extern "C" SKI_JIT_SYSV void ski_jit_recover(
    ski::jit::thread_state *ts, value_t *value, size_t mark,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!value) {
        yyerror("recover value is missing");
        return;
    }
    if (jit_handler_index(ts, mark, 1) < 0) {
        yyerror("recover outside error handler");
        freeval(value);
        return;
    }
    set_eval_control(EVAL_CONTROL_RECOVER, value);}

extern "C" SKI_JIT_SYSV void ski_jit_pass(
    ski::jit::thread_state *ts, value_t *value, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!value) {
        yyerror("pass value is missing");
        return;
    }
    if (!ts || ts->handler_body_depth <= 0) {
        yyerror("pass outside error handler");
        freeval(value);
        return;
    }
    ski_vm_eval_raise(value);
}

extern "C" SKI_JIT_SYSV int64_t ski_jit_unwind(
    ski::jit::thread_state *ts, size_t mark) {
    if (!ts || !ts->ctx)
        return -1;
    eval_context &context = *ts->ctx;
    if (context.control == EVAL_CONTROL_CLOSE)
        return -1;

    int kind = 0;
    if (context.control == EVAL_CONTROL_RECOVER)
        kind = 1;
    else if (context.control != EVAL_CONTROL_NONE &&
             context.control != EVAL_CONTROL_FAIL)
        return -1;

    const int index = jit_handler_index(ts, mark, kind);
    if (index < 0)
        return -1;

    value_t *value = nullptr;
    if (context.control == EVAL_CONTROL_FAIL)
        value = take_eval_control(EVAL_CONTROL_FAIL);
    else if (context.control == EVAL_CONTROL_RECOVER)
        value = take_eval_control(EVAL_CONTROL_RECOVER);

    for (size_t i = ts->handlers.size(); i > (size_t)index + 1; --i) {
        value_t *error = jit_end_handler_capture(ts->handlers[i - 1]);
        freeval(error);
    }
    ski::jit::thread_state::handler_state handler =
        ts->handlers[(size_t)index];
    value_t *captured = jit_end_handler_capture(ts->handlers[(size_t)index]);
    ts->handlers.resize((size_t)index);
    if (!value)
        value = captured;
    else
        freeval(captured);
    if (!value) {
        value = eval_build_error(
            context.has_captured_error ? context.captured_error
                                       : std::string("runtime error"),
            context.captured_source, context.captured_line,
            context.captured_column, context.captured_trace);
    }
    if (!value)
        value = newerrorval("runtime", "runtime error");

    while (context.scopes.restore_stack.size() > handler.scope_depth)
        ski_jit_pop_scope(ts);
    ts->handler_body_depth = handler.body_depth;
    context.handler_depth = handler.eval_handler_depth;
    ts->unwind_value = value;
    return handler.target;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_take_unwind_value(
    ski::jit::thread_state *ts) {
    if (!ts)
        return nullptr;
    value_t *value = ts->unwind_value;
    ts->unwind_value = nullptr;
    return value;
}

extern "C" SKI_JIT_SYSV void ski_jit_clear_slot(
    ski::jit::thread_state *ts, value_t **slot) {
    if (!slot)
        return;
    if (ts) {
        for (auto it = ts->open_cells.begin(); it != ts->open_cells.end();) {
            auto &cell = *it;
            if (cell && cell->slot == slot) {
                close_upvalue_cell(*cell);
                it = ts->open_cells.erase(it);
            } else {
                ++it;
            }
        }
    }
    freeval(*slot);
    *slot = nullptr;
}

extern "C" SKI_JIT_SYSV void ski_jit_drop_slots(value_t **slots,
                                                    uint32_t count) {
    if (!slots)
        return;
    for (uint32_t i = 0; i < count; ++i) {
        freeval(slots[i]);
        slots[i] = nullptr;
    }
}

extern "C" SKI_JIT_SYSV void ski_jit_enter_defer_frame(
    ski::jit::thread_state *ts) {
    if (!ts)
        return;
    ts->frame_defer_mark = ts->defer_scopes.size();
    ts->defer_scopes.emplace_back();
}

extern "C" SKI_JIT_SYSV void ski_jit_push_defer_scope(
    ski::jit::thread_state *ts) {
    if (ts)
        ts->defer_scopes.emplace_back();
}

extern "C" SKI_JIT_SYSV void ski_jit_pop_defer_scope(
    ski::jit::thread_state *ts) {
    if (!ts || ts->defer_scopes.size() <= ts->frame_defer_mark)
        return;
    std::vector<ski::jit::thread_state::defer_record> records =
        std::move(ts->defer_scopes.back());
    ts->defer_scopes.pop_back();
    ski::jit::run_defer_scope_fn run = ski::jit::run_defer_scope();
    if (run)
        run(records);
}

extern "C" SKI_JIT_SYSV int ski_jit_run_frame_defers(
    ski::jit::thread_state *ts) {
    if (!ts || !ts->ctx)
        return 0;
    eval_context &context = *ts->ctx;
    const int errors_before = context.runtime_error_count;
    ski::jit::run_defer_scope_fn run = ski::jit::run_defer_scope();
    while (ts->defer_scopes.size() > ts->frame_defer_mark) {
        std::vector<ski::jit::thread_state::defer_record> records =
            std::move(ts->defer_scopes.back());
        ts->defer_scopes.pop_back();
        if (run)
            run(records);
    }
    return context.runtime_error_count != errors_before ||
                   context.control != EVAL_CONTROL_NONE
               ? 1
               : 0;
}

extern "C" SKI_JIT_SYSV int ski_jit_defer_push(
    ski::jit::thread_state *ts, const ski::bc::Proto *proto,
    uint32_t index, value_t **frame_values, function_def *def,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!ts || !proto || !frame_values || !def ||
        index >= proto->defer_protos.size() || !proto->defer_protos[index] ||
        ts->defer_scopes.empty()) {
        yyerror("invalid bytecode defer descriptor");
        return 0;
    }

    ski::jit::thread_state::defer_record record;
    record.proto = proto->defer_protos[index];
    if (index < proto->defer_captures.size()) {
        for (const ski::bc::DeferCapture &capture :
             proto->defer_captures[index]) {
            std::shared_ptr<upvalue_cell> cell;
            switch (capture.kind) {
                case ski::bc::DeferCaptureKind::Slot: {
                    if (capture.index >= proto->slots.size()) {
                        yyerror("invalid defer slot capture %s",
                                capture.name.c_str());
                        return 0;
                    }
                    const ski::bc::SlotDesc &slot =
                        proto->slots[capture.index];
                    cell = jit_open_cell(
                        ts, &frame_values[proto->nparams + capture.index],
                        &slot.type, capture.name, slot.is_const);
                    break;
                }
                case ski::bc::DeferCaptureKind::Param: {
                    if (capture.index >= proto->nparams) {
                        yyerror("invalid defer parameter capture %s",
                                capture.name.c_str());
                        return 0;
                    }
                    cell = jit_open_cell(
                        ts, &frame_values[capture.index],
                        jit_param_type(def, capture.index), capture.name,
                        false);
                    break;
                }
                case ski::bc::DeferCaptureKind::Upvalue: {
                    if (capture.index >= def->upvalues.size() ||
                        !def->upvalues[capture.index]) {
                        yyerror("upvalue %s is not captured by a frame slot",
                                capture.name.c_str());
                        return 0;
                    }
                    cell = def->upvalues[capture.index];
                    break;
                }
            }
            if (!cell)
                return 0;
            record.upvalues.push_back(std::move(cell));
        }
    }
    ts->defer_scopes.back().push_back(std::move(record));
    return 1;
}

namespace {

constexpr uint64_t jit_iter_active = 1;
constexpr uint64_t jit_iter_generator = 2;

} // namespace

extern "C" SKI_JIT_SYSV value_t *ski_jit_iter_new(
    value_t **slot, uint64_t *state, const ski::bc::IterDesc *desc,
    value_t *iterable, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!slot || !state || !desc || !iterable) {
        freeval(iterable);
        yyerror("invalid bytecode iterator");
        return nullptr;
    }
    freeval(*slot);
    *slot = nullptr;
    state[0] = 0;
    state[1] = 0;
    state[2] = 0;

    if (!unwrap_ref_for_iteration(iterable))
        return nullptr;

    if (iterable->type == T_struct || iterable->type == T_enum) {
        const type_def *def =
            iterable->type == T_struct
                ? static_cast<const type_def *>(
                      ((struct struct_value_t *)iterable)->def)
                : static_cast<const type_def *>(
                      ((struct enum_value_t *)iterable)->def);
        std::shared_ptr<function_def> method;
        if (!def || !structtype_find_iter_method(def, method)) {
            yyerror("type %s does not implement Iterable",
                    def ? def->name.c_str() : "value");
            freeval(iterable);
            return nullptr;
        }
        struct func_value_t function;
        function.type = T_func;
        function.def = method;
        std::vector<value_t *> call_args;
        call_args.push_back(iterable);
        value_t *result = ski_vm_call_value_args(
            (value_t *)&function, std::move(call_args));
        if (!result || g_interrupted) {
            freeval(result);
            return nullptr;
        }
        iterable = result;
    }

    if (ski::jit::generator_test() &&
        ski::jit::generator_test()(iterable)) {
        if (desc->two_vars) {
            yyerror("two-variable for-in requires dict, got generator");
            freeval(iterable);
            return nullptr;
        }
        *slot = iterable;
        state[2] = jit_iter_active | jit_iter_generator;
        return newnull();
    }

    if (iterable->type == T_deque || iterable->type == T_heap ||
        iterable->type == T_set) {
        struct list_value_t *materialized = newlistval();
        std::vector<value_t *> items;
        if (iterable->type == T_deque) {
            deque_items_in_order(
                ((struct deque_value_t *)iterable)->payload.get(), items);
        } else if (iterable->type == T_heap) {
            heap_items_level_order(
                ((struct heap_value_t *)iterable)->payload.get(), items);
        } else {
            set_values_in_order(
                ((struct set_value_t *)iterable)->payload.get(), items);
        }
        materialized->payload->items.reserve(items.size());
        for (value_t *item : items)
            materialized->payload->items.push_back(dupval(item));
        freeval(iterable);
        iterable = (value_t *)materialized;
    }

    size_t count = 0;
    if (iterable->type == T_list) {
        count = ((struct list_value_t *)iterable)->payload->items.size();
    } else if (iterable->type == T_dict) {
        count = ((struct dict_value_t *)iterable)->payload->items.size();
    } else if (iterable->type == T_string) {
        count = string_length((struct string_value_t *)iterable);
    } else if (iterable->type == T_bytes) {
        count = ((struct bytes_value_t *)iterable)->value.size();
    } else {
        yyerror("cannot iterate %s", typename_of(iterable));
        freeval(iterable);
        return nullptr;
    }

    if (desc->two_vars && iterable->type != T_dict) {
        yyerror("two-variable for-in requires dict, got %s",
                typename_of(iterable));
        freeval(iterable);
        return nullptr;
    }
    if (desc->two_vars && desc->key_name == desc->value_name) {
        yyerror("loop variable repeated: %s", desc->key_name.c_str());
        freeval(iterable);
        return nullptr;
    }

    *slot = iterable;
    state[1] = count;
    state[2] = jit_iter_active;
    return newnull();
}

extern "C" SKI_JIT_SYSV int ski_jit_iter_next(
    value_t **slot, uint64_t *state, value_t **dest_key,
    value_t **dest_value, const ski::bc::IterDesc *desc,
    uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!slot || !state || !desc || !dest_key) {
        yyerror("invalid bytecode iterator");
        return -1;
    }
    if (!(state[2] & jit_iter_active) || !*slot)
        return 1;

    if (state[2] & jit_iter_generator) {
        ski::jit::generator_step_fn step = ski::jit::generator_step();
        if (!step) {
            yyerror("generator support is not installed");
            return -1;
        }
        value_t *item = nullptr;
        bool done = false;
        if (!step(*slot, item, done)) {
            freeval(item);
            return -1;
        }
        if (done) {
            freeval(item);
            return 1;
        }
        freeval(*dest_key);
        *dest_key = item;
        ++state[0];
        return 0;
    }

    const size_t index = (size_t)state[0];
    if (index >= (size_t)state[1])
        return 1;

    value_t *item = nullptr;
    value_t *second = nullptr;
    if ((*slot)->type == T_list) {
        item = dupval(((struct list_value_t *)*slot)->payload->items[index]);
    } else if ((*slot)->type == T_dict) {
        struct dict_value_t *dict = (struct dict_value_t *)*slot;
        if (desc->two_vars) {
            item = dupval(dict->payload->items[index].first);
            second = dupval(dict->payload->items[index].second);
        } else {
            struct list_value_t *pair = newtupleval();
            pair->payload->items.push_back(
                dupval(dict->payload->items[index].first));
            pair->payload->items.push_back(
                dupval(dict->payload->items[index].second));
            item = (value_t *)pair;
        }
    } else if ((*slot)->type == T_string) {
        unsigned int codepoint = 0;
        if (!string_codepoint_at((struct string_value_t *)*slot, index,
                                 codepoint)) {
            yyerror("invalid UTF-8 string iteration");
            return -1;
        }
        item = newcharval(codepoint);
    } else if ((*slot)->type == T_bytes) {
        item = newbyteval((unsigned char)((struct bytes_value_t *)*slot)
                              ->value[index]);
    } else {
        yyerror("cannot iterate %s", typename_of(*slot));
        return -1;
    }

    freeval(*dest_key);
    *dest_key = item;
    if (desc->two_vars && dest_value) {
        freeval(*dest_value);
        *dest_value = second;
    } else {
        freeval(second);
    }
    ++state[0];
    return 0;
}

extern "C" SKI_JIT_SYSV void ski_jit_iter_end(value_t **slot,
                                                  uint64_t *state) {
    if (slot) {
        freeval(*slot);
        *slot = nullptr;
    }
    if (state) {
        state[0] = 0;
        state[1] = 0;
        state[2] = 0;
    }
}

extern "C" SKI_JIT_SYSV void ski_jit_pop_scope(
    ski::jit::thread_state *ts) {
    /*
     * A block scope owns the symbols declared inside it.  Close any cells the
     * JIT opened on those values before the scope (and its symbols) is freed,
     * and drop them from open_cells so closed cells do not stay rooted.
     */
    scope_t *scope = topscope();
    if (ts && scope) {
        for (auto it = ts->open_cells.begin(); it != ts->open_cells.end();) {
            auto &cell = *it;
            if (!cell || !cell->slot) {
                ++it;
                continue;
            }
            bool closed = false;
            for (symbol *sym : scope->syms.small) {
                if (sym && cell->slot == &sym->val) {
                    close_upvalue_cell(*cell);
                    closed = true;
                    break;
                }
            }
            if (!closed) {
                for (auto &entry : scope->syms.index) {
                    if (entry.second && cell->slot == &entry.second->val) {
                        close_upvalue_cell(*cell);
                        closed = true;
                        break;
                    }
                }
            }
            if (closed)
                it = ts->open_cells.erase(it);
            else
                ++it;
        }
    }
    ski_vm_eval_popscope();
}

extern "C" SKI_JIT_SYSV int ski_jit_bind_patterns(function_def *def, value_t **values,
                                       uint32_t argc) {
    ski::jit::bind_frame_fn fn = ski::jit::bind_frame();
    if (!fn) {
        yyerror("JIT pattern binder is not installed");
        return 0;
    }
    return fn(def, values, argc);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_new_list(value_t **items,
                                       uint32_t count, uint32_t frozen,
                                       int line, int column) {
    diag_set_location(line, column);
    struct list_value_t *list =
        frozen ? newtupleval() : newlistval();
    for (uint32_t i = 0; i < count; ++i) {
        list->payload->items.push_back(items[i]);
        items[i] = nullptr;
    }
    return (value_t *)list;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_new_dict(value_t **items, uint32_t count,
                                       int line, int column) {
    diag_set_location(line, column);
    struct dict_value_t *dict = newdictval();
    for (uint32_t i = 0; i < count; ++i) {
        value_t *key = items[(size_t)i * 2];
        value_t *value = items[(size_t)i * 2 + 1];
        items[(size_t)i * 2] = nullptr;
        items[(size_t)i * 2 + 1] = nullptr;
        if (!dict_key_allowed(key)) {
            yyerror("%s, got %s", dict_key_error(), typename_of(key));
            freeval(key);
            freeval(value);
            for (uint32_t j = i + 1; j < count; ++j) {
                freeval(items[(size_t)j * 2]);
                freeval(items[(size_t)j * 2 + 1]);
                items[(size_t)j * 2] = nullptr;
                items[(size_t)j * 2 + 1] = nullptr;
            }
            freeval((value_t *)dict);
            return nullptr;
        }
        int found = dict_find_index(dict, key);
        if (found >= 0) {
            freeval(dict->payload->items[(size_t)found].second);
            dict->payload->items[(size_t)found].second = value;
            freeval(key);
        } else {
            dict_append_item(dict, key, value);
        }
    }
    return (value_t *)dict;
}

/*
 * Index read that borrows both operands.  `container` and `index` must stay
 * alive for the duration of the call; the returned value is a new reference.
 */
static value_t *read_index_borrowed(value_t *container, value_t *index,
                                    ski::bc::IndexReadCacheEntry *cache) {
    if (container->type == T_dict && ((dict_value_t *)container)->payload) {
        struct dict_value_t *dict = (struct dict_value_t *)container;
        if (!dict_key_allowed(index)) {
            yyerror("%s, got %s", dict_key_error(), typename_of(index));
            return nullptr;
        }
        const auto &items = dict->payload->items;
        int found = -1;
        if (cache && cache->index >= 0 && cache->size == items.size() &&
            (size_t)cache->index < items.size() &&
            dict_key_equals(items[(size_t)cache->index].first, index)) {
            found = cache->index;
        } else {
            found = dict_find_index(dict, index);
            if (found < 0) {
                yyerror("key not found");
                return nullptr;
            }
            if (cache) {
                cache->size = items.size();
                cache->index = found;
            }
        }
        return dupval(items[(size_t)found].second);
    }
    return ski_vm_read_member_value(container, index, false);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_is_type(
    const ski::bc::Proto *proto, uint32_t index, value_t *value,
    int line, int column) {
    diag_set_location(line, column);
    if (!proto || index >= proto->consts.size() ||
        proto->consts[index].kind != ski::bc::ConstantKind::Type ||
        !proto->consts[index].type) {
        freeval(value);
        yyerror("invalid bytecode type constant");
        return nullptr;
    }
    const type_constraint *type = proto->consts[index].type;
    if (!validate_type_constraint(type)) {
        freeval(value);
        return nullptr;
    }
    struct type_constraint runtime_resolved;
    const type_constraint *effective = ski::typecheck::resolve_runtime_constraint(
        type, runtime_resolved);
    const bool matched =
        type_constraint_matches(effective, value, true);
    freeval(value);
    return newboolval(matched);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_get_index(
    value_t *container, value_t *index, int field, int line, int column) {
    diag_set_location(line, column);
    if (!container || !index) {
        freeval(container);
        freeval(index);
        return nullptr;
    }
    value_t *result = read_member_value(container, index, field != 0);
    freeval(container);
    freeval(index);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_get_index_cached(
    value_t *container, value_t *index,
    ski::bc::IndexReadCacheEntry *cache, int line, int column) {
    diag_set_location(line, column);
    if (!container || !index) {
        freeval(container);
        freeval(index);
        return nullptr;
    }
    value_t *result = read_index_borrowed(container, index, cache);
    freeval(container);
    freeval(index);
    return result;
}

/*
 * Fused `name[key]` read.  The base is resolved directly from its frame or
 * global slot and the key may be borrowed from the proto constants, so
 * neither operand needs a reference-counted copy.
 */
extern "C" SKI_JIT_SYSV value_t *ski_jit_get_index_base_cached(
    const ski::bc::IndexDesc *desc, value_t **base_slot, value_t *key,
    ski::bc::IndexReadCacheEntry *cache, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    const bool owns_key = desc && desc->const_key == UINT32_MAX;
    if (!desc || !key) {
        if (owns_key)
            freeval(key);
        return nullptr;
    }

    using ski::bc::IndexBaseKind;
    value_t *container = nullptr;
    if (desc->base_kind == IndexBaseKind::Slot ||
        desc->base_kind == IndexBaseKind::Param) {
        if (!base_slot || !*base_slot) {
            if (desc->base_kind == IndexBaseKind::Param)
                yyerror("parameter %s is used before it is initialized",
                        desc->base_name.c_str());
            else
                yyerror("symbol not found %s", desc->base_name.c_str());
        } else {
            container = *base_slot;
        }
    } else if (desc->base_kind == IndexBaseKind::Global) {
        symbol *sym = resolve_global_symbol(desc->base_index,
                                            desc->base_name.c_str());
        if (!sym) {
            yyerror("symbol not found %s", desc->base_name.c_str());
        } else if (sym->is_uninitialized) {
            yyerror("parameter %s is used before it is initialized",
                    desc->base_name.c_str());
        } else if (!sym->val) {
            yyerror("symbol not found %s", desc->base_name.c_str());
        } else {
            container = sym->val;
        }
    } else {
        yyerror("invalid bytecode index descriptor");
    }

    if (!container) {
        if (owns_key)
            freeval(key);
        return nullptr;
    }
    value_t *result = read_index_borrowed(container, key, cache);
    if (owns_key)
        freeval(key);
    return result;
}

static void jit_free_indices(value_t **indices, uint32_t count) {
    if (!indices)
        return;
    for (uint32_t i = 0; i < count; ++i) {
        freeval(indices[i]);
        indices[i] = nullptr;
    }
}

struct jit_index_base_state {
    struct symbol view {};
    symbol *base = nullptr;
    upvalue_cell *upvalue = nullptr;
    value_t *upvalue_before = nullptr;
    value_t **base_slot_ptr = nullptr;
};

static symbol *jit_resolve_index_base(const ski::bc::IndexDesc *desc,
                                      value_t **base_slot,
                                      jit_index_base_state &state) {
    using ski::bc::IndexBaseKind;
    if (desc->base_kind == IndexBaseKind::Slot ||
        desc->base_kind == IndexBaseKind::Param) {
        if (!base_slot || !*base_slot) {
            yyerror("symbol not found %s", desc->base_name.c_str());
            return nullptr;
        }
        state.base_slot_ptr = base_slot;
        state.view.name = const_cast<char *>(desc->base_name.c_str());
        state.view.name_len = desc->base_name.size();
        state.view.val = *base_slot;
        state.view.type.kind = TYPE_ANY;
        state.base = &state.view;
        return state.base;
    }
    if (desc->base_kind == IndexBaseKind::Upvalue) {
        function_def *def = reinterpret_cast<function_def *>(base_slot);
        if (!def || desc->base_index >= def->upvalues.size()) {
            yyerror("invalid bytecode upvalue");
            return nullptr;
        }
        state.upvalue = def->upvalues[desc->base_index].get();
        state.view.name = const_cast<char *>(desc->base_name.c_str());
        state.view.name_len = desc->base_name.size();
        state.view.type.kind = TYPE_ANY;
        if (state.upvalue) {
            state.upvalue_before = upvalue_cell_value(state.upvalue);
            state.view.val = state.upvalue_before;
            state.base = &state.view;
            return state.base;
        }
        symbol *sym = lookupsym(desc->base_name.c_str());
        scope_context &scopes = active_scope_context();
        if (!sym || !scopes.global_scope ||
            scopes.global_scope->syms.find(desc->base_name) != sym) {
            yyerror("upvalue %s is not captured by a frame slot",
                    desc->base_name.c_str());
            return nullptr;
        }
        state.base = sym;
        return state.base;
    }
    if (desc->base_kind == IndexBaseKind::Global) {
        state.base = resolve_global_symbol(desc->base_index,
                                           desc->base_name.c_str());
    } else if (desc->base_kind == IndexBaseKind::Name) {
        state.base = lookupsym(desc->base_name.c_str());
    } else {
        yyerror("invalid bytecode index descriptor");
        return nullptr;
    }
    if (!state.base)
        yyerror("symbol not found %s", desc->base_name.c_str());
    return state.base;
}

static void jit_sync_index_base(jit_index_base_state &state) {
    if (state.base != &state.view)
        return;
    if (state.upvalue && state.view.val != state.upvalue_before) {
        if (state.upvalue->slot)
            *state.upvalue->slot = state.view.val;
        else
            state.upvalue->value = state.view.val;
        freeval(state.upvalue_before);
        state.upvalue_before = nullptr;
        state.view.val = nullptr;
    } else if (state.base_slot_ptr &&
               *state.base_slot_ptr != state.view.val) {
        freeval(*state.base_slot_ptr);
        *state.base_slot_ptr = state.view.val;
        state.view.val = nullptr;
    }
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_assign_index(
    const ski::bc::IndexDesc *desc, value_t **indices,
    value_t *value, value_t **base_slot, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!desc || !indices || !value || desc->fields.empty()) {
        freeval(value);
        return nullptr;
    }
    const uint32_t count = static_cast<uint32_t>(desc->fields.size());

    jit_index_base_state state;
    symbol *base = jit_resolve_index_base(desc, base_slot, state);
    if (!base) {
        jit_free_indices(indices, count);
        freeval(value);
        return nullptr;
    }

    /*
     * Common case: one non-field write into a dictionary.  The generic path
     * builds argument vectors and re-resolves the container; do the same
     * checks directly.  `assign_dict_index_fast` consumes the key and value,
     * and generated code clears the matching frame slots.
     */
    if (count == 1 && !desc->fields[0] &&
        (desc->slices.empty() || !desc->slices[0]) && base->val &&
        base->val->type == T_dict) {
        return assign_dict_index_fast(base->val, indices[0], value);
    }

    std::vector<value_t *> args(indices, indices + count);
    value_t *result =
        assign_index_symbol(base, desc->base_name.c_str(), args,
                            desc->fields, desc->slices, value);
    jit_sync_index_base(state);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_compound_index(
    const ski::bc::IndexDesc *desc, value_t **indices, value_t *value,
    value_t **base_slot, int op, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!desc || !indices || !value || desc->fields.empty()) {
        freeval(value);
        return nullptr;
    }
    const uint32_t count = static_cast<uint32_t>(desc->fields.size());

    jit_index_base_state state;
    symbol *base = jit_resolve_index_base(desc, base_slot, state);
    if (!base) {
        jit_free_indices(indices, count);
        freeval(value);
        return nullptr;
    }

    std::vector<value_t *> args(indices, indices + count);
    value_t *result =
        compound_index_symbol(base, desc->base_name.c_str(), op, args,
                              desc->fields, value);
    jit_sync_index_base(state);
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_incdec_index(
    const ski::bc::IndexDesc *desc, value_t **indices, int delta,
    int prefix, value_t **base_slot, uint64_t packed_loc) {
    int line = 0;
    int column = 0;
    unpack_loc(packed_loc, line, column);
    diag_set_location(line, column);
    if (!desc || !indices || desc->fields.empty()) {
        return nullptr;
    }
    const uint32_t count = static_cast<uint32_t>(desc->fields.size());

    jit_index_base_state state;
    symbol *base = jit_resolve_index_base(desc, base_slot, state);
    if (!base) {
        jit_free_indices(indices, count);
        return nullptr;
    }

    std::vector<value_t *> args(indices, indices + count);
    value_t *result =
        increment_index_symbol(base, desc->base_name.c_str(), delta,
                               prefix != 0, args, desc->fields);
    jit_sync_index_base(state);
    return result;
}

extern "C" SKI_JIT_SYSV void ski_jit_set_call_location(int line,
                                                            int column) {
    diag_set_location(line, column);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_invoke(value_t *callee, value_t **args,
                                     uint32_t argc, int line, int column) {
    diag_set_location(line, column);
    ski::jit::invoke_fn fn = ski::jit::invoke();
    if (!fn) {
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        freeval(callee);
        yyerror("JIT call target is not installed");
        return nullptr;
    }
    value_t *result = fn(callee, args, argc);
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_invoke_typed(
    value_t *callee, value_t **args, uint32_t argc, int line, int column,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *type_args) {
    diag_set_location(line, column);
    ski::jit::invoke_typed_fn fn = ski::jit::invoke_typed();
    if (!fn) {
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        freeval(callee);
        yyerror("JIT call target is not installed");
        return nullptr;
    }
    value_t *result = fn(callee, args, argc, type_args);
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_invoke_raw(
    value_t *callee, value_t **args, uint32_t argc, int line, int column) {
    diag_set_location(line, column);
    ski::jit::invoke_fn fn = ski::jit::raw_invoke();
    if (!fn) {
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        freeval(callee);
        yyerror("JIT raw async call target is not installed");
        return nullptr;
    }
    value_t *result = fn(callee, args, argc);
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_invoke_method_cached(
    value_t *receiver, const char *name, value_t **args, uint32_t argc,
    ski::bc::MethodCallCacheEntry *cache,
    ski::jit::thread_state *ts) {
    ski::jit::invoke_method_cached_fn fn =
        ski::jit::invoke_method_cached();
    if (!fn)
        return ski::jit::method_fallback_marker();
    return fn(receiver, name, args, argc, cache, ts);
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_invoke_method(
    value_t *receiver, const char *name, value_t **args, uint32_t argc,
    int line, int column, uint32_t store_back) {
    diag_set_location(line, column);
    if (receiver && name && argc == 0 && std::strcmp(name, "iter") == 0) {
        int builtin_id = builtin_iter_method_id(receiver);
        if (builtin_id >= 0) {
            value_t *builtin = newbuiltinval(builtin_id);
            std::vector<value_t *> call_args;
            call_args.push_back(receiver);
            value_t *result =
                ski_vm_call_value_args(builtin, std::move(call_args));
            freeval(builtin);
            if (g_interrupted) {
                freeval(result);
                return nullptr;
            }
            return result;
        }
    }
    if (receiver && name && argc == 0 &&
        (std::strcmp(name, "length") == 0 ||
         std::strcmp(name, "size") == 0)) {
        int builtin_id = builtin_length_method_id(receiver);
        /* Primitive scalars have no members; route them through B_len so
         * callers get the canonical diagnostic while user-defined `length`
         * methods keep the field path. */
        if (builtin_id < 0 &&
            (receiver->type == T_int || receiver->type == T_float ||
             receiver->type == T_bool || receiver->type == T_null))
            builtin_id = B_len;
        if (builtin_id >= 0) {
            value_t *builtin = newbuiltinval(builtin_id);
            std::vector<value_t *> call_args;
            call_args.push_back(receiver);
            value_t *result =
                ski_vm_call_value_args(builtin, std::move(call_args));
            freeval(builtin);
            if (g_interrupted) {
                freeval(result);
                return nullptr;
            }
            return result;
        }
    }
    value_t *callee = nullptr;
    bool receiver_owned = false;
    if (receiver && name) {
        const char *private_owner = nullptr;
        if (receiver->type == T_struct) {
            const struct struct_value_t *sv =
                (const struct struct_value_t *)receiver;
            if (sv->def)
                private_owner = sv->def->package.c_str();
        } else if (receiver->type == T_enum) {
            const struct enum_value_t *ev =
                (const struct enum_value_t *)receiver;
            if (ev->def)
                private_owner = ev->def->package.c_str();
        }
        if (private_owner &&
            !private_member_access_allowed(name, private_owner)) {
            yyerror("private member %s", name);
            freeval(receiver);
            for (uint32_t i = 0; i < argc; ++i)
                freeval(args[i]);
            return nullptr;
        }
        if (receiver->type == T_struct) {
            struct struct_value_t *sv = (struct struct_value_t *)receiver;
            if (sv->def) {
                std::shared_ptr<function_def> method =
                    structtype_method(sv->def, name);
                if (method && !structtype_is_constructor(method.get())) {
                    /* A value receiver's &self body needs a caller-owned
                     * token so its Return can publish the final receiver for
                     * the StoreBack that follows this call. */
                    if (store_back &&
                        structtype_method_self_is_inout(method.get()) &&
                        !method->code->suppress_inout_capture &&
                        !is_ref_value(receiver)) {
                        method = std::make_shared<function_def>(*method);
                        method->out_token = inout_token_make(true);
                    }
                    callee = newmethodval(receiver, method);
                }
            }
        } else if (receiver->type == T_enum) {
            struct enum_value_t *ev = (struct enum_value_t *)receiver;
            if (ev->def) {
                std::shared_ptr<function_def> method =
                    structtype_method(ev->def, name);
                if (method && !structtype_is_constructor(method.get())) {
                    if (store_back &&
                        structtype_method_self_is_inout(method.get()) &&
                        !method->code->suppress_inout_capture &&
                        !is_ref_value(receiver)) {
                        method = std::make_shared<function_def>(*method);
                        method->out_token = inout_token_make(true);
                    }
                    callee = newmethodval(receiver, method);
                }
            }
        }
        if (!callee) {
            struct string_value_t key;
            key.type = T_string;
            key.value = const_cast<char *>(name);
            callee = ski_vm_read_member_value(receiver,
                                                (struct value_t *)&key,
                                                true);
            /* Keep the receiver alive until the nested call returns: its JIT
             * slot is still rooted while callee runs. */
            if (callee)
                receiver_owned = true;
        }
    }
    if (!callee) {
        freeval(receiver);
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        return nullptr;
    }
    ski::jit::invoke_fn fn = ski::jit::invoke();
    if (!fn) {
        if (receiver_owned)
            freeval(receiver);
        freeval(callee);
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        yyerror("JIT call target is not installed");
        return nullptr;
    }
    value_t *result = fn(callee, args, argc);
    if (receiver_owned)
        freeval(receiver);
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_list_append_self(
    value_t *callee, value_t *list, value_t **args, uint32_t argc,
    int line, int column) {
    diag_set_location(line, column);
    const bool append_builtin =
        callee && callee->type == T_builtin &&
        ((builtin_value_t *)callee)->functype == B_list_append;
    if (append_builtin && list_grow_append(list, args, argc)) {
        freeval(callee);
        value_t *result = dupval(list);
        freeval(list);
        return result;
    }
    std::vector<value_t *> call_args;
    call_args.reserve((size_t)argc + 1);
    call_args.push_back(list);
    for (uint32_t i = 0; i < argc; ++i)
        call_args.push_back(args[i]);
    ski::jit::invoke_fn fn = ski::jit::invoke();
    if (!fn) {
        freeval(callee);
        freeval(list);
        for (uint32_t i = 0; i < argc; ++i)
            freeval(args[i]);
        yyerror("JIT call target is not installed");
        return nullptr;
    }
    value_t *result =
        fn(callee, call_args.data(), (uint32_t)call_args.size());
    if (g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_list_concat_self(
    value_t *left, value_t *right, int line, int column) {
    diag_set_location(line, column);
    if (left && right && left->type == T_list && right->type == T_list &&
        list_grow_concat(left, right)) {
        freeval(right);
        value_t *result = dupval(left);
        freeval(left);
        return result;
    }
    value_t *result = ski_vm_apply_binary_value('+', left, right);
    freeval(left);
    freeval(right);
    if (!result || g_interrupted) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV value_t *ski_jit_string_append_self(
    value_t *left, value_t *right, int line, int column) {
    diag_set_location(line, column);
    if (!left || !right) {
        freeval(left);
        freeval(right);
        return nullptr;
    }
    if (string_append_in_place(left, right, 1)) {
        freeval(right);
        return left;
    }
    const int errors_before = active_eval_context().runtime_error_count;
    value_t *result = ski_vm_apply_binary_value('+', left, right);
    freeval(left);
    freeval(right);
    if (!result || g_interrupted ||
        active_eval_context().runtime_error_count != errors_before) {
        freeval(result);
        return nullptr;
    }
    return result;
}

extern "C" SKI_JIT_SYSV void *ski_jit_direct_target(
    value_t *callee, value_t **args, uint32_t argc,
    ski::jit::thread_state *ts, function_def **def_out) {
    ski::jit::direct_fn fn = ski::jit::direct();
    if (!fn)
        return nullptr;
    return fn(callee, args, argc, ts, def_out);
}

extern "C" SKI_JIT_SYSV int ski_jit_enter(ski::jit::thread_state *ts,
                               function_def *def, value_t **args,
                               uint32_t argc, int64_t *type_env_mark) {
    if (!ts || !ts->ctx)
        return 0;
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *pending_type_args = ts->pending_type_args;
    ts->pending_type_args = nullptr;
    eval_context &context = *ts->ctx;
    ts->tail_pending = false;
    if (!ts->tail_call && context.vm_call_depth >= ts->max_depth) {
        yyerror("maximum recursion depth (%d) exceeded", ts->max_depth);
        return 0;
    }
    if (type_env_mark) {
        *type_env_mark = (int64_t)type_env_depth();
        type_env_push(
            def && def->code && def->code->is_method && argc > 0
                ? args[0]
                : nullptr,
            def && def->code ? def->code.get() : nullptr,
            pending_type_args, def ? &def->type_env : nullptr);
    }

    /*
     * Direct JIT-to-JIT calls reuse the caller's thread_state.  Save the
     * caller's per-call fields so nested enters/leaves form a proper stack.
     */
    ski::jit::thread_state::call_save saved;
    saved.saved_handler_depth = ts->saved_handler_depth;
    saved.handler_body_depth = ts->handler_body_depth;
    saved.scope_mark = ts->scope_mark;
    saved.frame_scope_mark = ts->frame_scope_mark;
    saved.frame_defer_mark = ts->frame_defer_mark;
    saved.saved_package = ts->saved_package;
    saved.saved_source = ts->saved_source;
    saved.entered = ts->entered;
    saved.depth_counted = ts->depth_counted;
    saved.diag_pushed = ts->diag_pushed;
    saved.tail_call = ts->tail_call;
    saved.top_level = ts->top_level;
    saved.package_valid = ts->saved_package_valid;
    saved.source_valid = ts->saved_source_valid;
    saved.private_package = current_private_package;
    saved.frame_handler_mark = ts->frame_handler_mark;
    ts->saves.push_back(std::move(saved));

    current_private_package =
        def && def->code ? &def->code->package : nullptr;
    if (def)
        ts->top_level = false;

    ts->saved_handler_depth = context.handler_depth;
    ts->handler_body_depth = 0;
    ts->scope_mark = context.scopes.restore_stack.size();
    /* Updated by the prologue when the frame pushes its own scope. */
    ts->frame_scope_mark = ts->scope_mark;
    ts->frame_defer_mark = ts->defer_scopes.size();
    ts->saved_package_valid = false;
    ts->saved_source_valid = false;
    ts->entered = true;
    if (!ts->tail_call) {
        ++context.vm_call_depth;
        ts->depth_counted = true;
    } else {
        ts->depth_counted = false;
    }
    context.handler_depth = 0;

    const std::string *caller_source =
        diag_intern_source(diag_current_source_name());
    if (!ts->top_level) {
        if (def && def->code) {
            const std::string &current_package = diag_current_package_name();
            if (!def->code->package.empty() &&
                def->code->package != current_package) {
                ts->saved_package = current_package;
                ts->saved_package_valid = true;
                diag_set_package_name(def->code->package);
            }
            const std::string &current_source = diag_current_source_name();
            if (!def->code->source.empty() &&
                def->code->source != current_source) {
                ts->saved_source = current_source;
                ts->saved_source_valid = true;
                diag_set_source_name(def->code->source);
            }
        }
        const char *name = "<anonymous>";
        int line = g_error_line;
        int column = g_error_column;
        if (def && def->code) {
            if (!def->code->name.empty())
                name = def->code->name.c_str();
            if (line <= 0)
                line = def->code->def_line;
            if (column <= 0)
                column = def->code->def_column;
        }
        if (diag_call_depth() < 64) {
            static const bool debug_enabled =
                read_bool_env("SKI_JIT_DEBUG", false);
            if (debug_enabled)
                std::fprintf(stderr, "[jit] enter %s depth=%d\n", name,
                             diag_call_depth());
            diag_push_call(name, caller_source, line, column);
            ts->diag_pushed = true;
        }
    }
    return 1;
}

extern "C" SKI_JIT_SYSV void ski_jit_type_env_restore(int64_t mark) {
    if (mark < 0)
        return;
    type_env_truncate((std::size_t)mark);
}

/* Validate a frame's result against the declared return type while the
 * frame's type environment is still installed.  Mirrors the checks the VM
 * bridge applies after a top-level JIT call. */
extern "C" SKI_JIT_SYSV void ski_jit_coerce_return(function_def *def,
                                                  value_t **result) {
    if (!def || !def->code || !result || !*result)
        return;
    const std::shared_ptr<const struct type_constraint> &ret =
        def->code->ret_type;
    if (!ret)
        return;
    value_t *value = coerce_return_ref(ret.get(), *result);
    if (!value) {
        *result = nullptr;
        return;
    }
    if (value->type != T_null &&
        (ret->kind == TYPE_BYTE || ret->kind == TYPE_INT ||
         ret->kind == TYPE_CHAR || ret->kind == TYPE_FLOAT ||
         ret->kind == TYPE_VAR)) {
        value = coerce_store_value(ret.get(), nullptr, value);
    }
    *result = value;
}

extern "C" SKI_JIT_SYSV void ski_jit_leave(ski::jit::thread_state *ts) {
    if (!ts || !ts->entered || !ts->ctx)
        return;
    eval_context &context = *ts->ctx;
    while (context.scopes.restore_stack.size() > ts->scope_mark)
        ski_vm_eval_popscope();
    context.handler_depth = ts->saved_handler_depth;
    if (!ts->tail_pending) {
        if (ts->saved_package_valid)
            diag_set_package_name(ts->saved_package);
        if (ts->saved_source_valid)
            diag_set_source_name(ts->saved_source);
    }
    if (ts->depth_counted && context.vm_call_depth > 0)
        --context.vm_call_depth;
    if (!ts->top_level && ts->diag_pushed) {
        static const bool debug_enabled =
            read_bool_env("SKI_JIT_DEBUG", false);
        if (debug_enabled)
            std::fprintf(stderr, "[jit] leave depth=%d tail=%d\n",
                         diag_call_depth(), ts->tail_pending ? 1 : 0);
        if (ts->tail_pending)
            ++ts->retained_diag_frames;
        else
            diag_pop_call();
    }

    if (!ts->saves.empty()) {
        ski::jit::thread_state::call_save saved = std::move(ts->saves.back());
        ts->saves.pop_back();
        ts->saved_handler_depth = saved.saved_handler_depth;
        ts->handler_body_depth = saved.handler_body_depth;
        ts->frame_handler_mark = saved.frame_handler_mark;
        ts->scope_mark = saved.scope_mark;
        ts->frame_scope_mark = saved.frame_scope_mark;
        ts->frame_defer_mark = saved.frame_defer_mark;
        ts->saved_package = std::move(saved.saved_package);
        ts->saved_source = std::move(saved.saved_source);
        ts->entered = saved.entered;
        ts->depth_counted = saved.depth_counted;
        ts->diag_pushed = saved.diag_pushed;
        ts->tail_call = saved.tail_call;
        ts->top_level = saved.top_level;
        ts->saved_package_valid = saved.package_valid;
        ts->saved_source_valid = saved.source_valid;
        current_private_package = saved.private_package;
    } else {
        ts->diag_pushed = false;
        ts->entered = false;
        ts->top_level = false;
        ts->handler_body_depth = 0;
        ts->saved_package_valid = false;
        ts->saved_source_valid = false;
    }
}

extern "C" SKI_JIT_SYSV void ski_jit_cleanup(ski::jit::thread_state *ts,
                                  value_t **values, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        value_t *value = values[i];
        values[i] = nullptr;
        if (!value)
            continue;
        if (value->type == T_int) {
            if (((int_value_t *)value)->interned)
                continue;
        } else if (value->type == T_bool || value->type == T_null) {
            continue;
        }
        freeval(value);
    }
    ski_jit_leave(ts);
}
