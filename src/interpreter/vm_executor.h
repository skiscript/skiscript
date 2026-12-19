#ifndef SKI_VM_EXECUTOR_H
#define SKI_VM_EXECUTOR_H

#include "vm.h"
#include "vm_internal.h"
#include "vm_config.h"
#include "vm_helpers.h"

#include "list_grow.h"
#include "string_grow.h"
#include "bytecode.h"
#include "builtin_ids.h"
#include "control_runtime.h"
#include "diagnostics.h"
#include "dict.h"
#include "eval_context.h"
#include "eval_helpers.h"
#include "fiber.h"
#include "gc.h"
#include "gc_roots.h"
#include "import_runtime.h"
#include "package.h"
#include "pattern.h"
#include "platform.h"
#include "runtime_state.h"
#include "refvalue.h"
#include "scopestack.h"
#include "structeval.h"
#include "structtype.h"
#include "symbol.h"
#include "task.h"
#include "unicode.h"
#include "value_ops.h"
#include "value_runtime.h"
#include "valuetype.h"
#include "vm_eval.h"
#include "vm_frame.h"
#include "vm_gc_roots.h"
#include "vm_slots.h"
#include "vm_state.h"
#include "vm_host.h"
#include "vm_host_calls.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ski {
namespace vm_exec {

namespace import_runtime = ski::import_runtime;


using ski::vm::vm_max_depth;
using ski::vm::vm_param_pool_enabled;
using ski::vm::vm_slot_pool_enabled;
using ski::vm::vm_trace_enabled;
using ski::vm::fiber_launch_host;
using ski::vm::free_stack;
using ski::vm::pattern_dict_string_key_index;
using ski::vm::pattern_fields_have_key;
using ski::vm::pop_scopes_to;
using ski::vm::vm_unwind;

using ski::bc::Constant;
using ski::bc::ConstantKind;
using ski::bc::Instr;
using ski::bc::NameCacheEntry;
using ski::bc::Op;
using ski::bc::Proto;
using ski::bc::ProtoPtr;
using ski::bc::SourceLoc;

struct vm_depth_guard {
    eval_context &context;
    explicit vm_depth_guard(eval_context &ctx) : context(ctx) {
        ++context.vm_call_depth;
    }
    ~vm_depth_guard() { --context.vm_call_depth; }
};

inline const Constant *constant_at(const Proto &proto, uint32_t index) {
    if (index >= proto.consts.size())
        return NULL;
    return &proto.consts[index];
}

inline const char *name_at(const Proto &proto, uint32_t index) {
    const Constant *c = constant_at(proto, index);
    return c ? c->name.c_str() : "";
}

[[noreturn]] inline void throw_unwind(UnwindKind kind, value_t *value) {
    throw vm_unwind{kind, value};
}

value_t *execute_proto(
    const Proto &proto,
    const std::shared_ptr<function_def> &def = nullptr);

/* Verify that a match over `subject` covers every enum variant. */
bool match_exhaustive(const Proto &proto, uint32_t arms_index,
                      value_t *subject);


class Executor {
public:
    explicit Executor(const Proto &proto,
                      std::shared_ptr<function_def> def = nullptr)
        : proto_ptr_(&proto),
          context_(active_eval_context()),
          errors_before_(context_.runtime_error_count),
          scope_mark_(context_.scopes.restore_stack.size()),
          saved_handler_depth_(context_.handler_depth),
          current_def_(std::move(def)) {
        stack_.reserve(64);
        if (proto.uses_names)
            name_cache_.assign(proto.consts.size(), NameCacheSlot{});
        if (proto.uses_defers)
            defer_scopes_.emplace_back();
        if (proto.uses_params) {
            param_symbols_.reserve(proto.param_names.size());
            for (const std::string &name : proto.param_names)
                param_symbols_.push_back(lookupsym(name.c_str()));
        }
        direct_slots_ = !proto.slots.empty() && proto.slots_direct_safe &&
                        vm_slot_pool_enabled();
        if (direct_slots_) {
            slot_values_.assign(proto.slots.size(), NULL);
            slot_const_.assign(proto.slots.size(), 0);
        } else if (proto.uses_slots) {
            slot_symbols_.assign(proto.slots.size(), NULL);
        }
        gc_root_mark_ = gc_roots_push_visitor(
            context_.scopes, this, &Executor::gc_root_visit);
        gc_roots_registered_ = true;
    }

    ~Executor();

    /*
     * Continue keeps dispatching, Abort returns the current error, and
     * Control returns a pending break/continue/return value to the caller.
     */
    enum class OpResult { Continue, Abort, Control };

    /*
     * Handler, defer, and result-control opcodes are cold relative to the
     * arithmetic/name/slot paths.  Keeping them in a separate method makes the
     * main dispatch loop easier to navigate without changing its hot cases.
     */
    OpResult run_handler_defer_op(Op op, const Instr &ins);

    OpResult run_module_op(Op op, const Instr &ins);

    OpResult run_type_decl_op(Op op, const Instr &ins);

    OpResult run_pattern_op(Op op, const Instr &ins);

    /*
     * Yield, fail, pass, and recover only manipulate the operand stack and
     * unwind into an enclosing handler.  They never produce a control value,
     * so they fit the plain Continue/Abort result.
     */
    OpResult run_error_flow_op(Op op, const Instr &ins);

    OpResult run_scope_op(Op op, const Instr &ins, const SourceLoc &loc,
                          value_t *&control_out) {
        switch (op) {
            case Op::PushScope:
                if (!block_scopes_) {
                    ++skipped_scopes_;
                    return OpResult::Continue;
                }
                /*
                 * A fresh scope has no symbols yet, so it cannot shadow
                 * anything.  Cached outer-symbol pointers remain valid
                 * until a declaration in the new scope invalidates them.
                 */
                ski_vm_eval_pushscope();
                if (proto().uses_defers)
                    defer_scopes_.emplace_back();
                return OpResult::Continue;

            case Op::PopScope: {
                if (!block_scopes_ && skipped_scopes_ > 0) {
                    --skipped_scopes_;
                    return OpResult::Continue;
                }
                /* Plain slot/param frames skip their function scope; the
                 * trailing PopScope for that frame is a no-op. */
                if (!frame_scope_pushed_ &&
                    context_.scopes.restore_stack.size() <= scope_mark_)
                    return OpResult::Continue;
                scope_t *scope = topscope();
                bool had_symbols = scope && !scope->syms.small.empty();
                if (proto().uses_defers && !defer_scopes_.empty()) {
                    run_defer_scope(defer_scopes_.back());
                    defer_scopes_.pop_back();
                }
                close_scope_upvalues(scope);
                ski_vm_eval_popscope();
                if (had_symbols)
                    invalidate_name_cache();
                if (context_.control != EVAL_CONTROL_NONE)
                    return OpResult::Abort;
                if (context_.runtime_error_count != errors_before_)
                    return OpResult::Abort;
                return OpResult::Continue;
            }

            case Op::ControlBreak:
            case Op::ControlContinue: {
                const char *label = NULL;
                if (ins.b != UINT32_MAX)
                    label = name_at(proto(), ins.b);
                diag_set_flow_location(
                    loc.line > 0 ? loc.line : 0,
                    loc.column > 0 ? loc.column : 0);
                control_out = op == Op::ControlBreak ? newbreak(label)
                                                     : newcontinue(label);
                return OpResult::Control;
            }

            default:
                return OpResult::Continue;
        }
    }

    OpResult run_index_write_op(Op op, const Instr &ins,
                                value_t *&control_out) {
        if (ins.b >= proto().index_ops.size()) {
            yyerror("invalid bytecode index descriptor");
            return OpResult::Abort;
        }
        const ski::bc::IndexDesc &desc = proto().index_ops[ins.b];
        size_t count = desc.fields.size();
        if (count == 0) {
            yyerror("invalid bytecode index descriptor");
            return OpResult::Abort;
        }
        std::vector<value_t *> indices(count);
        for (size_t i = count; i > 0; --i) {
            value_t *index = pop_checked();
            if (!index) {
                free_args(indices);
                return OpResult::Abort;
            }
            indices[i - 1] = index;
        }

        value_t *result = NULL;
        struct symbol *base = index_base_symbol(desc);
        if (op == Op::IncDecIndex) {
            result = ski_vm_increment_index_symbol(
                base, desc.base_name.c_str(), ins.a ? 1 : -1,
                (ins.flags & 1) != 0, indices, desc.fields);
        } else {
            value_t *value = pop_checked();
            if (!value) {
                free_args(indices);
                return OpResult::Abort;
            }
            if (op == Op::AssignIndex) {
                result = ski_vm_assign_index_symbol(
                    base, desc.base_name.c_str(), indices, desc.fields,
                    desc.slices, value);
            } else {
                result = ski_vm_compound_index_symbol(
                    base, desc.base_name.c_str(), (int)ins.flags, indices,
                    desc.fields, value);
            }
        }
        if (!result)
            return OpResult::Abort;
        if (is_control(result)) {
            control_out = abort_control(result);
            return OpResult::Control;
        }
        push(result);
        return OpResult::Continue;
    }

    OpResult run_switch_op(Op op, const Instr &ins);

    OpResult run_function_op(Op op, const Instr &ins);

    OpResult run_call_spread_op(const Instr &ins,
                                 value_t *&control_out) {
        if (ins.b >= proto().call_descs.size()) {
            yyerror("invalid bytecode call descriptor");
            return OpResult::Abort;
        }
        const ski::bc::CallDesc &desc = proto().call_descs[ins.b];
        size_t count = desc.spread.size();
        std::vector<value_t *> raw(count);
        for (size_t i = count; i > 0; --i) {
            value_t *arg = pop_checked();
            if (!arg) {
                free_args(raw);
                return OpResult::Abort;
            }
            raw[i - 1] = arg;
        }

        std::vector<value_t *> args;
        args.reserve(count);
        bool spread_failed = false;
        for (size_t i = 0; i < count; ++i) {
            value_t *value = raw[i];
            raw[i] = NULL;
            if (!desc.spread[i]) {
                args.push_back(value);
                continue;
            }
            if (!value || value->type != T_list) {
                yyerror("spread expects a list, got %s",
                        typename_of(value));
                freeval(value);
                free_args(args);
                free_args(raw);
                spread_failed = true;
                break;
            }
            struct list_value_t *list = (struct list_value_t *)value;
            for (value_t *item : list->payload->items)
                args.push_back(dupval(item));
            freeval(value);
        }
        if (spread_failed)
            return OpResult::Abort;

        value_t *callee = pop_checked();
        if (!callee) {
            free_args(args);
            free_args(raw);
            return OpResult::Abort;
        }
        value_t *result;
        if (ins.flags & 1) {
            result = fiber_launch_host(callee, std::move(args),
                                       (ins.flags & 2) != 0,
                                       desc.type_args);
        } else if (!desc.type_args.empty() &&
                   ski_vm_host().fn_ski_vm_call_value_args_typed) {
            result = ski_vm_host().fn_ski_vm_call_value_args_typed(
                callee, std::move(args), desc.type_args);
        } else {
            result = ski_vm_call_value_args(callee, std::move(args));
        }
        freeval(callee);
        return finish_call_result(result, control_out);
    }

    /*
     * Shared tails for value-producing opcodes: push a result or report the
     * abort/control outcome.
     */
    OpResult push_result(value_t *result);

    OpResult finish_call_result(value_t *result, value_t *&control_out);

    OpResult run_member_read_op(Op op, const Instr &ins);

    OpResult run_iter_op(Op op, const Instr &ins);

    /*
     * TailCall and Return can either continue the loop (fast frame completed
     * in place) or hand a finished value back to the caller.  Both the
     * abort_control path and fast_frame_return's abort value use the Control
     * result so the caller returns control_out unchanged.
     */
    OpResult run_return_op(Op op, const Instr &ins, value_t *&control_out);

    OpResult run_symbol_op(Op op, const Instr &ins, value_t *&control_out);

    OpResult run_upvalue_op(Op op, const Instr &ins,
                            value_t *&control_out) {
        switch (op) {
            case Op::LoadUpvalue: {
                struct upvalue_cell *cell = upvalue_cell_at(ins.b);
                if (cell) {
                    value_t *value = cell_value(cell);
                    if (!value) {
                        yyerror("invalid bytecode upvalue");
                        return OpResult::Abort;
                    }
                    push(dupval(value));
                    return OpResult::Continue;
                }
                struct symbol *sym = upvalue_fallback_symbol(ins.b);
                if (!sym)
                    return OpResult::Abort;
                if (sym->is_uninitialized) {
                    yyerror("parameter %s is used before it is initialized",
                            sym->name);
                    return OpResult::Abort;
                }
                push(dupval(sym->val));
                return OpResult::Continue;
            }

            case Op::StoreUpvalue: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                struct upvalue_cell *cell = upvalue_cell_at(ins.b);
                value_t *result = NULL;
                if (cell) {
                    value = coerce_store_value(NULL, cell_value(cell), value);
                    if (!value)
                        return OpResult::Abort;
                    result = assign_upvalue_cell(cell, value);
                } else {
                    struct symbol *sym = upvalue_fallback_symbol(ins.b);
                    if (!sym) {
                        freeval(value);
                        return OpResult::Abort;
                    }
                    result = ski_vm_assign_symbol_direct(sym, value);
                }
                if (!result)
                    return OpResult::Abort;
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            case Op::CompoundUpvalue: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                struct upvalue_cell *cell = upvalue_cell_at(ins.b);
                value_t *result = NULL;
                if (cell) {
                    result = compound_upvalue_cell(cell, (int)ins.flags,
                                                   value);
                } else {
                    struct symbol *sym = upvalue_fallback_symbol(ins.b);
                    if (!sym) {
                        freeval(value);
                        return OpResult::Abort;
                    }
                    result = ski_vm_compound_symbol_direct(
                        sym, (int)ins.flags, value);
                }
                if (!result)
                    return OpResult::Abort;
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            case Op::IncDecUpvalue: {
                struct upvalue_cell *cell = upvalue_cell_at(ins.b);
                value_t *result = NULL;
                if (cell) {
                    result = incdec_upvalue_cell(cell, ins.a ? 1 : -1,
                                                 (ins.flags & 1) != 0);
                } else {
                    struct symbol *sym = upvalue_fallback_symbol(ins.b);
                    if (!sym)
                        return OpResult::Abort;
                    result = ski_vm_increment_symbol_direct(
                        sym, ins.a ? 1 : -1, (ins.flags & 1) != 0);
                }
                if (!result)
                    return OpResult::Abort;
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

    OpResult run_param_op(Op op, const Instr &ins,
                          value_t *&control_out) {
        switch (op) {
            case Op::LoadParam: {
                if (direct_params_) {
                    if (ins.b >= param_values_.size()) {
                        yyerror("invalid bytecode parameter slot");
                        return OpResult::Abort;
                    }
                    if (!param_values_[ins.b]) {
                        yyerror("parameter %s is used before it is "
                                "initialized", param_name(ins.b));
                        return OpResult::Abort;
                    }
                    push(dupval(param_values_[ins.b]));
                    return OpResult::Continue;
                }
                if (ins.b >= param_symbols_.size()) {
                    yyerror("invalid bytecode parameter slot");
                    return OpResult::Abort;
                }
                struct symbol *sym = param_symbols_[ins.b];
                if (!sym) {
                    yyerror("symbol not found %s",
                            ins.b < proto().param_names.size()
                                ? proto().param_names[ins.b].c_str()
                                : "");
                    return OpResult::Abort;
                }
                if (sym->is_uninitialized) {
                    yyerror("parameter %s is used before it is "
                            "initialized", sym->name);
                    return OpResult::Abort;
                }
                push(dupval(sym->val));
                return OpResult::Continue;
            }

            case Op::StoreParam: {
                if (direct_params_) {
                    value_t *value = pop_checked();
                    if (!value)
                        return OpResult::Abort;
                    if (direct_param_is_const(ins.b)) {
                        freeval(value);
                        yyerror("cannot assign to constant self");
                        return OpResult::Abort;
                    }
                    value = coerce_store_value(
                        NULL,
                        ins.b < param_values_.size() ? param_values_[ins.b]
                                                     : NULL,
                        value);
                    if (!value)
                        return OpResult::Abort;
                    value_t *result = assign_direct_param(ins.b, value);
                    if (!result)
                        return OpResult::Abort;
                    if (is_control(result)) {
                        control_out = abort_control(result);
                        return OpResult::Control;
                    }
                    push(result);
                    return OpResult::Continue;
                }
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (ins.b >= param_symbols_.size() ||
                    !param_symbols_[ins.b]) {
                    yyerror("invalid bytecode parameter slot");
                    freeval(value);
                    return OpResult::Abort;
                }
                value_t *result =
                    ski_vm_assign_symbol_direct(param_symbols_[ins.b],
                                                  value);
                if (!result)
                    return OpResult::Abort;
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            case Op::CompoundParam: {
                if (direct_params_) {
                    value_t *value = pop_checked();
                    if (!value)
                        return OpResult::Abort;
                    if (direct_param_is_const(ins.b)) {
                        freeval(value);
                        yyerror("cannot assign to constant self");
                        return OpResult::Abort;
                    }
                    value_t *result = compound_direct_param(
                        ins.b, (int)ins.flags, value);
                    if (!result)
                        return OpResult::Abort;
                    if (is_control(result)) {
                        control_out = abort_control(result);
                        return OpResult::Control;
                    }
                    push(result);
                    return OpResult::Continue;
                }
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (ins.b >= param_symbols_.size() ||
                    !param_symbols_[ins.b]) {
                    yyerror("invalid bytecode parameter slot");
                    freeval(value);
                    return OpResult::Abort;
                }
                value_t *result = ski_vm_compound_symbol_direct(
                    param_symbols_[ins.b], (int)ins.flags, value);
                if (!result)
                    return OpResult::Abort;
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            case Op::IncDecParam: {
                if (direct_params_) {
                    if (direct_param_is_const(ins.b)) {
                        yyerror("cannot assign to constant self");
                        return OpResult::Abort;
                    }
                    value_t *result = incdec_direct_param(
                        ins.b, ins.a ? 1 : -1, (ins.flags & 1) != 0);
                    if (!result)
                        return OpResult::Abort;
                    if (is_control(result)) {
                        control_out = abort_control(result);
                        return OpResult::Control;
                    }
                    push(result);
                    return OpResult::Continue;
                }
                if (ins.b >= param_symbols_.size() ||
                    !param_symbols_[ins.b]) {
                    yyerror("invalid bytecode parameter slot");
                    return OpResult::Abort;
                }
                value_t *result = ski_vm_increment_symbol_direct(
                    param_symbols_[ins.b], ins.a ? 1 : -1,
                    (ins.flags & 1) != 0);
                if (!result)
                    return OpResult::Abort;
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

    OpResult run_slot_op(Op op, const Instr &ins, value_t *&control_out);

    /*
     * Self-append opcodes mutate a receiver in place when possible and fall
     * back to the ordinary call/binary paths otherwise.
     */
    OpResult run_self_append_op(Op op, const Instr &ins,
                                value_t *&control_out) {
        switch (op) {
            case Op::ListAppendSelf: {
                if (vm_stats_enabled)
                    ++vm_stats.calls;
                const uint32_t argc = ins.a;
                std::array<value_t *, 8> inline_args;
                std::vector<value_t *> heap_args;
                value_t **args = inline_args.data();
                if (argc > inline_args.size()) {
                    heap_args.resize(argc);
                    args = heap_args.data();
                }
                for (uint32_t i = argc; i > 0; --i) {
                    value_t *arg = pop_checked();
                    if (!arg) {
                        free_args(args, argc);
                        return OpResult::Abort;
                    }
                    args[i - 1] = arg;
                }
                value_t *list = pop_checked();
                value_t *callee = pop_checked();
                if (!list || !callee) {
                    free_args(args, argc);
                    freeval(list);
                    freeval(callee);
                    return OpResult::Abort;
                }
                const bool append_builtin =
                    callee->type == T_builtin &&
                    ((struct builtin_value_t *)callee)->functype ==
                        B_list_append;
                if (append_builtin && list_grow_append(list, args, argc)) {
                    freeval(callee);
                    value_t *result = dupval(list);
                    freeval(list);
                    push(result);
                    return OpResult::Continue;
                }
                std::vector<value_t *> call_args;
                call_args.reserve((size_t)argc + 1);
                call_args.push_back(list);
                for (uint32_t i = 0; i < argc; ++i)
                    call_args.push_back(args[i]);
                FastCallResult fast = try_fast_call(
                    callee, call_args.data(), (uint32_t)call_args.size());
                if (fast == FastCallResult::Pushed) {
                    freeval(callee);
                    if (g_interrupted)
                        return OpResult::Abort;
                    return OpResult::Continue;
                }
                if (fast == FastCallResult::JitFailed) {
                    freeval(callee);
                    return OpResult::Abort;
                }
                if (fast == FastCallResult::Failed) {
                    free_args(call_args.data(),
                              (uint32_t)call_args.size());
                    freeval(callee);
                    return OpResult::Abort;
                }
                value_t *result =
                    ski_vm_call_value_args(callee, std::move(call_args));
                freeval(callee);
                return finish_call_result(result, control_out);
            }

            case Op::ListConcatSelf: {
                value_t *right = pop_checked();
                value_t *left = pop_checked();
                if (!left || !right) {
                    freeval(left);
                    freeval(right);
                    return OpResult::Abort;
                }
                if (list_grow_concat(left, right)) {
                    freeval(right);
                    value_t *result = dupval(left);
                    freeval(left);
                    push(result);
                    return OpResult::Continue;
                }
                const int errors_before_concat =
                    context_.runtime_error_count;
                value_t *result =
                    ski_vm_apply_binary_value('+', left, right);
                freeval(left);
                freeval(right);
                if (!result)
                    return OpResult::Abort;
                if (context_.runtime_error_count != errors_before_concat) {
                    freeval(result);
                    return OpResult::Abort;
                }
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            case Op::StringAppendSelf: {
                value_t *right = pop_checked();
                value_t *left = pop_checked();
                if (!left || !right) {
                    freeval(left);
                    freeval(right);
                    return OpResult::Abort;
                }
                if (string_append_in_place(left, right, 1)) {
                    freeval(right);
                    push(left);
                    return OpResult::Continue;
                }
                const int errors_before_append =
                    context_.runtime_error_count;
                value_t *result =
                    ski_vm_apply_binary_value('+', left, right);
                freeval(left);
                freeval(right);
                if (!result)
                    return OpResult::Abort;
                if (context_.runtime_error_count != errors_before_append) {
                    freeval(result);
                    return OpResult::Abort;
                }
                if (is_control(result)) {
                    control_out = abort_control(result);
                    return OpResult::Control;
                }
                push(result);
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

    /*
     * Direct and method calls share argument marshalling, fast call results,
     * and fallback handling.  Method calls first resolve the receiver method
     * through the member cache.
     */
    OpResult run_call_op(Op op, const Instr &ins, value_t *&control_out);
    /* Writes the just-returned `&self` receiver back to its source place. */
    OpResult run_store_back_op(const Instr &ins, value_t *&control_out,
                               bool from_result = false);
    OpResult run_store_back_place_op(const Instr &ins,
                                     value_t *&control_out,
                                     bool from_result = false);

    /*
     * Stack and container construction opcodes only touch the operand stack,
     * so they never need a control-value channel.
     */
    OpResult run_stack_op(Op op, const Instr &ins);

    OpResult run_declare_op(Op op, const Instr &ins,
                            value_t *&control_out) {
        switch (op) {
            case Op::CheckRedefine: {
                const char *name = name_at(proto(), ins.b);
                if (isrepeated(name)) {
                    yyerror("symbol repeated %s", name ? name : "");
                    return OpResult::Abort;
                }
                return OpResult::Continue;
            }

            case Op::DefineName: {
                if (ins.b >= proto().decls.size()) {
                    yyerror("invalid bytecode declaration");
                    return OpResult::Abort;
                }
                const ski::bc::DeclDesc &def = proto().decls[ins.b];
                value_t *value = NULL;
                if (ins.flags & 1) {
                    value = pop_checked();
                    if (!value)
                        return OpResult::Abort;
                } else {
                    value = ski_vm_default_value_for_type(&def.type);
                    if (!value) {
                        yyerror("variable %s of type %s requires an "
                                "initializer", def.name.c_str(),
                                type_constraint_name(&def.type));
                        return OpResult::Abort;
                    }
                }

                if (is_control(value)) {
                    control_out = abort_control(value);
                    return OpResult::Control;
                }

                if (isrepeated(def.name.c_str())) {
                    yyerror("symbol repeated %s", def.name.c_str());
                    freeval(value);
                    return OpResult::Abort;
                }
                if (!validate_type_constraint(&def.type)) {
                    freeval(value);
                    return OpResult::Abort;
                }
                value = coerce_store_value(&def.type, NULL, value);
                if (!value)
                    return OpResult::Abort;
                if (!type_constraint_matches(&def.type, value)) {
                    yyerror("variable %s expects %s, got %s",
                            def.name.c_str(),
                            type_constraint_name(&def.type),
                            typename_of(value));
                    freeval(value);
                    return OpResult::Abort;
                }

                struct symbol *sym = newsym(def.name.c_str());
                sym->val = value;
                type_constraint_assign(&sym->type, &def.type);
                if (def.type.kind == TYPE_ANY)
                    type_constraint_set_from_ref(&sym->type, value);
                sym->exported = def.exported;
                sym->is_const = def.is_const;
                savesym(sym);
                invalidate_name_cache(def.name.c_str());
                push(newnull());
                return OpResult::Continue;
            }

            case Op::BindName: {
                value_t *value = pop_checked();
                if (!value)
                    return OpResult::Abort;
                if (direct_slots_ && ins.a != UINT16_MAX &&
                    ins.a < slot_values_.size()) {
                    freeval(slot_values_[ins.a]);
                    slot_values_[ins.a] = value;
                    if (ins.a < slot_const_.size())
                        slot_const_[ins.a] = (ins.flags & 1) != 0 ? 1 : 0;
                    return OpResult::Continue;
                }
                const char *name = name_at(proto(), ins.b);
                struct symbol *sym = newsym(name);
                sym->val = value;
                sym->is_const = (ins.flags & 1) != 0;
                savesym(sym);
                if (ins.a != UINT16_MAX && ins.a < slot_symbols_.size())
                    slot_symbols_[ins.a] = sym;
                invalidate_name_cache(name);
                return OpResult::Continue;
            }

            default:
                return OpResult::Continue;
        }
    }

    OpResult run_unary_op(Op op, const Instr &ins);

    /*
     * Jump opcodes mutate pc_ directly, which is fine because they run as
     * Executor members.
     */
    OpResult run_jump_op(Op op, const Instr &ins);

    value_t *run();

private:
    const Proto *proto_ptr_;
    eval_context &context_;
    int errors_before_;
    size_t scope_mark_;
    int saved_handler_depth_;
    std::vector<value_t *> stack_;
    std::vector<NameCacheSlot> name_cache_;
    std::vector<struct symbol *> param_symbols_;
    std::vector<value_t *> param_values_;
    std::vector<struct symbol> param_symbol_views_;
    std::vector<struct symbol *> slot_symbols_;
    std::vector<value_t *> slot_values_;
    std::vector<uint8_t> slot_const_;
    std::vector<struct symbol> slot_symbol_views_;
    std::vector<struct symbol> upvalue_symbol_views_;
    std::vector<std::shared_ptr<struct upvalue_cell>> open_upvalues_;
    std::vector<iterator_state> iterators_;
    std::vector<std::vector<defer_record>> defer_scopes_;
    std::vector<handler_state> handlers_;
    int handler_body_depth_ = 0;
    size_t pc_ = 0;
    size_t frame_stack_base_ = 0;
    size_t diag_frames_ = 0;
    uint64_t name_scope_generation_ = 0;
    std::vector<SavedVmState> saved_states_;
    std::shared_ptr<function_def> current_def_;
    bool param_pool_safe_ = false;
    bool slot_pool_safe_ = false;
    bool direct_params_ = false;
    bool direct_slots_ = false;
    /* True when this frame pushed the function-level closure scope. */
    bool frame_scope_pushed_ = true;
    /* False when block scopes are elided (PushScope/PopScope pair as no-ops). */
    bool block_scopes_ = true;
    int skipped_scopes_ = 0;
    bool gc_roots_registered_ = false;
    size_t gc_root_mark_ = 0;
    std::vector<struct symbol *> param_symbol_pool_;
    std::vector<struct symbol *> slot_symbol_pool_;
    unsigned instruction_count_ = 0;
    unsigned gc_stress_ticks_ = 0;

    /*
     * Fast calls move the caller's bookkeeping vectors into saved_states_.
     * Recycle the callee vectors so repeated calls at the same depth do not
     * allocate name/slot caches from scratch.
     */
    std::vector<std::vector<NameCacheSlot>> name_cache_pool_;
    std::vector<std::vector<struct symbol *>> param_symbols_pool_;
    std::vector<std::vector<value_t *>> param_values_pool_;
    std::vector<std::vector<struct symbol *>> slot_symbols_pool_;
    std::vector<std::vector<value_t *>> slot_values_pool_;

    const Proto &proto() const { return *proto_ptr_; }

    VmFrameView make_frame_view();

    void save_current_state(bool save_package = true, bool save_source = true);

    void restore_state(SavedVmState state);

    void unwind_one_fast_frame();

    void unwind_fast_frames();

    bool proto_can_frame(const Proto &proto);

    enum class FastCallResult {
        Pushed,
        Fallback,
        Failed,
        /* The JIT ran the call and already consumed the argument pointers. */
        JitFailed
    };

    bool fast_call_target(value_t *callee,
                          value_t **args, size_t argc,
                          std::shared_ptr<function_def> &def,
                          ProtoPtr &proto) {
        if (!callee || callee->type != T_func)
            return false;
        struct func_value_t *fv = (struct func_value_t *)callee;
        def = fv->def;
        if (!def || !def->code)
            return false;
        function_code *code = def->code.get();
        if (code->is_generator ||
            code->variadic || code->required_params != code->nparams ||
            (int)argc != code->nparams)
            return false;

        proto = ski_vm_prepare_function_body(def);
        if (!proto || !proto_can_frame(*proto))
            return false;

        int index = 0;
        for (struct symlist *sl = code->sl; sl; sl = sl->next, ++index) {
            if (sl->variadic)
                return false;
            /* Destructuring parameters only run in the fast frame when the
             * compiler bound them into slots at frame entry. */
            if (sl->has_pattern && !proto->param_patterns_bound)
                return false;
            if (!type_constraint_matches(sl->type, args[(size_t)index]))
                return false;
        }
        return true;
    }

    bool has_pattern_params(function_code *code);

    value_t *fast_param_value(uint32_t index);

    /*
     * Fill the slots of destructuring parameters at frame entry.  Mirrors the
     * MatchBind opcode so a VM frame and the AST call path bind identically.
     */
    bool bind_param_patterns(function_code *code);

    static struct symbol *take_pooled_symbol(
        std::vector<struct symbol *> &pool, const char *name) {
        if (!name)
            return NULL;
        const size_t len = std::strlen(name);
        for (size_t i = pool.size(); i > 0; --i) {
            struct symbol *sym = pool[i - 1];
            if (!sym || sym->name_len != len ||
                std::memcmp(sym->name, name, len) != 0)
                continue;
            pool[i - 1] = pool.back();
            pool.pop_back();
            return sym;
        }
        return NULL;
    }

    struct symbol *take_param_symbol(const char *name);

    static void reset_param_symbol(struct symbol *sym,
                                   struct symlist *sl,
                                   value_t *value) {
        sym->val = value;
        type_constraint_set_any(&sym->type);
        sym->exported = false;
        sym->is_const = false;
        sym->is_uninitialized = false;
        sym->scope_owned = false;
        sym->global_slot = UINT32_MAX;
        if (sl->type)
            type_constraint_assign(&sym->type, sl->type);
    }

    static void reset_slot_symbol(struct symbol *sym,
                                  const ski::bc::SlotDesc &slot,
                                  value_t *value) {
        sym->val = value;
        type_constraint_assign(&sym->type, &slot.type);
        sym->exported = false;
        sym->is_const = slot.is_const;
        sym->is_uninitialized = false;
        sym->scope_owned = false;
        sym->global_slot = UINT32_MAX;
    }

    struct symlist *param_meta(uint32_t index);

    const char *param_name(uint32_t index);

    VmSlotView make_slot_view();

    bool direct_param_is_const(uint32_t index) const;

    value_t *assign_direct_param(uint32_t index, value_t *value);

    value_t *compound_direct_param(uint32_t index, int op, value_t *value);

    value_t *incdec_direct_param(uint32_t index, int delta, bool prefix);

    struct symbol *direct_param_symbol(uint32_t index);

    void recycle_param_values();

    void recycle_params();

    void recycle_param_symbols();

    struct symbol *direct_slot_symbol(uint32_t index);

    value_t *assign_direct_slot(uint32_t index, value_t *value);

    value_t *compound_direct_slot(uint32_t index, int op, value_t *value);

    value_t *incdec_direct_slot(uint32_t index, int delta, bool prefix);

    value_t *binary_slot_fused_direct(const Instr &ins,
                                      bool constant_rhs) {
        return ::binary_slot_fused_direct(make_slot_view(), ins,
                                          constant_rhs);
    }

    void recycle_slot_values();

    void recycle_slots();

    void recycle_slot_symbols();

    /* A fast frame only needs a scope when something inside can observe the
     * scope: names, closures, handlers or defers.  Plain slot/param frames
     * skip the per-call scope allocation entirely. */
    bool frame_needs_scope(const Proto &proto);

    void setup_frame_scopes();

    bool bind_fast_arguments(function_code *code,
                             value_t **args, size_t argc) {
        (void)argc;
        if (direct_params_) {
            param_values_.clear();
            param_values_.reserve((size_t)code->nparams);
            struct symlist *sl = code->sl;
            for (int i = 0; i < code->nparams; ++i) {
                value_t *value = args[(size_t)i];
                if (sl && sl->type) {
                    value = coerce_store_value(sl->type, NULL, value);
                    args[(size_t)i] = value;
                    if (!value)
                        return false;
                }
                param_values_.push_back(value);
                args[(size_t)i] = NULL;
                if (sl)
                    sl = sl->next;
            }
            return true;
        }
        int index = 0;
        for (struct symlist *sl = code->sl; sl; sl = sl->next, ++index) {
            struct symbol *sym =
                param_pool_safe_ ? take_param_symbol(sl->sym->name) : NULL;
            if (sl->type) {
                value_t *value = coerce_store_value(
                    sl->type, NULL, args[(size_t)index]);
                args[(size_t)index] = value;
                if (!value)
                    return false;
            }
            if (sym) {
                reset_param_symbol(sym, sl, args[(size_t)index]);
            } else {
                sym = newsym(sl->sym->name);
                sym->val = args[(size_t)index];
                if (sl->type)
                    type_constraint_assign(&sym->type, sl->type);
            }
            args[(size_t)index] = NULL;
            if (!param_pool_safe_)
                savesym(sym);
            if (index == 0 && code->is_method)
                sym->is_const = !sl->inout_receiver;
            param_symbols_.push_back(sym);
        }
        return true;
    }

    FastCallResult try_fast_call(
        value_t *callee, value_t **args, size_t argc,
        const std::vector<std::shared_ptr<const struct type_constraint>>
            *type_args = nullptr) {
#ifdef SKI_ENABLE_JIT
        if (ski_vm_host().fn_ski_vm_try_jit_call) {
            value_t *jit_result = NULL;
            /* The JIT runs the callee outside the VM frame machinery, so
             * scope its type-parameter environment explicitly. */
            std::shared_ptr<function_def> jit_def;
            if (callee && callee->type == T_func)
                jit_def = ((struct func_value_t *)callee)->def;
            const bool jit_method =
                jit_def && jit_def->code && jit_def->code->is_method;
            type_env_guard jit_env(
                jit_method && argc > 0 ? args[0] : nullptr,
                jit_def && jit_def->code ? jit_def->code.get() : nullptr,
                type_args, jit_def ? &jit_def->type_env : nullptr);
            if (ski_vm_try_jit_call(callee, args, (uint32_t)argc,
                                      &jit_result, type_args)) {
                if (!jit_result)
                    return FastCallResult::JitFailed;
                if (g_interrupted) {
                    freeval(jit_result);
                    return FastCallResult::JitFailed;
                }
                push(jit_result);
                return FastCallResult::Pushed;
            }
        }
#endif
        std::shared_ptr<function_def> def;
        ProtoPtr proto;
        if (!fast_call_target(callee, args, argc, def, proto))
            return FastCallResult::Fallback;
        function_code *code = def->code.get();

        int limit = vm_max_depth();
        if (context_.vm_call_depth >= limit) {
            yyerror("maximum recursion depth (%d) exceeded", limit);
            return FastCallResult::Failed;
        }

        const char *name = code->name.empty() ? "<anonymous>"
                                              : code->name.c_str();
        int line = g_error_line > 0 ? g_error_line : code->def_line;
        int column = g_error_line > 0 ? g_error_column : code->def_column;

        const std::string *caller_source =
            diag_intern_source(diag_current_source_name());
        /* Only copy the diagnostic names when this frame actually changes
         * them; same-module calls are the common case. */
        const bool change_package =
            !code->package.empty() &&
            code->package != diag_current_package_name();
        const bool change_source =
            !code->source.empty() &&
            code->source != diag_current_source_name();
        save_current_state(change_package, change_source);
        if (change_package)
            diag_set_package_name(code->package);
        if (change_source)
            diag_set_source_name(code->source);
        current_private_package = &code->package;
        /* The callee's type parameters come from its receiver instance and
         * the explicit type arguments of the call site; the frame is always
         * pushed so callees cannot see caller params. */
        type_env_push(code->is_method && argc > 0 ? args[0] : nullptr, code,
                      type_args, &def->type_env);
        current_def_ = std::move(def);
        proto_ptr_ = proto.get();
        param_pool_safe_ = proto->params_direct &&
                           !proto->has_closures && !proto->uses_defers &&
                           vm_param_pool_enabled();
        direct_params_ = proto->params_direct &&
                         vm_param_pool_enabled();
        direct_slots_ = !proto->slots.empty() &&
                        proto->slots_direct_safe &&
                        vm_slot_pool_enabled();
        slot_pool_safe_ = proto->params_direct &&
                          !proto->has_closures && !proto->uses_defers &&
                          !proto->uses_handlers &&
                          vm_slot_pool_enabled();
        pc_ = 0;
        errors_before_ = context_.runtime_error_count;
        saved_handler_depth_ = context_.handler_depth;
        handler_body_depth_ = 0;
        context_.handler_depth = 0;
        scope_mark_ = context_.scopes.restore_stack.size();
        frame_stack_base_ = stack_.size();
        if (proto->uses_names)
            name_cache_.assign(proto->consts.size(), NameCacheSlot{});
        else
            name_cache_.clear();
        name_scope_generation_ = 0;
        param_symbols_.clear();
        param_symbols_.reserve((size_t)code->nparams);
        slot_symbols_.clear();
        if (direct_slots_) {
            slot_values_.assign(proto->slots.size(), NULL);
            slot_const_.assign(proto->slots.size(), 0);
        } else
            slot_symbols_.assign(proto->slots.size(), NULL);
        iterators_.clear();
        handlers_.clear();
        defer_scopes_.clear();
        if (proto->uses_defers)
            defer_scopes_.emplace_back();

        setup_frame_scopes();
        if (!bind_fast_arguments(code, args, argc))
            return FastCallResult::Failed;
        ++context_.vm_call_depth;
        diag_frames_ = 1;
        diag_push_call(name, caller_source, line, column);
        /* Push the frame before binding so a pattern mismatch reports the
         * same call context as the AST path.  Failure unwinds this frame. */
        if (!bind_param_patterns(code))
            return FastCallResult::Failed;
        return FastCallResult::Pushed;
    }

    bool try_tail_call(value_t *callee, value_t **args, size_t argc);

    void free_iterators();

    /*
     * Complete the current fast frame.  Returns NULL on success; otherwise
     * returns the control/error result that run() must propagate.
     */
    value_t *fast_frame_return(value_t *value, bool &completed);

    void push(value_t *value);

    value_t *pop_checked();

    value_t *read_index_cached(value_t *container, value_t *index,
                               ski::bc::IndexReadCacheEntry *cache) {
        if (container && container->type == T_dict) {
            struct dict_value_t *dict = (struct dict_value_t *)container;
            if (!dict_key_allowed(index)) {
                yyerror("%s, got %s", dict_key_error(),
                        typename_of(index));
                return NULL;
            }
            const auto &items = dict->payload->items;
            if (cache && cache->index >= 0 && cache->size == items.size() &&
                (size_t)cache->index < items.size() &&
                dict_key_equals(items[(size_t)cache->index].first, index)) {
                if (vm_stats_enabled)
                    ++vm_stats.index_ic_hits;
                return dupval(items[(size_t)cache->index].second);
            }
            if (vm_stats_enabled)
                ++vm_stats.index_ic_misses;
            int found = dict_find_index(dict, index);
            if (found < 0) {
                yyerror("key not found");
                return NULL;
            }
            if (cache) {
                cache->size = items.size();
                cache->index = found;
            }
            return dupval(items[(size_t)found].second);
        }
        return ski_vm_read_member_value(container, index, false);
    }

    std::shared_ptr<function_def> lookup_method_cached(
        value_t *receiver, const char *name,
        ski::bc::MemberCacheEntry *cache) {
        if (!receiver || !name)
            return nullptr;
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
            return nullptr;
        }
        if (receiver->type == T_struct) {
            struct struct_value_t *sv = (struct struct_value_t *)receiver;
            if (!sv->def)
                return nullptr;
            if (cache && cache->owner == sv->def && cache->field < 0 &&
                cache->method) {
                if (!structtype_is_constructor(cache->method.get()))
                    return cache->method;
                cache->method.reset();
            }
            std::shared_ptr<function_def> method =
                structtype_method(sv->def, name);
            if (!method || structtype_is_constructor(method.get()))
                return nullptr;
            if (cache) {
                cache->owner = sv->def;
                cache->variant = -1;
                cache->field = -1;
                cache->method = method;
            }
            return method;
        }
        if (receiver->type == T_enum) {
            struct enum_value_t *ev = (struct enum_value_t *)receiver;
            if (!ev->def || ev->variant < 0 ||
                (size_t)ev->variant >= ev->def->variants.size())
                return nullptr;
            if (cache && cache->owner == ev->def &&
                cache->variant == ev->variant && cache->field < 0 &&
                cache->method) {
                if (!structtype_is_constructor(cache->method.get()))
                    return cache->method;
                cache->method.reset();
            }
            std::shared_ptr<function_def> method =
                structtype_method(ev->def, name);
            if (!method || structtype_is_constructor(method.get()))
                return nullptr;
            if (cache) {
                cache->owner = ev->def;
                cache->variant = ev->variant;
                cache->field = -1;
                cache->method = method;
            }
            return method;
        }
        return nullptr;
    }

    value_t *read_field_cached(value_t *container, const char *name,
                               ski::bc::MemberCacheEntry *cache) {
        if (!container || !name)
            return NULL;
        const char *private_owner = nullptr;
        if (container->type == T_struct) {
            const struct struct_value_t *sv =
                (const struct struct_value_t *)container;
            if (sv->def)
                private_owner = sv->def->package.c_str();
        } else if (container->type == T_enum) {
            const struct enum_value_t *ev =
                (const struct enum_value_t *)container;
            if (ev->def)
                private_owner = ev->def->package.c_str();
        }
        if (private_owner &&
            !private_member_access_allowed(name, private_owner)) {
            yyerror("private member %s", name);
            return NULL;
        }

        if (container->type == T_struct) {
            struct struct_value_t *sv = (struct struct_value_t *)container;
            if (!sv->def) {
                yyerror("invalid struct value");
                return NULL;
            }
            if (cache && cache->owner == sv->def) {
                if (cache->field >= 0 && sv->payload &&
                    (size_t)cache->field < sv->payload->fields.size()) {
                    if (vm_stats_enabled)
                        ++vm_stats.member_ic_hits;
                    return dupval(sv->payload->fields[(size_t)cache->field]);
                }
                if (cache->field < 0 && cache->method) {
                    if (!structtype_is_constructor(cache->method.get())) {
                        if (structtype_method_self_is_inout(
                                cache->method.get())) {
                            yyerror("&self method %s cannot be used as a "
                                    "value", name);
                            return NULL;
                        }
                        if (vm_stats_enabled)
                            ++vm_stats.member_ic_hits;
                        return newmethodval(dupval(container), cache->method);
                    }
                    cache->method.reset();
                }
            }
            if (vm_stats_enabled)
                ++vm_stats.member_ic_misses;
            int field = structtype_field_index(sv->def, name);
            if (field >= 0 && sv->payload &&
                (size_t)field < sv->payload->fields.size()) {
                if (cache) {
                    cache->owner = sv->def;
                    cache->variant = -1;
                    cache->field = field;
                    cache->method.reset();
                }
                return dupval(sv->payload->fields[(size_t)field]);
            }
            std::shared_ptr<function_def> method =
                structtype_method(sv->def, name);
            if (method && !structtype_is_constructor(method.get())) {
                if (structtype_method_self_is_inout(method.get())) {
                    yyerror("&self method %s cannot be used as a value",
                            name);
                    return NULL;
                }
                if (cache) {
                    cache->owner = sv->def;
                    cache->variant = -1;
                    cache->field = -1;
                    cache->method = method;
                }
                return newmethodval(dupval(container), method);
            }
            yyerror("field %s not found in %s", name, sv->def->name.c_str());
            return NULL;
        }

        if (container->type == T_enum) {
            struct enum_value_t *ev = (struct enum_value_t *)container;
            if (!ev->def || ev->variant < 0 ||
                (size_t)ev->variant >= ev->def->variants.size()) {
                yyerror("invalid enum value");
                return NULL;
            }
            const struct variant_def &variant =
                ev->def->variants[(size_t)ev->variant];
            if (cache && cache->owner == ev->def &&
                cache->variant == ev->variant) {
                if (cache->field >= 0 && ev->payload &&
                    (size_t)cache->field < ev->payload->fields.size()) {
                    if (vm_stats_enabled)
                        ++vm_stats.member_ic_hits;
                    return dupval(ev->payload->fields[(size_t)cache->field]);
                }
                if (cache->field < 0 && cache->method) {
                    if (!structtype_is_constructor(cache->method.get())) {
                        if (vm_stats_enabled)
                            ++vm_stats.member_ic_hits;
                        return newmethodval(dupval(container), cache->method);
                    }
                    cache->method.reset();
                }
            }
            if (vm_stats_enabled)
                ++vm_stats.member_ic_misses;
            int field = structtype_variant_field_index(&variant, name);
            if (field >= 0 && ev->payload &&
                (size_t)field < ev->payload->fields.size()) {
                if (cache) {
                    cache->owner = ev->def;
                    cache->variant = ev->variant;
                    cache->field = field;
                    cache->method.reset();
                }
                return dupval(ev->payload->fields[(size_t)field]);
            }
            std::shared_ptr<function_def> method =
                structtype_method(ev->def, name);
            if (method && !structtype_is_constructor(method.get())) {
                if (cache) {
                    cache->owner = ev->def;
                    cache->variant = ev->variant;
                    cache->field = -1;
                    cache->method = method;
                }
                return newmethodval(dupval(container), method);
            }
            yyerror("field %s not found in %s.%s", name,
                    ev->def->name.c_str(), variant.name.c_str());
            return NULL;
        }

        /*
         * Dict namespaces, userdata and invalid member kinds keep the
         * generic path.  A stack string avoids allocating a key value.
         */
        struct string_value_t key;
        key.type = T_string;
        key.value = const_cast<char *>(name);
        return ski_vm_read_member_value(container, (struct value_t *)&key, true);
    }

    ski::bc::MemberCacheEntry *member_cache(uint32_t index);

    /*
     * Global/namespace names were resolved lexically at compile time.  Look
     * them up from the function's defining scope instead of the dynamic
     * caller chain, so a fast frame without its own scope still sees module
     * imports.
     */
    struct symbol *lookup_lexical_global(const char *name);

    struct symbol *global_symbol(uint16_t slot, uint32_t name_index);

    struct symbol *global_symbol(uint16_t slot, const char *name);

    struct symbol *index_base_symbol(const ski::bc::IndexDesc &desc);

    struct symbol *cached_symbol(uint32_t index);

    value_t *cell_value(const struct upvalue_cell *cell);

    void close_upvalue(struct upvalue_cell &cell);

    void close_upvalue_at(value_t **storage);

    void close_upvalues();

    void mark_gc_roots(gc_mark_fn mark, void *ctx);

    static void gc_root_visit(void *ctx, gc_mark_fn mark,
                              void *mark_ctx) {
        static_cast<Executor *>(ctx)->mark_gc_roots(mark, mark_ctx);
    }

    /*
     * Symbols owned by a scope are freed when that scope pops.  Open
     * upvalue cells may still point at their storage (for example a defer
     * capture in a handler body), so detach them before the symbols go
     * away.
     */
    void close_scope_upvalues(scope_t *scope);

    std::shared_ptr<struct upvalue_cell> open_cell(
        value_t **storage, const struct type_constraint *type,
        const std::string &name, bool is_const) {
        for (auto &cell : open_upvalues_) {
            if (cell->slot == storage)
                return cell;
        }
        std::shared_ptr<struct upvalue_cell> cell =
            std::make_shared<struct upvalue_cell>();
        cell->slot = storage;
        cell->type = type;
        cell->owner = &active_scope_context();
        cell->name = name;
        cell->is_const = is_const;
        open_upvalues_.push_back(cell);
        return cell;
    }

    std::shared_ptr<struct upvalue_cell> capture_defer_cell(
        const ski::bc::DeferCapture &capture) {
        switch (capture.kind) {
            case ski::bc::DeferCaptureKind::Slot: {
                if (capture.index >= proto().slots.size()) {
                    yyerror("invalid defer slot capture %s",
                            capture.name.c_str());
                    return NULL;
                }
                const ski::bc::SlotDesc &slot =
                    proto().slots[capture.index];
                bool is_const =
                    slot.is_const ||
                    (capture.index < slot_const_.size() &&
                     slot_const_[capture.index]);
                if (direct_slots_)
                    return open_cell(&slot_values_[capture.index],
                                     &slot.type, capture.name, is_const);
                if (capture.index >= slot_symbols_.size() ||
                    !slot_symbols_[capture.index]) {
                    yyerror("local %s is not captured by a frame slot",
                            capture.name.c_str());
                    return NULL;
                }
                struct symbol *sym = slot_symbols_[capture.index];
                return open_cell(&sym->val, &sym->type, capture.name,
                                 sym->is_const);
            }
            case ski::bc::DeferCaptureKind::Param: {
                if (capture.index >= proto().param_names.size()) {
                    yyerror("invalid defer parameter capture %s",
                            capture.name.c_str());
                    return NULL;
                }
                if (direct_params_ &&
                    capture.index < param_values_.size()) {
                    struct symlist *sl = param_meta(capture.index);
                    return open_cell(&param_values_[capture.index],
                                     sl ? sl->type : NULL,
                                     capture.name, false);
                }
                if (capture.index >= param_symbols_.size() ||
                    !param_symbols_[capture.index]) {
                    yyerror("parameter %s is not captured by a frame slot",
                            capture.name.c_str());
                    return NULL;
                }
                struct symbol *sym = param_symbols_[capture.index];
                return open_cell(&sym->val, &sym->type, capture.name,
                                 sym->is_const);
            }
            case ski::bc::DeferCaptureKind::Upvalue:
                if (!current_def_ ||
                    capture.index >= current_def_->upvalues.size() ||
                    !current_def_->upvalues[capture.index]) {
                    yyerror("upvalue %s is not captured by a frame slot",
                            capture.name.c_str());
                    return NULL;
                }
                return current_def_->upvalues[capture.index];
        }
        yyerror("invalid defer capture %s", capture.name.c_str());
        return NULL;
    }

    bool frame_uses_symbol_cells() const;

    /* A local of the current function shadows any inherited capture with the
     * same name.  Walk only the function's own scopes (block scopes up to the
     * function scope); the closure parent is a different function. */
    struct symbol *local_symbol_for_capture(const char *name);

    std::shared_ptr<struct upvalue_cell> capture_upvalue(
        const std::string &name) {
        if (direct_params_) {
            for (size_t i = 0; i < proto().param_names.size(); ++i) {
                if (proto().param_names[i] != name)
                    continue;
                struct symlist *sl = param_meta((uint32_t)i);
                return open_cell(&param_values_[i],
                                 sl ? sl->type : NULL, name, false);
            }
        }
        if (direct_slots_) {
            for (size_t i = 0; i < proto().slots.size(); ++i) {
                const ski::bc::SlotDesc &slot = proto().slots[i];
                if (slot.name != name)
                    continue;
                return open_cell(
                    &slot_values_[i], &slot.type, name,
                    slot.is_const ||
                        (i < slot_const_.size() && slot_const_[i]));
            }
        }
        if (struct symbol *local = local_symbol_for_capture(name.c_str()))
            return open_cell(&local->val, &local->type, name,
                             local->is_const);
        if (current_def_) {
            for (size_t i = 0; i < proto().upvalues.size() &&
                               i < current_def_->upvalues.size();
                 ++i) {
                if (proto().upvalues[i] == name &&
                    current_def_->upvalues[i])
                    return current_def_->upvalues[i];
            }
        }
        struct symbol *sym = lookupsym(name.c_str());
        scope_context &scopes = active_scope_context();
        if (!sym || (scopes.global_scope &&
                     scopes.global_scope->syms.find(name.c_str()) == sym))
            return NULL;
        if (frame_uses_symbol_cells())
            return open_cell(&sym->val, &sym->type, name, sym->is_const);
        yyerror("local %s is not captured by a frame slot",
                name.c_str());
        return NULL;
    }

    struct upvalue_cell *upvalue_cell_at(uint32_t index);

    struct symbol *upvalue_symbol_view(uint32_t index);

    struct symbol *upvalue_fallback_symbol(uint32_t index);

    value_t *assign_upvalue_cell(struct upvalue_cell *cell,
                                 value_t *value) {
        return upvalue_store(cell, value);
    }

    value_t *compound_upvalue_cell(struct upvalue_cell *cell, int op,
                                   value_t *value) {
        return upvalue_compound(cell, op, value);
    }

    value_t *incdec_upvalue_cell(struct upvalue_cell *cell, int delta,
                                 bool prefix) {
        return upvalue_incdec(cell, delta, prefix);
    }

    void invalidate_name_cache();

    void invalidate_name_cache(const char *name);

    void free_items(std::vector<value_t *> &items, size_t start = 0);

    void free_args(std::vector<value_t *> &args);

    void free_args(value_t **args, size_t argc);

    bool is_control(const value_t *value);

    bool assign_pattern_slot_direct(uint32_t pattern_index,
                                    const std::string &name,
                                    value_t *value, bool is_const) {
        if (pattern_index >= proto().patterns.size())
            return false;
        for (const auto &binding :
             proto().patterns[pattern_index].binding_slots) {
            if (binding.name == name &&
                binding.slot < slot_values_.size()) {
                freeval(slot_values_[binding.slot]);
                slot_values_[binding.slot] = value;
                if (binding.slot < slot_const_.size())
                    slot_const_[binding.slot] = is_const ? 1 : 0;
                return true;
            }
        }
        return false;
    }

    void assign_pattern_slot(uint32_t pattern_index,
                             const std::string &name,
                             struct symbol *sym) {
        if (pattern_index >= proto().patterns.size())
            return;
        for (const auto &binding :
             proto().patterns[pattern_index].binding_slots) {
            if (binding.name == name &&
                binding.slot < slot_symbols_.size()) {
                slot_symbols_[binding.slot] = sym;
                break;
            }
        }
    }

public:
    /*
     * The AST call path binds destructuring parameters into the enclosing
     * scope and then runs the compiled body as a root proto.  Rebuild the
     * parameter slots from those bindings so the body reads the same values
     * instead of uninitialized slots.
     */
    bool bind_entry_param_patterns();

    static bool match_pattern_proto(const Proto &proto, uint32_t index,
                                    value_t *value,
                                    std::vector<pattern_binding> &bindings) {
        if (index >= proto.patterns.size() || !value)
            return false;
        const ski::bc::PatternDesc &pattern = proto.patterns[index];

        struct RefTargetGuard {
            value_t *value = nullptr;
            ~RefTargetGuard() {
                if (value)
                    freeval(value);
            }
        } ref_target;
        if ((pattern.kind == ski::bc::PatternDesc::Kind::List ||
             pattern.kind == ski::bc::PatternDesc::Kind::Tuple ||
             pattern.kind == ski::bc::PatternDesc::Kind::Container) &&
            is_ref_value(value)) {
            ref_target.value = ref_iteration_target(value);
            if (!ref_target.value)
                return false;
            value = ref_target.value;
        }

        switch (pattern.kind) {
            case ski::bc::PatternDesc::Kind::Literal: {
                value_t *literal = NULL;
                if (pattern.literal_value) {
                    literal = dupval(pattern.literal_value.get());
                } else if (pattern.literal_expr) {
                    literal = execute_proto(*pattern.literal_expr);
                }
                if (!literal)
                    return false;
                bool equal = value_equals(literal, value);
                freeval(literal);
                return equal;
            }
            case ski::bc::PatternDesc::Kind::Binding:
                return bind_pattern_value(bindings, pattern.name.c_str(),
                                          value);
            case ski::bc::PatternDesc::Kind::Type:
                return type_constraint_matches(&pattern.type, value, true);
            case ski::bc::PatternDesc::Kind::Or: {
                size_t mark = bindings.size();
                for (uint32_t item_index : pattern.items) {
                    if (match_pattern_proto(proto, item_index, value, bindings))
                        return true;
                    for (size_t i = mark; i < bindings.size(); ++i)
                        freeval(bindings[i].value);
                    bindings.resize(mark);
                }
                return false;
            }
            case ski::bc::PatternDesc::Kind::And: {
                size_t mark = bindings.size();
                for (uint32_t item_index : pattern.items) {
                    if (match_pattern_proto(proto, item_index, value, bindings))
                        continue;
                    for (size_t i = mark; i < bindings.size(); ++i)
                        freeval(bindings[i].value);
                    bindings.resize(mark);
                    return false;
                }
                return true;
            }
            case ski::bc::PatternDesc::Kind::Range:
                return value->type == T_int &&
                       ((struct int_value_t *)value)->value >=
                           pattern.range_start &&
                       ((struct int_value_t *)value)->value <=
                           pattern.range_end;
            case ski::bc::PatternDesc::Kind::As:
                if (!match_pattern_proto(proto, pattern.child, value, bindings))
                    return false;
                return bind_pattern_value(bindings, pattern.name.c_str(),
                                          value);
            case ski::bc::PatternDesc::Kind::Rest:
                yyerror("rest pattern is only allowed at the end of a "
                        "list or dict pattern");
                return false;
            case ski::bc::PatternDesc::Kind::Never:
                return false;
            case ski::bc::PatternDesc::Kind::List: {
                if (value->type != T_list)
                    return false;
                struct list_value_t *list = (struct list_value_t *)value;
                size_t item_index = 0;
                for (size_t pattern_index_pos = 0;
                     pattern_index_pos < pattern.items.size();
                     ++pattern_index_pos) {
                    uint32_t pattern_index =
                        pattern.items[pattern_index_pos];
                    const ski::bc::PatternDesc &item =
                        proto.patterns[pattern_index];
                    if (item.kind ==
                        ski::bc::PatternDesc::Kind::Rest) {
                        if (pattern_index_pos + 1 !=
                            pattern.items.size()) {
                            yyerror("rest pattern must be last");
                            return false;
                        }
                        struct list_value_t *rest = newlistval();
                        while (item_index < list->payload->items.size())
                            rest->payload->items.push_back(
                                dupval(list->payload->items[item_index++]));
                        bool ok = bind_pattern_value(
                            bindings, item.name.c_str(),
                            (struct value_t *)rest);
                        freeval((struct value_t *)rest);
                        return ok;
                    }
                    if (item_index >= list->payload->items.size())
                        return false;
                    if (!match_pattern_proto(
                            proto, pattern_index,
                            list->payload->items[item_index], bindings))
                        return false;
                    ++item_index;
                }
                return item_index == list->payload->items.size();
            }
            case ski::bc::PatternDesc::Kind::Tuple: {
                if (value->type != T_list)
                    return false;
                struct list_value_t *list = (struct list_value_t *)value;
                if (!list->payload || !list->payload->frozen)
                    return false;
                if (pattern.items.size() != list->payload->items.size())
                    return false;
                for (size_t i = 0; i < pattern.items.size(); ++i) {
                    if (!match_pattern_proto(
                            proto, pattern.items[i],
                            list->payload->items[i], bindings))
                        return false;
                }
                return true;
            }
            case ski::bc::PatternDesc::Kind::Container: {
                const char *pattern_name =
                    pattern.type_name.empty()
                        ? nullptr
                        : pattern.type_name.c_str();
                const char *variant_name =
                    pattern.variant.empty()
                        ? nullptr
                        : pattern.variant.c_str();
                enum_def *qualified_enum = nullptr;
                struct_def *qualified_struct = nullptr;
                int qualified_variant = -1;
                std::string fallback_name;
                std::string fallback_variant;
                if (pattern.qualified) {
                    qualified_literal_type qualified;
                    bool resolved = false;
                    if (ski_vm_host().fn_resolve_qualified_literal_type)
                        resolved =
                            ski_vm_host().fn_resolve_qualified_literal_type(
                                pattern.source.c_str(),
                                pattern.type_name.c_str(), qualified);
                    if (resolved) {
                        if (qualified.structure) {
                            qualified_struct = qualified.structure;
                            pattern_name =
                                qualified.structure->name.c_str();
                            variant_name = nullptr;
                        } else if (qualified.enumeration) {
                            qualified_enum = qualified.enumeration;
                            qualified_variant = qualified.variant_index;
                            pattern_name =
                                qualified.enumeration->name.c_str();
                            fallback_variant = qualified.variant_name;
                            variant_name = fallback_variant.c_str();
                        }
                    } else {
                        const std::size_t dot =
                            pattern.type_name.rfind('.');
                        if (dot != std::string::npos && dot > 0 &&
                            dot + 1 < pattern.type_name.size()) {
                            fallback_name =
                                pattern.type_name.substr(0, dot);
                            fallback_variant =
                                pattern.type_name.substr(dot + 1);
                            pattern_name = fallback_name.c_str();
                            variant_name = fallback_variant.c_str();
                        }
                    }
                }
                if (variant_name || qualified_enum) {
                    if (value->type != T_enum)
                        return false;
                    struct enum_value_t *instance =
                        (struct enum_value_t *)value;
                    enum_def *def =
                        qualified_enum
                            ? qualified_enum
                            : structtype_find_enum(
                                  pattern.source.c_str(), pattern_name);
                    if (!def || instance->def != def)
                        return false;
                    int variant_index =
                        qualified_variant >= 0
                            ? qualified_variant
                            : structtype_variant_index(def,
                                                       variant_name);
                    if (variant_index < 0) {
                        yyerror("unknown enum variant %s.%s",
                                def->name.c_str(), variant_name);
                        return false;
                    }
                    if (instance->variant != variant_index)
                        return false;
                    const variant_def &variant =
                        def->variants[(size_t)variant_index];
                    std::vector<bool> seen(variant.fields.size(), false);
                    for (const auto &field : pattern.fields) {
                        if (field.rest)
                            continue;
                        if (!private_member_access_allowed(
                                field.key.c_str(), def->package.c_str())) {
                            yyerror("private member %s", field.key.c_str());
                            return false;
                        }
                        int field_index =
                            structtype_variant_field_index(
                                &variant, field.key.c_str());
                        if (field_index < 0) {
                            yyerror("unknown field %s in %s.%s",
                                    field.key.c_str(), def->name.c_str(),
                                    variant.name.c_str());
                            return false;
                        }
                        if (seen[(size_t)field_index]) {
                            yyerror("field %s repeated in pattern",
                                    field.key.c_str());
                            return false;
                        }
                        seen[(size_t)field_index] = true;
                        if (!match_pattern_proto(proto,
                                field.pattern,
                                instance->payload
                                    ->fields[(size_t)field_index],
                                bindings))
                            return false;
                    }
                    for (const auto &field : pattern.fields) {
                        if (!field.rest)
                            continue;
                        if (!field.rest_name.empty()) {
                            struct dict_value_t *rest = newdictval();
                            for (size_t i = 0; i < variant.fields.size();
                                 ++i) {
                                if (seen[i])
                                    continue;
                                if (!private_member_access_allowed(
                                        variant.fields[i].name.c_str(),
                                        def->package.c_str())) {
                                    freeval((struct value_t *)rest);
                                    yyerror("private member %s",
                                            variant.fields[i].name.c_str());
                                    return false;
                                }
                                rest->payload->items.push_back(
                                    std::make_pair(
                                        newstrval(variant.fields[i]
                                                      .name.c_str()),
                                        dupval(instance->payload
                                                   ->fields[i])));
                            }
                            bool ok = bind_pattern_value(
                                bindings, field.rest_name.c_str(),
                                (struct value_t *)rest);
                            freeval((struct value_t *)rest);
                            if (!ok)
                                return false;
                        }
                        break;
                    }
                    return true;
                }

                if (pattern_name) {
                    if (value->type != T_struct)
                        return false;
                    struct struct_value_t *instance =
                        (struct struct_value_t *)value;
                    struct_def *def =
                        qualified_struct
                            ? qualified_struct
                            : structtype_find_struct(
                                  pattern.source.c_str(), pattern_name);
                    if (!def || instance->def != def)
                        return false;
                    std::vector<bool> seen(def->fields.size(), false);
                    for (const auto &field : pattern.fields) {
                        if (field.rest)
                            continue;
                        if (!private_member_access_allowed(
                                field.key.c_str(), def->package.c_str())) {
                            yyerror("private member %s", field.key.c_str());
                            return false;
                        }
                        int field_index = structtype_field_index(
                            def, field.key.c_str());
                        if (field_index < 0) {
                            yyerror("unknown field %s in %s",
                                    field.key.c_str(), def->name.c_str());
                            return false;
                        }
                        if (seen[(size_t)field_index]) {
                            yyerror("field %s repeated in pattern",
                                    field.key.c_str());
                            return false;
                        }
                        seen[(size_t)field_index] = true;
                        if (!match_pattern_proto(proto,
                                field.pattern,
                                instance->payload
                                    ->fields[(size_t)field_index],
                                bindings))
                            return false;
                    }
                    for (const auto &field : pattern.fields) {
                        if (!field.rest)
                            continue;
                        if (!field.rest_name.empty()) {
                            struct dict_value_t *rest = newdictval();
                            for (size_t i = 0; i < def->fields.size(); ++i) {
                                if (seen[i])
                                    continue;
                                if (!private_member_access_allowed(
                                        def->fields[i].name.c_str(),
                                        def->package.c_str())) {
                                    freeval((struct value_t *)rest);
                                    yyerror("private member %s",
                                            def->fields[i].name.c_str());
                                    return false;
                                }
                                rest->payload->items.push_back(
                                    std::make_pair(
                                        newstrval(
                                            def->fields[i].name.c_str()),
                                        dupval(instance->payload
                                                   ->fields[i])));
                            }
                            bool ok = bind_pattern_value(
                                bindings, field.rest_name.c_str(),
                                (struct value_t *)rest);
                            freeval((struct value_t *)rest);
                            if (!ok)
                                return false;
                        }
                        break;
                    }
                    return true;
                }

                if (value->type != T_dict)
                    return false;
                struct dict_value_t *dict = (struct dict_value_t *)value;
                for (const auto &field : pattern.fields) {
                    if (field.rest)
                        continue;
                    int field_index = pattern_dict_string_key_index(
                        dict, field.key.c_str());
                    if (field_index < 0)
                        return false;
                    if (!match_pattern_proto(proto,
                            field.pattern,
                            dict->payload->items[(size_t)field_index].second,
                            bindings))
                        return false;
                }
                for (const auto &field : pattern.fields) {
                    if (!field.rest)
                        continue;
                    if (!field.rest_name.empty()) {
                        struct dict_value_t *rest = newdictval();
                        for (const auto &entry : dict->payload->items) {
                            bool listed = false;
                            if (entry.first &&
                                entry.first->type == T_string) {
                                listed = pattern_fields_have_key(
                                    pattern.fields,
                                    ((struct string_value_t *)entry.first)
                                        ->value);
                            }
                            if (!listed) {
                                rest->payload->items.push_back(
                                    std::make_pair(
                                        dupval(entry.first),
                                        dupval(entry.second)));
                            }
                        }
                        bool ok = bind_pattern_value(
                            bindings, field.rest_name.c_str(),
                            (struct value_t *)rest);
                        freeval((struct value_t *)rest);
                        if (!ok)
                            return false;
                    }
                    break;
                }
                return true;
            }
        }
        return false;
    }

public:
    static bool pattern_covers_all_desc(const Proto &proto, enum_def *def,
                                        value_t *subject, uint32_t index) {
        if (index >= proto.patterns.size())
            return false;
        const ski::bc::PatternDesc &pattern = proto.patterns[index];
        if (pattern.kind == ski::bc::PatternDesc::Kind::As)
            return pattern_covers_all_desc(proto, def, subject,
                                           pattern.child);
        if (pattern.kind == ski::bc::PatternDesc::Kind::Binding)
            return true;
        if (pattern.kind == ski::bc::PatternDesc::Kind::Type &&
            type_constraint_matches(&pattern.type, subject, true))
            return true;
        if (pattern.kind == ski::bc::PatternDesc::Kind::Or) {
            for (uint32_t child : pattern.items) {
                if (pattern_covers_all_desc(proto, def, subject, child))
                    return true;
            }
        }
        return false;
    }

    static void collect_enum_variants_desc(const Proto &proto,
                                           enum_def *def, uint32_t index,
                                           std::vector<bool> &covered) {
        if (index >= proto.patterns.size())
            return;
        const ski::bc::PatternDesc &pattern = proto.patterns[index];
        if (pattern.kind == ski::bc::PatternDesc::Kind::As) {
            collect_enum_variants_desc(proto, def, pattern.child, covered);
            return;
        }
        if (pattern.kind == ski::bc::PatternDesc::Kind::Or) {
            for (uint32_t child : pattern.items)
                collect_enum_variants_desc(proto, def, child, covered);
            return;
        }
        if (pattern.kind ==
                ski::bc::PatternDesc::Kind::Container ||
            pattern.kind ==
                ski::bc::PatternDesc::Kind::Literal) {
            const char *variant_name =
                pattern.variant.empty() ? nullptr
                                        : pattern.variant.c_str();
            enum_def *pattern_def = nullptr;
            std::string fallback_name;
            std::string fallback_variant;
            if (pattern.kind ==
                    ski::bc::PatternDesc::Kind::Container &&
                pattern.qualified) {
                qualified_literal_type qualified;
                bool resolved = false;
                if (ski_vm_host().fn_resolve_qualified_literal_type)
                    resolved =
                        ski_vm_host().fn_resolve_qualified_literal_type(
                            pattern.source.c_str(),
                            pattern.type_name.c_str(), qualified);
                if (resolved && qualified.enumeration) {
                    pattern_def = qualified.enumeration;
                    fallback_variant = qualified.variant_name;
                    variant_name = fallback_variant.c_str();
                } else {
                    const std::size_t dot =
                        pattern.type_name.rfind('.');
                    if (dot != std::string::npos && dot > 0 &&
                        dot + 1 < pattern.type_name.size()) {
                        fallback_name =
                            pattern.type_name.substr(0, dot);
                        fallback_variant =
                            pattern.type_name.substr(dot + 1);
                        variant_name = fallback_variant.c_str();
                    }
                }
            }
            if (!variant_name)
                return;
            if (!pattern_def) {
                const char *pattern_name =
                    pattern.qualified && !fallback_name.empty()
                        ? fallback_name.c_str()
                        : pattern.type_name.c_str();
                pattern_def = structtype_find_enum(
                    pattern.source.c_str(), pattern_name);
            }
            if (pattern_def != def)
                return;
            int variant = structtype_variant_index(def, variant_name);
            if (variant >= 0)
                covered[(size_t)variant] = true;
        }
    }

private:

    bool match_exhaustive_desc(uint32_t arms_index, value_t *subject);

    bool has_handler(UnwindKind kind) const;

    value_t *end_handler_capture(handler_state &handler);

    void discard_handlers();

    value_t *run_defer(const defer_record &record);

    void run_defer_scope(std::vector<defer_record> &records);

    void run_all_defers();

    void pop_scopes_with_defers(size_t mark);

    bool dispatch_unwind(vm_unwind &unwind);

    void raise_fail_value(value_t *value, const char *kind);

    value_t *abort_control(value_t *control);

    value_t *abort_error();

    value_t *finish();

    bool compare_result(int op, int cmp);

    value_t *binary_slot_fused(const Instr &ins, bool constant_rhs);

    bool binary_op(uint8_t opcode);

    bool compare_values(int op, value_t *left, value_t *right,
                        bool &value) {
        if (left->type == T_int && right->type == T_int) {
            const long long x = ((struct int_value_t *)left)->value;
            const long long y = ((struct int_value_t *)right)->value;
            const int cmp = x < y ? -1 : (x > y ? 1 : 0);
            value = compare_result(op, cmp);
            return true;
        }

        if (left->type == T_float && right->type == T_float) {
            const double x = ((struct float_value_t *)left)->value;
            const double y = ((struct float_value_t *)right)->value;
            if (std::isnan(x) || std::isnan(y))
                value = (op == 3);
            else {
                const int cmp = x < y ? -1 : (x > y ? 1 : 0);
                value = compare_result(op, cmp);
            }
            return true;
        }

        if ((left->type == T_int || left->type == T_float) &&
            (right->type == T_int || right->type == T_float)) {
            bool unordered = false;
            const int cmp = compare_numeric(left, right, unordered);
            value = unordered ? (op == 3) : compare_result(op, cmp);
            return true;
        }

        value_t *result = ski_vm_do_compare(op, left, right);
        if (!result)
            return false;
        value = truthy(result);
        freeval(result);
        return true;
    }

    bool compare_op(uint8_t opcode);
};

} // namespace vm_exec
} // namespace ski

#endif
