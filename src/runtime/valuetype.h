#ifndef _VALUETYPE_H_
#define _VALUETYPE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>
#include <utility>

#include "error_info.h"
#include "tensor.h"

struct symlist;
struct scope_t;
struct symbol;
struct value_t;
struct type_constraint;
struct scope_context;

struct function_code : std::enable_shared_from_this<function_code> {
    struct symlist *sl;
    int nparams;
    int required_params;
    std::string name;
    bool is_method;
    /* Decorated &self wrapper: do not capture self on Return. */
    bool suppress_inout_capture = false;
    bool variadic;
    bool is_generator;
    int def_line = 0;
    int def_column = 0;
    /* Package that defined this function, used for lazy compilation. */
    std::string package;
    /* Module container that defined this function; empty for ordinary
     * packages and the entry script. */
    std::string module;
    /* Source file that defined this function, used for import alias lookup. */
    std::string source;
    /* Optional static return type annotation; shared by function values. */
    std::shared_ptr<const struct type_constraint> ret_type;
    /* Static-only return type inferred from the body when there is no
     * annotation.  The runtime keeps using ret_type for coercion. */
    std::shared_ptr<const struct type_constraint> inferred_ret_type;
    /* Names of this function's own generic parameters, in declaration
     * order.  Used to bind explicit type arguments at runtime. */
    std::vector<std::string> generic_params;
    /* Source-level constraints parallel to generic_params (empty string
     * when unconstrained), kept for runtime checks and diagnostics. */
    std::vector<std::string> generic_constraints;
    /* Captured binding names, resolved to symbol cells at closure creation. */
    std::vector<std::string> upvalues;
    /* Parallel to `upvalues`: the parent-frame slot to capture, or
     * UINT32_MAX when the name must be resolved through params, inherited
     * upvalues or global symbols. */
    std::vector<std::uint32_t> upvalue_slots;
    /* Static types parallel to `upvalues`; compile-time only. */
    std::vector<struct type_constraint> upvalue_types;
    /*
     * Opaque per-function execution cache owned by the VM bridge.  Kept as
     * void* so the runtime layer does not depend on interpreter/JIT types.
     */
    void *vm_cache = nullptr;
};

/* Package whose code is currently executing, used by `_` package-private members. */
extern thread_local const std::string *current_private_package;

struct private_package_guard {
    const std::string *previous;

    explicit private_package_guard(const std::string *package)
        : previous(current_private_package) {
        current_private_package = package;
    }
    ~private_package_guard() { current_private_package = previous; }
    private_package_guard(const private_package_guard &) = delete;
    private_package_guard &operator=(const private_package_guard &) = delete;
};

/* True when `name` may be accessed from the current package context. */
bool private_member_access_allowed(const char *name,
                                   const char *owner_package);

/*
 * Explicit upvalue storage.  While a frame is alive the cell is open and
 * points at the frame slot (or symbol cell); when the frame exits the cell is
 * closed and takes ownership of the value.  Closures only hold cells, never
 * raw frame/symbol pointers.
 */
struct upvalue_cell {
    struct value_t **slot = nullptr;
    struct value_t *value = nullptr;
    const struct type_constraint *type = nullptr;
    struct scope_context *owner = nullptr;
    std::string name;
    bool is_const = false;

    /*
     * Cells are chained per thread so the cycle collector can find cells
     * that are no longer reachable from any root.  A closed cell
     * (slot == nullptr) owns its value.
     */
    uint64_t gc_epoch = 0;
    struct upvalue_cell *gc_prev = nullptr;
    struct upvalue_cell *gc_next = nullptr;

    upvalue_cell();
    ~upvalue_cell();
};

/* Head of the current thread's upvalue-cell registry (GC use only). */
struct upvalue_cell *gc_cell_registry_head();

/* Cell allocation budget accounting for the runtime safepoint. */
std::size_t value_cell_allocations();
void value_reset_cell_allocations();
std::size_t value_live_functions();

/*
 * Destination for a decorated &self body's final receiver.  The token owns
 * the published value: a raw pointer into a VM operand stack would dangle
 * when the stack reallocates or a frame is saved and restored.
 */
struct inout_token {
    struct value_t *value = nullptr;
    bool alive = true;
    /* True when this token belongs to the call site, so a callee Return
     * publishes it for the following StoreBack.  Wrapper tokens are
     * published by _inout.finish instead. */
    bool caller_owned = false;
    int fills = 0;

    ~inout_token();
};

/*
 * One type-parameter binding captured by a closure.  Plain C++ data: it
 * never enters the GC graph and is released together with the closure.
 */
struct type_env_capture {
    std::string name;
    std::shared_ptr<const struct type_constraint> type;
};

struct function_def {
    std::shared_ptr<function_code> code;
    std::shared_ptr<scope_t> closure;
    std::vector<std::shared_ptr<upvalue_cell>> upvalues;
    /* Type-parameter bindings visible where this closure was created.
     * Restored beneath the callee's own bindings on every call. */
    std::vector<type_env_capture> type_env;
    /* Set on forwarded bodies so Return can publish into the caller slot. */
    std::shared_ptr<inout_token> out_token;
};

enum val_type {
    T_int = 1,
    T_float,
    T_bool,
    T_string,
    T_char,
    T_byte,
    T_bytes,
    T_tensor,
    T_list,
    T_dict,
    T_func,
    T_builtin,
    T_userdata,
    T_result,
    T_error,
    T_struct,
    T_enum,
    T_deque,
    T_heap,
    T_set,
    T_method,
    T_native,
    T_null,
    T_class,
    T_return,
    T_break,
    T_continue,
    T_goto
};

struct value_t {
    enum val_type type;
};

struct control_value_t {
    enum val_type type;
    char *label;
};

struct int_value_t {
    enum val_type type;
    long long value;
    /* True for process-wide small-int singletons; freeval must not delete. */
    bool interned = false;
};

struct float_value_t {
    enum val_type type;
    double value;
};

struct bool_value_t {
    enum val_type type;
    bool value;
};

/* Lazily built positional metadata for a string value.  Byte offsets are
 * sampled every sparse_index_stride codepoints so random access only rescans
 * a bounded number of characters. */
struct string_index {
    const char *value = nullptr;
    std::size_t byte_length = 0;
    std::size_t storage_size = 0;
    std::size_t codepoint_count = 0;
    bool ascii = false;
    bool offsets_ready = false;
    std::vector<std::size_t> offsets;
};

struct string_storage {
    std::string data;
    /* Shared by every string value/slice that uses this buffer. */
    mutable std::shared_ptr<string_index> index;

    string_storage() = default;
    explicit string_storage(std::string value) : data(std::move(value)) {}
};

struct string_value_t {
    enum val_type type;
    /* `value` points at `storage->data` when storage is set.  Borrowed
     * names (VM member lookups) leave storage null and point `value` at
     * caller-owned memory that outlives the temporary value.  The buffer is
     * mutable so STRING_APPEND_SELF can grow it when uniquely owned. */
    char *value = nullptr;
    std::shared_ptr<string_storage> storage;
};

struct char_value_t {
    enum val_type type;
    unsigned int value; /* Unicode scalar value */
};

struct byte_value_t {
    enum val_type type;
    unsigned int value; /* 0..255 */
};

/* Reference-counted byte buffer with copy-on-write mutation.  Values that
 * share a buffer keep value semantics; `write()` detaches when the buffer is
 * aliased. */
struct bytes_buffer {
    std::shared_ptr<std::string> storage;

    bytes_buffer() = default;
    explicit bytes_buffer(std::string data);

    const std::string &read() const;
    std::string &write();
    std::size_t size() const;
    bool empty() const;
    const char *data() const;
    const char *c_str() const;
    const char &operator[](std::size_t index) const;
    operator const std::string &() const { return read(); }
};

struct bytes_value_t {
    enum val_type type;
    bytes_buffer value;
};

/* Tensor values share one immutable storage payload.  Every write first
 * detaches into a fresh dense buffer, so aliased values never observe it. */
struct tensor_buffer {
    tensor_storage_ptr storage;

    tensor_buffer() = default;
    explicit tensor_buffer(tensor_storage_ptr data);
    const tensor_storage_ptr &read() const;
    tensor_storage_ptr detach(tensor_error *error) const;
};

struct tensor_value_t {
    enum val_type type;
    tensor_buffer value;
};

struct list_payload {
    std::vector<value_t *> items;
    /* Tuple/pair literals and pair-producing builtins create immutable
     * payloads.  Ordinary list literals remain mutable. */
    bool frozen = false;
    /* Cached structural hash for frozen list payloads used as dict/set
     * keys.  Frozen payloads never change, so the cache stays valid. */
    mutable std::uint64_t hash = 0;
    mutable bool hash_valid = false;
    ~list_payload();
};

struct dict_payload {
    std::vector<std::pair<value_t *, value_t *>> items;
    /* True for std/package namespaces, which keep dot access for exports. */
    bool is_namespace = false;
    /* Logical package name for a namespace value (for example "app.aa.bb").
     * Empty for ordinary dicts.  Qualified type lookup uses this to map a
     * visible package path such as aa.bb to the registered package name. */
    std::string logical_package;
    /* Lazily built index for large dictionaries.  Indices refer to `items`;
     * any size change invalidates it. */
    mutable std::unordered_map<std::uint64_t, std::vector<std::size_t>> index;
    mutable bool index_valid = false;
    mutable std::size_t index_size = 0;
    /* Root std namespace lazily materializes script-only modules on first
     * member access. */
    std::function<value_t *(const std::string &)> lazy_member;
    bool lazy_member_active = false;
    ~dict_payload();
};

struct list_value_t {
    enum val_type type;
    std::shared_ptr<list_payload> payload;
};

/*
 * Persistent deque: two singly-linked stacks sharing their tails with older
 * versions, so push/pop are O(1) amortized while the value keeps value
 * semantics.  `front` is in queue order (head is the front element); `back`
 * is stored reversed (head is the back element).
 */
struct deque_node {
    value_t *value = nullptr;
    std::shared_ptr<deque_node> next;
    ~deque_node();
};

struct deque_payload {
    std::shared_ptr<deque_node> front;
    std::shared_ptr<deque_node> front_tail;
    std::shared_ptr<deque_node> back;
    std::shared_ptr<deque_node> back_tail;
    std::size_t front_size = 0;
    std::size_t back_size = 0;
    ~deque_payload();
};

struct deque_value_t {
    enum val_type type;
    std::shared_ptr<deque_payload> payload;
};

/*
 * Persistent leftist heap: immutable nodes shared between versions, so push
 * and pop create O(log n) new nodes while the value keeps value semantics.
 */
struct heap_node {
    value_t *value = nullptr;
    std::shared_ptr<heap_node> left;
    std::shared_ptr<heap_node> right;
    int rank = 1;
    ~heap_node();
};

struct heap_payload {
    std::shared_ptr<heap_node> root;
    value_t *less = nullptr;
    std::size_t size = 0;
    ~heap_payload();
};

struct heap_value_t {
    enum val_type type;
    std::shared_ptr<heap_payload> payload;
};

/*
 * Persistent set: a randomized treap ordered by key hash (with a bucket per
 * hash for collisions) plus a persistent insertion log, so add/remove are
 * O(log n) and the value keeps value semantics.
 */
struct set_bucket {
    std::vector<value_t *> keys;
    ~set_bucket();
};

struct set_node {
    std::uint64_t hash = 0;
    std::uint64_t priority = 0;
    std::shared_ptr<set_bucket> bucket;
    std::shared_ptr<set_node> left;
    std::shared_ptr<set_node> right;
};

struct set_payload {
    std::shared_ptr<set_node> root;
    std::shared_ptr<deque_payload> order;
    std::size_t size = 0;
    ~set_payload();
};

struct set_value_t {
    enum val_type type;
    std::shared_ptr<set_payload> payload;
};

struct dict_value_t {
    enum val_type type;
    std::shared_ptr<dict_payload> payload;
};

struct func_value_t {
    enum val_type type;
    std::shared_ptr<function_def> def;
    /* Type arguments bound to a generic function value, e.g. `f[int]`.
     * Empty when erased. */
    std::vector<std::shared_ptr<const struct type_constraint>> type_args;
    /* Free-list link used only while the object is pooled. */
    struct func_value_t *next = nullptr;
};

struct builtin_value_t {
    enum val_type type;
    int functype;
};

/* Native callable value: static bindings and manifest-bound FFI functions.
 * `children` keeps script values reachable for the cycle collector. */
struct native_function_value {
    enum val_type type;
    std::function<struct value_t *(
        const std::vector<struct value_t *> &args)>
        call;
    std::shared_ptr<void> owner;
    std::vector<struct value_t *> children;

    ~native_function_value();
};

/* Capability markers for opaque network handles.  Presence of one of these
 * tables on a native_type declares that instances implement the matching
 * static capability type; the tables carry no methods of their own. */
struct socket_ops {};
struct listener_ops {};

struct stream_ops {
    bool (*read)(void *data, std::size_t max_bytes, long long timeout_ms,
                 std::string &out, bool &eof, std::string &error);
    bool (*write)(void *data, const std::string &bytes, long long timeout_ms,
                  std::size_t &written, std::string &error);
    bool (*flush)(void *data, std::string &error);
    bool (*close)(void *data, bool &was_open, std::string &error);
    bool (*eof)(void *data, bool &eof, std::string &error);
    bool (*seekable)(void *data);
    bool (*seek)(void *data, long long offset, int whence,
                 long long &position, std::string &error);
    bool (*tell)(void *data, long long &position, std::string &error);
    struct value_t *(*read_async)(void *data,
                                  const std::shared_ptr<void> &owner,
                                  std::size_t max_bytes, long long timeout_ms,
                                  std::string &error);
    struct value_t *(*write_async)(void *data,
                                   const std::shared_ptr<void> &owner,
                                   const std::string &bytes,
                                   long long timeout_ms,
                                   std::string &error);
};

struct native_type {
    const char *name;
    /* Return a human-readable representation of one instance. */
    std::string (*describe)(const void *data);
    const struct stream_ops *stream = nullptr;
    /* Optional named field access for dot syntax (`p.x`, `p.x = v`).
     * Implementations report their own errors. */
    struct value_t *(*get_field)(void *data, const char *name) = nullptr;
    bool (*set_field)(void *data, const char *name,
                      struct value_t *value) = nullptr;
    /* Visit script values owned by the userdata payload so the cycle
     * collector can see them (e.g. a callback holding a script function).
     * See the GC integration checklist in docs/architecture.md. */
    void (*for_each_child)(
        const void *data,
        const std::function<void(const struct value_t *)> &fn) = nullptr;
    /* Field lookup that also receives the userdata being indexed.  Natives
     * whose methods capture the owner state use this to root that exact
     * userdata; `self` is a borrowed pointer valid for the call only. */
    struct value_t *(*get_field_with_self)(
        struct value_t *self, void *data, const char *name) = nullptr;
    const struct socket_ops *socket_ops = nullptr;
    const struct listener_ops *listener_ops = nullptr;
    /* Opaque capability markers for static types.  These are identity tags:
     * only their non-null presence matters, just like the network ops tables.
     * Keep them at the end so existing aggregate initializers stay valid. */
    const void *endpoint_ops = nullptr;
    const void *job_ops = nullptr;
    const void *process_ops = nullptr;
    /* Marker for the Lockable prelude protocol. */
    const void *lockable_ops = nullptr;
};

extern const char kEndpointCapability;
extern const char kJobCapability;
extern const char kProcessCapability;

struct userdata_value_t {
    enum val_type type;
    const struct native_type *meta;
    std::shared_ptr<void> data;
};

struct error_value_t {
    enum val_type type;
    std::string kind;
    std::string message;
    /* Source location and call stack captured when the error is raised.
     * Errors constructed by user code (for example std.error.new) leave
     * these empty.  `trace` is ordered from the innermost frame to the
     * outermost one. */
    std::string source;
    int line = 0;
    int column = 0;
    std::vector<error_frame> trace;
};

struct result_value_t {
    enum val_type type;
    bool ok;
    struct value_t *value;
    struct value_t *error;
};

struct value_t *newreturn();
struct value_t *newbreak(const char *label = NULL);
struct value_t *newcontinue(const char *label = NULL);
struct value_t *newgotoval(const char *label);
struct value_t *newintval(long long i);
struct value_t *newfloatval(double f);
struct value_t *newboolval(bool b);
struct value_t *newstrval(const char *s);
struct value_t *newstrval(const char *s, size_t len);
struct value_t *newcharval(unsigned int codepoint);
struct value_t *newbyteval(unsigned int value);
struct value_t *newbytesval(std::string data);
struct value_t *newtensorval(tensor_storage_ptr data);
struct value_t *newbuiltinval(int functype);
struct value_t *newnativeval(
    std::function<struct value_t *(
        const std::vector<struct value_t *> &args)> call,
    std::shared_ptr<void> owner = nullptr);
/* Register a script value that a native callable keeps reachable in C++
 * state, so the cycle collector can see it even if the owning value is
 * dropped while the native callable is still alive. */
void native_add_child(struct value_t *native, struct value_t *child);
struct value_t *newerrorval(const std::string &kind,
                            const std::string &message);
/* Attach a source location and call stack to an error value.  Errors that
 * already carry a location (for example one re-raised with `pass`) keep it. */
void error_set_trace(struct value_t *value, const std::string &source,
                     int line, int column,
                     const std::vector<error_frame> &trace);
bool error_has_trace(const struct value_t *value);
struct value_t *newresultok(struct value_t *value);
struct value_t *newresulterr(struct value_t *error);
struct value_t *newresulterr_message(const std::string &kind,
                                     const std::string &message);
/* Convert any value into an error value, taking ownership of `value`. */
struct value_t *normalize_error(struct value_t *value,
                                const char *default_kind);
const char *error_kind_of(const struct value_t *value);
std::string error_message_of(const struct value_t *value);
struct value_t *newuserdataval(const struct native_type *meta,
                               std::shared_ptr<void> data);
struct value_t *newnull();
struct value_t *newfuncval(
    std::shared_ptr<function_code> code,
    std::shared_ptr<struct scope_t> closure,
    std::vector<std::shared_ptr<struct upvalue_cell>> upvalues = {},
    std::vector<std::shared_ptr<const struct type_constraint>> type_args = {});
void free_function_code(struct function_code *code);
struct value_t *dupval(struct value_t *v);

/* Release thread-local value free lists before a worker runtime exits. */
void value_runtime_thread_shutdown();
struct list_value_t *newlistval();
struct list_value_t *newtupleval();
struct dict_value_t *newdictval();
struct deque_value_t *newdequeval();
/* Takes ownership of `less`. */
struct heap_value_t *newheapval(struct value_t *less);
struct set_value_t *newsetval();

/* Borrowed pointers in queue order; no dupval. */
void deque_items_in_order(const struct deque_payload *payload,
                          std::vector<value_t *> &out);
/* Persistent push; dupvals `value` and returns a new payload. */
std::shared_ptr<deque_payload> deque_push_back_payload(
    const std::shared_ptr<deque_payload> &source, struct value_t *value);
/* Borrowed pointers in level order; no dupval. */
void heap_items_level_order(const struct heap_payload *payload,
                            std::vector<value_t *> &out);
/* Set membership and persistent updates. */
bool set_contains(const struct set_payload *payload, const struct value_t *key);
std::shared_ptr<set_node> set_insert(const std::shared_ptr<set_node> &root,
                                     const struct value_t *key, bool &added);
std::shared_ptr<set_node> set_erase(const std::shared_ptr<set_node> &root,
                                    const struct value_t *key, bool &removed);
/* Borrowed keys in insertion order (latest occurrence wins); no dupval. */
void set_values_in_order(const struct set_payload *payload,
                         std::vector<value_t *> &out);

/* Free a value and everything it owns. NULL is safe. */
void freeval(struct value_t *v);

/* Print a value in a human-readable form (no trailing newline). */
void printvalue(struct value_t *v);

/* Convert a value to its human-readable string form. */
std::string value_to_string(const struct value_t *v);

const char *typename_of(const struct value_t *v);

#endif
