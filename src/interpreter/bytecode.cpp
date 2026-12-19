#include "bytecode.h"

#include <iomanip>
#include <sstream>

namespace ski {
namespace bc {

const char *op_name(Op op) {
    switch (op) {
        case Op::Nop: return "NOP";
        case Op::LoadNull: return "LOAD_NULL";
        case Op::LoadConst: return "LOAD_CONST";
        case Op::LoadName: return "LOAD_NAME";
        case Op::StoreName: return "STORE_NAME";
        case Op::CompoundName: return "COMPOUND_NAME";
        case Op::IncDecName: return "INCDEC_NAME";
        case Op::LoadGlobal: return "LOAD_GLOBAL";
        case Op::StoreGlobal: return "STORE_GLOBAL";
        case Op::CompoundGlobal: return "COMPOUND_GLOBAL";
        case Op::IncDecGlobal: return "INCDEC_GLOBAL";
        case Op::DefineName: return "DEFINE_NAME";
        case Op::CheckRedefine: return "CHECK_REDEFINE";
        case Op::LoadParam: return "LOAD_PARAM";
        case Op::StoreParam: return "STORE_PARAM";
        case Op::CompoundParam: return "COMPOUND_PARAM";
        case Op::IncDecParam: return "INCDEC_PARAM";
        case Op::DefineSlot: return "DEFINE_SLOT";
        case Op::LoadSlot: return "LOAD_SLOT";
        case Op::StoreSlot: return "STORE_SLOT";
        case Op::CompoundSlot: return "COMPOUND_SLOT";
        case Op::IncDecSlot: return "INCDEC_SLOT";
        case Op::BinarySlots: return "BINARY_SLOTS";
        case Op::BinarySlotConst: return "BINARY_SLOT_CONST";
        case Op::ClearSlot: return "CLEAR_SLOT";
        case Op::LoadUpvalue: return "LOAD_UPVALUE";
        case Op::StoreUpvalue: return "STORE_UPVALUE";
        case Op::CompoundUpvalue: return "COMPOUND_UPVALUE";
        case Op::IncDecUpvalue: return "INCDEC_UPVALUE";
        case Op::Pop: return "POP";
        case Op::Dup: return "DUP";
        case Op::Swap: return "SWAP";
        case Op::Add: return "ADD";
        case Op::Sub: return "SUB";
        case Op::Mul: return "MUL";
        case Op::Div: return "DIV";
        case Op::Mod: return "MOD";
        case Op::Neg: return "NEG";
        case Op::BitAnd: return "BIT_AND";
        case Op::BitOr: return "BIT_OR";
        case Op::BitXor: return "BIT_XOR";
        case Op::Shl: return "SHL";
        case Op::Shr: return "SHR";
        case Op::Ushr: return "USHR";
        case Op::BitNot: return "BIT_NOT";
        case Op::Not: return "NOT";
        case Op::CmpEq: return "CMP_EQ";
        case Op::CmpNe: return "CMP_NE";
        case Op::CmpLt: return "CMP_LT";
        case Op::CmpLe: return "CMP_LE";
        case Op::CmpGt: return "CMP_GT";
        case Op::CmpGe: return "CMP_GE";
        case Op::CmpJump: return "CMP_JUMP";
        case Op::IsType: return "IS_TYPE";
        case Op::CheckType: return "CHECK_TYPE";
        case Op::Jump: return "JUMP";
        case Op::JumpIfFalse: return "JUMP_IF_FALSE";
        case Op::JumpIfTrue: return "JUMP_IF_TRUE";
        case Op::NewList: return "NEW_LIST";
        case Op::NewDict: return "NEW_DICT";
        case Op::GetIndex: return "GET_INDEX";
        case Op::GetIndexCached: return "GET_INDEX_CACHED";
        case Op::GetIndexBaseCached: return "GET_INDEX_BASE_CACHED";
        case Op::GetField: return "GET_FIELD";
        case Op::GetFieldName: return "GET_FIELD_NAME";
        case Op::GetFieldOrEnum: return "GET_FIELD_OR_ENUM";
        case Op::IterNew: return "ITER_NEW";
        case Op::IterNext: return "ITER_NEXT";
        case Op::IterEnd: return "ITER_END";
        case Op::SwitchCheck: return "SWITCH_CHECK";
        case Op::CaseMatch: return "CASE_MATCH";
        case Op::MatchBegin: return "MATCH_BEGIN";
        case Op::MatchTest: return "MATCH_TEST";
        case Op::MatchBind: return "MATCH_BIND";
        case Op::AssignIndex: return "ASSIGN_INDEX";
        case Op::CompoundIndex: return "COMPOUND_INDEX";
        case Op::IncDecIndex: return "INCDEC_INDEX";
        case Op::Yield: return "YIELD";
        case Op::Fail: return "FAIL";
        case Op::Pass: return "PASS";
        case Op::Recover: return "RECOVER";
        case Op::PushFailHandler: return "PUSH_FAIL_HANDLER";
        case Op::PushRecoverHandler: return "PUSH_RECOVER_HANDLER";
        case Op::PopHandler: return "POP_HANDLER";
        case Op::PopHandlers: return "POP_HANDLERS";
        case Op::CheckResult: return "CHECK_RESULT";
        case Op::BindName: return "BIND_NAME";
        case Op::EnterHandlerBody: return "ENTER_HANDLER_BODY";
        case Op::LeaveHandlerBody: return "LEAVE_HANDLER_BODY";
        case Op::DeferPush: return "DEFER_PUSH";
        case Op::NewStruct: return "NEW_STRUCT";
        case Op::NewEnum: return "NEW_ENUM";
        case Op::DeclareStruct: return "DECLARE_STRUCT";
        case Op::DeclareEnum: return "DECLARE_ENUM";
        case Op::DeclareProtocol: return "DECLARE_PROTOCOL";
        case Op::DeclareImpl: return "DECLARE_IMPL";
        case Op::Closure: return "CLOSURE";
        case Op::BindFunc: return "BIND_FUNC";
        case Op::BindTypeArgs: return "BIND_TYPE_ARGS";
        case Op::CallSpread: return "CALL_SPREAD";
        case Op::DeclarePackage: return "DECLARE_PACKAGE";
        case Op::Import: return "IMPORT";
        case Op::Call: return "CALL";
        case Op::CallMethod: return "CALL_METHOD";
        case Op::StoreBack: return "STORE_BACK";
        case Op::StoreBackPlace: return "STORE_BACK_PLACE";
        case Op::StoreResultBack: return "STORE_RESULT_BACK";
        case Op::StoreResultBackPlace: return "STORE_RESULT_BACK_PLACE";
        case Op::ListAppendSelf: return "LIST_APPEND_SELF";
        case Op::ListConcatSelf: return "LIST_CONCAT_SELF";
        case Op::StringAppendSelf: return "STRING_APPEND_SELF";
        case Op::TailCall: return "TAIL_CALL";
        case Op::Return: return "RETURN";
        case Op::PushScope: return "PUSH_SCOPE";
        case Op::PopScope: return "POP_SCOPE";
        case Op::ControlBreak: return "CONTROL_BREAK";
        case Op::ControlContinue: return "CONTROL_CONTINUE";
        case Op::RuntimeError: return "RUNTIME_ERROR";
        case Op::Count: break;
    }
    return "?";
}

namespace {

std::string constant_brief(const Constant &c) {
    switch (c.kind) {
        case ConstantKind::Value:
            return c.value ? value_to_string(c.value.get()) : "null";
        case ConstantKind::Name:
            return c.name;
        case ConstantKind::Type:
            return "<type>";
        case ConstantKind::Function:
            return c.function ? c.function->name : "<function>";
    }
    return "?";
}

} // namespace

bool proto_may_suspend(const Proto &proto) {
    if (proto.is_generator)
        return true;
    for (const Instr &ins : proto.code) {
        if (ins.op == static_cast<uint8_t>(Op::Yield))
            return true;
    }
    return false;
}

std::string disassemble(const Proto &proto) {
    std::ostringstream out;
    out << "proto " << (proto.name.empty() ? "<anonymous>" : proto.name)
        << " params=" << proto.nparams
        << " required=" << proto.required_params
        << " locals=" << proto.nlocals
        << " max_stack=" << proto.max_stack << "\n";

    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const Instr &ins = proto.code[pc];
        const SourceLoc &loc =
            pc < proto.locs.size() ? proto.locs[pc] : SourceLoc();
        out << std::setw(5) << pc << "  "
            << std::setw(18) << std::left << op_name(static_cast<Op>(ins.op))
            << std::right;
        if (ins.flags)
            out << " flags=" << (unsigned)ins.flags;
        if (ins.a)
            out << " a=" << ins.a;
        if (ins.b)
            out << " b=" << ins.b;
        const Op op = static_cast<Op>(ins.op);
        bool const_operand =
            op == Op::LoadConst || op == Op::LoadName ||
            op == Op::StoreName || op == Op::CompoundName ||
            op == Op::IncDecName ||
            op == Op::LoadGlobal || op == Op::StoreGlobal ||
            op == Op::CompoundGlobal || op == Op::IncDecGlobal ||
            op == Op::GetFieldName ||
            op == Op::BinarySlotConst ||
            op == Op::IsType ||
            op == Op::CheckType ||
            op == Op::BindName ||
            op == Op::Closure || op == Op::BindFunc ||
            op == Op::ControlBreak || op == Op::ControlContinue ||
            op == Op::RuntimeError;
        if (const_operand && ins.b < proto.consts.size())
            out << " (" << constant_brief(proto.consts[ins.b]) << ")";
        if (op == Op::DefineName && ins.b < proto.decls.size())
            out << " (" << proto.decls[ins.b].name << ")";
        if ((op == Op::IterNew || op == Op::IterNext || op == Op::IterEnd) &&
            ins.a < proto.iters.size()) {
            out << " iter=" << ins.a << "(" << proto.iters[ins.a].key_name;
            if (proto.iters[ins.a].two_vars)
                out << "," << proto.iters[ins.a].value_name;
            out << ")";
        }
        if ((op == Op::AssignIndex || op == Op::CompoundIndex ||
             op == Op::IncDecIndex || op == Op::GetIndexBaseCached) &&
            ins.b < proto.index_ops.size()) {
            out << " index=" << ins.b << "("
                << proto.index_ops[ins.b].base_name << ","
                << proto.index_ops[ins.b].fields.size() << ")";
        }
        if (op == Op::GetIndexCached)
            out << " cache=" << ins.b;
        if (op == Op::GetIndexBaseCached && ins.b < proto.index_ops.size())
            out << " cache=" << proto.index_ops[ins.b].read_cache
                << " key=" << proto.index_ops[ins.b].const_key;
        if (op == Op::BinarySlots) {
            out << " slots=" << ins.a << "," << (ins.b & 0xffffu)
                << "->" << (ins.b >> 16);
        }
        if (op == Op::BinarySlotConst)
            out << " slot=" << ins.a;
        if (op == Op::Import && ins.a < proto.imports.size()) {
            out << " import=" << proto.imports[ins.a].path;
            if (!proto.imports[ins.a].selections.empty())
                out << " select=" << proto.imports[ins.a].selections.size();
        }
        if (op == Op::DeferPush && ins.b < proto.defer_protos.size())
            out << " defer=" << ins.b;
        if ((op == Op::NewStruct || op == Op::NewEnum) &&
            ins.b < proto.constructs.size())
            out << " construct=" << proto.constructs[ins.b].name;
        if (op == Op::DeclareStruct && ins.b < proto.struct_decls.size())
            out << " struct=" << proto.struct_decls[ins.b].name;
        if (op == Op::DeclareEnum && ins.b < proto.enum_decls.size())
            out << " enum=" << proto.enum_decls[ins.b].name;
        if (op == Op::DeclareProtocol && ins.b < proto.protocol_decls.size())
            out << " proto=" << proto.protocol_decls[ins.b].name;
        if (op == Op::DeclareImpl && ins.b < proto.impl_decls.size())
            out << " impl=" << proto.impl_decls[ins.b].type_name;
        if (op == Op::DeclarePackage && ins.b < proto.packages.size())
            out << " package=" << proto.packages[ins.b].name;
        if ((op == Op::DefineSlot || op == Op::LoadSlot ||
             op == Op::StoreSlot || op == Op::CompoundSlot ||
             op == Op::IncDecSlot || op == Op::ClearSlot) &&
            ins.b < proto.slots.size())
            out << " slot=" << ins.b << "("
                << proto.slots[ins.b].name << ")";
        if ((op == Op::LoadUpvalue || op == Op::StoreUpvalue ||
             op == Op::CompoundUpvalue || op == Op::IncDecUpvalue) &&
            ins.b < proto.upvalues.size())
            out << " upvalue=" << ins.b << "("
                << proto.upvalues[ins.b] << ")";
        if (op == Op::CallSpread && ins.b < proto.call_descs.size())
            out << " args=" << proto.call_descs[ins.b].spread.size();
        if (loc.line > 0)
            out << "  @" << loc.line << ":" << loc.column;
        out << "\n";
    }
    return out.str();
}

} // namespace bc
} // namespace ski
