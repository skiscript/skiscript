#include "vm_executor.h"

namespace ski {
namespace vm_exec {

value_t *Executor::run() {
        while (true) {
            if (pc_ >= proto().code.size()) {
                if (saved_states_.empty())
                    break;
                bool completed = false;
                value_t *abort =
                    fast_frame_return(newnull(), completed);
                if (!completed)
                    return abort;
                continue;
            }
            if (((++instruction_count_) & 1023u) == 0) {
                if (g_interrupted)
                    return abort_error();
                if (!g_package_loading)
                    gc_safepoint(context_.scopes);
            }
            if (gc_stress_enabled() &&
                ((++gc_stress_ticks_) & 4095u) == 0) {
                collect_cycles(context_.scopes);
            }

            try {
            const Instr ins = proto().code[pc_];
            if (vm_stats_enabled) {
                ++vm_stats.instructions;
                if (ins.op < vm_stats.opcodes.size())
                    ++vm_stats.opcodes[ins.op];
            }
            const SourceLoc loc =
                pc_ < proto().locs.size() ? proto().locs[pc_] : SourceLoc();
            ++pc_;
            if (loc.line > 0)
                diag_set_location(loc.line, loc.column);

            if (vm_trace_enabled()) {
                std::fprintf(stderr,
                             "[vm] %s pc=%zu op=%s a=%u b=%u stack=%zu\n",
                             proto().name.empty() ? "<top>"
                                                 : proto().name.c_str(),
                             pc_ - 1, ski::bc::op_name(
                                          static_cast<Op>(ins.op)),
                             (unsigned)ins.a, ins.b, stack_.size());
            }

            switch (static_cast<Op>(ins.op)) {
                case Op::Nop:
                case Op::LoadNull:
                case Op::LoadConst:
                case Op::Pop:
                case Op::Dup:
                case Op::Swap:
                case Op::NewList:
                case Op::NewDict:
                    if (run_stack_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::LoadName:
                case Op::LoadGlobal:
                case Op::StoreName:
                case Op::CompoundName:
                case Op::IncDecName:
                case Op::StoreGlobal:
                case Op::CompoundGlobal:
                case Op::IncDecGlobal: {
                    value_t *control_out = NULL;
                    OpResult result = run_symbol_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::LoadParam:
                case Op::StoreParam:
                case Op::CompoundParam:
                case Op::IncDecParam: {
                    value_t *control_out = NULL;
                    OpResult result = run_param_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::DefineSlot:
                case Op::LoadSlot:
                case Op::StoreSlot:
                case Op::CompoundSlot:
                case Op::IncDecSlot:
                case Op::BinarySlots:
                case Op::BinarySlotConst:
                case Op::ClearSlot: {
                    value_t *control_out = NULL;
                    OpResult result = run_slot_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::LoadUpvalue:
                case Op::StoreUpvalue:
                case Op::CompoundUpvalue:
                case Op::IncDecUpvalue: {
                    value_t *control_out = NULL;
                    OpResult result = run_upvalue_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::CheckRedefine:
                case Op::DefineName:
                case Op::BindName: {
                    value_t *control_out = NULL;
                    OpResult result = run_declare_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::Neg:
                case Op::Not:
                case Op::BitNot:
                    if (run_unary_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::Add:
                case Op::Sub:
                case Op::Mul:
                case Op::Div:
                case Op::Mod:
                case Op::BitAnd:
                case Op::BitOr:
                case Op::BitXor:
                case Op::Shl:
                case Op::Shr:
                case Op::Ushr:
                    if (!binary_op(ins.op))
                        return abort_error();
                    break;

                case Op::CmpEq:
                case Op::CmpNe:
                case Op::CmpLt:
                case Op::CmpLe:
                case Op::CmpGt:
                case Op::CmpGe:
                    if (!compare_op(ins.op))
                        return abort_error();
                    break;

                case Op::CmpJump:
                case Op::Jump:
                case Op::JumpIfFalse:
                case Op::JumpIfTrue:
                    if (run_jump_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::IsType:
                case Op::CheckType:
                case Op::SwitchCheck:
                case Op::CaseMatch:
                    if (run_switch_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::GetIndex:
                case Op::GetField:
                case Op::GetIndexCached:
                case Op::GetIndexBaseCached:
                case Op::GetFieldName:
                case Op::GetFieldOrEnum:
                    if (run_member_read_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::IterNew:
                case Op::IterNext:
                case Op::IterEnd:
                    if (run_iter_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::MatchBegin:
                case Op::MatchTest:
                case Op::MatchBind:
                    if (run_pattern_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::Closure:
                case Op::BindFunc:
                case Op::BindTypeArgs:
                    if (run_function_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::DeclareStruct:
                case Op::DeclareEnum:
                case Op::DeclareProtocol:
                case Op::DeclareImpl:
                case Op::NewStruct:
                case Op::NewEnum:
                    if (run_type_decl_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::AssignIndex:
                case Op::CompoundIndex:
                case Op::IncDecIndex: {
                    value_t *control_out = NULL;
                    OpResult result = run_index_write_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::Yield:
                case Op::Fail:
                case Op::Pass:
                case Op::Recover:
                    if (run_error_flow_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::PushFailHandler:
                case Op::PushRecoverHandler:
                case Op::PopHandler:
                case Op::PopHandlers:
                case Op::CheckResult:
                case Op::EnterHandlerBody:
                case Op::LeaveHandlerBody:
                case Op::DeferPush:
                    if (run_handler_defer_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::DeclarePackage:
                case Op::Import:
                    if (run_module_op(static_cast<Op>(ins.op), ins) ==
                        OpResult::Abort)
                        return abort_error();
                    break;

                case Op::CallSpread: {
                    value_t *control_out = NULL;
                    OpResult result = run_call_spread_op(ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::Call:
                case Op::CallMethod: {
                    value_t *control_out = NULL;
                    OpResult result = run_call_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::StoreBack:
                case Op::StoreResultBack: {
                    value_t *control_out = NULL;
                    OpResult result = run_store_back_op(
                        ins, control_out,
                        static_cast<Op>(ins.op) == Op::StoreResultBack);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::StoreBackPlace:
                case Op::StoreResultBackPlace: {
                    value_t *control_out = NULL;
                    OpResult result = run_store_back_place_op(
                        ins, control_out,
                        static_cast<Op>(ins.op) ==
                            Op::StoreResultBackPlace);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::ListAppendSelf:
                case Op::ListConcatSelf:
                case Op::StringAppendSelf: {
                    value_t *control_out = NULL;
                    OpResult result = run_self_append_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::TailCall:
                case Op::Return: {
                    value_t *control_out = NULL;
                    OpResult result = run_return_op(
                        static_cast<Op>(ins.op), ins, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::PushScope:
                case Op::PopScope:
                case Op::ControlBreak:
                case Op::ControlContinue: {
                    value_t *control_out = NULL;
                    OpResult result = run_scope_op(
                        static_cast<Op>(ins.op), ins, loc, control_out);
                    if (result == OpResult::Abort)
                        return abort_error();
                    if (result == OpResult::Control)
                        return control_out;
                    break;
                }

                case Op::RuntimeError: {
                    const char *message = name_at(proto(), ins.b);
                    yyerror("%s", message);
                    return abort_error();
                }

                case Op::Count:
                    yyerror("invalid bytecode opcode");
                    return abort_error();
            }
            } catch (vm_unwind &unwind) {
                if (!dispatch_unwind(unwind)) {
                    discard_handlers();
                    run_all_defers();
                    close_upvalues();
                    free_stack(stack_);
                    recycle_params();
                    recycle_slots();
                    pop_scopes_to(scope_mark_);
                    return NULL;
                }
                continue;
            }
        }

        return finish();
    }

} // namespace vm_exec
} // namespace ski
