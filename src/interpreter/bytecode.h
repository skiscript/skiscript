#ifndef SKI_BYTECODE_H
#define SKI_BYTECODE_H

#include "valuetype.h"
#include "symbol.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct ast;
struct symdef;
struct type_constraint;

namespace ski {
namespace bc {

/*
 * A compact, stack-based instruction.  The first implementation keeps a
 * fixed 8-byte encoding: one opcode byte, one flags byte, a 16-bit small
 * operand and a 32-bit large operand (constant index, jump target or argc).
 *
 * The layout deliberately leaves room for wide instructions and side tables
 * (inline caches, handlers, defer tables) in later phases.
 */
struct Proto;

struct Instr {
    uint8_t op = 0;
    uint8_t flags = 0;
    uint16_t a = 0;
    uint32_t b = 0;
};

enum class Op : uint8_t {
    Nop = 0,

    LoadNull,
    LoadConst,
    LoadName,

    StoreName,
    CompoundName,
    IncDecName,
    LoadGlobal,
    StoreGlobal,
    CompoundGlobal,
    IncDecGlobal,
    DefineName,
    CheckRedefine,
    LoadParam,
    StoreParam,
    CompoundParam,
    IncDecParam,
    DefineSlot,
    LoadSlot,
    StoreSlot,
    CompoundSlot,
    IncDecSlot,
    BinarySlots,
    BinarySlotConst,
    ClearSlot,
    LoadUpvalue,
    StoreUpvalue,
    CompoundUpvalue,
    IncDecUpvalue,

    Pop,
    Dup,
    Swap,

    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Neg,
    BitAnd,
    BitOr,
    BitXor,
    Shl,
    Shr,
    Ushr,
    BitNot,
    Not,

    CmpEq,
    CmpNe,
    CmpLt,
    CmpLe,
    CmpGt,
    CmpGe,
    CmpJump,

    IsType,
    /* Validate a value against a type constant without consuming it. */
    CheckType,

    Jump,
    JumpIfFalse,
    JumpIfTrue,

    NewList,
    NewDict,
    GetIndex,
    GetIndexCached,
    GetIndexBaseCached,
    GetField,
    GetFieldName,
    GetFieldOrEnum,

    IterNew,
    IterNext,
    IterEnd,

    SwitchCheck,
    CaseMatch,
    MatchBegin,
    MatchTest,
    MatchBind,

    AssignIndex,
    CompoundIndex,
    IncDecIndex,

    Yield,
    Fail,
    Pass,
    Recover,

    PushFailHandler,
    PushRecoverHandler,
    PopHandler,
    PopHandlers,
    CheckResult,
    BindName,
    EnterHandlerBody,
    LeaveHandlerBody,

    DeferPush,

    NewStruct,
    NewEnum,
    DeclareStruct,
    DeclareEnum,
    DeclareProtocol,
    DeclareImpl,

    Closure,
    BindFunc,
    /* Attach the type arguments of call descriptor `b` to the function
     * value on top of the stack (`f[int]` as a value). */
    BindTypeArgs,

    CallSpread,

    DeclarePackage,

    Import,

    Call,
    CallMethod,
    StoreBack,
    StoreBackPlace,
    StoreResultBack,
    StoreResultBackPlace,
    ListAppendSelf,
    ListConcatSelf,
    StringAppendSelf,
    TailCall,
    Return,

    PushScope,
    PopScope,

    ControlBreak,
    ControlContinue,
    RuntimeError,

    Count
};

struct SourceLoc {
    int line = 0;
    int column = 0;
};

struct IterDesc {
    std::string key_name;
    std::string value_name;
    bool two_vars = false;
    uint32_t key_slot = UINT32_MAX;
    uint32_t value_slot = UINT32_MAX;
};

enum class IndexBaseKind : uint8_t {
    Name,
    Slot,
    Param,
    Upvalue,
    Global
};

struct IndexDesc {
    std::string base_name;
    std::vector<bool> fields;
    /* Parallel to `fields`: a slice subscript step (`x[a:b]`) carries a
     * `[start, stop, step]` bounds list as its runtime index value. */
    std::vector<bool> slices;
    /* Resolved base used to avoid a name lookup on every write. */
    IndexBaseKind base_kind = IndexBaseKind::Name;
    uint32_t base_index = UINT32_MAX;
    /*
     * Read fusion: `read_cache` selects the threaded inline cache and
     * `const_key` names the constant used as the index.  Both are only set
     * for descriptors referenced by GetIndexBaseCached.
     */
    uint32_t read_cache = UINT32_MAX;
    uint32_t const_key = UINT32_MAX;
};

struct ImportSelectionDesc {
    std::string name;
    std::string alias;
    uint32_t slot = UINT32_MAX;
};
/* Pre-resolved receiver place for an `&self` call on a field/index chain. */
struct StoreBackDesc {
    uint32_t index_desc = UINT32_MAX;
    std::vector<uint32_t> index_slots;
};struct ImportDesc {
    std::string path;
    std::string alias;
    std::string base;
    std::vector<ImportSelectionDesc> selections;
};

struct ConstructDesc {
    std::string source;
    std::string name;
    std::string variant;
    bool is_ref = false;
    std::vector<std::string> fields;
    std::vector<bool> spread;
    /* Interned type arguments of an explicitly parameterized literal. */
    std::vector<std::shared_ptr<const struct type_constraint>> type_args;
};

struct FieldOrEnumDesc {
    std::string source;
    std::string base;
    std::string field;
};

struct CallDesc {
    std::vector<bool> spread;
    /* Explicit type arguments written at the call site (f[int](...)).
     * Empty for ordinary calls. */
    std::vector<std::shared_ptr<const struct type_constraint>> type_args;
};

struct PatternFieldDesc {
    std::string key;
    std::string rest_name;
    uint32_t pattern = UINT32_MAX;
    bool rest = false;
};

struct PatternSlotDesc {
    std::string name;
    uint32_t slot = UINT32_MAX;
};

struct PatternDesc {
    enum class Kind {
        Literal,
        Binding,
        Type,
        Or,
        And,
        Range,
        As,
        Rest,
        Never,
        List,
        Tuple,
        Container
    };

    Kind kind = Kind::Never;
    std::string name;
    std::string source;
    std::string type_name;
    std::string variant;
    type_constraint type;
    long long range_start = 0;
    long long range_end = 0;
    std::shared_ptr<value_t> literal_value;
    std::shared_ptr<const Proto> literal_expr;
    std::vector<uint32_t> items;
    uint32_t child = UINT32_MAX;
    std::vector<PatternFieldDesc> fields;
    std::vector<PatternSlotDesc> binding_slots;
    bool is_dict = false;
    /* True when type_name is a full visible path such as aa.bb.T or
     * aa.bb.E.A; runtime resolves struct vs enum variant. */
    bool qualified = false;
};

struct MatchArmDesc {
    uint32_t pattern = UINT32_MAX;
    bool has_guard = false;
};

/* Storage backing one captured local of a deferred expression. */
enum class DeferCaptureKind : uint8_t {
    Slot,
    Param,
    Upvalue,
};

struct DeferCapture {
    std::string name;
    DeferCaptureKind kind = DeferCaptureKind::Slot;
    uint32_t index = 0;
};

struct SlotDesc {
    std::string name;
    type_constraint type;
    bool is_const = false;
};

struct DeclDesc {
    std::string name;
    type_constraint type;
    bool exported = false;
    bool is_const = false;
};

struct DeclFieldMeta {
    std::string name;
    type_constraint type;
    std::shared_ptr<function_code> default_code;
};

struct DeclMethodMeta {
    std::string name;
    std::shared_ptr<function_code> code;
};

struct StructDeclMeta {
    std::string source;
    std::string module;
    std::string name;
    bool exported = false;
    std::vector<std::string> generic_params;
    std::vector<std::string> generic_defaults;
    std::vector<std::string> generic_constraints;
    std::vector<DeclFieldMeta> fields;
};

struct EnumVariantMeta {
    std::string name;
    std::vector<DeclFieldMeta> fields;
};

struct EnumDeclMeta {
    std::string source;
    std::string module;
    std::string name;
    bool exported = false;
    std::vector<std::string> generic_params;
    std::vector<std::string> generic_defaults;
    std::vector<std::string> generic_constraints;
    std::vector<EnumVariantMeta> variants;
};

struct ProtocolParamMeta {
    std::string name;
    type_constraint type;
    bool variadic = false;
    bool has_default = false;
    /* True for an `&self` receiver. */
    bool inout_receiver = false;
};

struct ProtocolMethodMeta {
    std::string name;
    std::vector<ProtocolParamMeta> params;
    /* Optional declared return type of the protocol method. */
    std::shared_ptr<const type_constraint> return_type;
    /* Optional default implementation compiled with the protocol. */
    std::shared_ptr<function_code> code;
};

struct ProtocolDeclMeta {
    std::string source;
    std::string module;
    std::string name;
    bool exported = false;
    std::vector<std::string> generic_params;
    std::vector<std::string> generic_constraints;
    std::vector<ProtocolMethodMeta> methods;
};

struct ImplDeclMeta {
    std::string source;
    std::string type_name;
    /* Reserved for serialization compatibility; protocol impls were removed. */
    std::string protocol_name;
    bool has_protocol = false;
    std::vector<DeclMethodMeta> methods;
};

struct PackageDesc {
    std::string name;
    std::shared_ptr<const Proto> body;
};

enum class ConstantKind {
    Value,
    Name,
    Type,
    Function
};

struct Constant {
    ConstantKind kind = ConstantKind::Value;
    std::shared_ptr<value_t> value;
    std::string name;
    const struct type_constraint *type = nullptr;
    std::shared_ptr<type_constraint> type_storage;
    std::shared_ptr<function_code> function;
};

/*
 * Per-name inline cache for globals.  It is shared by every Executor that
 * runs this Proto and is only valid while the owning global scope and its
 * generation are unchanged.
 */
struct NameCacheEntry {
    struct symbol *sym = nullptr;
    const void *global_owner = nullptr;
    uint64_t generation = 0;
};

/*
 * Per-call-site member cache for `obj.field` with a literal field name.
 * It stores the resolved struct/enum owner, field slot or method.  The
 * owner pointer identifies the type definition, so redefinitions naturally
 * miss the cache.
 */
struct MemberCacheEntry {
    const void *owner = nullptr;
    int variant = -1;
    int field = -1;
    std::shared_ptr<function_def> method;
};

/*
 * Per-call-site cache for indexing.  The key at `index` is revalidated on
 * every hit, so copy-on-write payload replacement and reordering stay safe.
 */
struct IndexReadCacheEntry {
    size_t size = 0;
    int index = -1;
};

/*
 * Per-call-site cache for `receiver.method(...)` on struct and enum values.
 * The owner pointer identifies the type definition and the generation catches
 * thread-local method-table overrides installed after the cache was filled.
 */
struct MethodCallCacheEntry {
    const void *owner = nullptr;
    std::shared_ptr<function_def> method;
    uint32_t argc = 0;
    uint64_t method_generation = 0;
    int8_t tail_calls = -1;
    bool valid = false;
};

/*
 * A compiled function or top-level chunk.
 *
 * `locs` is parallel to `code`: one source location per instruction.  This is
 * enough to preserve the current diagnostics file:line:column output without
 * storing line information in every instruction.
 */
struct Proto {
    std::string name;
    std::string package;
    int def_line = 0;
    int def_column = 0;

    std::vector<Instr> code;
    std::vector<Constant> consts;
    mutable std::vector<NameCacheEntry> name_ic;
    mutable std::vector<MemberCacheEntry> member_ic;
    mutable std::vector<IndexReadCacheEntry> index_read_ic;
    mutable std::vector<MethodCallCacheEntry> call_method_ic;
    std::vector<SourceLoc> locs;
    std::vector<IterDesc> iters;
    std::vector<IndexDesc> index_ops;
    std::vector<StoreBackDesc> store_back_descs;
    std::vector<ImportDesc> imports;
    std::vector<ConstructDesc> constructs;
    std::vector<FieldOrEnumDesc> field_or_enum;
    std::vector<StructDeclMeta> struct_decls;
    std::vector<EnumDeclMeta> enum_decls;
    std::vector<ProtocolDeclMeta> protocol_decls;
    std::vector<ImplDeclMeta> impl_decls;
    std::vector<PackageDesc> packages;
    std::vector<PatternDesc> patterns;
    std::vector<std::vector<MatchArmDesc>> match_arms;
    std::vector<CallDesc> call_descs;
    std::vector<std::shared_ptr<const Proto>> defer_protos;
    /* Parallel to defer_protos: locals captured by each deferred expression. */
    std::vector<std::vector<DeferCapture>> defer_captures;

    std::vector<std::string> param_names;
    /* Names of the function's own generic parameters (declaration order)
     * and their source-level constraints. */
    std::vector<std::string> generic_params;
    std::vector<std::string> generic_constraints;
    /* Parallel static parameter types (compile-time checks only). */
    std::vector<struct type_constraint> param_types;
    /*
     * Parallel to the parameter list: root pattern index used to destructure
     * a parameter, or UINT32_MAX for a plain parameter.
     */
    std::vector<uint32_t> param_patterns;
    /*
     * True when every destructuring parameter is bound into slots at frame
     * entry.  Only then may the VM enter a fast frame for the function;
     * otherwise it uses the AST call path, which binds patterns itself.
     */
    bool param_patterns_bound = false;
    std::vector<std::string> upvalues;
    /* Static types parallel to `upvalues`; compile-time only. */
    std::vector<struct type_constraint> upvalue_types;
    std::vector<SlotDesc> slots;
    std::vector<DeclDesc> decls;
    bool uses_names = false;
    bool uses_params = false;
    bool uses_defers = false;
    bool uses_slots = false;
    /*
     * True when a fast frame can keep slot values directly instead of
     * allocating symbol cells.  Set by the compiler after the final code pass.
     */
    bool slots_direct_safe = false;
    /* True when no parameter name needs a runtime scope lookup. */
    bool params_direct = false;
    /* True when the body creates a closure that can capture parameters. */
    bool has_closures = false;
    /* True when the body installs fail/recover handlers. */
    bool uses_handlers = false;
    /* True when the first parameter is an `&self` inout receiver. */
    bool inout_receiver = false;
    /* Decorated &self wrapper: the body already published the receiver. */
    bool suppress_inout_capture = false;
    /*
     * True when the body emits YIELD / break / continue, which disqualifies
     * it from the VM fast-frame path.  Set by the compiler so the call path
     * does not have to scan the code array on every call.
     */
    bool fast_frame_blocked = false;
    /* True for a function body whose declared return type must be
     * validated against the actual result inside the frame. */
    bool checks_return_type = false;
    /* True when the frame's own types can mention a type parameter, so its
     * JIT code must push a TypeEnv entry. */
    bool may_need_type_env = false;

    uint32_t nparams = 0;
    uint32_t required_params = 0;
    uint32_t nlocals = 0;
    uint32_t max_stack = 0;
    /*
     * Operand-stack depth before each instruction, computed by the verifier.
     * -1 marks an unreachable instruction.  The JIT uses this to address
     * operands at fixed frame offsets instead of maintaining a runtime stack
     * pointer.
     */
    mutable std::vector<int> stack_depth;

    bool variadic = false;
    bool is_generator = false;
    bool is_method = false;

    uint32_t version = 1;
};

using ProtoPtr = std::shared_ptr<const Proto>;

const char *op_name(Op op);

/* Human-readable disassembly, used by SKI_VM_TRACE and debugging. */
std::string disassemble(const Proto &proto);

/*
 * True when executing this proto contains an explicit suspension opcode
 * (YIELD) or is a generator body.  JIT compilation rejects these.
 *
 * Ordinary functions may still suspend through native task.wait() calls;
 * their JIT slots are memory-backed GC roots, so those frames can be
 * suspended and resumed by the fiber runtime.
 */
bool proto_may_suspend(const Proto &proto);

} // namespace bc
} // namespace ski

#endif
