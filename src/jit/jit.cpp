#include "jit.h"

#include "jit_internal.h"

#include "diagnostics.h"
#include "dict.h"
#include "eval_context.h"
#include "gc.h"
#include "gc_roots.h"
#include "scopestack.h"
#include "structtype.h"
#include "symbol.h"
#include "value_ops.h"
#include "value_runtime.h"
#include "vm_eval.h"

#include <asmjit/core.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <asmjit/x86.h>
#else
#include <asmjit/a64.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

/*
 * JIT helpers use the SysV register convention even on Windows.  The JIT
 * entry thunk itself follows the native ABI (Win64 on MinGW); using SysV for
 * the small helper calls keeps the emitted call sequences identical across
 * platforms.  MinGW GCC/Clang support this attribute.
 */
#if defined(_WIN32) && (defined(__GNUC__) || defined(__clang__))
#define SKI_JIT_SYSV __attribute__((sysv_abi))
#else
#define SKI_JIT_SYSV
#endif

extern "C" {
SKI_JIT_SYSV value_t *ski_jit_null();
SKI_JIT_SYSV value_t *ski_jit_int(long long value);
SKI_JIT_SYSV value_t *ski_jit_dup(value_t *value);
SKI_JIT_SYSV void ski_jit_free(value_t *value);
SKI_JIT_SYSV value_t *ski_jit_take_inout_self();
SKI_JIT_SYSV void ski_jit_capture_inout_self(function_def *def,
                                            value_t *self,
                                            value_t *result);
SKI_JIT_SYSV value_t *ski_jit_binary(value_t *left, value_t *right, int op, int line,
                          int column);
SKI_JIT_SYSV int ski_jit_compare(int op, value_t *left, value_t *right, int *valid,
                      int line, int column);
SKI_JIT_SYSV int ski_jit_truthy(value_t *value);
SKI_JIT_SYSV value_t *ski_jit_load_global(const ski::bc::Proto *proto, uint32_t slot,
                               uint32_t name_index, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_store_global(const ski::bc::Proto *proto, uint32_t slot,
                                uint32_t name_index, value_t *value,
                                int line, int column);
SKI_JIT_SYSV value_t *ski_jit_compound_global(const ski::bc::Proto *proto,
                                   uint32_t slot, uint32_t name_index,
                                   value_t *value, int op, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_incdec_global(const ski::bc::Proto *proto,
                                 uint32_t slot, uint32_t name_index,
                                 int delta, int prefix, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_neg(value_t *value, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_not(value_t *value, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_compare_value(int op, value_t *left,
                                                value_t *right, int line,
                                                int column);
SKI_JIT_SYSV value_t *ski_jit_bitnot(value_t *value, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_load_name(const ski::bc::Proto *proto,
                             uint32_t name_index, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_get_field_or_enum(
    const ski::bc::FieldOrEnumDesc *desc, int line, int column);
SKI_JIT_SYSV void ski_jit_fail(value_t *value, uint64_t loc);
SKI_JIT_SYSV void ski_jit_runtime_error(const char *message,
                                            uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_store_name(const ski::bc::Proto *proto,
                              uint32_t name_index, value_t *value, int line,
                              int column);
SKI_JIT_SYSV value_t *ski_jit_compound_name(const ski::bc::Proto *proto,
                                uint32_t name_index, value_t *value, int op,
                                uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_incdec_name(const ski::bc::Proto *proto,
                              uint32_t name_index, int delta, int prefix,
                              uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_define_name(const ski::bc::Proto *proto,
                              uint32_t decl_index, value_t *value,
                              uint64_t loc);
SKI_JIT_SYSV int ski_jit_check_redefine(const ski::bc::Proto *proto,
                            uint32_t name_index, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_iter_new(value_t **slot, uint64_t *state,
                           const ski::bc::IterDesc *desc,
                           value_t *iterable, uint64_t loc);
SKI_JIT_SYSV int ski_jit_iter_next(value_t **slot, uint64_t *state,
                       value_t **dest_key, value_t **dest_value,
                       const ski::bc::IterDesc *desc, uint64_t loc);
SKI_JIT_SYSV void ski_jit_iter_end(value_t **slot, uint64_t *state);
SKI_JIT_SYSV value_t *ski_jit_load_upvalue(function_def *def,
                               uint32_t index, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_store_upvalue(function_def *def,
                                uint32_t index, value_t *value, int line,
                                int column);
SKI_JIT_SYSV value_t *ski_jit_compound_upvalue(function_def *def,
                                   uint32_t index, int op, value_t *value,
                                   int line, int column);
SKI_JIT_SYSV value_t *ski_jit_incdec_upvalue(function_def *def,
                                 uint32_t index, int delta, int prefix,
                                 int line, int column);
SKI_JIT_SYSV size_t ski_jit_push_cell_mark(ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_close_cells(ski::jit::thread_state *ts,
                           size_t mark);
SKI_JIT_SYSV void ski_jit_push_frame_scope(function_def *def);
SKI_JIT_SYSV void ski_jit_frame_scope_pushed(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV size_t ski_jit_push_handler_mark(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_discard_handlers(
    ski::jit::thread_state *ts, size_t mark);
SKI_JIT_SYSV int ski_jit_push_handler(ski::jit::thread_state *ts,
                                          int kind, int32_t target,
                                          int32_t stack_depth, int flags,
                                          uint64_t loc);
SKI_JIT_SYSV void ski_jit_pop_handler(ski::jit::thread_state *ts,
                                          size_t mark);
SKI_JIT_SYSV void ski_jit_enter_handler_body(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_leave_handler_body(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV int ski_jit_check_result(ski::jit::thread_state *ts,
                                          value_t **slot, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_bind_name(ski::jit::thread_state *ts,
                                            value_t **slot, const char *name,
                                            int is_const, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_bind_func(ski::jit::thread_state *ts,
                                            value_t *value,
                                            const ski::bc::Proto *proto,
                                            uint32_t name_index, int exported,
                                            uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_bind_type_args(
    value_t *value,
    const std::vector<std::shared_ptr<const struct type_constraint>> *args);
SKI_JIT_SYSV value_t *ski_jit_import(const ski::bc::Proto *proto,
                                         uint32_t index, value_t **slots,
                                         uint32_t slot_index, uint64_t loc);
SKI_JIT_SYSV void ski_jit_recover(ski::jit::thread_state *ts,
                                      value_t *value, uint64_t loc);
SKI_JIT_SYSV void ski_jit_pass(ski::jit::thread_state *ts,
                                   value_t *value, uint64_t loc);
SKI_JIT_SYSV int64_t ski_jit_unwind(ski::jit::thread_state *ts,
                                        size_t mark);
SKI_JIT_SYSV value_t *ski_jit_take_unwind_value(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_drop_slots(value_t **slots, uint32_t count);
SKI_JIT_SYSV void ski_jit_clear_slot(ski::jit::thread_state *ts,
                                         value_t **slot);
SKI_JIT_SYSV int ski_jit_defer_push(ski::jit::thread_state *ts,
                                        const ski::bc::Proto *proto,
                                        uint32_t index, value_t **frame_values,
                                        function_def *def, uint64_t loc);
SKI_JIT_SYSV void ski_jit_push_defer_scope(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_pop_defer_scope(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_enter_defer_frame(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV int ski_jit_run_frame_defers(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV value_t *ski_jit_closure(
    ski::jit::thread_state *ts, function_def *def,
    const ski::bc::Proto *proto, uint32_t const_index,
    value_t **frame_values, uint64_t loc);
SKI_JIT_SYSV void ski_jit_push_scope();
SKI_JIT_SYSV void ski_jit_pop_scope(ski::jit::thread_state *ts);
SKI_JIT_SYSV value_t *ski_jit_new_list(value_t **items, uint32_t count,
                            uint32_t frozen, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_new_dict(value_t **items, uint32_t count, int line,
                            int column);
SKI_JIT_SYSV int ski_jit_bind_patterns(function_def *def, value_t **values,
                            uint32_t argc);
SKI_JIT_SYSV value_t *ski_jit_invoke(value_t *callee, value_t **args, uint32_t argc,
                          int line, int column);
SKI_JIT_SYSV value_t *ski_jit_invoke_raw(value_t *callee, value_t **args,
                             uint32_t argc, int line, int column);
/*
 * Fast-path resolver used by generated CALL sites.  Returns the native entry
 * of an already-compiled callee, or null when the generic invoke path must be
 * used.  It does not consume `callee` or `args`.
 */
SKI_JIT_SYSV void *ski_jit_direct_target(value_t *callee, value_t **args,
                                             uint32_t argc,
                                             ski::jit::thread_state *ts,
                                             function_def **def_out);
SKI_JIT_SYSV void ski_jit_set_call_location(int line, int column);
SKI_JIT_SYSV value_t *ski_jit_invoke_method_cached(
    value_t *receiver, const char *name, value_t **args, uint32_t argc,
    ski::bc::MethodCallCacheEntry *cache,
    ski::jit::thread_state *ts);
char ski_jit_method_fallback_marker = 0;
SKI_JIT_SYSV value_t *ski_jit_tail_invoke(value_t *callee, value_t **args,
                               uint32_t argc, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_invoke_method(
    value_t *receiver, const char *name, value_t **args, uint32_t argc,
    int line, int column, uint32_t store_back);
SKI_JIT_SYSV value_t *ski_jit_list_append_self(
    value_t *callee, value_t *list, value_t **args, uint32_t argc,
    int line, int column);
SKI_JIT_SYSV value_t *ski_jit_list_concat_self(value_t *left,
                                                   value_t *right,
                                                   int line, int column);
SKI_JIT_SYSV value_t *ski_jit_string_append_self(
    value_t *left, value_t *right, int line, int column);
SKI_JIT_SYSV int ski_jit_tail_self(ski::jit::thread_state *ts,
                        function_def *current_def, value_t *callee,
                        value_t **params, value_t **args, uint32_t argc);
SKI_JIT_SYSV value_t *ski_jit_tail_request(ski::jit::thread_state *ts,
                                value_t *callee, value_t **args,
                                uint32_t argc);
SKI_JIT_SYSV size_t ski_jit_push_roots(ski::jit::thread_state *ts,
                                           value_t **values,
                                           uint32_t count);
SKI_JIT_SYSV void ski_jit_pop_roots(ski::jit::thread_state *ts,
                                        size_t mark);
SKI_JIT_SYSV value_t *ski_jit_define_slot(const ski::bc::SlotDesc *desc,
                               value_t *value, value_t **dest, int line,
                               int column);
SKI_JIT_SYSV value_t *ski_jit_load_slot(value_t *value, int line, int column);
SKI_JIT_SYSV int ski_jit_control_needs_unwind(
    ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_pop_handlers(
    ski::jit::thread_state *ts, size_t target, int body_depth);
SKI_JIT_SYSV value_t *ski_jit_call_spread(
    const ski::bc::CallDesc *desc, value_t **args, uint32_t argc,
    value_t *callee);
SKI_JIT_SYSV int ski_jit_switch_check(value_t *subject);
SKI_JIT_SYSV value_t *ski_jit_case_match(value_t *subject, value_t *values);
SKI_JIT_SYSV int ski_jit_match_begin(
    const ski::bc::Proto *proto, uint32_t index, value_t *subject);
SKI_JIT_SYSV value_t *ski_jit_match_test(
    const ski::bc::Proto *proto, uint32_t index, value_t *subject,
    value_t **values, int flags);
SKI_JIT_SYSV int ski_jit_match_bind(
    const ski::bc::Proto *proto, uint32_t index, value_t *subject,
    value_t **values, int flags);
SKI_JIT_SYSV value_t *ski_jit_is_type(
    const ski::bc::Proto *proto, uint32_t index, value_t *value,
    int line, int column);
SKI_JIT_SYSV value_t *ski_jit_store_param(
    const ski::bc::Proto *proto, uint32_t index, value_t **dest,
    value_t *value, int is_const, uint64_t packed_loc);
SKI_JIT_SYSV value_t *ski_jit_store_slot(const ski::bc::SlotDesc *desc,
                              value_t *value, value_t **dest, int line,
                              int column);
SKI_JIT_SYSV value_t *ski_jit_compound_slot(const ski::bc::SlotDesc *desc,
                                 value_t *value, value_t **dest, int op,
                                 uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_incdec_slot(const ski::bc::SlotDesc *desc,
                               value_t **dest, int delta, int prefix,
                               uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_compound_param(
    function_def *def, uint32_t index, value_t *value, value_t **dest,
    int op, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_incdec_param(
    function_def *def, uint32_t index, int delta, int prefix,
    value_t **dest, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_slot_binary(value_t *left, value_t *right,
                               value_t **dest,
                               const ski::bc::SlotDesc *desc, int op,
                               uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_slot_binary_const(value_t *left,
                                     const value_t *constant,
                                     value_t **dest,
                                     const ski::bc::SlotDesc *desc,
                                     int op, uint64_t loc);
SKI_JIT_SYSV value_t *ski_jit_new_enum(
    const ski::bc::ConstructDesc *desc, value_t **fields);
SKI_JIT_SYSV value_t *ski_jit_new_struct(const ski::bc::ConstructDesc *desc,
                              value_t **fields);
SKI_JIT_SYSV value_t *ski_jit_get_index(
    value_t *container, value_t *index, int field, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_get_field(value_t *container, const char *name, int line,
                             int column);
SKI_JIT_SYSV value_t *ski_jit_get_index_cached(
    value_t *container, value_t *index,
    ski::bc::IndexReadCacheEntry *cache, int line, int column);
SKI_JIT_SYSV value_t *ski_jit_get_index_base_cached(
    const ski::bc::IndexDesc *desc, value_t **base_slot, value_t *key,
    ski::bc::IndexReadCacheEntry *cache, uint64_t packed_loc);
SKI_JIT_SYSV value_t *ski_jit_assign_index(const ski::bc::IndexDesc *desc,
                                value_t **indices, value_t *value,
                                value_t **base_slot, uint64_t packed_loc);
SKI_JIT_SYSV value_t *ski_jit_compound_index(
    const ski::bc::IndexDesc *desc, value_t **indices, value_t *value,
    value_t **base_slot, int op, uint64_t packed_loc);
SKI_JIT_SYSV value_t *ski_jit_incdec_index(
    const ski::bc::IndexDesc *desc, value_t **indices, int delta,
    int prefix, value_t **base_slot, uint64_t packed_loc);
SKI_JIT_SYSV value_t *ski_jit_invoke_typed(
    value_t *callee, value_t **args, uint32_t argc, int line, int column,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *type_args);
SKI_JIT_SYSV int ski_jit_enter(ski::jit::thread_state *ts, function_def *def,
                               value_t **args, uint32_t argc,
                               int64_t *type_env_mark);
SKI_JIT_SYSV void ski_jit_leave(ski::jit::thread_state *ts);
SKI_JIT_SYSV void ski_jit_type_env_restore(int64_t mark);
SKI_JIT_SYSV void ski_jit_coerce_return(function_def *def,
                                        value_t **result);
SKI_JIT_SYSV void ski_jit_cleanup(ski::jit::thread_state *ts, value_t **values,
                       uint32_t count);
SKI_JIT_SYSV int ski_jit_check_interrupt();
SKI_JIT_SYSV void ski_jit_gc_safepoint(ski::jit::thread_state *ts);
}

namespace {

using ski::jit::internal::read_bool_env;

struct JitRuntimeState {
    asmjit::JitRuntime runtime;
    std::mutex mutex;
};

JitRuntimeState &runtime_state() {
    static JitRuntimeState state;
    return state;
}

template <typename Fn>
uint64_t fn_address(Fn fn) {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(fn));
}

constexpr int kTsOff = 8;
constexpr int kDefOff = 16;
constexpr int kResultOff = 24;
constexpr int kStatusOff = 32;
#if defined(_WIN32)
constexpr int kSavedRdiOff = 40;
constexpr int kSavedRsiOff = 48;
constexpr int kRootMarkOff = 56;
constexpr int kDirectDefOff = 64;
constexpr int kCellMarkOff = 72;
constexpr int kHandlerMarkOff = 80;
constexpr int kTypeEnvMarkOff = 88;
constexpr int kHeaderSize = 96;
#else
constexpr int kRootMarkOff = 40;
constexpr int kDirectDefOff = 48;
constexpr int kCellMarkOff = 56;
constexpr int kHandlerMarkOff = 64;
constexpr int kTypeEnvMarkOff = 72;
constexpr int kHeaderSize = 80;
#endif

int slot_op_char(uint8_t opcode) {
    switch (static_cast<ski::bc::Op>(opcode)) {
        case ski::bc::Op::Add: return '+';
        case ski::bc::Op::Sub: return '-';
        case ski::bc::Op::Mul: return '*';
        case ski::bc::Op::Div: return '/';
        case ski::bc::Op::Mod: return '%';
        case ski::bc::Op::BitAnd: return '&';
        case ski::bc::Op::BitOr: return '|';
        case ski::bc::Op::BitXor: return '^';
        case ski::bc::Op::Shl: return 's';
        case ski::bc::Op::Shr: return 'r';
        case ski::bc::Op::Ushr: return 'z';
        default: return 0;
    }
}

bool is_binary_op_char(int op) {
    switch (op) {
        case '+': case '-': case '*': case '/': case '%':
        case '&': case '|': case '^': case 's': case 'r': case 'z':
            return true;
        default:
            return false;
    }
}

uint64_t pack_loc(const ski::bc::SourceLoc &loc) {
    return (static_cast<uint64_t>(static_cast<uint32_t>(loc.line)) << 32) |
           static_cast<uint32_t>(loc.column);
}

} // namespace

namespace ski {
namespace jit {

struct JitCode {
    const ski::bc::Proto *proto = nullptr;
    asmjit::JitRuntime *runtime = nullptr;
    void (*entry)() = nullptr;
    size_t size = 0;
    bool top_level = false;
};

namespace {

invoke_fn g_invoke = nullptr;
invoke_typed_fn g_invoke_typed = nullptr;
invoke_fn g_raw_invoke = nullptr;
invoke_fn g_tail_invoke = nullptr;
construct_fn g_build_struct = nullptr;
enum_construct_fn g_enum_construct = nullptr;
bind_frame_fn g_bind_frame = nullptr;
match_op_fn g_match_op = nullptr;
direct_fn g_direct = nullptr;
/*
 * The VM bridge installs the cached method dispatcher at runtime.  Keeping it
 * behind a callback lets libski_jit stay independent of the interpreter
 * layer that owns struct/type metadata.
 */
invoke_method_cached_fn g_invoke_method_cached = nullptr;
generator_test_fn g_generator_test = nullptr;
generator_step_fn g_generator_step = nullptr;
build_enum_fn g_build_enum = nullptr;
run_defer_scope_fn g_run_defer_scope = nullptr;
import_fn g_import = nullptr;

} // namespace

void set_invoke(invoke_fn fn) { g_invoke = fn; }
invoke_fn invoke() { return g_invoke; }
void set_invoke_typed(invoke_typed_fn fn) { g_invoke_typed = fn; }
invoke_typed_fn invoke_typed() { return g_invoke_typed; }
void set_raw_invoke(invoke_fn fn) { g_raw_invoke = fn; }
invoke_fn raw_invoke() { return g_raw_invoke; }
void set_tail_invoke(invoke_fn fn) { g_tail_invoke = fn; }
invoke_fn tail_invoke() { return g_tail_invoke; }
void set_construct(construct_fn fn) { g_build_struct = fn; }
construct_fn construct() { return g_build_struct; }
void set_enum_construct(enum_construct_fn fn) { g_enum_construct = fn; }
enum_construct_fn enum_construct() { return g_enum_construct; }
void set_bind_frame(bind_frame_fn fn) { g_bind_frame = fn; }
bind_frame_fn bind_frame() { return g_bind_frame; }
void set_match_op(match_op_fn fn) { g_match_op = fn; }
match_op_fn match_op() { return g_match_op; }
void set_direct(direct_fn fn) { g_direct = fn; }
direct_fn direct() { return g_direct; }
void set_invoke_method_cached(invoke_method_cached_fn fn) {
    g_invoke_method_cached = fn;
}
invoke_method_cached_fn invoke_method_cached() {
    return g_invoke_method_cached;
}
value_t *method_fallback_marker() {
    return reinterpret_cast<value_t *>(&ski_jit_method_fallback_marker);
}
void set_generator_test(generator_test_fn fn) { g_generator_test = fn; }
generator_test_fn generator_test() { return g_generator_test; }
void set_generator_step(generator_step_fn fn) { g_generator_step = fn; }
generator_step_fn generator_step() { return g_generator_step; }
void set_build_enum(build_enum_fn fn) { g_build_enum = fn; }
build_enum_fn build_enum() { return g_build_enum; }
void set_run_defer_scope(run_defer_scope_fn fn) { g_run_defer_scope = fn; }
run_defer_scope_fn run_defer_scope() { return g_run_defer_scope; }
void set_import(import_fn fn) { g_import = fn; }
import_fn import() { return g_import; }

bool available() {
    static int state = -1;
    if (state < 0)
        state = read_bool_env("SKI_JIT", true) ? 1 : 0;
    return state != 0;
}

bool can_compile(const ski::bc::Proto &proto, bool top_level,
                 bool pattern_frame) {
    auto reject = [&](const char *why) {
        if (read_bool_env("SKI_JIT_DEBUG", false))
            std::fprintf(stderr, "[jit] reject %s: %s\n",
                         proto.name.empty() ? "<anonymous>"
                                            : proto.name.c_str(),
                         why);
        return false;
    };
    /*
     * Name-based locals are compiled through scope helpers, and the prologue
     * binds direct parameters into the frame.  A top-level statement has no
     * parameters; only its name-mode form is compiled because the plain form
     * would route calls through the generic (non-tail) path.
     */
    const bool frame_shape_ok =
        proto.params_direct || (top_level && proto.nparams == 0) ||
        pattern_frame;
    if (!frame_shape_ok)
        return reject("frame shape");
    if (proto.uses_defers) {
        if (proto.uses_handlers)
            return reject("handler + defer");
        if (top_level)
            return reject("top-level defer");
    }
    /* Top-level statements execute in the global scope; keep handler
     * statements on the VM path. */
    if (top_level && proto.uses_handlers)
        return reject("top-level handler");
    if (proto_may_suspend(proto))
        return reject("suspend");
    if (proto.variadic)
        return reject("variadic");
    if (proto.nparams != proto.required_params)
        return reject("default parameters");
    if (proto.stack_depth.size() < proto.code.size())
        return reject("stack depth");

    const uint64_t value_count =
        static_cast<uint64_t>(proto.nparams) + proto.slots.size() +
        proto.max_stack + proto.iters.size();
    if (value_count > 512)
        return reject("frame too large");

    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::Nop:
            case ski::bc::Op::LoadNull:
            case ski::bc::Op::Add:
            case ski::bc::Op::Sub:
            case ski::bc::Op::Mul:
            case ski::bc::Op::Div:
            case ski::bc::Op::Mod:
            case ski::bc::Op::BitAnd:
            case ski::bc::Op::BitOr:
            case ski::bc::Op::BitXor:
            case ski::bc::Op::Shl:
            case ski::bc::Op::Shr:
            case ski::bc::Op::Ushr:
            case ski::bc::Op::Neg:
            case ski::bc::Op::Not:
            case ski::bc::Op::BitNot:
            case ski::bc::Op::Jump:
            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue:
            case ski::bc::Op::CmpJump:
            case ski::bc::Op::CmpEq:
            case ski::bc::Op::CmpNe:
            case ski::bc::Op::CmpLt:
            case ski::bc::Op::CmpLe:
            case ski::bc::Op::CmpGt:
            case ski::bc::Op::CmpGe:
                break;
            case ski::bc::Op::LoadParam:
            case ski::bc::Op::StoreParam:
                if (ins.b >= proto.nparams)
                    return reject("parameter index");
                break;
            case ski::bc::Op::CompoundParam:
                if (ins.b >= proto.nparams || !is_binary_op_char(ins.flags))
                    return reject("compound parameter");
                break;
            case ski::bc::Op::IncDecParam:
                if (ins.b >= proto.nparams)
                    return reject("incdec parameter");
                break;
            case ski::bc::Op::CallSpread:
                if (ins.b >= proto.call_descs.size())
                    return reject("call descriptor");
                if (ins.flags & 1)
                    return reject("fiber launch call");
                break;
            case ski::bc::Op::Call:
                /* `launch f()` uses flags & 1 to start a new fiber.  The JIT
                 * call helpers do not implement fiber launch, so compiling
                 * such a call would invoke the callee synchronously in the
                 * caller's fiber and misattribute its control flow (e.g. a
                 * `fail` would escape as an uncaught error instead of being
                 * reported as a detached task failure). */
                if (ins.flags & 1)
                    return reject("fiber launch call");
                break;
            case ski::bc::Op::CallMethod:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("call-method constant");
                break;
            case ski::bc::Op::ListAppendSelf:
            case ski::bc::Op::ListConcatSelf:
            case ski::bc::Op::StringAppendSelf:
                break;
            case ski::bc::Op::TailCall:
                /* Defensive: compile_call() never sets launch on a tail call,
                 * but the JIT call path is synchronous either way. */
                if (ins.flags & 1)
                    return reject("launch tail call");
                if (top_level)
                    return reject("top-level tail call");
                break;
            case ski::bc::Op::StoreBack:
            case ski::bc::Op::StoreResultBack:
                switch (ins.flags) {
                    case 0:
                        if (ins.b >= proto.slots.size())
                            return reject("store back slot");
                        break;
                    case 1:
                        if (ins.b >= proto.nparams)
                            return reject("store back parameter");
                        break;
                    case 2:
                        if (ins.b >= proto.upvalues.size())
                            return reject("store back upvalue");
                        break;
                    case 3:
                    case 4:
                        if (ins.b >= proto.consts.size() ||
                            proto.consts[ins.b].kind !=
                                ski::bc::ConstantKind::Name)
                            return reject("store back name");
                        break;
                    default:
                        return reject("store back kind");
                }
                break;
            case ski::bc::Op::StoreBackPlace:
            case ski::bc::Op::StoreResultBackPlace: {
                if (ins.b >= proto.store_back_descs.size())
                    return reject("store back place");
                const ski::bc::StoreBackDesc &place =
                    proto.store_back_descs[ins.b];
                if (place.index_desc >= proto.index_ops.size())
                    return reject("store back place descriptor");
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[place.index_desc];
                if (desc.fields.empty())
                    return reject("store back place fields");
                if (desc.fields.size() + 1 > 16)
                    return reject("store back place scratch");
                for (uint32_t slot : place.index_slots)
                    if (slot >= proto.slots.size())
                        return reject("store back place slot");
                using ski::bc::IndexBaseKind;
                if (desc.base_kind == IndexBaseKind::Slot ||
                    desc.base_kind == IndexBaseKind::Param) {
                    const size_t limit =
                        desc.base_kind == IndexBaseKind::Slot
                            ? proto.slots.size()
                            : proto.nparams;
                    if (desc.base_index >= limit)
                        return reject("store back place base");
                } else if (desc.base_kind == IndexBaseKind::Upvalue) {
                    if (desc.base_index >= proto.upvalues.size())
                        return reject("store back place upvalue");
                } else if (desc.base_kind != IndexBaseKind::Global &&
                           desc.base_kind != IndexBaseKind::Name) {
                    return reject("store back place base kind");
                }
                break;
            }
            case ski::bc::Op::PopHandlers:
                break;
            case ski::bc::Op::SwitchCheck:
            case ski::bc::Op::CaseMatch:
                break;
            case ski::bc::Op::MatchBegin:
                if (ins.b >= proto.match_arms.size())
                    return reject("match arm index");
                break;
            case ski::bc::Op::MatchTest:
            case ski::bc::Op::MatchBind:
                if (ins.b >= proto.patterns.size())
                    return reject("pattern index");
                break;
            case ski::bc::Op::IsType:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Type)
                    return reject("is-type constant");
                break;
            case ski::bc::Op::Return:
            case ski::bc::Op::PushScope:
            case ski::bc::Op::PopScope:
            case ski::bc::Op::Pop:
            case ski::bc::Op::Dup:
            case ski::bc::Op::Swap:
            case ski::bc::Op::Fail:
            case ski::bc::Op::Pass:
            case ski::bc::Op::Recover:
            case ski::bc::Op::CheckResult:
            case ski::bc::Op::EnterHandlerBody:
            case ski::bc::Op::LeaveHandlerBody:
            case ski::bc::Op::PopHandler:
                if (top_level &&
                    static_cast<ski::bc::Op>(ins.op) ==
                        ski::bc::Op::Return)
                    return reject("top-level return");
                break;
            case ski::bc::Op::PushFailHandler:
            case ski::bc::Op::PushRecoverHandler:
                if (ins.b >= proto.code.size())
                    return reject("handler target");
                break;
            case ski::bc::Op::BindName:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("bind name constant");
                if (ins.a != UINT16_MAX && ins.a >= proto.slots.size())
                    return reject("bind name slot");
                break;
            case ski::bc::Op::BindFunc:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("bind func name");
                break;
            case ski::bc::Op::Import:
                if (ins.a >= proto.imports.size())
                    return reject("import descriptor");
                if (ins.b != UINT32_MAX && ins.b >= proto.slots.size())
                    return reject("import slot");
                for (const ski::bc::ImportSelectionDesc &sel :
                     proto.imports[ins.a].selections)
                    if (sel.slot != UINT32_MAX &&
                        sel.slot >= proto.slots.size())
                        return reject("import selection slot");
                break;
            case ski::bc::Op::RuntimeError:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("runtime-error message");
                break;
            case ski::bc::Op::DeferPush:
                if (ins.b >= proto.defer_protos.size())
                    return reject("defer descriptor");
                break;
            case ski::bc::Op::LoadConst:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Value ||
                    !proto.consts[ins.b].value)
                    return reject("load-const");
                break;
            case ski::bc::Op::LoadGlobal:
            case ski::bc::Op::StoreGlobal:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("global constant");
                break;
            case ski::bc::Op::CompoundGlobal:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name ||
                    !is_binary_op_char(ins.flags))
                    return false;
                break;
            case ski::bc::Op::IncDecGlobal:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return false;
                break;
            case ski::bc::Op::LoadUpvalue:
            case ski::bc::Op::StoreUpvalue:
                if (ins.b >= proto.upvalues.size())
                    return false;
                break;
            case ski::bc::Op::CompoundUpvalue:
                if (ins.b >= proto.upvalues.size() ||
                    !is_binary_op_char(ins.flags))
                    return false;
                break;
            case ski::bc::Op::IncDecUpvalue:
                if (ins.b >= proto.upvalues.size())
                    return false;
                break;
            case ski::bc::Op::Closure:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Function ||
                    !proto.consts[ins.b].function)
                    return reject("closure constant");
                break;
            case ski::bc::Op::BindTypeArgs:
                if (ins.b >= proto.call_descs.size())
                    return reject("bind type args descriptor");
                break;
            case ski::bc::Op::LoadSlot:
            case ski::bc::Op::StoreSlot:
            case ski::bc::Op::ClearSlot:
                if (ins.b >= proto.slots.size())
                    return reject("slot index");
                break;
            case ski::bc::Op::CompoundSlot:
                if (ins.b >= proto.slots.size() ||
                    !is_binary_op_char(ins.flags))
                    return false;
                break;
            case ski::bc::Op::IncDecSlot:
                if (ins.b >= proto.slots.size())
                    return false;
                break;
            case ski::bc::Op::DefineSlot:
                if (ins.b >= proto.slots.size() || (ins.flags & 1) == 0)
                    return reject("define slot");
                break;
            case ski::bc::Op::BinarySlots: {
                const uint32_t left = ins.a;
                const uint32_t right = ins.b & 0xffffu;
                const uint32_t dest = ins.b >> 16;
                if (left >= proto.slots.size() ||
                    right >= proto.slots.size() ||
                    dest >= proto.slots.size() ||
                    slot_op_char(ins.flags) == 0)
                    return false;
                break;
            }
            case ski::bc::Op::BinarySlotConst:
                if (ins.a >= proto.slots.size() ||
                    ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Value ||
                    !proto.consts[ins.b].value ||
                    slot_op_char(ins.flags) == 0)
                    return false;
                break;
            case ski::bc::Op::NewList:
                if (proto.stack_depth[pc] < static_cast<int>(ins.b))
                    return false;
                break;
            case ski::bc::Op::NewDict:
                if (proto.stack_depth[pc] <
                    static_cast<int>(ins.b) * 2)
                    return false;
                break;
            case ski::bc::Op::NewStruct:
            case ski::bc::Op::NewEnum: {
                if (ins.b >= proto.constructs.size())
                    return false;
                const ski::bc::ConstructDesc &desc =
                    proto.constructs[ins.b];
                const int depth = proto.stack_depth[pc];
                if (depth < static_cast<int>(desc.fields.size()))
                    return false;
                for (bool spread : desc.spread)
                    if (spread)
                        return false;
                break;
            }
            case ski::bc::Op::GetIndex:
            case ski::bc::Op::GetField:
                break;
            case ski::bc::Op::GetFieldName:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("field-name constant");
                break;
            case ski::bc::Op::GetFieldOrEnum:
                if (ins.b >= proto.field_or_enum.size())
                    return reject("field-or-enum descriptor");
                break;
            case ski::bc::Op::GetIndexCached:
                if (ins.b >= proto.index_read_ic.size())
                    return reject("index-read descriptor");
                break;
            case ski::bc::Op::GetIndexBaseCached: {
                if (ins.b >= proto.index_ops.size())
                    return reject("index-read-base descriptor");
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[ins.b];
                if (desc.fields.size() != 1)
                    return reject("index-read-base fields");
                using ski::bc::IndexBaseKind;
                if (desc.base_kind == IndexBaseKind::Slot ||
                    desc.base_kind == IndexBaseKind::Param) {
                    const size_t limit =
                        desc.base_kind == IndexBaseKind::Slot
                            ? proto.slots.size()
                            : proto.param_names.size();
                    if (desc.base_index >= limit)
                        return reject("index-read-base slot");
                } else if (desc.base_kind != IndexBaseKind::Global) {
                    return reject("index-read-base kind");
                }
                if (desc.read_cache != UINT32_MAX &&
                    desc.read_cache >= proto.index_read_ic.size())
                    return reject("index-read-base cache");
                if (desc.const_key != UINT32_MAX) {
                    if (desc.const_key >= proto.consts.size() ||
                        proto.consts[desc.const_key].kind !=
                            ski::bc::ConstantKind::Value ||
                        !proto.consts[desc.const_key].value)
                        return reject("index-read-base key");
                }
                break;
            }
            case ski::bc::Op::AssignIndex:
            case ski::bc::Op::CompoundIndex:
            case ski::bc::Op::IncDecIndex: {
                if (ins.b >= proto.index_ops.size())
                    return reject("index-write descriptor");
                if (static_cast<ski::bc::Op>(ins.op) ==
                        ski::bc::Op::CompoundIndex &&
                    !is_binary_op_char(ins.flags))
                    return reject("compound index operator");
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[ins.b];
                if (desc.fields.empty())
                    return reject("index-write fields");
                using ski::bc::IndexBaseKind;
                if (desc.base_kind == IndexBaseKind::Slot ||
                    desc.base_kind == IndexBaseKind::Param) {
                    const size_t limit =
                        desc.base_kind == IndexBaseKind::Slot
                            ? proto.slots.size()
                            : proto.nparams;
                    if (desc.base_index >= limit)
                        return reject("index-write base slot");
                } else if (desc.base_kind == IndexBaseKind::Upvalue) {
                    if (desc.base_index >= proto.upvalues.size())
                        return reject("index-write upvalue");
                } else if (desc.base_kind != IndexBaseKind::Global &&
                           desc.base_kind != IndexBaseKind::Name) {
                    return reject("index-write base kind");
                }
                break;
            }
            case ski::bc::Op::LoadName:
            case ski::bc::Op::StoreName:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return reject("name constant");
                break;
            case ski::bc::Op::CompoundName:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name ||
                    !is_binary_op_char(ins.flags))
                    return false;
                break;
            case ski::bc::Op::IncDecName:
            case ski::bc::Op::CheckRedefine:
                if (ins.b >= proto.consts.size() ||
                    proto.consts[ins.b].kind !=
                        ski::bc::ConstantKind::Name)
                    return false;
                break;
            case ski::bc::Op::DefineName:
                if (ins.b >= proto.decls.size() || (ins.flags & 1) == 0)
                    return false;
                break;
            case ski::bc::Op::IterNew:
            case ski::bc::Op::IterEnd: {
                if (ins.a >= proto.iters.size())
                    return reject("iterator index");
                const ski::bc::IterDesc &desc = proto.iters[ins.a];
                if (desc.key_slot >= proto.slots.size())
                    return reject("iterator key slot");
                if (desc.two_vars && desc.value_slot >= proto.slots.size())
                    return reject("iterator value slot");
                break;
            }
            case ski::bc::Op::IterNext: {
                if (ins.a >= proto.iters.size() ||
                    ins.b > proto.code.size())
                    return reject("iterator target");
                const ski::bc::IterDesc &desc = proto.iters[ins.a];
                if (desc.key_slot >= proto.slots.size())
                    return reject("iterator key slot");
                if (desc.two_vars && desc.value_slot >= proto.slots.size())
                    return reject("iterator value slot");
                break;
            }
            default:
                if (read_bool_env("SKI_JIT_DEBUG", false))
                    std::fprintf(stderr, "[jit] unsupported op %s in %s\n",
                                 ski::bc::op_name(
                                     static_cast<ski::bc::Op>(ins.op)),
                                 proto.name.empty() ? "<anonymous>"
                                                    : proto.name.c_str());
                return false;
        }
    }
    return true;
}

#if defined(__x86_64__) || defined(_M_X64)

JitCode *compile(const ski::bc::Proto &proto, bool top_level,
                 bool pattern_frame) {
    if (!available() || !can_compile(proto, top_level, pattern_frame))
        return nullptr;
    if (proto.call_method_ic.size() < proto.code.size())
        proto.call_method_ic.resize(proto.code.size());

    asmjit::JitRuntime &rt = runtime_state().runtime;
    asmjit::CodeHolder code;
    if (code.init(rt.environment(), rt.cpu_features()) != asmjit::kErrorOk)
        return nullptr;

    asmjit::StringLogger logger;
    const bool dump = read_bool_env("SKI_JIT_DUMP", false);
    if (dump)
        code.set_logger(&logger);

    asmjit::x86::Assembler a(&code);

    std::vector<asmjit::Label> labels(proto.code.size());
    for (asmjit::Label &label : labels)
        label = a.new_label();
    const asmjit::Label end_label = a.new_label();
    const asmjit::Label abort_label = a.new_label();
    const asmjit::Label epilogue_label = a.new_label();

    /* Bytecode targets of PUSH_*_HANDLER, used by the abort trampoline. */
    std::vector<uint32_t> handler_targets;
    std::vector<int> handler_depths;
    std::vector<asmjit::Label> handler_dispatch;
    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        const ski::bc::Op op = static_cast<ski::bc::Op>(ins.op);
        if (op != ski::bc::Op::PushFailHandler &&
            op != ski::bc::Op::PushRecoverHandler)
            continue;
        if (std::find(handler_targets.begin(), handler_targets.end(),
                      ins.b) != handler_targets.end())
            continue;
        handler_targets.push_back(ins.b);
        /* The handler is entered with the raised value on the stack; the
         * verifier does not model that edge, so derive the depth from the
         * push site instead of stack_depth[target]. */
        handler_depths.push_back(
            pc < proto.stack_depth.size() ? proto.stack_depth[pc] + 1 : 0);
        handler_dispatch.push_back(a.new_label());
    }

    /*
     * The VM polls g_interrupted every 1024 instructions.  Generated code
     * must do the same at loop headers, otherwise a JIT-compiled tight loop
     * cannot be stopped with Ctrl-C.  A poll at the header (instead of at
     * the branching instruction) also avoids clobbering flags that CmpJump
     * carries into its conditional branch.  Self tail calls jump back to pc 0
     * without a bytecode branch, so mark that header as well.
     */
    std::vector<bool> poll_at(labels.size(), false);
    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::Jump:
            case ski::bc::Op::CmpJump:
            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue:
                if (ins.b < labels.size() && ins.b <= pc)
                    poll_at[ins.b] = true;
                break;
            case ski::bc::Op::TailCall:
                if (!proto.code.empty())
                    poll_at[0] = true;
                break;
            default:
                break;
        }
    }

    const uint32_t iter_count =
        static_cast<uint32_t>(proto.iters.size());
    /* 32 bytes per iterator: index, count, flags, padding. */
    const int iter_stride = 32;
    const int iter_bytes = static_cast<int>(iter_count) * iter_stride;
    /* StoreBack/StoreBackPlace use temporary operand slots above the
     * verifier-computed stack depth.  Reserve scratch so those writes cannot
     * reach the frame header. */
    constexpr uint32_t kStoreBackScratch = 16;
    const uint32_t value_count =
        proto.nparams + static_cast<uint32_t>(proto.slots.size()) +
        proto.max_stack + iter_count + kStoreBackScratch;
    const int values_low =
        kHeaderSize + iter_bytes + static_cast<int>(value_count) * 8;
    const int frame_size = (values_low + 15) & ~15;
#if defined(_WIN32)
    /* Windows stack probing is only needed for large frames; fall back to VM. */
    if (frame_size > 3072)
        return nullptr;
#endif

    auto value_off = [&](uint32_t index) -> int {
        return -values_low + static_cast<int>(index) * 8;
    };
    auto param_off = [&](uint32_t index) -> int {
        return value_off(index);
    };
    auto slot_off = [&](uint32_t index) -> int {
        return value_off(proto.nparams + index);
    };
    auto stack_off = [&](int depth) -> int {
        return value_off(proto.nparams +
                         static_cast<uint32_t>(proto.slots.size()) +
                         static_cast<uint32_t>(depth));
    };
    /*
     * Iterator state lives in the frame header, directly below the fixed
     * header fields; the iterable value itself is kept in a hidden value slot
     * (see `stack_off(max_stack + index)`) so the existing frame root covers
     * it.
     */
    auto iter_state_off = [&](uint32_t index) -> int {
        return -(kHeaderSize + static_cast<int>(index) * iter_stride + 8);
    };
    auto target_label = [&](uint32_t target) -> asmjit::Label {
        return target < labels.size() ? labels[target] : end_label;
    };
    auto call_addr = [&](uint64_t address) {
        a.mov(asmjit::x86::r11, asmjit::imm(address));
        a.call(asmjit::x86::r11);
    };
    auto push_reg = [&](int depth, const asmjit::x86::Gp &reg) {
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                     stack_off(depth)),
              reg);
    };
    auto clear_slot = [&](int depth) {
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                     stack_off(depth)),
              asmjit::imm(0));
    };
    /*
     * Consume an operand known to be an int.  Interned small ints need no
     * work; allocate a branch around the helper for the uncommon case.
     */
    auto free_int_slot = [&](int depth) {
        asmjit::Label skip = a.new_label();
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, stack_off(depth)));
        a.cmp(asmjit::x86::byte_ptr(
                  asmjit::x86::rdi,
                  static_cast<int>(offsetof(int_value_t, interned))),
              asmjit::imm(0));
        a.jne(skip);
        call_addr(fn_address(&ski_jit_free));
        a.bind(skip);
        clear_slot(depth);
    };

    /* Prologue. */
    a.push(asmjit::x86::rbp);
    a.mov(asmjit::x86::rbp, asmjit::x86::rsp);
    a.sub(asmjit::x86::rsp, frame_size);
#if defined(_WIN32)
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kSavedRdiOff),
          asmjit::x86::rdi);
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kSavedRsiOff),
          asmjit::x86::rsi);
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff),
          asmjit::x86::rcx);
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff),
          asmjit::x86::rdx);
#else
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff),
          asmjit::x86::rdi);
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff),
          asmjit::x86::rsi);
#endif
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kResultOff),
          asmjit::imm(0));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kStatusOff),
          asmjit::imm(0));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kRootMarkOff),
          asmjit::imm(static_cast<int64_t>(-1)));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kCellMarkOff),
          asmjit::imm(static_cast<int64_t>(-1)));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kHandlerMarkOff),
          asmjit::imm(static_cast<int64_t>(-1)));
    if (proto.may_need_type_env) {
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTypeEnvMarkOff),
              asmjit::imm(static_cast<int64_t>(-1)));
    }
    a.xor_(asmjit::x86::eax, asmjit::x86::eax);
    for (uint32_t i = 0; i < value_count; ++i)
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                     value_off(i)),
              asmjit::x86::rax);
    for (uint32_t i = 0; i < iter_count * 4; ++i)
        a.mov(asmjit::x86::qword_ptr(
                  asmjit::x86::rbp, -(kHeaderSize + 8 + (int)i * 8)),
              asmjit::x86::rax);
    for (uint32_t i = 0; i < proto.nparams; ++i) {
#if defined(_WIN32)
        a.mov(asmjit::x86::rax,
              asmjit::x86::ptr(asmjit::x86::r8, i * 8));
#else
        a.mov(asmjit::x86::rax,
              asmjit::x86::ptr(asmjit::x86::rdx, i * 8));
#endif
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                     param_off(i)),
              asmjit::x86::rax);
    }

    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    a.mov(asmjit::x86::rsi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
#if defined(_WIN32)
    /* Native args arrive in r8/r9; map them to SysV rdx/rcx for the helper. */
    a.mov(asmjit::x86::rdx, asmjit::x86::r8);
    a.mov(asmjit::x86::rcx, asmjit::x86::r9);
#endif
    if (proto.may_need_type_env)
        a.lea(asmjit::x86::r8,
              asmjit::x86::ptr(asmjit::x86::rbp, -kTypeEnvMarkOff));
    else
        a.xor_(asmjit::x86::r8, asmjit::x86::r8);
    call_addr(fn_address(&ski_jit_enter));
    a.test(asmjit::x86::eax, asmjit::x86::eax);
    a.jz(abort_label);
    if (pattern_frame) {
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
        a.lea(asmjit::x86::rsi,
              asmjit::x86::ptr(asmjit::x86::rbp, -values_low));
        a.mov(asmjit::x86::edx, asmjit::imm(proto.nparams));
        call_addr(fn_address(&ski_jit_bind_patterns));
        a.test(asmjit::x86::eax, asmjit::x86::eax);
        a.jz(abort_label);
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
        call_addr(fn_address(&ski_jit_frame_scope_pushed));
    } else if ((proto.has_closures || proto.uses_names ||
                proto.uses_handlers) &&
               !top_level) {
        /* Name-based locals and closure creation both resolve through the
         * live scope chain, so such frames need their own scope.  Top-level
         * code deliberately runs in the global scope. */
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
        call_addr(fn_address(&ski_jit_push_frame_scope));
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
        call_addr(fn_address(&ski_jit_frame_scope_pushed));
    }
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    call_addr(fn_address(&ski_jit_push_cell_mark));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kCellMarkOff),
          asmjit::x86::rax);
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    call_addr(fn_address(&ski_jit_push_handler_mark));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kHandlerMarkOff),
          asmjit::x86::rax);
    if (proto.uses_defers) {
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
        call_addr(fn_address(&ski_jit_enter_defer_frame));
    }
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    a.lea(asmjit::x86::rsi,
          asmjit::x86::ptr(asmjit::x86::rbp, -values_low));
    a.mov(asmjit::x86::edx, asmjit::imm(value_count));
    call_addr(fn_address(&ski_jit_push_roots));
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kRootMarkOff),
          asmjit::x86::rax);
    a.jmp(proto.code.empty() ? end_label : labels[0]);

    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        a.bind(labels[pc]);
        if (poll_at[pc]) {
            call_addr(fn_address(&ski_jit_check_interrupt));
            a.test(asmjit::x86::eax, asmjit::x86::eax);
            a.jnz(abort_label);
            a.mov(asmjit::x86::rdi,
                  asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
            call_addr(fn_address(&ski_jit_gc_safepoint));
        }
        const int depth = proto.stack_depth[pc];
        if (depth < 0)
            continue;

        const ski::bc::Instr &ins = proto.code[pc];
        const ski::bc::SourceLoc loc =
            pc < proto.locs.size() ? proto.locs[pc]
                                   : ski::bc::SourceLoc();
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::Nop:
                break;

            case ski::bc::Op::LoadNull:
                call_addr(fn_address(&ski_jit_null));
                push_reg(depth, asmjit::x86::rax);
                break;

            case ski::bc::Op::LoadConst: {
                const ski::bc::Constant &constant = proto.consts[ins.b];
                const value_t *value = constant.value.get();
                bool shared_singleton = false;
                if (value) {
                    if (value->type == T_int)
                        shared_singleton =
                            ((const int_value_t *)value)->interned;
                    else if (value->type == T_bool ||
                             value->type == T_null)
                        shared_singleton = true;
                }
                if (shared_singleton) {
                    a.mov(asmjit::x86::rax,
                          asmjit::imm(fn_address(value)));
                    push_reg(depth, asmjit::x86::rax);
                } else {
                    a.mov(asmjit::x86::rdi,
                          asmjit::imm(fn_address(value)));
                    call_addr(fn_address(&ski_jit_dup));
                    push_reg(depth, asmjit::x86::rax);
                    a.test(asmjit::x86::rax, asmjit::x86::rax);
                    a.jz(abort_label);
                }
                break;
            }

            case ski::bc::Op::LoadParam: {
                const asmjit::Label slow_load = a.new_label();
                const asmjit::Label load_done = a.new_label();
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             param_off(ins.b)));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(slow_load);
                a.cmp(asmjit::x86::dword_ptr(asmjit::x86::rax),
                      asmjit::imm(T_int));
                a.jne(slow_load);
                a.cmp(asmjit::x86::byte_ptr(
                          asmjit::x86::rax,
                          static_cast<int>(
                              offsetof(int_value_t, interned))),
                      asmjit::imm(0));
                a.je(slow_load);
                push_reg(depth, asmjit::x86::rax);
                a.jmp(load_done);
                a.bind(slow_load);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             param_off(ins.b)));
                call_addr(fn_address(&ski_jit_dup));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.bind(load_done);
                break;
            }

            case ski::bc::Op::StoreParam: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       param_off(ins.b)));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::r8d,
                      asmjit::imm((ins.b == 0 && proto.is_method &&
                                   !proto.inout_receiver)
                                      ? 1
                                      : 0));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_store_param));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::LoadGlobal:
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.a));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_global));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::LoadName:
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_name));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::StoreName: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_name));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CompoundName: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::ecx, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_name));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IncDecName:
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.a ? 1 : -1));
                a.mov(asmjit::x86::ecx,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_name));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::CheckRedefine:
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_check_redefine));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::DefineName: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rcx, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_define_name));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IterNew: {
                const int value_depth = depth - 1;
                const uint32_t desc_index = ins.a;
                a.lea(asmjit::x86::rdi,
                      asmjit::x86::ptr(
                          asmjit::x86::rbp,
                          stack_off(static_cast<int>(proto.max_stack) +
                                    static_cast<int>(desc_index))));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       iter_state_off(desc_index)));
                a.mov(asmjit::x86::rdx,
                      asmjit::imm(fn_address(&proto.iters[desc_index])));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_iter_new));
                clear_slot(value_depth);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IterNext: {
                const uint32_t desc_index = ins.a;
                const ski::bc::IterDesc &desc = proto.iters[desc_index];
                a.lea(asmjit::x86::rdi,
                      asmjit::x86::ptr(
                          asmjit::x86::rbp,
                          stack_off(static_cast<int>(proto.max_stack) +
                                    static_cast<int>(desc_index))));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       iter_state_off(desc_index)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(desc.key_slot)));
                if (desc.two_vars)
                    a.lea(asmjit::x86::rcx,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           slot_off(desc.value_slot)));
                else
                    a.xor_(asmjit::x86::ecx, asmjit::x86::ecx);
                a.mov(asmjit::x86::r8,
                      asmjit::imm(fn_address(&desc)));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_iter_next));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.js(abort_label);
                a.jnz(target_label(ins.b));
                break;
            }

            case ski::bc::Op::IterEnd:
                a.lea(asmjit::x86::rdi,
                      asmjit::x86::ptr(
                          asmjit::x86::rbp,
                          stack_off(static_cast<int>(proto.max_stack) +
                                    static_cast<int>(ins.a))));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       iter_state_off(ins.a)));
                call_addr(fn_address(&ski_jit_iter_end));
                break;

            case ski::bc::Op::StoreGlobal: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.a));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_global));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CompoundGlobal: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.a));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::r8d, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_global));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IncDecGlobal:
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.a));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::ecx,
                      asmjit::imm((ins.flags & 2) ? 1 : -1));
                a.mov(asmjit::x86::r8d,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_global));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::Closure: {
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::rdx,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::ecx, asmjit::imm(ins.b));
                a.lea(asmjit::x86::r8,
                      asmjit::x86::ptr(asmjit::x86::rbp, -values_low));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_closure));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::LoadUpvalue:
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_upvalue));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::StoreUpvalue: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_upvalue));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CompoundUpvalue: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_compound_upvalue));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IncDecUpvalue:
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.a ? 1 : -1));
                a.mov(asmjit::x86::ecx,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_incdec_upvalue));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::LoadSlot: {
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             slot_off(ins.b)));
                a.mov(asmjit::x86::esi, asmjit::imm(loc.line));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_slot));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::DefineSlot: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto.slots[ins.b])));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(ins.b)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_define_slot));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::StoreSlot: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto.slots[ins.b])));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(ins.b)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_slot));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CompoundSlot: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto.slots[ins.b])));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(ins.b)));
                a.mov(asmjit::x86::ecx, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_slot));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IncDecSlot:
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto.slots[ins.b])));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(ins.b)));
                a.mov(asmjit::x86::edx,
                      asmjit::imm(ins.a ? 1 : -1));
                a.mov(asmjit::x86::ecx,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_slot));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::CompoundParam: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.lea(asmjit::x86::rcx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       param_off(ins.b)));
                a.mov(asmjit::x86::r8d, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_param));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IncDecParam:
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::edx,
                      asmjit::imm(ins.a ? 1 : -1));
                a.mov(asmjit::x86::ecx,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.lea(asmjit::x86::r8,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       param_off(ins.b)));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_param));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;

            case ski::bc::Op::ClearSlot:
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(ins.b)));
                call_addr(fn_address(&ski_jit_clear_slot));
                break;

            case ski::bc::Op::BinarySlots: {
                const uint32_t left = ins.a;
                const uint32_t right = ins.b & 0xffffu;
                const uint32_t dest = ins.b >> 16;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             slot_off(left)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             slot_off(right)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(dest)));
                a.mov(asmjit::x86::rcx,
                      asmjit::imm(fn_address(&proto.slots[dest])));
                a.mov(asmjit::x86::r8d,
                      asmjit::imm(slot_op_char(ins.flags)));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_slot_binary));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::BinarySlotConst: {
                const uint32_t dest = ins.a;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             slot_off(dest)));
                a.mov(asmjit::x86::rsi,
                      asmjit::imm(fn_address(
                          proto.consts[ins.b].value.get())));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       slot_off(dest)));
                a.mov(asmjit::x86::rcx,
                      asmjit::imm(fn_address(&proto.slots[dest])));
                a.mov(asmjit::x86::r8d,
                      asmjit::imm(slot_op_char(ins.flags)));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_slot_binary_const));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::NewList: {
                const int count = static_cast<int>(ins.b);
                const int first = depth - count;
                a.lea(asmjit::x86::rdi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(first)));
                a.mov(asmjit::x86::esi, asmjit::imm(count));
                a.mov(asmjit::x86::edx,
                      asmjit::imm(static_cast<uint32_t>(ins.flags & 1)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_new_list));
                for (int i = first; i < depth; ++i)
                    clear_slot(i);
                push_reg(first, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::NewDict: {
                const int count = static_cast<int>(ins.b);
                const int first = depth - count * 2;
                a.lea(asmjit::x86::rdi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(first)));
                a.mov(asmjit::x86::esi, asmjit::imm(count));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_new_dict));
                for (int i = first; i < depth; ++i)
                    clear_slot(i);
                push_reg(first, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::NewStruct:
            case ski::bc::Op::NewEnum: {
                const ski::bc::ConstructDesc &desc =
                    proto.constructs[ins.b];
                const int count = static_cast<int>(desc.fields.size());
                const int first = depth - count;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(first)));
                if (static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::NewEnum)
                    call_addr(fn_address(&ski_jit_new_enum));
                else
                    call_addr(fn_address(&ski_jit_new_struct));
                for (int i = first; i < depth; ++i)
                    clear_slot(i);
                push_reg(first, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::GetIndex:
            case ski::bc::Op::GetField: {
                const int container_depth = depth - 2;
                const int index_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(container_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(index_depth)));
                a.mov(asmjit::x86::edx,
                      asmjit::imm(static_cast<int>(ins.op) ==
                                          static_cast<int>(
                                              ski::bc::Op::GetField)
                                      ? 1
                                      : 0));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_index));
                clear_slot(container_depth);
                clear_slot(index_depth);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(container_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::GetFieldName: {
                const int value_depth = depth - 1;
                const std::string &name = proto.consts[ins.b].name;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::imm(fn_address(name.c_str())));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_field));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::GetFieldOrEnum: {
                const ski::bc::FieldOrEnumDesc &desc =
                    proto.field_or_enum[ins.b];
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.mov(asmjit::x86::esi, asmjit::imm(loc.line));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_field_or_enum));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::GetIndexBaseCached: {
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[ins.b];
                const bool const_key = desc.const_key != UINT32_MAX;
                const int key_depth = depth - 1;
                const int result_depth = const_key ? depth : key_depth;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        a.lea(asmjit::x86::rsi,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               slot_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        a.lea(asmjit::x86::rsi,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               param_off(desc.base_index)));
                        break;
                    default:
                        a.xor_(asmjit::x86::esi, asmjit::x86::esi);
                        break;
                }
                if (const_key) {
                    a.mov(asmjit::x86::rdx,
                          asmjit::imm(fn_address(
                              proto.consts[desc.const_key].value.get())));
                } else {
                    a.mov(asmjit::x86::rdx,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 stack_off(key_depth)));
                }
                if (desc.read_cache < proto.index_read_ic.size()) {
                    a.mov(asmjit::x86::rcx,
                          asmjit::imm(fn_address(
                              &proto.index_read_ic[desc.read_cache])));
                } else {
                    a.xor_(asmjit::x86::ecx, asmjit::x86::ecx);
                }
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_get_index_base_cached));
                if (!const_key)
                    clear_slot(key_depth);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(result_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::GetIndexCached: {
                const int container_depth = depth - 2;
                const int index_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(container_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(index_depth)));
                a.mov(asmjit::x86::rdx,
                      asmjit::imm(fn_address(
                          &proto.index_read_ic[ins.b])));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_index_cached));
                clear_slot(container_depth);
                clear_slot(index_depth);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(container_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::AssignIndex: {
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[ins.b];
                const int count = static_cast<int>(desc.fields.size());
                const int value_depth = depth - count - 1;
                const int indices_start = depth - count;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(indices_start)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               slot_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               param_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        a.mov(asmjit::x86::rcx,
                              asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                     -kDefOff));
                        break;
                    default:
                        a.xor_(asmjit::x86::ecx, asmjit::x86::ecx);
                        break;
                }
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_assign_index));
                for (int i = value_depth; i < depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CompoundIndex: {
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[ins.b];
                const int count = static_cast<int>(desc.fields.size());
                const int value_depth = depth - count - 1;
                const int indices_start = depth - count;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(indices_start)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               slot_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               param_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        a.mov(asmjit::x86::rcx,
                              asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                     -kDefOff));
                        break;
                    default:
                        a.xor_(asmjit::x86::ecx, asmjit::x86::ecx);
                        break;
                }
                a.mov(asmjit::x86::r8d, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_index));
                for (int i = value_depth; i < depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::IncDecIndex: {
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[ins.b];
                const int count = static_cast<int>(desc.fields.size());
                const int base_depth = depth - count;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(base_depth)));
                a.mov(asmjit::x86::edx,
                      asmjit::imm(ins.a ? 1 : -1));
                a.mov(asmjit::x86::ecx,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        a.lea(asmjit::x86::r8,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               slot_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        a.lea(asmjit::x86::r8,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               param_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        a.mov(asmjit::x86::r8,
                              asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                     -kDefOff));
                        break;
                    default:
                        a.xor_(asmjit::x86::r8d, asmjit::x86::r8d);
                        break;
                }
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_index));
                for (int i = base_depth; i < depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(base_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::Neg:
            case ski::bc::Op::Not:
            case ski::bc::Op::BitNot: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::esi, asmjit::imm(loc.line));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.column));
                const ski::bc::Op unary =
                    static_cast<ski::bc::Op>(ins.op);
                uint64_t fn = unary == ski::bc::Op::Neg
                                  ? fn_address(&ski_jit_neg)
                                  : unary == ski::bc::Op::Not
                                        ? fn_address(&ski_jit_not)
                                        : fn_address(&ski_jit_bitnot);
                call_addr(fn);
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::Dup: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                call_addr(fn_address(&ski_jit_dup));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CmpEq:
            case ski::bc::Op::CmpNe:
            case ski::bc::Op::CmpLt:
            case ski::bc::Op::CmpLe:
            case ski::bc::Op::CmpGt:
            case ski::bc::Op::CmpGe: {
                const int left_depth = depth - 2;
                const int right_depth = depth - 1;
                int op = 4;
                switch (static_cast<ski::bc::Op>(ins.op)) {
                    case ski::bc::Op::CmpGt: op = 1; break;
                    case ski::bc::Op::CmpLt: op = 2; break;
                    case ski::bc::Op::CmpNe: op = 3; break;
                    case ski::bc::Op::CmpEq: op = 4; break;
                    case ski::bc::Op::CmpGe: op = 5; break;
                    case ski::bc::Op::CmpLe: op = 6; break;
                    default: break;
                }
                a.mov(asmjit::x86::rdi, asmjit::imm(op));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(right_depth)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_compare_value));
                clear_slot(left_depth);
                clear_slot(right_depth);
                push_reg(left_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::Add:
            case ski::bc::Op::Sub:
            case ski::bc::Op::Mul:
            case ski::bc::Op::Div:
            case ski::bc::Op::Mod:
            case ski::bc::Op::BitAnd:
            case ski::bc::Op::BitOr:
            case ski::bc::Op::BitXor:
            case ski::bc::Op::Shl:
            case ski::bc::Op::Shr:
            case ski::bc::Op::Ushr: {
                const int left_depth = depth - 2;
                const int right_depth = depth - 1;
                const int op = slot_op_char(ins.op);
                const bool int_fast_path = op == '+' || op == '-';
                asmjit::Label slow_binary;
                asmjit::Label binary_done;
                if (int_fast_path) {
                    slow_binary = a.new_label();
                    binary_done = a.new_label();

                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp, stack_off(left_depth)));
                    a.mov(asmjit::x86::rsi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp, stack_off(right_depth)));
                    a.test(asmjit::x86::rdi, asmjit::x86::rdi);
                    a.jz(slow_binary);
                    a.test(asmjit::x86::rsi, asmjit::x86::rsi);
                    a.jz(slow_binary);
                    a.cmp(asmjit::x86::dword_ptr(asmjit::x86::rdi),
                          asmjit::imm(T_int));
                    a.jne(slow_binary);
                    a.cmp(asmjit::x86::dword_ptr(asmjit::x86::rsi),
                          asmjit::imm(T_int));
                    a.jne(slow_binary);

                    a.mov(asmjit::x86::rax,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rdi,
                              static_cast<int>(
                                  offsetof(int_value_t, value))));
                    if (op == '+') {
                        a.add(asmjit::x86::rax,
                              asmjit::x86::qword_ptr(
                                  asmjit::x86::rsi,
                                  static_cast<int>(
                                      offsetof(int_value_t, value))));
                    } else {
                        a.sub(asmjit::x86::rax,
                              asmjit::x86::qword_ptr(
                                  asmjit::x86::rsi,
                                  static_cast<int>(
                                      offsetof(int_value_t, value))));
                    }
                    a.jo(slow_binary);

                    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 -kResultOff),
                          asmjit::x86::rax);
                    free_int_slot(left_depth);
                    free_int_slot(right_depth);
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 -kResultOff));
                    call_addr(fn_address(&ski_jit_int));
                    a.mov(asmjit::x86::qword_ptr(
                              asmjit::x86::rbp, stack_off(left_depth)),
                          asmjit::x86::rax);
                    clear_slot(right_depth);
                    a.test(asmjit::x86::rax, asmjit::x86::rax);
                    a.jz(abort_label);
                    a.jmp(binary_done);
                    a.bind(slow_binary);
                }

                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(right_depth)));
                a.mov(asmjit::x86::edx, asmjit::imm(op));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_binary));
                clear_slot(right_depth);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                if (int_fast_path)
                    a.bind(binary_done);
                break;
            }

            case ski::bc::Op::CmpJump: {
                const int left_depth = depth - 2;
                const int right_depth = depth - 1;
                const int op = ins.flags & 0x7f;
                const bool jump_true = (ins.flags & 0x80) != 0;
                const bool int_fast_path = op >= 1 && op <= 6;
                asmjit::Label slow_compare;
                asmjit::Label compare_done;
                if (int_fast_path) {
                    asmjit::x86::CondCode cond =
                        asmjit::x86::CondCode::kNE;
                    switch (op) {
                        case 1:
                            cond = asmjit::x86::CondCode::kSignedGT;
                            break;
                        case 2:
                            cond = asmjit::x86::CondCode::kSignedLT;
                            break;
                        case 3: cond = asmjit::x86::CondCode::kNE; break;
                        case 4: cond = asmjit::x86::CondCode::kE; break;
                        case 5:
                            cond = asmjit::x86::CondCode::kSignedGE;
                            break;
                        case 6:
                            cond = asmjit::x86::CondCode::kSignedLE;
                            break;
                        default: break;
                    }

                    slow_compare = a.new_label();
                    compare_done = a.new_label();
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp, stack_off(left_depth)));
                    a.mov(asmjit::x86::rsi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp, stack_off(right_depth)));
                    a.test(asmjit::x86::rdi, asmjit::x86::rdi);
                    a.jz(slow_compare);
                    a.test(asmjit::x86::rsi, asmjit::x86::rsi);
                    a.jz(slow_compare);
                    a.cmp(asmjit::x86::dword_ptr(asmjit::x86::rdi),
                          asmjit::imm(T_int));
                    a.jne(slow_compare);
                    a.cmp(asmjit::x86::dword_ptr(asmjit::x86::rsi),
                          asmjit::imm(T_int));
                    a.jne(slow_compare);
                    a.mov(asmjit::x86::rax,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rdi,
                              static_cast<int>(
                                  offsetof(int_value_t, value))));
                    a.cmp(asmjit::x86::rax,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rsi,
                              static_cast<int>(
                                  offsetof(int_value_t, value))));
                    a.set(cond, asmjit::x86::al);
                    a.movzx(asmjit::x86::eax, asmjit::x86::al);
                    a.mov(asmjit::x86::dword_ptr(asmjit::x86::rbp,
                                                 -kStatusOff),
                          asmjit::x86::eax);
                    free_int_slot(left_depth);
                    free_int_slot(right_depth);
                    a.mov(asmjit::x86::eax,
                          asmjit::x86::dword_ptr(asmjit::x86::rbp,
                                                 -kStatusOff));
                    a.test(asmjit::x86::al, asmjit::x86::al);
                    if (jump_true)
                        a.jnz(target_label(ins.b));
                    else
                        a.jz(target_label(ins.b));
                    a.jmp(compare_done);
                    a.bind(slow_compare);
                }

                a.mov(asmjit::x86::edi, asmjit::imm(op));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(right_depth)));
                a.lea(asmjit::x86::rcx,
                      asmjit::x86::ptr(asmjit::x86::rbp, -kStatusOff));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_compare));
                clear_slot(left_depth);
                clear_slot(right_depth);
                a.cmp(asmjit::x86::dword_ptr(asmjit::x86::rbp,
                                             -kStatusOff),
                      asmjit::imm(0));
                a.je(abort_label);
                a.test(asmjit::x86::al, asmjit::x86::al);
                if (jump_true)
                    a.jnz(target_label(ins.b));
                else
                    a.jz(target_label(ins.b));
                if (int_fast_path)
                    a.bind(compare_done);
                break;
            }

            case ski::bc::Op::Jump:
                a.jmp(target_label(ins.b));
                break;

            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                call_addr(fn_address(&ski_jit_truthy));
                clear_slot(value_depth);
                a.test(asmjit::x86::al, asmjit::x86::al);
                if (static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::JumpIfFalse)
                    a.jz(target_label(ins.b));
                else
                    a.jnz(target_label(ins.b));
                break;
            }

            case ski::bc::Op::Swap: {
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(depth - 1)));
                a.mov(asmjit::x86::r10,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(depth - 2)));
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(depth - 1)),
                      asmjit::x86::r10);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(depth - 2)),
                      asmjit::x86::rax);
                break;
            }

            case ski::bc::Op::IsType: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_is_type));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::Pop: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                call_addr(fn_address(&ski_jit_free));
                clear_slot(value_depth);
                break;
            }

            case ski::bc::Op::CallSpread: {
                const ski::bc::CallDesc &desc = proto.call_descs[ins.b];
                const int count = static_cast<int>(desc.spread.size());
                const int args_start = depth - count;
                const int callee_depth = args_start - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(args_start)));
                a.mov(asmjit::x86::edx, asmjit::imm(count));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(
                          asmjit::x86::rbp, stack_off(callee_depth)));
                call_addr(fn_address(&ski_jit_call_spread));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                push_reg(callee_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::Call: {
                const int argc = static_cast<int>(ins.b);
                const int callee_depth = depth - argc - 1;
                /* Explicit type arguments of f[int](...) travel in a call
                 * descriptor indexed by ins.a (see the compiler). */
                const ski::bc::CallDesc *type_arg_desc =
                    (ins.flags & 8) && ins.a < proto.call_descs.size()
                        ? &proto.call_descs[ins.a]
                        : nullptr;
                if (ins.flags & 4) {
                    /* Compiler-recognized direct async builtin: consume the
                     * callee/args and return the underlying task value. */
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 stack_off(callee_depth)));
                    a.lea(asmjit::x86::rsi,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           stack_off(depth - argc)));
                    a.mov(asmjit::x86::edx, asmjit::imm(argc));
                    a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                    a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_invoke_raw));
                    for (int i = callee_depth; i < depth; ++i)
                        clear_slot(i);
                    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 stack_off(callee_depth)),
                          asmjit::x86::rax);
                    a.test(asmjit::x86::rax, asmjit::x86::rax);
                    a.jz(abort_label);
                    break;
                }
                const asmjit::Label slow_call = a.new_label();
                const asmjit::Label call_done = a.new_label();

                /*
                 * Fast path: resolve an already-compiled callee and call its
                 * native entry directly.  This avoids the generic
                 * invoke -> VM bridge -> enter round trip on every call.
                 * The resolver does not consume callee or arguments.
                 */
                a.mov(asmjit::x86::edi, asmjit::imm(loc.line));
                a.mov(asmjit::x86::esi, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_set_call_location));
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::edx, asmjit::imm(argc));
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.lea(asmjit::x86::r8,
                      asmjit::x86::ptr(asmjit::x86::rbp, -kDirectDefOff));
                call_addr(fn_address(&ski_jit_direct_target));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(slow_call);
                if (type_arg_desc) {
                    /* Hand the explicit type arguments to the callee
                     * prologue (consumed by ski_jit_enter). */
                    a.mov(asmjit::x86::r10,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                    a.mov(asmjit::x86::r11,
                          asmjit::imm(
                              fn_address(&type_arg_desc->type_args)));
                    a.mov(asmjit::x86::qword_ptr(
                              asmjit::x86::r10,
                              static_cast<int>(offsetof(
                                  ski::jit::thread_state,
                                  pending_type_args))),
                          asmjit::x86::r11);
                }

#if defined(_WIN32)
                a.mov(asmjit::x86::rcx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             -kDirectDefOff));
                a.lea(asmjit::x86::r8,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::r9d, asmjit::imm(argc));
#else
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             -kDirectDefOff));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::ecx, asmjit::imm(argc));
#endif
                a.call(asmjit::x86::rax);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             -kResultOff),
                      asmjit::x86::rax);

                /* Arguments now belong to the callee's frame; callee is ours. */
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                call_addr(fn_address(&ski_jit_free));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             -kResultOff));
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)),
                      asmjit::x86::rax);
                /* The direct JIT-to-JIT path bypasses ski_jit_invoke(),
                 * which polls after a call; keep interrupt handling equal. */
                call_addr(fn_address(&ski_jit_check_interrupt));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jnz(abort_label);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jnz(abort_label);
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.jmp(call_done);

                a.bind(slow_call);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::edx, asmjit::imm(argc));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                if (type_arg_desc) {
                    a.mov(asmjit::x86::r9,
                          asmjit::imm(
                              fn_address(&type_arg_desc->type_args)));
                    call_addr(fn_address(&ski_jit_invoke_typed));
                } else {
                    call_addr(fn_address(&ski_jit_invoke));
                }
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)),
                      asmjit::x86::rax);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jnz(abort_label);
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.bind(call_done);
                {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                    call_addr(fn_address(&ski_jit_control_needs_unwind));
                    a.test(asmjit::x86::eax, asmjit::x86::eax);
                    a.jnz(abort_label);
                }
                break;
            }

            case ski::bc::Op::CallMethod: {
                const int argc = static_cast<int>(ins.a);
                const int receiver_depth = depth - argc - 1;
                const std::string &method_name = proto.consts[ins.b].name;
                const asmjit::Label slow_method = a.new_label();
                const asmjit::Label method_done = a.new_label();
                a.mov(asmjit::x86::edi, asmjit::imm(loc.line));
                a.mov(asmjit::x86::esi, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_set_call_location));
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(receiver_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::imm(fn_address(method_name.c_str())));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::ecx, asmjit::imm(argc));
                a.mov(asmjit::x86::r8,
                      asmjit::imm(fn_address(&proto.call_method_ic[pc])));
                a.mov(asmjit::x86::r9,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::byte_ptr(
                          asmjit::x86::r9,
                          static_cast<int>(offsetof(
                              ski::jit::thread_state,
                              store_back_expected))),
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                call_addr(fn_address(&ski_jit_invoke_method_cached));
                a.mov(asmjit::x86::r10,
                      asmjit::imm(fn_address(
                          &ski_jit_method_fallback_marker)));
                a.cmp(asmjit::x86::rax, asmjit::x86::r10);
                a.je(slow_method);
                for (int i = receiver_depth; i < depth; ++i)
                    clear_slot(i);
                push_reg(receiver_depth, asmjit::x86::rax);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jnz(abort_label);
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(receiver_depth)));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.jmp(method_done);

                a.bind(slow_method);
                /*
                 * The helper is declared SKI_JIT_SYSV, so it uses the SysV
                 * register convention even on Windows (sysv_abi attribute).
                 */
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(receiver_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::imm(fn_address(method_name.c_str())));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::ecx, asmjit::imm(argc));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                /* Seventh argument: whether a StoreBack follows.  Keep
                 * rsp 16-byte aligned across the call. */
                a.sub(asmjit::x86::rsp, 16);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rsp),
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                call_addr(fn_address(&ski_jit_invoke_method));
                a.add(asmjit::x86::rsp, 16);
                for (int i = receiver_depth; i < depth; ++i)
                    clear_slot(i);
                push_reg(receiver_depth, asmjit::x86::rax);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jnz(abort_label);
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(receiver_depth)));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.bind(method_done);
                {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                    call_addr(fn_address(&ski_jit_control_needs_unwind));
                    a.test(asmjit::x86::eax, asmjit::x86::eax);
                    a.jnz(abort_label);
                }
                break;
            }

            case ski::bc::Op::ListAppendSelf: {
                const int argc = static_cast<int>(ins.a);
                const int callee_depth = depth - argc - 2;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth + 1)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::ecx, asmjit::imm(argc));
                a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_list_append_self));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                push_reg(callee_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::ListConcatSelf: {
                const int left_depth = depth - 2;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth + 1)));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_list_concat_self));
                clear_slot(left_depth);
                clear_slot(left_depth + 1);
                push_reg(left_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::StringAppendSelf: {
                const int left_depth = depth - 2;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(left_depth + 1)));
                a.mov(asmjit::x86::edx, asmjit::imm(loc.line));
                a.mov(asmjit::x86::ecx, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_string_append_self));
                clear_slot(left_depth);
                clear_slot(left_depth + 1);
                push_reg(left_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::TailCall: {
                const int argc = static_cast<int>(ins.b);
                const int callee_depth = depth - argc - 1;
                const asmjit::Label slow_tail = a.new_label();

                /*
                 * Deferred expressions must run after the callee returns.
                 * A tail request exits this frame first, so use a regular
                 * call and then leave when the function has defers.
                 */
                if (proto.uses_defers) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 stack_off(callee_depth)));
                    a.lea(asmjit::x86::rsi,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           stack_off(depth - argc)));
                    a.mov(asmjit::x86::edx, asmjit::imm(argc));
                    a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                    a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_invoke));
                    for (int i = callee_depth; i < depth; ++i)
                        clear_slot(i);
                    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 -kResultOff),
                          asmjit::x86::rax);
                    a.test(asmjit::x86::rax, asmjit::x86::rax);
                    a.jz(abort_label);
                    a.jmp(epilogue_label);
                    break;
                }

                /* Reuse the current frame when tail-calling this same code.
                 * An active iterator holds per-frame state, so skip the
                 * reuse then; the slow path keeps the VM's behaviour. */
                if (proto.iters.empty()) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                    a.mov(asmjit::x86::rsi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                    a.mov(asmjit::x86::rdx,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 stack_off(callee_depth)));
                    a.lea(asmjit::x86::rcx,
                          asmjit::x86::ptr(asmjit::x86::rbp, -values_low));
                    a.lea(asmjit::x86::r8,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           stack_off(depth - argc)));
                    a.mov(asmjit::x86::r9d, asmjit::imm(argc));
                    call_addr(fn_address(&ski_jit_tail_self));
                    a.test(asmjit::x86::eax, asmjit::x86::eax);
                    a.jz(slow_tail);
                    for (int i = callee_depth; i < depth; ++i)
                        clear_slot(i);
                    a.jmp(proto.code.empty() ? end_label : labels[0]);
                }

                a.bind(slow_tail);
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(callee_depth)));
                a.lea(asmjit::x86::rdx,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(depth - argc)));
                a.mov(asmjit::x86::ecx, asmjit::imm(argc));
                call_addr(fn_address(&ski_jit_tail_request));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             -kResultOff),
                      asmjit::imm(0));
                a.jmp(epilogue_label);
                break;
            }

            case ski::bc::Op::Fail: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rsi, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_fail));
                clear_slot(value_depth);
                a.jmp(abort_label);
                break;
            }

            case ski::bc::Op::Pass: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rdx, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_pass));
                clear_slot(value_depth);
                a.jmp(abort_label);
                break;
            }

            case ski::bc::Op::Recover: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rdi, asmjit::x86::rax);
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(
                          asmjit::x86::rax,
                          static_cast<int>(offsetof(
                              ski::jit::thread_state,
                              frame_handler_mark))));
                a.mov(asmjit::x86::rcx, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_recover));
                clear_slot(value_depth);
                a.jmp(abort_label);
                break;
            }

            case ski::bc::Op::PushFailHandler:
            case ski::bc::Op::PushRecoverHandler: {
                const bool fail =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::PushFailHandler;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::esi, asmjit::imm(fail ? 0 : 1));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::ecx, asmjit::imm(depth));
                a.mov(asmjit::x86::r8d, asmjit::imm(ins.flags));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_push_handler));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::PopHandler:
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rdi, asmjit::x86::rax);
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(
                          asmjit::x86::rax,
                          static_cast<int>(offsetof(
                              ski::jit::thread_state,
                              frame_handler_mark))));
                call_addr(fn_address(&ski_jit_pop_handler));
                break;

            case ski::bc::Op::EnterHandlerBody:
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_enter_handler_body));
                break;

            case ski::bc::Op::LeaveHandlerBody:
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_leave_handler_body));
                break;

            case ski::bc::Op::CheckResult: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(value_depth)));
                a.mov(asmjit::x86::rdx, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_check_result));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jnz(abort_label);
                break;
            }

            case ski::bc::Op::BindName: {
                const int value_depth = depth - 1;
                const std::string &name = proto.consts[ins.b].name;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                if (ins.a != UINT16_MAX)
                    a.lea(asmjit::x86::rdx,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           slot_off(ins.a)));
                else
                    a.xor_(asmjit::x86::edx, asmjit::x86::edx);
                a.mov(asmjit::x86::rcx,
                      asmjit::imm(fn_address(name.c_str())));
                a.mov(asmjit::x86::r8d,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_bind_name));
                clear_slot(value_depth);
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::DeferPush: {
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                a.lea(asmjit::x86::rcx,
                      asmjit::x86::ptr(asmjit::x86::rbp, -values_low));
                a.mov(asmjit::x86::r8,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_defer_push));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::BindFunc: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rdx,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::ecx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::r8d,
                      asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_bind_func));
                clear_slot(value_depth);
                push_reg(value_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::BindTypeArgs: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::imm(fn_address(
                          &proto.call_descs[ins.b].type_args)));
                call_addr(fn_address(&ski_jit_bind_type_args));
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::Import: {
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.a));
                if (!proto.slots.empty())
                    a.lea(asmjit::x86::rdx,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           slot_off(0)));
                else
                    a.xor_(asmjit::x86::edx, asmjit::x86::edx);
                a.mov(asmjit::x86::ecx, asmjit::imm(ins.b));
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_import));
                push_reg(depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::RuntimeError: {
                const std::string &message = proto.consts[ins.b].name;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(message.c_str())));
                a.mov(asmjit::x86::rsi, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_runtime_error));
                a.jmp(abort_label);
                break;
            }

            case ski::bc::Op::SwitchCheck: {
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(depth - 1)));
                call_addr(fn_address(&ski_jit_switch_check));
                a.test(asmjit::x86::eax, asmjit::x86::eax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::CaseMatch: {
                const int values_depth = depth - 1;
                const int subject_depth = depth - 2;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(subject_depth)));
                a.mov(asmjit::x86::rsi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(values_depth)));
                call_addr(fn_address(&ski_jit_case_match));
                clear_slot(values_depth);
                push_reg(values_depth, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                break;
            }

            case ski::bc::Op::MatchBegin: {
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(depth - 1)));
                call_addr(fn_address(&ski_jit_match_begin));
                a.cmp(asmjit::x86::eax, asmjit::imm(0));
                a.jle(abort_label);
                break;
            }

            case ski::bc::Op::MatchTest:
            case ski::bc::Op::MatchBind: {
                const bool is_test =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::MatchTest;
                const int subject_depth = depth - 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&proto)));
                a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(subject_depth)));
                a.lea(asmjit::x86::rcx,
                      asmjit::x86::ptr(asmjit::x86::rbp, value_off(proto.nparams)));
                a.mov(asmjit::x86::r8d, asmjit::imm(ins.flags));
                if (is_test) {
                    call_addr(fn_address(&ski_jit_match_test));
                    clear_slot(subject_depth);
                    push_reg(subject_depth, asmjit::x86::rax);
                    a.test(asmjit::x86::rax, asmjit::x86::rax);
                    a.jz(abort_label);
                } else {
                    call_addr(fn_address(&ski_jit_match_bind));
                    clear_slot(subject_depth);
                    a.test(asmjit::x86::eax, asmjit::x86::eax);
                    a.js(abort_label);
                }
                break;
            }

            case ski::bc::Op::Return: {
                const int value_depth = depth - 1;
                a.mov(asmjit::x86::rax,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)));
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             -kResultOff),
                      asmjit::x86::rax);
                clear_slot(value_depth);
                if (proto.inout_receiver &&
                    !proto.suppress_inout_capture) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
                    a.mov(asmjit::x86::rsi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 param_off(0)));
                    a.mov(asmjit::x86::rdx, asmjit::x86::rax);
                    call_addr(
                        fn_address(&ski_jit_capture_inout_self));
                }
                a.jmp(epilogue_label);
                break;
            }

            case ski::bc::Op::StoreBack:
            case ski::bc::Op::StoreResultBack: {
                const bool from_result =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::StoreResultBack;
                asmjit::Label skip = a.new_label();
                if (from_result) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp,
                              stack_off(depth - 1)));
                    call_addr(fn_address(&ski_jit_dup));
                } else {
                    call_addr(fn_address(&ski_jit_take_inout_self));
                    a.test(asmjit::x86::rax, asmjit::x86::rax);
                    a.jz(skip);
                }
                if (ins.flags == 1) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::imm(fn_address(&proto)));
                    a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                    a.lea(asmjit::x86::rdx,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           param_off(ins.b)));
                    a.mov(asmjit::x86::rcx, asmjit::x86::rax);
                    a.mov(asmjit::x86::r8d, asmjit::imm(0));
                    a.mov(asmjit::x86::r9, asmjit::imm(pack_loc(loc)));
                    call_addr(fn_address(&ski_jit_store_param));
                } else if (ins.flags == 0) {
                    a.mov(asmjit::x86::rsi, asmjit::x86::rax);
                    a.mov(asmjit::x86::rdi,
                          asmjit::imm(
                              fn_address(&proto.slots[ins.b])));
                    a.lea(asmjit::x86::rdx,
                          asmjit::x86::ptr(asmjit::x86::rbp,
                                           slot_off(ins.b)));
                    a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                    a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_slot));
                } else if (ins.flags == 2) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 -kDefOff));
                    a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                    a.mov(asmjit::x86::rdx, asmjit::x86::rax);
                    a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                    a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_upvalue));
                } else if (ins.flags == 3) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::imm(fn_address(&proto)));
                    a.mov(asmjit::x86::esi, asmjit::imm(ins.a));
                    a.mov(asmjit::x86::edx, asmjit::imm(ins.b));
                    a.mov(asmjit::x86::rcx, asmjit::x86::rax);
                    a.mov(asmjit::x86::r8d, asmjit::imm(loc.line));
                    a.mov(asmjit::x86::r9d, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_global));
                } else {
                    a.mov(asmjit::x86::rdi,
                          asmjit::imm(fn_address(&proto)));
                    a.mov(asmjit::x86::esi, asmjit::imm(ins.b));
                    a.mov(asmjit::x86::rdx, asmjit::x86::rax);
                    a.mov(asmjit::x86::ecx, asmjit::imm(loc.line));
                    a.mov(asmjit::x86::r8d, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_name));
                }
                a.mov(asmjit::x86::rdi, asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                call_addr(fn_address(&ski_jit_free));
                a.bind(skip);
                break;
            }

            case ski::bc::Op::StoreBackPlace: {
                const ski::bc::StoreBackDesc &place =
                    proto.store_back_descs[ins.b];
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[place.index_desc];
                const int count = static_cast<int>(desc.fields.size());
                const int saved_depth = depth;
                const int value_depth = saved_depth;
                const int indices_start = saved_depth + 1;
                const int call_depth = saved_depth + count + 1;
                asmjit::Label skip = a.new_label();
                call_addr(fn_address(&ski_jit_take_inout_self));
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(skip);
                push_reg(value_depth, asmjit::x86::rax);
                for (int i = 0; i < count; ++i) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp,
                              slot_off(place.index_slots[(size_t)i])));
                    call_addr(fn_address(&ski_jit_dup));
                    push_reg(indices_start + i, asmjit::x86::rax);
                }
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(indices_start)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(
                          asmjit::x86::rbp, stack_off(value_depth)));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               slot_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               param_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        a.mov(asmjit::x86::rcx,
                              asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                     -kDefOff));
                        break;
                    default:
                        a.xor_(asmjit::x86::ecx, asmjit::x86::ecx);
                        break;
                }
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_assign_index));
                for (int i = value_depth; i < call_depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.mov(asmjit::x86::rdi, asmjit::x86::rax);
                call_addr(fn_address(&ski_jit_free));
                clear_slot(value_depth);
                a.bind(skip);
                break;
            }

            case ski::bc::Op::StoreResultBackPlace: {
                const ski::bc::StoreBackDesc &place =
                    proto.store_back_descs[ins.b];
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[place.index_desc];
                const int count = static_cast<int>(desc.fields.size());
                const int saved_depth = depth;
                const int value_depth = saved_depth;
                const int indices_start = saved_depth + 1;
                const int call_depth = saved_depth + count + 1;
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(saved_depth - 1)));
                call_addr(fn_address(&ski_jit_dup));
                push_reg(value_depth, asmjit::x86::rax);
                for (int i = 0; i < count; ++i) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(
                              asmjit::x86::rbp,
                              slot_off(place.index_slots[(size_t)i])));
                    call_addr(fn_address(&ski_jit_dup));
                    push_reg(indices_start + i, asmjit::x86::rax);
                }
                a.mov(asmjit::x86::rdi,
                      asmjit::imm(fn_address(&desc)));
                a.lea(asmjit::x86::rsi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(indices_start)));
                a.mov(asmjit::x86::rdx,
                      asmjit::x86::qword_ptr(
                          asmjit::x86::rbp, stack_off(value_depth)));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               slot_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        a.lea(asmjit::x86::rcx,
                              asmjit::x86::ptr(asmjit::x86::rbp,
                                               param_off(desc.base_index)));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        a.mov(asmjit::x86::rcx,
                              asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                     -kDefOff));
                        break;
                    default:
                        a.xor_(asmjit::x86::ecx, asmjit::x86::ecx);
                        break;
                }
                a.mov(asmjit::x86::r8, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_assign_index));
                for (int i = value_depth; i < call_depth; ++i)
                    clear_slot(i);
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(value_depth)),
                      asmjit::x86::rax);
                a.test(asmjit::x86::rax, asmjit::x86::rax);
                a.jz(abort_label);
                a.mov(asmjit::x86::rdi, asmjit::x86::rax);
                call_addr(fn_address(&ski_jit_free));
                clear_slot(value_depth);
                break;
            }

            case ski::bc::Op::PopHandlers: {
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                a.mov(asmjit::x86::rsi, asmjit::imm(ins.a));
                a.mov(asmjit::x86::edx, asmjit::imm(ins.flags));
                call_addr(fn_address(&ski_jit_pop_handlers));
                break;
            }

            case ski::bc::Op::PushScope:
                if (proto.uses_names || proto.uses_handlers)
                    call_addr(fn_address(&ski_jit_push_scope));
                if (proto.uses_defers) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                    call_addr(fn_address(&ski_jit_push_defer_scope));
                }
                break;

            case ski::bc::Op::PopScope:
                if (proto.uses_defers) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                    call_addr(fn_address(&ski_jit_pop_defer_scope));
                }
                if (proto.uses_names || proto.uses_handlers) {
                    a.mov(asmjit::x86::rdi,
                          asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                                 -kTsOff));
                    call_addr(fn_address(&ski_jit_pop_scope));
                }
                break;

            default:
                a.jmp(abort_label);
                break;
        }
    }

    a.bind(end_label);
    if (top_level) {
        const int final_depth =
            proto.stack_depth.size() > proto.code.size()
                ? proto.stack_depth[proto.code.size()]
                : -1;
        if (final_depth > 0) {
            const int value_depth = final_depth - 1;
            a.mov(asmjit::x86::rax,
                  asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                         stack_off(value_depth)));
            a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                         -kResultOff),
                  asmjit::x86::rax);
            clear_slot(value_depth);
        } else {
            call_addr(fn_address(&ski_jit_null));
            a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                         -kResultOff),
                  asmjit::x86::rax);
        }
    } else {
        call_addr(fn_address(&ski_jit_null));
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kResultOff),
              asmjit::x86::rax);
    }
    a.jmp(epilogue_label);

    a.bind(abort_label);
    if (proto.uses_handlers) {
        const asmjit::Label no_handler = a.new_label();
        a.mov(asmjit::x86::rax,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
        a.mov(asmjit::x86::rsi,
              asmjit::x86::qword_ptr(
                  asmjit::x86::rax,
                  static_cast<int>(offsetof(
                      ski::jit::thread_state,
                      frame_handler_mark))));
        a.mov(asmjit::x86::rdi, asmjit::x86::rax);
        call_addr(fn_address(&ski_jit_unwind));
        a.cmp(asmjit::x86::rax, asmjit::imm(-1));
        a.je(no_handler);
        for (size_t i = 0; i < handler_targets.size(); ++i) {
            a.cmp(asmjit::x86::rax, asmjit::imm(handler_targets[i]));
            a.je(handler_dispatch[i]);
        }
        a.jmp(no_handler);

        for (size_t i = 0; i < handler_targets.size(); ++i) {
            a.bind(handler_dispatch[i]);
            const uint32_t target = handler_targets[i];
            const int target_depth = handler_depths[i];
            const int start = target_depth - 1;
            if (target < labels.size() && start >= 0 &&
                start < static_cast<int>(proto.max_stack)) {
                const uint32_t count =
                    proto.max_stack - static_cast<uint32_t>(start);
                a.lea(asmjit::x86::rdi,
                      asmjit::x86::ptr(asmjit::x86::rbp,
                                       stack_off(start)));
                a.mov(asmjit::x86::esi, asmjit::imm(count));
                call_addr(fn_address(&ski_jit_drop_slots));
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_take_unwind_value));
                a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                             stack_off(start)),
                      asmjit::x86::rax);
            } else {
                a.mov(asmjit::x86::rdi,
                      asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
                call_addr(fn_address(&ski_jit_take_unwind_value));
                a.mov(asmjit::x86::rdi, asmjit::x86::rax);
                call_addr(fn_address(&ski_jit_free));
            }
            a.jmp(target < labels.size() ? labels[target] : end_label);
        }
        a.bind(no_handler);
    }
    a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kResultOff),
          asmjit::imm(0));

    a.bind(epilogue_label);
    {
        const asmjit::Label defer_done = a.new_label();
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
        call_addr(fn_address(&ski_jit_run_frame_defers));
        a.test(asmjit::x86::eax, asmjit::x86::eax);
        a.jz(defer_done);
        a.mov(asmjit::x86::qword_ptr(asmjit::x86::rbp, -kResultOff),
              asmjit::imm(0));
        a.bind(defer_done);
    }
    if (proto.checks_return_type) {
        const asmjit::Label ret_done = a.new_label();
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp, -kDefOff));
        a.test(asmjit::x86::rdi, asmjit::x86::rdi);
        a.jz(ret_done);
        a.lea(asmjit::x86::rsi,
              asmjit::x86::ptr(asmjit::x86::rbp, -kResultOff));
        call_addr(fn_address(&ski_jit_coerce_return));
        a.bind(ret_done);
    }
    if (proto.may_need_type_env) {
        const asmjit::Label env_done = a.new_label();
        a.mov(asmjit::x86::rdi,
              asmjit::x86::qword_ptr(asmjit::x86::rbp,
                                    -kTypeEnvMarkOff));
        a.cmp(asmjit::x86::rdi, asmjit::imm(-1));
        a.je(env_done);
        call_addr(fn_address(&ski_jit_type_env_restore));
        a.bind(env_done);
    }
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    a.mov(asmjit::x86::rsi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kRootMarkOff));
    call_addr(fn_address(&ski_jit_pop_roots));
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    a.mov(asmjit::x86::rsi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kCellMarkOff));
    call_addr(fn_address(&ski_jit_close_cells));
    a.mov(asmjit::x86::rax,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    a.mov(asmjit::x86::rdi, asmjit::x86::rax);
    a.mov(asmjit::x86::rsi,
          asmjit::x86::qword_ptr(
              asmjit::x86::rax,
              static_cast<int>(offsetof(ski::jit::thread_state,
                                        frame_handler_mark))));
    call_addr(fn_address(ski_jit_discard_handlers));
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kTsOff));
    a.lea(asmjit::x86::rsi,
          asmjit::x86::ptr(asmjit::x86::rbp, -values_low));
    a.mov(asmjit::x86::edx, asmjit::imm(value_count));
    call_addr(fn_address(&ski_jit_cleanup));
    a.mov(asmjit::x86::rax,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kResultOff));
#if defined(_WIN32)
    a.mov(asmjit::x86::rdi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kSavedRdiOff));
    a.mov(asmjit::x86::rsi,
          asmjit::x86::qword_ptr(asmjit::x86::rbp, -kSavedRsiOff));
#endif
    a.mov(asmjit::x86::rsp, asmjit::x86::rbp);
    a.pop(asmjit::x86::rbp);
    a.ret();

    if (dump) {
        std::fprintf(stderr, "[jit] compile %s\n%s\n",
                     proto.name.empty() ? "<anonymous>" : proto.name.c_str(),
                     logger.data());
    }

    void (*entry)() = nullptr;
    {
        std::lock_guard<std::mutex> lock(runtime_state().mutex);
        asmjit::Error err = rt.add(&entry, &code);
        if (err != asmjit::kErrorOk) {
            if (read_bool_env("SKI_JIT_DEBUG", false))
                std::fprintf(stderr, "[jit] asmjit error: %s\n",
                             asmjit::stringify_error(err));
            return nullptr;
        }
    }

    JitCode *result = new JitCode;
    result->proto = &proto;
    result->runtime = &rt;
    result->entry = entry;
    result->size = code.code_size();
    result->top_level = top_level;
    return result;
}

#else // AArch64

namespace {

/* The A64 backend starts with the helper-call lowering of the common
 * instruction set; calls keep the generic invoke path and the remaining
 * opcodes fall back to the VM until they are ported. */
bool can_compile_a64(const ski::bc::Proto &proto) {
    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::Nop:
            case ski::bc::Op::LoadNull:
            case ski::bc::Op::LoadConst:
            case ski::bc::Op::LoadParam:
            case ski::bc::Op::StoreParam:
            case ski::bc::Op::LoadGlobal:
            case ski::bc::Op::StoreGlobal:
            case ski::bc::Op::CompoundGlobal:
            case ski::bc::Op::IncDecGlobal:
            case ski::bc::Op::LoadName:
            case ski::bc::Op::StoreName:
            case ski::bc::Op::CompoundName:
            case ski::bc::Op::IncDecName:
            case ski::bc::Op::DefineName:
            case ski::bc::Op::CheckRedefine:
            case ski::bc::Op::LoadSlot:
            case ski::bc::Op::DefineSlot:
            case ski::bc::Op::StoreSlot:
            case ski::bc::Op::CompoundSlot:
            case ski::bc::Op::IncDecSlot:
            case ski::bc::Op::LoadUpvalue:
            case ski::bc::Op::StoreUpvalue:
            case ski::bc::Op::CompoundUpvalue:
            case ski::bc::Op::IncDecUpvalue:
            case ski::bc::Op::CompoundParam:
            case ski::bc::Op::IncDecParam:
            case ski::bc::Op::ClearSlot:
            case ski::bc::Op::BinarySlots:
            case ski::bc::Op::BinarySlotConst:
            case ski::bc::Op::NewList:
            case ski::bc::Op::NewDict:
            case ski::bc::Op::NewStruct:
            case ski::bc::Op::NewEnum:
            case ski::bc::Op::GetIndex:
            case ski::bc::Op::GetField:
            case ski::bc::Op::GetFieldName:
            case ski::bc::Op::GetFieldOrEnum:
            case ski::bc::Op::GetIndexBaseCached:
            case ski::bc::Op::GetIndexCached:
            case ski::bc::Op::AssignIndex:
            case ski::bc::Op::CompoundIndex:
            case ski::bc::Op::IncDecIndex:
            case ski::bc::Op::Neg:
            case ski::bc::Op::Not:
            case ski::bc::Op::BitNot:
            case ski::bc::Op::Dup:
            case ski::bc::Op::CmpEq:
            case ski::bc::Op::CmpNe:
            case ski::bc::Op::CmpLt:
            case ski::bc::Op::CmpLe:
            case ski::bc::Op::CmpGt:
            case ski::bc::Op::CmpGe:
            case ski::bc::Op::Add:
            case ski::bc::Op::Sub:
            case ski::bc::Op::Mul:
            case ski::bc::Op::Div:
            case ski::bc::Op::Mod:
            case ski::bc::Op::BitAnd:
            case ski::bc::Op::BitOr:
            case ski::bc::Op::BitXor:
            case ski::bc::Op::Shl:
            case ski::bc::Op::Shr:
            case ski::bc::Op::Ushr:
            case ski::bc::Op::CmpJump:
            case ski::bc::Op::Jump:
            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue:
            case ski::bc::Op::Swap:
            case ski::bc::Op::IsType:
            case ski::bc::Op::Pop:
            case ski::bc::Op::IterNew:
            case ski::bc::Op::IterNext:
            case ski::bc::Op::IterEnd:
                break;
            case ski::bc::Op::Call:
                break;
            case ski::bc::Op::Closure:
            case ski::bc::Op::BindFunc:
            case ski::bc::Op::BindTypeArgs:
            case ski::bc::Op::BindName:
            case ski::bc::Op::Import:
            case ski::bc::Op::RuntimeError:
            case ski::bc::Op::SwitchCheck:
            case ski::bc::Op::CaseMatch:
            case ski::bc::Op::MatchBegin:
            case ski::bc::Op::MatchTest:
            case ski::bc::Op::MatchBind:
            case ski::bc::Op::DeferPush:
            case ski::bc::Op::ListAppendSelf:
            case ski::bc::Op::ListConcatSelf:
            case ski::bc::Op::StringAppendSelf:
            case ski::bc::Op::TailCall:
            case ski::bc::Op::CallMethod:
            case ski::bc::Op::CallSpread:
            case ski::bc::Op::StoreBack:
            case ski::bc::Op::StoreResultBack:
            case ski::bc::Op::StoreBackPlace:
            case ski::bc::Op::StoreResultBackPlace:
            case ski::bc::Op::Fail:
            case ski::bc::Op::Pass:
            case ski::bc::Op::Recover:
            case ski::bc::Op::PushFailHandler:
            case ski::bc::Op::PushRecoverHandler:
            case ski::bc::Op::PopHandler:
            case ski::bc::Op::PopHandlers:
            case ski::bc::Op::EnterHandlerBody:
            case ski::bc::Op::LeaveHandlerBody:
            case ski::bc::Op::CheckResult:
            case ski::bc::Op::Return:
            case ski::bc::Op::PushScope:
            case ski::bc::Op::PopScope:
                break;
            default:
                return false;
        }
    }
    return true;
}

} // namespace

JitCode *compile(const ski::bc::Proto &proto, bool top_level,
                 bool pattern_frame) {
    if (!available() || !can_compile(proto, top_level, pattern_frame))
        return nullptr;
    if (pattern_frame || !can_compile_a64(proto))
        return nullptr;
    if (proto.call_method_ic.size() < proto.code.size())
        proto.call_method_ic.resize(proto.code.size());

    using namespace asmjit::a64;

    asmjit::JitRuntime &rt = runtime_state().runtime;
    asmjit::CodeHolder code;
    if (code.init(rt.environment(), rt.cpu_features()) != asmjit::kErrorOk)
        return nullptr;

    asmjit::StringLogger logger;
    const bool dump = read_bool_env("SKI_JIT_DUMP", false);
    if (dump)
        code.set_logger(&logger);

    Assembler a(&code);

    std::vector<asmjit::Label> labels(proto.code.size());
    for (asmjit::Label &label : labels)
        label = a.new_label();
    const asmjit::Label end_label = a.new_label();
    const asmjit::Label abort_label = a.new_label();
    const asmjit::Label epilogue_label = a.new_label();

    /* Bytecode targets of PUSH_*_HANDLER, used by the abort trampoline. */
    std::vector<uint32_t> handler_targets;
    std::vector<int> handler_depths;
    std::vector<asmjit::Label> handler_dispatch;
    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        const ski::bc::Op op = static_cast<ski::bc::Op>(ins.op);
        if (op != ski::bc::Op::PushFailHandler &&
            op != ski::bc::Op::PushRecoverHandler)
            continue;
        if (std::find(handler_targets.begin(), handler_targets.end(),
                      ins.b) != handler_targets.end())
            continue;
        handler_targets.push_back(ins.b);
        handler_depths.push_back(
            pc < proto.stack_depth.size() ? proto.stack_depth[pc] + 1 : 0);
        handler_dispatch.push_back(a.new_label());
    }

    std::vector<bool> poll_at(labels.size(), false);
    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        const ski::bc::Instr &ins = proto.code[pc];
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::Jump:
            case ski::bc::Op::CmpJump:
            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue:
                if (ins.b < labels.size() && ins.b <= pc)
                    poll_at[ins.b] = true;
                break;
            case ski::bc::Op::TailCall:
                if (!proto.code.empty())
                    poll_at[0] = true;
                break;
            default:
                break;
        }
    }

    const uint32_t iter_count = static_cast<uint32_t>(proto.iters.size());
    const int iter_stride = 32;
    const int iter_bytes = static_cast<int>(iter_count) * iter_stride;
    constexpr uint32_t kStoreBackScratch = 16;
    const uint32_t value_count =
        proto.nparams + static_cast<uint32_t>(proto.slots.size()) +
        proto.max_stack + iter_count + kStoreBackScratch;
    const int values_low =
        kHeaderSize + iter_bytes + static_cast<int>(value_count) * 8;
    const int frame_size = (values_low + 15) & ~15;

    auto value_off = [&](uint32_t index) -> int {
        return -values_low + static_cast<int>(index) * 8;
    };
    auto param_off = [&](uint32_t index) -> int {
        return value_off(index);
    };
    auto slot_off = [&](uint32_t index) -> int {
        return value_off(proto.nparams + index);
    };
    auto stack_off = [&](int depth) -> int {
        return value_off(proto.nparams +
                         static_cast<uint32_t>(proto.slots.size()) +
                         static_cast<uint32_t>(depth));
    };
    auto iter_state_off = [&](uint32_t index) -> int {
        return -(kHeaderSize + static_cast<int>(index) * iter_stride + 8);
    };
    auto target_label = [&](uint32_t target) -> asmjit::Label {
        return target < labels.size() ? labels[target] : end_label;
    };
    auto call_addr = [&](uint64_t address) {
        a.mov(x16, asmjit::imm(address));
        a.blr(x16);
    };
    /* asmjit rejects (and silently drops) out-of-range encodings: the
     * LDR/STR signed imm9 only spans [-256, 255], SUB imm12 only 4095, and
     * ADD has no negative immediate at all, so frame addresses must go
     * through address_of() rather than add/sub with a raw offset. */
    auto address_of = [&](const Gp &reg, int off) {
        const uint64_t magnitude =
            static_cast<uint64_t>(-static_cast<int64_t>(off));
        if (magnitude <= 4095) {
            a.sub(reg, x29, asmjit::imm(magnitude));
        } else {
            a.mov(x16, asmjit::imm(magnitude));
            a.sub(reg, x29, x16);
        }
    };
    auto frame_load = [&](const Gp &reg, int off) {
        if (off >= -256) {
            a.ldr(reg, ptr(x29, off));
        } else {
            address_of(x15, off);
            a.ldr(reg, ptr(x15, 0));
        }
    };
    auto frame_store = [&](int off, const Gp &reg) {
        if (off >= -256) {
            a.str(reg, ptr(x29, off));
        } else {
            address_of(x15, off);
            a.str(reg, ptr(x15, 0));
        }
    };
    auto value_load = [&](const Gp &reg, int depth) {
        frame_load(reg, stack_off(depth));
    };
    auto value_store = [&](int depth, const Gp &reg) {
        frame_store(stack_off(depth), reg);
    };
    auto clear_slot = [&](int depth) {
        frame_store(stack_off(depth), xzr);
    };
    auto check_abort = [&](const Gp &reg) { a.cbz(reg, abort_label); };

    /* Prologue: keep the AAPCS64 frame record, then the JIT frame header and
     * value slots at fixed negative offsets from x29. */
    a.sub(sp, sp, 16);
    a.stp(x29, x30, ptr(sp, 0));
    a.mov(x29, sp);
    for (int remaining = frame_size; remaining > 0;) {
        const int chunk = std::min(remaining, 4080);
        a.sub(sp, sp, asmjit::imm(chunk));
        remaining -= chunk;
    }

    frame_store(-kTsOff, x0);
    frame_store(-kDefOff, x1);

    a.str(xzr, ptr(x29, -kResultOff));
    a.str(xzr, ptr(x29, -kStatusOff));
    a.mov(x9, asmjit::imm(static_cast<int64_t>(-1)));
    frame_store(-kRootMarkOff, x9);
    frame_store(-kCellMarkOff, x9);
    frame_store(-kHandlerMarkOff, x9);
    if (proto.may_need_type_env)
        frame_store(-kTypeEnvMarkOff, x9);

    for (uint32_t i = 0; i < value_count; ++i)
        frame_store(value_off(i), xzr);
    for (uint32_t i = 0; i < iter_count * 4; ++i)
        frame_store(-(kHeaderSize + 8 + static_cast<int>(i) * 8), xzr);
    for (uint32_t i = 0; i < proto.nparams; ++i) {
        a.ldr(x9, ptr(x2, static_cast<int>(i) * 8));
        frame_store(param_off(i), x9);
    }

    frame_load(x0, -kTsOff);
    frame_load(x1, -kDefOff);
    /* x2 (args) and x3 (argc) still hold the incoming arguments; the fifth
     * parameter is the optional type environment mark. */
    if (proto.may_need_type_env)
        a.sub(x4, x29, kTypeEnvMarkOff);
    else
        a.mov(x4, xzr);
    call_addr(fn_address(&ski_jit_enter));
    a.cbz(w0, abort_label);
    if ((proto.has_closures || proto.uses_names ||
         proto.uses_handlers) &&
        !top_level) {
        frame_load(x0, -kDefOff);
        call_addr(fn_address(&ski_jit_push_frame_scope));
        frame_load(x0, -kTsOff);
        call_addr(fn_address(&ski_jit_frame_scope_pushed));
    }
    frame_load(x0, -kTsOff);
    call_addr(fn_address(&ski_jit_push_cell_mark));
    frame_store(-kCellMarkOff, x0);
    frame_load(x0, -kTsOff);
    call_addr(fn_address(&ski_jit_push_handler_mark));
    frame_store(-kHandlerMarkOff, x0);
    if (proto.uses_defers) {
        frame_load(x0, -kTsOff);
        call_addr(fn_address(&ski_jit_enter_defer_frame));
    }
    frame_load(x0, -kTsOff);
    address_of(x1, -values_low);
    a.mov(x2, asmjit::imm(value_count));
    call_addr(fn_address(&ski_jit_push_roots));
    frame_store(-kRootMarkOff, x0);
    a.b(proto.code.empty() ? end_label : labels[0]);

    for (size_t pc = 0; pc < proto.code.size(); ++pc) {
        a.bind(labels[pc]);
        if (poll_at[pc]) {
            call_addr(fn_address(&ski_jit_check_interrupt));
            a.cbnz(w0, abort_label);
            frame_load(x0, -kTsOff);
            call_addr(fn_address(&ski_jit_gc_safepoint));
        }
        const int depth = proto.stack_depth[pc];
        if (depth < 0)
            continue;

        const ski::bc::Instr &ins = proto.code[pc];
        const ski::bc::SourceLoc loc =
            pc < proto.locs.size() ? proto.locs[pc] : ski::bc::SourceLoc();
        switch (static_cast<ski::bc::Op>(ins.op)) {
            case ski::bc::Op::Nop:
                break;

            case ski::bc::Op::LoadNull:
                call_addr(fn_address(&ski_jit_null));
                value_store(depth, x0);
                break;

            case ski::bc::Op::LoadConst: {
                const ski::bc::Constant &constant = proto.consts[ins.b];
                const value_t *value = constant.value.get();
                bool shared_singleton = false;
                if (value) {
                    if (value->type == T_int)
                        shared_singleton =
                            ((const int_value_t *)value)->interned;
                    else if (value->type == T_bool ||
                             value->type == T_null)
                        shared_singleton = true;
                }
                a.mov(x0, asmjit::imm(fn_address(value)));
                if (!shared_singleton) {
                    call_addr(fn_address(&ski_jit_dup));
                    value_store(depth, x0);
                    check_abort(x0);
                } else {
                    value_store(depth, x0);
                }
                break;
            }

            case ski::bc::Op::LoadParam:
                frame_load(x0, param_off(ins.b));
                call_addr(fn_address(&ski_jit_dup));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::StoreParam: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                address_of(x2, param_off(ins.b));
                value_load(x3, value_depth);
                a.mov(x4, asmjit::imm((ins.b == 0 && proto.is_method &&
                                      !proto.inout_receiver)
                                         ? 1
                                         : 0));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_store_param));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::LoadGlobal:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.a));
                a.mov(x2, asmjit::imm(ins.b));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_global));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::LoadName:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(loc.line));
                a.mov(x3, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_name));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::StoreName: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, value_depth);
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_name));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::CompoundName: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, value_depth);
                a.mov(x3, asmjit::imm(ins.flags));
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_name));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IncDecName:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(ins.a ? 1 : -1));
                a.mov(x3, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_name));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::CheckRedefine:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_check_redefine));
                a.cbz(w0, abort_label);
                break;

            case ski::bc::Op::DefineName: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, value_depth);
                a.mov(x3, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_define_name));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IterNew: {
                const int value_depth = depth - 1;
                const uint32_t desc_index = ins.a;
                address_of(
                    x0, stack_off(static_cast<int>(proto.max_stack) +
                                  static_cast<int>(desc_index)));
                address_of(x1, iter_state_off(desc_index));
                a.mov(x2, asmjit::imm(
                              fn_address(&proto.iters[desc_index])));
                value_load(x3, value_depth);
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_iter_new));
                clear_slot(value_depth);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IterNext: {
                const uint32_t desc_index = ins.a;
                const ski::bc::IterDesc &desc = proto.iters[desc_index];
                address_of(
                    x0, stack_off(static_cast<int>(proto.max_stack) +
                                  static_cast<int>(desc_index)));
                address_of(x1, iter_state_off(desc_index));
                address_of(x2, slot_off(desc.key_slot));
                if (desc.two_vars)
                    address_of(x3, slot_off(desc.value_slot));
                else
                    a.mov(x3, xzr);
                a.mov(x4, asmjit::imm(fn_address(&desc)));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_iter_next));
                a.tbnz(w0, 31, abort_label);
                a.cbnz(w0, target_label(ins.b));
                break;
            }

            case ski::bc::Op::IterEnd:
                address_of(
                    x0, stack_off(static_cast<int>(proto.max_stack) +
                                  static_cast<int>(ins.a)));
                address_of(x1, iter_state_off(ins.a));
                call_addr(fn_address(&ski_jit_iter_end));
                break;

            case ski::bc::Op::StoreGlobal: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.a));
                a.mov(x2, asmjit::imm(ins.b));
                value_load(x3, value_depth);
                a.mov(x4, asmjit::imm(loc.line));
                a.mov(x5, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_global));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::CompoundGlobal: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.a));
                a.mov(x2, asmjit::imm(ins.b));
                value_load(x3, value_depth);
                a.mov(x4, asmjit::imm(ins.flags));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_global));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IncDecGlobal:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.a));
                a.mov(x2, asmjit::imm(ins.b));
                a.mov(x3, asmjit::imm((ins.flags & 2) ? 1 : -1));
                a.mov(x4, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_global));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::LoadUpvalue:
                frame_load(x0, -kDefOff);
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(loc.line));
                a.mov(x3, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_upvalue));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::StoreUpvalue: {
                const int value_depth = depth - 1;
                frame_load(x0, -kDefOff);
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, value_depth);
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_upvalue));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::CompoundUpvalue: {
                const int value_depth = depth - 1;
                frame_load(x0, -kDefOff);
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(ins.flags));
                value_load(x3, value_depth);
                a.mov(x4, asmjit::imm(loc.line));
                a.mov(x5, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_compound_upvalue));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IncDecUpvalue:
                frame_load(x0, -kDefOff);
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(ins.a ? 1 : -1));
                a.mov(x3, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(x4, asmjit::imm(loc.line));
                a.mov(x5, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_incdec_upvalue));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::LoadSlot:
                frame_load(x0, slot_off(ins.b));
                a.mov(x1, asmjit::imm(loc.line));
                a.mov(x2, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_load_slot));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::DefineSlot: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto.slots[ins.b])));
                value_load(x1, value_depth);
                address_of(x2, slot_off(ins.b));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_define_slot));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::StoreSlot: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto.slots[ins.b])));
                value_load(x1, value_depth);
                address_of(x2, slot_off(ins.b));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_store_slot));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::CompoundSlot: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto.slots[ins.b])));
                value_load(x1, value_depth);
                address_of(x2, slot_off(ins.b));
                a.mov(x3, asmjit::imm(ins.flags));
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_slot));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IncDecSlot:
                a.mov(x0, asmjit::imm(fn_address(&proto.slots[ins.b])));
                address_of(x1, slot_off(ins.b));
                a.mov(x2, asmjit::imm(ins.a ? 1 : -1));
                a.mov(x3, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_slot));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::CompoundParam: {
                const int value_depth = depth - 1;
                frame_load(x0, -kDefOff);
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, value_depth);
                address_of(x3, param_off(ins.b));
                a.mov(x4, asmjit::imm(ins.flags));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_compound_param));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::IncDecParam:
                frame_load(x0, -kDefOff);
                a.mov(x1, asmjit::imm(ins.b));
                a.mov(x2, asmjit::imm(ins.a ? 1 : -1));
                a.mov(x3, asmjit::imm((ins.flags & 1) ? 1 : 0));
                address_of(x4, param_off(ins.b));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_incdec_param));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::ClearSlot:
                frame_load(x0, -kTsOff);
                address_of(x1, slot_off(ins.b));
                call_addr(fn_address(&ski_jit_clear_slot));
                break;

            case ski::bc::Op::BinarySlots: {
                const uint32_t left = ins.a;
                const uint32_t right = ins.b & 0xffffu;
                const uint32_t dest = ins.b >> 16;
                frame_load(x0, slot_off(left));
                frame_load(x1, slot_off(right));
                address_of(x2, slot_off(dest));
                a.mov(x3, asmjit::imm(fn_address(&proto.slots[dest])));
                a.mov(x4, asmjit::imm(slot_op_char(ins.flags)));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_slot_binary));
                value_store(depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::BinarySlotConst: {
                const uint32_t dest = ins.a;
                frame_load(x0, slot_off(dest));
                a.mov(x1, asmjit::imm(fn_address(
                              proto.consts[ins.b].value.get())));
                address_of(x2, slot_off(dest));
                a.mov(x3, asmjit::imm(fn_address(&proto.slots[dest])));
                a.mov(x4, asmjit::imm(slot_op_char(ins.flags)));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_slot_binary_const));
                value_store(depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::NewList: {
                const int count = static_cast<int>(ins.b);
                const int first = depth - count;
                address_of(x0, stack_off(first));
                a.mov(x1, asmjit::imm(count));
                a.mov(x2, asmjit::imm(
                              static_cast<uint32_t>(ins.flags & 1)));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_new_list));
                for (int i = first; i < depth; ++i)
                    clear_slot(i);
                value_store(first, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::NewDict: {
                const int count = static_cast<int>(ins.b);
                const int first = depth - count * 2;
                address_of(x0, stack_off(first));
                a.mov(x1, asmjit::imm(count));
                a.mov(x2, asmjit::imm(loc.line));
                a.mov(x3, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_new_dict));
                for (int i = first; i < depth; ++i)
                    clear_slot(i);
                value_store(first, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::NewStruct:
            case ski::bc::Op::NewEnum: {
                const ski::bc::ConstructDesc &desc =
                    proto.constructs[ins.b];
                const int count = static_cast<int>(desc.fields.size());
                const int first = depth - count;
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                address_of(x1, stack_off(first));
                if (static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::NewEnum)
                    call_addr(fn_address(&ski_jit_new_enum));
                else
                    call_addr(fn_address(&ski_jit_new_struct));
                for (int i = first; i < depth; ++i)
                    clear_slot(i);
                value_store(first, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::GetIndex:
            case ski::bc::Op::GetField: {
                const int container_depth = depth - 2;
                const int index_depth = depth - 1;
                value_load(x0, container_depth);
                value_load(x1, index_depth);
                a.mov(x2, asmjit::imm(
                              static_cast<int>(ins.op) ==
                                      static_cast<int>(
                                          ski::bc::Op::GetField)
                                  ? 1
                                  : 0));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_index));
                clear_slot(container_depth);
                clear_slot(index_depth);
                value_store(container_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::GetFieldName: {
                const int value_depth = depth - 1;
                const std::string &name = proto.consts[ins.b].name;
                value_load(x0, value_depth);
                a.mov(x1, asmjit::imm(fn_address(name.c_str())));
                a.mov(x2, asmjit::imm(loc.line));
                a.mov(x3, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_field));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::GetFieldOrEnum: {
                const ski::bc::FieldOrEnumDesc &desc =
                    proto.field_or_enum[ins.b];
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                a.mov(x1, asmjit::imm(loc.line));
                a.mov(x2, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_field_or_enum));
                value_store(depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::GetIndexBaseCached: {
                const ski::bc::IndexDesc &desc = proto.index_ops[ins.b];
                const bool const_key = desc.const_key != UINT32_MAX;
                const int key_depth = depth - 1;
                const int result_depth = const_key ? depth : key_depth;
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        address_of(x1, slot_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        address_of(x1, param_off(desc.base_index));
                        break;
                    default:
                        a.mov(x1, xzr);
                        break;
                }
                if (const_key)
                    a.mov(x2, asmjit::imm(fn_address(
                                  proto.consts[desc.const_key].value.get())));
                else
                    value_load(x2, key_depth);
                if (desc.read_cache < proto.index_read_ic.size())
                    a.mov(x3, asmjit::imm(fn_address(
                                  &proto.index_read_ic[desc.read_cache])));
                else
                    a.mov(x3, xzr);
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_get_index_base_cached));
                if (!const_key)
                    clear_slot(key_depth);
                value_store(result_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::GetIndexCached: {
                const int container_depth = depth - 2;
                const int index_depth = depth - 1;
                value_load(x0, container_depth);
                value_load(x1, index_depth);
                a.mov(x2, asmjit::imm(
                              fn_address(&proto.index_read_ic[ins.b])));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_get_index_cached));
                clear_slot(container_depth);
                clear_slot(index_depth);
                value_store(container_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::AssignIndex:
            case ski::bc::Op::CompoundIndex:
            case ski::bc::Op::IncDecIndex: {
                const ski::bc::IndexDesc &desc = proto.index_ops[ins.b];
                const int count = static_cast<int>(desc.fields.size());
                const bool assign =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::AssignIndex;
                const bool compound =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::CompoundIndex;
                /* Assign/compound leave the result below the indices; incdec
                 * reuses the first index slot. */
                const int value_depth =
                    assign || compound ? depth - count - 1 : depth - count;
                const int indices_start = depth - count;
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                address_of(x1, stack_off(indices_start));
                if (assign) {
                    value_load(x2, value_depth);
                } else if (static_cast<ski::bc::Op>(ins.op) ==
                           ski::bc::Op::CompoundIndex) {
                    value_load(x2, value_depth);
                } else {
                    a.mov(x2, asmjit::imm(ins.a ? 1 : -1));
                }
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        address_of(x9, slot_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        address_of(x9, param_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        frame_load(x9, -kDefOff);
                        break;
                    default:
                        a.mov(x9, xzr);
                        break;
                }
                if (assign) {
                    a.mov(x3, x9);
                    a.mov(x4, asmjit::imm(pack_loc(loc)));
                    call_addr(fn_address(&ski_jit_assign_index));
                } else if (static_cast<ski::bc::Op>(ins.op) ==
                           ski::bc::Op::CompoundIndex) {
                    a.mov(x3, x9);
                    a.mov(x4, asmjit::imm(ins.flags));
                    a.mov(x5, asmjit::imm(pack_loc(loc)));
                    call_addr(fn_address(&ski_jit_compound_index));
                } else {
                    a.mov(x3, asmjit::imm((ins.flags & 1) ? 1 : 0));
                    a.mov(x4, x9);
                    a.mov(x5, asmjit::imm(pack_loc(loc)));
                    call_addr(fn_address(&ski_jit_incdec_index));
                }
                for (int i = value_depth; i < depth; ++i)
                    clear_slot(i);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::Neg:
            case ski::bc::Op::Not:
            case ski::bc::Op::BitNot: {
                const int value_depth = depth - 1;
                value_load(x0, value_depth);
                a.mov(x1, asmjit::imm(loc.line));
                a.mov(x2, asmjit::imm(loc.column));
                const ski::bc::Op unary =
                    static_cast<ski::bc::Op>(ins.op);
                const uint64_t address =
                    unary == ski::bc::Op::Neg
                        ? fn_address(&ski_jit_neg)
                        : unary == ski::bc::Op::Not
                              ? fn_address(&ski_jit_not)
                              : fn_address(&ski_jit_bitnot);
                call_addr(address);
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::Dup:
                value_load(x0, depth - 1);
                call_addr(fn_address(&ski_jit_dup));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::CmpEq:
            case ski::bc::Op::CmpNe:
            case ski::bc::Op::CmpLt:
            case ski::bc::Op::CmpLe:
            case ski::bc::Op::CmpGt:
            case ski::bc::Op::CmpGe: {
                const int left_depth = depth - 2;
                const int right_depth = depth - 1;
                int op = 4;
                switch (static_cast<ski::bc::Op>(ins.op)) {
                    case ski::bc::Op::CmpGt: op = 1; break;
                    case ski::bc::Op::CmpLt: op = 2; break;
                    case ski::bc::Op::CmpNe: op = 3; break;
                    case ski::bc::Op::CmpEq: op = 4; break;
                    case ski::bc::Op::CmpGe: op = 5; break;
                    case ski::bc::Op::CmpLe: op = 6; break;
                    default: break;
                }
                a.mov(x0, asmjit::imm(op));
                value_load(x1, left_depth);
                value_load(x2, right_depth);
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_compare_value));
                clear_slot(left_depth);
                clear_slot(right_depth);
                value_store(left_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::Add:
            case ski::bc::Op::Sub:
            case ski::bc::Op::Mul:
            case ski::bc::Op::Div:
            case ski::bc::Op::Mod:
            case ski::bc::Op::BitAnd:
            case ski::bc::Op::BitOr:
            case ski::bc::Op::BitXor:
            case ski::bc::Op::Shl:
            case ski::bc::Op::Shr:
            case ski::bc::Op::Ushr: {
                const int left_depth = depth - 2;
                const int right_depth = depth - 1;
                value_load(x0, left_depth);
                value_load(x1, right_depth);
                a.mov(x2, asmjit::imm(slot_op_char(ins.op)));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_binary));
                clear_slot(right_depth);
                value_store(left_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::CmpJump: {
                const int left_depth = depth - 2;
                const int right_depth = depth - 1;
                const int op = ins.flags & 0x7f;
                const bool jump_true = (ins.flags & 0x80) != 0;
                a.mov(x0, asmjit::imm(op));
                value_load(x1, left_depth);
                value_load(x2, right_depth);
                a.sub(x3, x29, kStatusOff);
                a.mov(x4, asmjit::imm(loc.line));
                a.mov(x5, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_compare));
                clear_slot(left_depth);
                clear_slot(right_depth);
                a.ldr(w9, ptr(x29, -kStatusOff));
                a.cbz(w9, abort_label);
                if (jump_true)
                    a.cbnz(w0, target_label(ins.b));
                else
                    a.cbz(w0, target_label(ins.b));
                break;
            }

            case ski::bc::Op::Jump:
                a.b(target_label(ins.b));
                break;

            case ski::bc::Op::JumpIfFalse:
            case ski::bc::Op::JumpIfTrue: {
                const int value_depth = depth - 1;
                value_load(x0, value_depth);
                call_addr(fn_address(&ski_jit_truthy));
                clear_slot(value_depth);
                if (static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::JumpIfFalse)
                    a.cbz(w0, target_label(ins.b));
                else
                    a.cbnz(w0, target_label(ins.b));
                break;
            }

            case ski::bc::Op::Swap: {
                frame_load(x9, stack_off(depth - 1));
                frame_load(x10, stack_off(depth - 2));
                frame_store(stack_off(depth - 1), x10);
                frame_store(stack_off(depth - 2), x9);
                break;
            }

            case ski::bc::Op::IsType: {
                const int value_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, value_depth);
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_is_type));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::Pop: {
                const int value_depth = depth - 1;
                value_load(x0, value_depth);
                call_addr(fn_address(&ski_jit_free));
                clear_slot(value_depth);
                break;
            }

            case ski::bc::Op::Call: {
                const int argc = static_cast<int>(ins.b);
                const int callee_depth = depth - argc - 1;
                const ski::bc::CallDesc *type_arg_desc =
                    (ins.flags & 8) && ins.a < proto.call_descs.size()
                        ? &proto.call_descs[ins.a]
                        : nullptr;
                if (ins.flags & 4) {
                    /* Compiler-recognized direct async builtin: consume the
                     * callee/args and return the underlying task value. */
                    value_load(x0, callee_depth);
                    address_of(x1, stack_off(depth - argc));
                    a.mov(x2, asmjit::imm(argc));
                    a.mov(x3, asmjit::imm(loc.line));
                    a.mov(x4, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_invoke_raw));
                    for (int i = callee_depth; i < depth; ++i)
                        clear_slot(i);
                    value_store(callee_depth, x0);
                    check_abort(x0);
                    break;
                }
                const asmjit::Label slow_call = a.new_label();
                const asmjit::Label call_done = a.new_label();

                a.mov(x0, asmjit::imm(loc.line));
                a.mov(x1, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_set_call_location));
                value_load(x0, callee_depth);
                address_of(x1, stack_off(depth - argc));
                a.mov(x2, asmjit::imm(argc));
                frame_load(x3, -kTsOff);
                address_of(x4, -kDirectDefOff);
                call_addr(fn_address(&ski_jit_direct_target));
                a.cbz(x0, slow_call);
                a.mov(x9, x0);
                if (type_arg_desc) {
                    frame_load(x10, -kTsOff);
                    a.mov(x11, asmjit::imm(
                                  fn_address(&type_arg_desc->type_args)));
                    a.str(x11, ptr(x10, static_cast<int>(offsetof(
                                           ski::jit::thread_state,
                                           pending_type_args))));
                }
                frame_load(x0, -kTsOff);
                frame_load(x1, -kDirectDefOff);
                address_of(x2, stack_off(depth - argc));
                a.mov(x3, asmjit::imm(argc));
                a.blr(x9);
                frame_store(-kResultOff, x0);

                /* Arguments now belong to the callee's frame; callee is
                 * ours. */
                frame_load(x0, stack_off(callee_depth));
                call_addr(fn_address(&ski_jit_free));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                frame_load(x0, -kResultOff);
                value_store(callee_depth, x0);
                /* The direct path bypasses ski_jit_invoke(), which polls
                 * after a call; keep interrupt handling equal. */
                call_addr(fn_address(&ski_jit_check_interrupt));
                a.cbnz(w0, abort_label);
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.cbnz(w0, abort_label);
                value_load(x0, callee_depth);
                check_abort(x0);
                a.b(call_done);

                a.bind(slow_call);
                value_load(x0, callee_depth);
                address_of(x1, stack_off(depth - argc));
                a.mov(x2, asmjit::imm(argc));
                a.mov(x3, asmjit::imm(loc.line));
                a.mov(x4, asmjit::imm(loc.column));
                if (type_arg_desc) {
                    a.mov(x5, asmjit::imm(
                                  fn_address(&type_arg_desc->type_args)));
                    call_addr(fn_address(&ski_jit_invoke_typed));
                } else {
                    call_addr(fn_address(&ski_jit_invoke));
                }
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                value_store(callee_depth, x0);
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.cbnz(w0, abort_label);
                value_load(x0, callee_depth);
                check_abort(x0);

                a.bind(call_done);
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.cbnz(w0, abort_label);
                break;
            }

            case ski::bc::Op::Closure: {
                frame_load(x0, -kTsOff);
                frame_load(x1, -kDefOff);
                a.mov(x2, asmjit::imm(fn_address(&proto)));
                a.mov(x3, asmjit::imm(ins.b));
                address_of(x4, -values_low);
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_closure));
                value_store(depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::BindFunc: {
                const int value_depth = depth - 1;
                frame_load(x0, -kTsOff);
                value_load(x1, value_depth);
                a.mov(x2, asmjit::imm(fn_address(&proto)));
                a.mov(x3, asmjit::imm(ins.b));
                a.mov(x4, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_bind_func));
                clear_slot(value_depth);
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::BindName: {
                const int value_depth = depth - 1;
                const std::string &name = proto.consts[ins.b].name;
                frame_load(x0, -kTsOff);
                value_load(x1, value_depth);
                if (ins.a != UINT16_MAX)
                    address_of(x2, slot_off(ins.a));
                else
                    a.mov(x2, xzr);
                a.mov(x3, asmjit::imm(fn_address(name.c_str())));
                a.mov(x4, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_bind_name));
                clear_slot(value_depth);
                a.cbz(w0, abort_label);
                break;
            }

            case ski::bc::Op::BindTypeArgs: {
                const int value_depth = depth - 1;
                value_load(x0, value_depth);
                a.mov(x1, asmjit::imm(
                              fn_address(&proto.call_descs[ins.b].type_args)));
                call_addr(fn_address(&ski_jit_bind_type_args));
                value_store(value_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::ListAppendSelf: {
                const int argc = static_cast<int>(ins.a);
                const int callee_depth = depth - argc - 2;
                value_load(x0, callee_depth);
                value_load(x1, callee_depth + 1);
                address_of(x2, stack_off(depth - argc));
                a.mov(x3, asmjit::imm(argc));
                a.mov(x4, asmjit::imm(loc.line));
                a.mov(x5, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_list_append_self));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                value_store(callee_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::ListConcatSelf: {
                const int left_depth = depth - 2;
                value_load(x0, left_depth);
                value_load(x1, left_depth + 1);
                a.mov(x2, asmjit::imm(loc.line));
                a.mov(x3, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_list_concat_self));
                clear_slot(left_depth);
                clear_slot(left_depth + 1);
                value_store(left_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::StringAppendSelf: {
                const int left_depth = depth - 2;
                value_load(x0, left_depth);
                value_load(x1, left_depth + 1);
                a.mov(x2, asmjit::imm(loc.line));
                a.mov(x3, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_string_append_self));
                clear_slot(left_depth);
                clear_slot(left_depth + 1);
                value_store(left_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::Import:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.a));
                if (!proto.slots.empty())
                    address_of(x2, slot_off(0));
                else
                    a.mov(x2, xzr);
                a.mov(x3, asmjit::imm(ins.b));
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_import));
                value_store(depth, x0);
                check_abort(x0);
                break;

            case ski::bc::Op::RuntimeError: {
                const std::string &message = proto.consts[ins.b].name;
                a.mov(x0, asmjit::imm(fn_address(message.c_str())));
                a.mov(x1, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_runtime_error));
                a.b(abort_label);
                break;
            }

            case ski::bc::Op::SwitchCheck:
                value_load(x0, depth - 1);
                call_addr(fn_address(&ski_jit_switch_check));
                a.cbz(w0, abort_label);
                break;

            case ski::bc::Op::CaseMatch: {
                const int values_depth = depth - 1;
                const int subject_depth = depth - 2;
                value_load(x0, subject_depth);
                value_load(x1, values_depth);
                call_addr(fn_address(&ski_jit_case_match));
                clear_slot(values_depth);
                value_store(values_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::MatchBegin:
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, depth - 1);
                call_addr(fn_address(&ski_jit_match_begin));
                a.cmp(w0, asmjit::imm(0));
                a.b(CondCode::kLE, abort_label);
                break;

            case ski::bc::Op::MatchTest:
            case ski::bc::Op::MatchBind: {
                const bool is_test =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::MatchTest;
                const int subject_depth = depth - 1;
                a.mov(x0, asmjit::imm(fn_address(&proto)));
                a.mov(x1, asmjit::imm(ins.b));
                value_load(x2, subject_depth);
                address_of(x3, value_off(proto.nparams));
                a.mov(x4, asmjit::imm(ins.flags));
                if (is_test) {
                    call_addr(fn_address(&ski_jit_match_test));
                    clear_slot(subject_depth);
                    value_store(subject_depth, x0);
                    check_abort(x0);
                } else {
                    call_addr(fn_address(&ski_jit_match_bind));
                    clear_slot(subject_depth);
                    a.tbnz(w0, 31, abort_label);
                }
                break;
            }

            case ski::bc::Op::DeferPush:
                frame_load(x0, -kTsOff);
                a.mov(x1, asmjit::imm(fn_address(&proto)));
                a.mov(x2, asmjit::imm(ins.b));
                address_of(x3, -values_low);
                frame_load(x4, -kDefOff);
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_defer_push));
                a.cbz(w0, abort_label);
                break;

            case ski::bc::Op::CallSpread: {
                const ski::bc::CallDesc &desc = proto.call_descs[ins.b];
                const int count = static_cast<int>(desc.spread.size());
                const int args_start = depth - count;
                const int callee_depth = args_start - 1;
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                address_of(x1, stack_off(args_start));
                a.mov(x2, asmjit::imm(count));
                value_load(x3, callee_depth);
                call_addr(fn_address(&ski_jit_call_spread));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                value_store(callee_depth, x0);
                check_abort(x0);
                break;
            }

            case ski::bc::Op::CallMethod: {
                const int argc = static_cast<int>(ins.a);
                const int receiver_depth = depth - argc - 1;
                const std::string &method_name = proto.consts[ins.b].name;
                const asmjit::Label slow_method = a.new_label();
                const asmjit::Label method_done = a.new_label();
                a.mov(x0, asmjit::imm(loc.line));
                a.mov(x1, asmjit::imm(loc.column));
                call_addr(fn_address(&ski_jit_set_call_location));
                value_load(x0, receiver_depth);
                a.mov(x1, asmjit::imm(fn_address(method_name.c_str())));
                address_of(x2, stack_off(depth - argc));
                a.mov(x3, asmjit::imm(argc));
                a.mov(x4, asmjit::imm(fn_address(&proto.call_method_ic[pc])));
                frame_load(x5, -kTsOff);
                frame_load(x9, -kTsOff);
                a.mov(w10, asmjit::imm((ins.flags & 1) ? 1 : 0));
                a.strb(w10, ptr(x9, static_cast<int>(offsetof(
                                  ski::jit::thread_state,
                                  store_back_expected))));
                call_addr(fn_address(&ski_jit_invoke_method_cached));
                a.mov(x10, asmjit::imm(
                              fn_address(&ski_jit_method_fallback_marker)));
                a.cmp(x0, x10);
                a.b(CondCode::kEQ, slow_method);
                for (int i = receiver_depth; i < depth; ++i)
                    clear_slot(i);
                value_store(receiver_depth, x0);
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.cbnz(w0, abort_label);
                value_load(x0, receiver_depth);
                check_abort(x0);
                a.b(method_done);

                a.bind(slow_method);
                value_load(x0, receiver_depth);
                a.mov(x1, asmjit::imm(fn_address(method_name.c_str())));
                address_of(x2, stack_off(depth - argc));
                a.mov(x3, asmjit::imm(argc));
                a.mov(x4, asmjit::imm(loc.line));
                a.mov(x5, asmjit::imm(loc.column));
                a.mov(x6, asmjit::imm((ins.flags & 1) ? 1 : 0));
                call_addr(fn_address(&ski_jit_invoke_method));
                for (int i = receiver_depth; i < depth; ++i)
                    clear_slot(i);
                value_store(receiver_depth, x0);
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.cbnz(w0, abort_label);
                value_load(x0, receiver_depth);
                check_abort(x0);

                a.bind(method_done);
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_control_needs_unwind));
                a.cbnz(w0, abort_label);
                break;
            }

            case ski::bc::Op::TailCall: {
                const int argc = static_cast<int>(ins.b);
                const int callee_depth = depth - argc - 1;
                const asmjit::Label slow_tail = a.new_label();

                /* Defers must run after the callee returns; leave the frame
                 * first via a regular call plus epilogue. */
                if (proto.uses_defers) {
                    value_load(x0, callee_depth);
                    address_of(x1, stack_off(depth - argc));
                    a.mov(x2, asmjit::imm(argc));
                    a.mov(x3, asmjit::imm(loc.line));
                    a.mov(x4, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_invoke));
                    for (int i = callee_depth; i < depth; ++i)
                        clear_slot(i);
                    frame_store(-kResultOff, x0);
                    check_abort(x0);
                    a.b(epilogue_label);
                    break;
                }

                /* Reuse the frame for self tail calls without active
                 * iterators. */
                if (proto.iters.empty()) {
                    frame_load(x0, -kTsOff);
                    frame_load(x1, -kDefOff);
                    value_load(x2, callee_depth);
                    address_of(x3, -values_low);
                    address_of(x4, stack_off(depth - argc));
                    a.mov(x5, asmjit::imm(argc));
                    call_addr(fn_address(&ski_jit_tail_self));
                    a.cbz(w0, slow_tail);
                    for (int i = callee_depth; i < depth; ++i)
                        clear_slot(i);
                    a.b(proto.code.empty() ? end_label : labels[0]);
                }

                a.bind(slow_tail);
                frame_load(x0, -kTsOff);
                value_load(x1, callee_depth);
                address_of(x2, stack_off(depth - argc));
                a.mov(x3, asmjit::imm(argc));
                call_addr(fn_address(&ski_jit_tail_request));
                for (int i = callee_depth; i < depth; ++i)
                    clear_slot(i);
                a.str(xzr, ptr(x29, -kResultOff));
                a.b(epilogue_label);
                break;
            }

            case ski::bc::Op::StoreBack:
            case ski::bc::Op::StoreResultBack: {
                const bool from_result =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::StoreResultBack;
                asmjit::Label skip = a.new_label();
                if (from_result) {
                    value_load(x0, depth - 1);
                    call_addr(fn_address(&ski_jit_dup));
                } else {
                    call_addr(fn_address(&ski_jit_take_inout_self));
                    a.cbz(x0, skip);
                }
                a.mov(x9, x0);
                if (ins.flags == 1) {
                    a.mov(x0, asmjit::imm(fn_address(&proto)));
                    a.mov(x1, asmjit::imm(ins.b));
                    address_of(x2, param_off(ins.b));
                    a.mov(x3, x9);
                    a.mov(x4, asmjit::imm(0));
                    a.mov(x5, asmjit::imm(pack_loc(loc)));
                    call_addr(fn_address(&ski_jit_store_param));
                } else if (ins.flags == 0) {
                    a.mov(x0, asmjit::imm(fn_address(&proto.slots[ins.b])));
                    a.mov(x1, x9);
                    address_of(x2, slot_off(ins.b));
                    a.mov(x3, asmjit::imm(loc.line));
                    a.mov(x4, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_slot));
                } else if (ins.flags == 2) {
                    frame_load(x0, -kDefOff);
                    a.mov(x1, asmjit::imm(ins.b));
                    a.mov(x2, x9);
                    a.mov(x3, asmjit::imm(loc.line));
                    a.mov(x4, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_upvalue));
                } else if (ins.flags == 3) {
                    a.mov(x0, asmjit::imm(fn_address(&proto)));
                    a.mov(x1, asmjit::imm(ins.a));
                    a.mov(x2, asmjit::imm(ins.b));
                    a.mov(x3, x9);
                    a.mov(x4, asmjit::imm(loc.line));
                    a.mov(x5, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_global));
                } else {
                    a.mov(x0, asmjit::imm(fn_address(&proto)));
                    a.mov(x1, asmjit::imm(ins.b));
                    a.mov(x2, x9);
                    a.mov(x3, asmjit::imm(loc.line));
                    a.mov(x4, asmjit::imm(loc.column));
                    call_addr(fn_address(&ski_jit_store_name));
                }
                check_abort(x0);
                call_addr(fn_address(&ski_jit_free));
                a.bind(skip);
                break;
            }

            case ski::bc::Op::StoreBackPlace: {
                const ski::bc::StoreBackDesc &place =
                    proto.store_back_descs[ins.b];
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[place.index_desc];
                const int count = static_cast<int>(desc.fields.size());
                const int saved_depth = depth;
                const int value_depth = saved_depth;
                const int indices_start = saved_depth + 1;
                const int call_depth = saved_depth + count + 1;
                asmjit::Label skip = a.new_label();
                call_addr(fn_address(&ski_jit_take_inout_self));
                a.cbz(x0, skip);
                frame_store(stack_off(value_depth), x0);
                for (int i = 0; i < count; ++i) {
                    frame_load(x0,
                               slot_off(place.index_slots[(size_t)i]));
                    call_addr(fn_address(&ski_jit_dup));
                    frame_store(stack_off(indices_start + i), x0);
                }
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                address_of(x1, stack_off(indices_start));
                frame_load(x2, stack_off(value_depth));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        address_of(x3, slot_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        address_of(x3, param_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        frame_load(x3, -kDefOff);
                        break;
                    default:
                        a.mov(x3, xzr);
                        break;
                }
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_assign_index));
                for (int i = value_depth; i < call_depth; ++i)
                    clear_slot(i);
                frame_store(stack_off(value_depth), x0);
                check_abort(x0);
                call_addr(fn_address(&ski_jit_free));
                clear_slot(value_depth);
                a.bind(skip);
                break;
            }

            case ski::bc::Op::StoreResultBackPlace: {
                const ski::bc::StoreBackDesc &place =
                    proto.store_back_descs[ins.b];
                const ski::bc::IndexDesc &desc =
                    proto.index_ops[place.index_desc];
                const int count = static_cast<int>(desc.fields.size());
                const int saved_depth = depth;
                const int value_depth = saved_depth;
                const int indices_start = saved_depth + 1;
                const int call_depth = saved_depth + count + 1;
                value_load(x0, saved_depth - 1);
                call_addr(fn_address(&ski_jit_dup));
                frame_store(stack_off(value_depth), x0);
                for (int i = 0; i < count; ++i) {
                    frame_load(x0,
                               slot_off(place.index_slots[(size_t)i]));
                    call_addr(fn_address(&ski_jit_dup));
                    frame_store(stack_off(indices_start + i), x0);
                }
                a.mov(x0, asmjit::imm(fn_address(&desc)));
                address_of(x1, stack_off(indices_start));
                frame_load(x2, stack_off(value_depth));
                switch (desc.base_kind) {
                    case ski::bc::IndexBaseKind::Slot:
                        address_of(x3, slot_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Param:
                        address_of(x3, param_off(desc.base_index));
                        break;
                    case ski::bc::IndexBaseKind::Upvalue:
                        frame_load(x3, -kDefOff);
                        break;
                    default:
                        a.mov(x3, xzr);
                        break;
                }
                a.mov(x4, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_assign_index));
                for (int i = value_depth; i < call_depth; ++i)
                    clear_slot(i);
                frame_store(stack_off(value_depth), x0);
                check_abort(x0);
                call_addr(fn_address(&ski_jit_free));
                clear_slot(value_depth);
                break;
            }

            case ski::bc::Op::Fail: {
                const int value_depth = depth - 1;
                value_load(x0, value_depth);
                a.mov(x1, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_fail));
                clear_slot(value_depth);
                a.b(abort_label);
                break;
            }

            case ski::bc::Op::Pass: {
                const int value_depth = depth - 1;
                frame_load(x0, -kTsOff);
                value_load(x1, value_depth);
                a.mov(x2, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_pass));
                clear_slot(value_depth);
                a.b(abort_label);
                break;
            }

            case ski::bc::Op::Recover: {
                const int value_depth = depth - 1;
                frame_load(x9, -kTsOff);
                a.mov(x0, x9);
                value_load(x1, value_depth);
                a.ldr(x2, ptr(x9, static_cast<int>(offsetof(
                                      ski::jit::thread_state,
                                      frame_handler_mark))));
                a.mov(x3, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_recover));
                clear_slot(value_depth);
                a.b(abort_label);
                break;
            }

            case ski::bc::Op::PushFailHandler:
            case ski::bc::Op::PushRecoverHandler: {
                const bool fail =
                    static_cast<ski::bc::Op>(ins.op) ==
                    ski::bc::Op::PushFailHandler;
                frame_load(x0, -kTsOff);
                a.mov(x1, asmjit::imm(fail ? 0 : 1));
                a.mov(x2, asmjit::imm(ins.b));
                a.mov(x3, asmjit::imm(depth));
                a.mov(x4, asmjit::imm(ins.flags));
                a.mov(x5, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_push_handler));
                a.cbz(w0, abort_label);
                break;
            }

            case ski::bc::Op::PopHandler: {
                frame_load(x9, -kTsOff);
                a.mov(x0, x9);
                a.ldr(x1, ptr(x9, static_cast<int>(offsetof(
                                      ski::jit::thread_state,
                                      frame_handler_mark))));
                call_addr(fn_address(&ski_jit_pop_handler));
                break;
            }

            case ski::bc::Op::PopHandlers:
                frame_load(x0, -kTsOff);
                a.mov(x1, asmjit::imm(ins.a));
                a.mov(x2, asmjit::imm(ins.flags));
                call_addr(fn_address(&ski_jit_pop_handlers));
                break;

            case ski::bc::Op::EnterHandlerBody:
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_enter_handler_body));
                break;

            case ski::bc::Op::LeaveHandlerBody:
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_leave_handler_body));
                break;

            case ski::bc::Op::CheckResult: {
                const int value_depth = depth - 1;
                frame_load(x0, -kTsOff);
                address_of(x1, stack_off(value_depth));
                a.mov(x2, asmjit::imm(pack_loc(loc)));
                call_addr(fn_address(&ski_jit_check_result));
                a.cbnz(w0, abort_label);
                break;
            }

            case ski::bc::Op::Return: {
                const int value_depth = depth - 1;
                frame_load(x9, stack_off(value_depth));
                frame_store(-kResultOff, x9);
                clear_slot(value_depth);
                if (proto.inout_receiver && !proto.suppress_inout_capture) {
                    frame_load(x0, -kDefOff);
                    frame_load(x1, param_off(0));
                    a.mov(x2, x9);
                    call_addr(fn_address(&ski_jit_capture_inout_self));
                }
                a.b(epilogue_label);
                break;
            }

            case ski::bc::Op::PushScope:
                if (proto.uses_names || proto.uses_handlers)
                    call_addr(fn_address(&ski_jit_push_scope));
                if (proto.uses_defers) {
                    frame_load(x0, -kTsOff);
                    call_addr(fn_address(&ski_jit_push_defer_scope));
                }
                break;

            case ski::bc::Op::PopScope:
                if (proto.uses_defers) {
                    frame_load(x0, -kTsOff);
                    call_addr(fn_address(&ski_jit_pop_defer_scope));
                }
                if (proto.uses_names || proto.uses_handlers) {
                    frame_load(x0, -kTsOff);
                    call_addr(fn_address(&ski_jit_pop_scope));
                }
                break;

            default:
                a.b(abort_label);
                break;
        }
    }

    a.bind(end_label);
    if (top_level) {
        const int final_depth =
            proto.stack_depth.size() > proto.code.size()
                ? proto.stack_depth[proto.code.size()]
                : -1;
        if (final_depth > 0) {
            const int value_depth = final_depth - 1;
            frame_load(x9, stack_off(value_depth));
            frame_store(-kResultOff, x9);
            clear_slot(value_depth);
        } else {
            call_addr(fn_address(&ski_jit_null));
            frame_store(-kResultOff, x0);
        }
    } else {
        call_addr(fn_address(&ski_jit_null));
        frame_store(-kResultOff, x0);
    }
    a.b(epilogue_label);

    a.bind(abort_label);
    if (proto.uses_handlers) {
        const asmjit::Label no_handler = a.new_label();
        frame_load(x0, -kTsOff);
        a.ldr(x1, ptr(x0, static_cast<int>(offsetof(
                              ski::jit::thread_state,
                              frame_handler_mark))));
        call_addr(fn_address(&ski_jit_unwind));
        a.mov(x9, asmjit::imm(static_cast<int64_t>(-1)));
        a.cmp(x0, x9);
        a.b(CondCode::kEQ, no_handler);
        for (size_t i = 0; i < handler_targets.size(); ++i) {
            a.mov(x9, asmjit::imm(handler_targets[i]));
            a.cmp(x0, x9);
            a.b(CondCode::kEQ, handler_dispatch[i]);
        }
        a.b(no_handler);

        for (size_t i = 0; i < handler_targets.size(); ++i) {
            a.bind(handler_dispatch[i]);
            const uint32_t target = handler_targets[i];
            const int target_depth = handler_depths[i];
            const int start = target_depth - 1;
            if (target < labels.size() && start >= 0 &&
                start < static_cast<int>(proto.max_stack)) {
                const uint32_t count =
                    proto.max_stack - static_cast<uint32_t>(start);
                address_of(x0, stack_off(start));
                a.mov(x1, asmjit::imm(count));
                call_addr(fn_address(&ski_jit_drop_slots));
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_take_unwind_value));
                frame_store(stack_off(start), x0);
            } else {
                frame_load(x0, -kTsOff);
                call_addr(fn_address(&ski_jit_take_unwind_value));
                call_addr(fn_address(&ski_jit_free));
            }
            a.b(target_label(target));
        }
        a.bind(no_handler);
    }
    a.str(xzr, ptr(x29, -kResultOff));

    a.bind(epilogue_label);
    {
        const asmjit::Label defer_done = a.new_label();
        frame_load(x0, -kTsOff);
        call_addr(fn_address(&ski_jit_run_frame_defers));
        a.cbz(w0, defer_done);
        a.str(xzr, ptr(x29, -kResultOff));
        a.bind(defer_done);
    }
    if (proto.checks_return_type) {
        const asmjit::Label ret_done = a.new_label();
        frame_load(x0, -kDefOff);
        a.cbz(x0, ret_done);
        a.sub(x1, x29, kResultOff);
        call_addr(fn_address(&ski_jit_coerce_return));
        a.bind(ret_done);
    }
    if (proto.may_need_type_env) {
        const asmjit::Label env_done = a.new_label();
        frame_load(x0, -kTypeEnvMarkOff);
        a.mov(x9, asmjit::imm(static_cast<int64_t>(-1)));
        a.cmp(x0, x9);
        a.b(CondCode::kEQ, env_done);
        call_addr(fn_address(&ski_jit_type_env_restore));
        a.bind(env_done);
    }
    frame_load(x0, -kTsOff);
    frame_load(x1, -kRootMarkOff);
    call_addr(fn_address(&ski_jit_pop_roots));
    frame_load(x0, -kTsOff);
    frame_load(x1, -kCellMarkOff);
    call_addr(fn_address(&ski_jit_close_cells));
    frame_load(x0, -kTsOff);
    a.ldr(x1, ptr(x0, static_cast<int>(offsetof(
                             ski::jit::thread_state, frame_handler_mark))));
    call_addr(fn_address(ski_jit_discard_handlers));
    frame_load(x0, -kTsOff);
    address_of(x1, -values_low);
    a.mov(x2, asmjit::imm(value_count));
    call_addr(fn_address(&ski_jit_cleanup));
    frame_load(x0, -kResultOff);
    a.mov(sp, x29);
    a.ldp(x29, x30, ptr(sp, 0));
    a.add(sp, sp, 16);
    a.ret(x30);

    if (dump) {
        std::fprintf(stderr, "[jit] compile %s\n%s\n",
                     proto.name.empty() ? "<anonymous>" : proto.name.c_str(),
                     logger.data());
    }

    void (*entry)() = nullptr;
    {
        std::lock_guard<std::mutex> lock(runtime_state().mutex);
        asmjit::Error err = rt.add(&entry, &code);
        if (err != asmjit::kErrorOk) {
            if (read_bool_env("SKI_JIT_DEBUG", false))
                std::fprintf(stderr, "[jit] asmjit error: %s\n",
                             asmjit::stringify_error(err));
            return nullptr;
        }
    }

    JitCode *result = new JitCode;
    result->proto = &proto;
    result->runtime = &rt;
    result->entry = entry;
    result->size = code.code_size();
    result->top_level = top_level;
    return result;
}

#endif // __aarch64__

value_t *enter(JitCode *code, thread_state *ts, function_def *def,
               value_t **args, uint32_t argc) {
    if (!code || !code->entry || !ts)
        return nullptr;
    using Entry = value_t *(*)(thread_state *, function_def *, value_t **,
                               uint32_t);
    Entry entry = reinterpret_cast<Entry>(code->entry);
    return entry(ts, def, args, argc);
}

void *entry(JitCode *code) {
    return code ? reinterpret_cast<void *>(code->entry) : nullptr;
}

void release(JitCode *code) {
    if (!code)
        return;
    {
        std::lock_guard<std::mutex> lock(runtime_state().mutex);
        if (code->runtime && code->entry)
            code->runtime->release(code->entry);
    }
    delete code;
}

} // namespace jit
} // namespace ski
