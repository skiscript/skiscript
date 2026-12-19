#include "vm_executor.h"

namespace ski {
namespace vm_exec {

Executor::OpResult Executor::run_call_op(Op op, const Instr &ins, value_t *&control_out) {
        switch (op) {
            case Op::Call: {
                if (vm_stats_enabled)
                    ++vm_stats.calls;
                uint32_t argc = ins.b;
                /* Bit 8: ins.a indexes a call descriptor carrying the
                 * explicit type arguments of a generic call. */
                const std::vector<std::shared_ptr<const struct type_constraint>>
                    *type_args = nullptr;
                if ((ins.flags & 8) && ins.a < proto().call_descs.size())
                    type_args = &proto().call_descs[ins.a].type_args;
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
                value_t *callee = pop_checked();
                if (!callee) {
                    free_args(args, argc);
                    return OpResult::Abort;
                }
                /* A callee value may carry its own type arguments
                 * (`let g = f[int]; g(...)`); the call site's win. */
                if ((!type_args || type_args->empty()) &&
                    callee->type == T_func) {
                    const auto &bound =
                        ((const struct func_value_t *)callee)->type_args;
                    if (!bound.empty())
                        type_args = &bound;
                } else if ((!type_args || type_args->empty()) &&
                           callee->type == T_method) {
                    const auto &bound =
                        ((const struct method_value_t *)callee)->type_args;
                    if (!bound.empty())
                        type_args = &bound;
                }
                if (ins.flags & 4) {
                    std::vector<value_t *> owned(args, args + argc);
                    value_t *result =
                        type_args && !type_args->empty() &&
                                ski_vm_host()
                                    .fn_ski_vm_call_value_args_raw_typed
                            ? ski_vm_host()
                                  .fn_ski_vm_call_value_args_raw_typed(
                                      callee, std::move(owned),
                                      *type_args)
                            : ski_vm_call_value_args_raw(
                                  callee, std::move(owned));
                    freeval(callee);
                    return finish_call_result(result, control_out);
                }
                if (ins.flags & 1) {
                    std::vector<value_t *> owned(args, args + argc);
                    value_t *result = fiber_launch_host(
                        callee, std::move(owned), (ins.flags & 2) != 0,
                        type_args
                            ? *type_args
                            : std::vector<std::shared_ptr<
                                  const struct type_constraint>>());
                    freeval(callee);
                    return finish_call_result(result, control_out);
                }
                FastCallResult fast = try_fast_call(callee, args, argc,
                                                    type_args);
                if (fast == FastCallResult::Pushed) {
                    if (vm_stats_enabled) {
                        ++vm_stats.fast_calls;
                        if ((uint64_t)context_.vm_call_depth >
                            vm_stats.max_depth)
                            vm_stats.max_depth = context_.vm_call_depth;
                    }
                    freeval(callee);
                    if (g_interrupted)
                        return OpResult::Abort;
                    return OpResult::Continue;
                }
                if (fast == FastCallResult::JitFailed) {
                    /* The JIT consumed the args before reporting. */
                    freeval(callee);
                    return OpResult::Abort;
                }
                if (fast == FastCallResult::Failed) {
                    freeval(callee);
                    free_args(args, argc);
                    return OpResult::Abort;
                }
                if (vm_stats_enabled)
                    ++vm_stats.fallback_calls;
                std::vector<value_t *> fallback(args, args + argc);
                value_t *result;
                if (type_args && !type_args->empty() &&
                    ski_vm_host().fn_ski_vm_call_value_args_typed) {
                    result = ski_vm_host().fn_ski_vm_call_value_args_typed(
                        callee, std::move(fallback), *type_args);
                } else {
                    result = ski_vm_call_value_args(
                        callee, std::move(fallback));
                }
                freeval(callee);
                return finish_call_result(result, control_out);
            }

            case Op::CallMethod: {
                if (vm_stats_enabled)
                    ++vm_stats.calls;
                const uint32_t argc = ins.a;
                const char *name = name_at(proto(), ins.b);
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
                value_t *receiver = pop_checked();
                if (!receiver) {
                    free_args(args, argc);
                    return OpResult::Abort;
                }

                std::shared_ptr<function_def> method = lookup_method_cached(
                    receiver, name, member_cache(ins.b));
                if (method && structtype_method_self_is_inout(method.get()) &&
                    (ins.flags & 1) == 0) {
                    yyerror("&self method %s requires a writable variable, "
                            "field or index; use ref(value) or std.inplace "
                            "for shared targets", name);
                    freeval(receiver);
                    free_args(args, argc);
                    return OpResult::Abort;
                }
                if (method) {
                    std::vector<value_t *> call_args;
                    call_args.reserve((size_t)argc + 1);
                    call_args.push_back(receiver);
                    for (uint32_t i = 0; i < argc; ++i)
                        call_args.push_back(args[i]);
                    /* Give a value receiver's &self body a caller-owned
                     * token.  Its Return publishes the token and the
                     * StoreBack after this call consumes it.  Ref
                     * receivers already share their target; wrapper
                     * bodies get their token from _inout.token. */
                    std::shared_ptr<function_def> call_def = method;
                    if (structtype_method_self_is_inout(method.get()) &&
                        !method->code->suppress_inout_capture &&
                        !is_ref_value(receiver)) {
                        call_def = std::make_shared<function_def>(*method);
                        call_def->out_token = inout_token_make(true);
                    }
                    struct func_value_t function;
                    function.type = T_func;
                    function.def = call_def;
                    FastCallResult fast = try_fast_call(
                        (value_t *)&function, call_args.data(),
                        (uint32_t)call_args.size());
                    if (fast == FastCallResult::Pushed) {
                        if (vm_stats_enabled) {
                            ++vm_stats.fast_calls;
                            if ((uint64_t)context_.vm_call_depth >
                                vm_stats.max_depth)
                                vm_stats.max_depth =
                                    context_.vm_call_depth;
                        }
                        if (g_interrupted)
                            return OpResult::Abort;
                        return OpResult::Continue;
                    }
                    if (fast == FastCallResult::JitFailed)
                        return OpResult::Abort;
                    if (fast == FastCallResult::Failed) {
                        free_args(call_args.data(),
                                  (uint32_t)call_args.size());
                        return OpResult::Abort;
                    }
                    if (vm_stats_enabled)
                        ++vm_stats.fallback_calls;
                    value_t *result = ski_vm_call_value_args(
                        (value_t *)&function, std::move(call_args));
                    return finish_call_result(result, control_out);
                }

                if (argc == 0 && std::strcmp(name, "iter") == 0) {
                    int builtin_id = builtin_iter_method_id(receiver);
                    if (builtin_id >= 0) {
                        value_t *builtin = newbuiltinval(builtin_id);
                        std::vector<value_t *> call_args;
                        call_args.push_back(receiver);
                        value_t *result = ski_vm_call_value_args(
                            builtin, std::move(call_args));
                        freeval(builtin);
                        return finish_call_result(result, control_out);
                    }
                }

                if (argc == 0 &&
                    (std::strcmp(name, "length") == 0 ||
                     std::strcmp(name, "size") == 0)) {
                    int builtin_id = builtin_length_method_id(receiver);
                    /* Primitive scalars have no members; route them through
                     * B_len so callers get the canonical diagnostic while
                     * user-defined `length` methods keep the field path. */
                    if (builtin_id < 0 && receiver &&
                        (receiver->type == T_int || receiver->type == T_float ||
                         receiver->type == T_bool || receiver->type == T_null))
                        builtin_id = B_len;
                    if (builtin_id >= 0) {
                        value_t *builtin = newbuiltinval(builtin_id);
                        std::vector<value_t *> call_args;
                        call_args.push_back(receiver);
                        value_t *result = ski_vm_call_value_args(
                            builtin, std::move(call_args));
                        freeval(builtin);
                        return finish_call_result(result, control_out);
                    }
                }

                value_t *callee =
                    read_field_cached(receiver, name, member_cache(ins.b));
                freeval(receiver);
                if (!callee) {
                    free_args(args, argc);
                    return OpResult::Abort;
                }
                FastCallResult fast = try_fast_call(callee, args, argc);
                if (fast == FastCallResult::Pushed) {
                    if (vm_stats_enabled) {
                        ++vm_stats.fast_calls;
                        if ((uint64_t)context_.vm_call_depth >
                            vm_stats.max_depth)
                            vm_stats.max_depth = context_.vm_call_depth;
                    }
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
                    freeval(callee);
                    free_args(args, argc);
                    return OpResult::Abort;
                }
                if (vm_stats_enabled)
                    ++vm_stats.fallback_calls;
                std::vector<value_t *> fallback(args, args + argc);
                value_t *result =
                    ski_vm_call_value_args(callee, std::move(fallback));
                freeval(callee);
                return finish_call_result(result, control_out);
            }

            default:
                return OpResult::Continue;
        }
    }

Executor::OpResult Executor::run_store_back_op(const Instr &ins,
                                               value_t *&control_out,
                                               bool from_result) {
    value_t *self_value = nullptr;
    if (from_result) {
        if (stack_.empty())
            return OpResult::Abort;
        /* Keep the call result as the expression value. */
        self_value = dupval(stack_.back());
    } else {
        /* Dynamic dispatch may resolve to a non-inout method: an empty
         * inout stack means there is nothing to write back. */
        self_value = inout_take_for_store_back();
        if (!self_value)
            return OpResult::Continue;
    }
    push(self_value);
    Instr store = ins;
    OpResult result;
    switch (ins.flags) {
        case 0:
            result = run_slot_op(Op::StoreSlot, store, control_out);
            break;
        case 1:
            result = run_param_op(Op::StoreParam, store, control_out);
            break;
        case 2:
            result = run_upvalue_op(Op::StoreUpvalue, store, control_out);
            break;
        case 3:
            result = run_symbol_op(Op::StoreGlobal, store, control_out);
            break;
        case 4:
            result = run_symbol_op(Op::StoreName, store, control_out);
            break;
        default:
            return OpResult::Abort;
    }
    /* Store opcodes leave the stored value on the stack; the call result is
     * already the expression value, so drop the extra copy. */
    if (result == OpResult::Continue) {
        value_t *stored = pop_checked();
        freeval(stored);
    }
    return result;
}


Executor::OpResult Executor::run_store_back_place_op(
    const Instr &ins, value_t *&control_out, bool from_result) {
    if (ins.b >= proto().store_back_descs.size())
        return OpResult::Abort;
    const ski::bc::StoreBackDesc &desc = proto().store_back_descs[ins.b];
    value_t *self_value = nullptr;
    if (from_result) {
        if (stack_.empty())
            return OpResult::Abort;
        self_value = dupval(stack_.back());
    } else {
        self_value = inout_take_for_store_back();
        if (!self_value)
            return OpResult::Continue;
    }
    /* run_index_write_op expects [value, index...] with indices on top. */
    push(self_value);
    for (uint32_t index : desc.index_slots) {
        Instr load;
        load.op = static_cast<uint8_t>(Op::LoadSlot);
        load.b = index;
        OpResult result = run_slot_op(Op::LoadSlot, load, control_out);
        if (result != OpResult::Continue) {
            return result;
        }
    }
    Instr assign;
    assign.op = static_cast<uint8_t>(Op::AssignIndex);
    assign.b = desc.index_desc;
    OpResult result =
        run_index_write_op(Op::AssignIndex, assign, control_out);
    if (result == OpResult::Continue) {
        value_t *stored = pop_checked();
        freeval(stored);
    }
    return result;
}

Executor::OpResult Executor::push_result(value_t *result){
    if (!result)
        return OpResult::Abort;
    push(result);
    return OpResult::Continue;
}

Executor::OpResult Executor::finish_call_result(value_t *result, value_t *&control_out){
    if (g_interrupted || context_.control != EVAL_CONTROL_NONE ||
        context_.runtime_error_count != errors_before_) {
        freeval(result);
        return OpResult::Abort;
    }
    if (result && is_control(result)) {
        control_out = abort_control(result);
        return OpResult::Control;
    }
    push(result ? result : newnull());
    return OpResult::Continue;
}


} // namespace vm_exec
} // namespace ski
