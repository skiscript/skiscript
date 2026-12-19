#ifndef _SYMBOL_H_
#define _SYMBOL_H_
#include <cstdarg>
#include <memory>
#include <vector>
#include "valuetype.h"
extern int yylineno;
void yyerror(const char *s, ...);
void yyerror_v(const char *s, va_list ap);

enum type_constraint_kind {
    TYPE_ANY,
    TYPE_INT,
    TYPE_FLOAT,
    TYPE_NUMBER,
    TYPE_BOOL,
    TYPE_STRING,
    TYPE_CHAR,
    TYPE_BYTE,
    TYPE_BYTES,
    TYPE_LIST,
    TYPE_DICT,
    TYPE_DEQUE,
    TYPE_HEAP,
    TYPE_SET,
    TYPE_FUNCTION,
    TYPE_BUILTIN,
    TYPE_CALLABLE,
    TYPE_NULL,
    /* Static-only "no successful value"; runtime value is null. */
    TYPE_VOID,
    TYPE_USERDATA,
    TYPE_RESULT,
    TYPE_ERROR,
    TYPE_NAMED,
    /* Typed handles.  `name`/`source` describe the inner target type. */
    TYPE_REF,
    TYPE_WEAK,
    TYPE_INVALID,
    /* Static-only type variable used by builtin polymorphic signatures. */
    TYPE_VAR,
    /* Static-only wrapper for task results and generator streams. */
    TYPE_TASK,
    TYPE_GENERATOR,
    /* Static-only opaque userdata categories. */
    TYPE_SOCKET,
    TYPE_LISTENER,
    TYPE_UDP_SOCKET,
    TYPE_WEBSOCKET,
    TYPE_STREAM,
    TYPE_FILE,
    /* Static-only pair and union types. */
    TYPE_PAIR,
    TYPE_UNION,
    TYPE_INTERSECTION,
    TYPE_TUPLE,
    /* Concrete network handles; names match runtime userdata names. */
    TYPE_TCP_SOCKET,
    TYPE_TCP_LISTENER,
    /* Concrete worker / thread handles; names match the runtime userdata
     * names so a value can be checked by either static category or by its
     * concrete identity. */
    TYPE_WORKER_POOL,
    TYPE_WORKER_JOB,
    TYPE_THREAD,
    TYPE_THREAD_MESSAGE,
    TYPE_THREAD_ENDPOINT,
    TYPE_THREAD_POOL,
    TYPE_THREAD_FUTURE,
    /* Static-only capabilities matched through native_type markers. */
    TYPE_ENDPOINT,
    TYPE_JOB,
    /* Concrete process handles and the process lifecycle capability. */
    TYPE_PROCESS,
    TYPE_PROCESS_IO,
    TYPE_PROCESS_PIPE,
    TYPE_PROCESS_HANDLE,
    /* Concrete file watcher handle returned by std.fs.watch. */
    TYPE_FS_WATCHER,
    /* Built-in copy-on-write tensor value. */
    TYPE_TENSOR
};

/* Opaque matcher for `detail` type graphs (union / intersection members).
 * The interpreter installs it; runtimes without one keep the loose check. */
using type_detail_match_fn = bool (*)(const void *detail,
                                     const struct value_t *value);
void set_type_detail_matcher(type_detail_match_fn matcher);
type_detail_match_fn type_detail_matcher();

/* Ref-unwrap helper for union targets: true when exactly one member
 * matches the target.  Installed by the interpreter; null keeps the ref. */
using type_detail_unique_fn = bool (*)(const void *detail,
                                       const struct value_t *target);
void set_type_detail_unique_matcher(type_detail_unique_fn matcher);
type_detail_unique_fn type_detail_unique_matcher();

/* Validates a value against a `detail` type graph (explicit `as` casts).
 * Installed by the interpreter; null accepts. */
using type_detail_validate_fn = bool (*)(const void *detail,
                                         const struct value_t *value);
void set_type_detail_validator(type_detail_validate_fn validator);
type_detail_validate_fn type_detail_validator();

/* Checks a value's interned generic instance against the type arguments of
 * an opaque `detail` graph at a storage boundary.  Installed by the
 * interpreter; null accepts. */
using type_detail_instance_fn = bool (*)(const void *detail,
                                         const struct value_t *value);
void set_type_detail_instance_matcher(type_detail_instance_fn matcher);
type_detail_instance_fn type_detail_instance_matcher();

/* Checks a stored value against the binding of a frame type parameter.
 * Installed by the interpreter; null keeps the erased TYPE_VAR semantics. */
using type_var_store_fn = bool (*)(const char *name,
                                   const struct value_t *value);
void set_type_var_store_checker(type_var_store_fn checker);
type_var_store_fn type_var_store_checker();

/* Validates one bound type argument against a declared generic constraint.
 * Installed by the interpreter; null accepts (erased semantics). */
using type_arg_constraint_fn = bool (*)(
    const struct type_constraint *arg, const char *constraint_text,
    const std::vector<std::string> &type_vars, const char *source,
    std::string &error);
void set_type_arg_constraint_checker(type_arg_constraint_fn checker);
type_arg_constraint_fn type_arg_constraint_checker();

/* Runtime resolution of type variables in `is` checks and generic literal
 * construction.  Installed by the interpreter; null leaves the runtime type
 * constant / type arguments unchanged. */
using runtime_constraint_resolve_fn = const struct type_constraint *(*)(
    const struct type_constraint *type, struct type_constraint &storage);
using runtime_type_args_resolve_fn =
    std::vector<std::shared_ptr<const struct type_constraint>> (*)(
        const std::vector<std::shared_ptr<const struct type_constraint>>
            &args);
void set_runtime_type_resolvers(runtime_constraint_resolve_fn constraint_fn,
                                runtime_type_args_resolve_fn args_fn);
const struct type_constraint *runtime_resolve_constraint(
    const struct type_constraint *type, struct type_constraint &storage);
std::vector<std::shared_ptr<const struct type_constraint>>
runtime_resolve_type_args(
    const std::vector<std::shared_ptr<const struct type_constraint>> &args);

/* Bits for the runtime member-kind prefilter on union constraints.  The
 * interpreter fills the mask from the member graph; the runtime only tests
 * the kind of the value, so a miss proves no member can match. */
enum type_member_mask : std::uint64_t {
    TYPE_MEMBER_NULL = 1ull << 0,
    TYPE_MEMBER_INT = 1ull << 1,
    TYPE_MEMBER_FLOAT = 1ull << 2,
    TYPE_MEMBER_NUMBER = 1ull << 3,
    TYPE_MEMBER_BOOL = 1ull << 4,
    TYPE_MEMBER_STRING = 1ull << 5,
    TYPE_MEMBER_CHAR = 1ull << 6,
    TYPE_MEMBER_BYTE = 1ull << 7,
    TYPE_MEMBER_BYTES = 1ull << 8,
    TYPE_MEMBER_TENSOR = 1ull << 9,
    TYPE_MEMBER_LIST = 1ull << 10,
    TYPE_MEMBER_DICT = 1ull << 11,
    TYPE_MEMBER_DEQUE = 1ull << 12,
    TYPE_MEMBER_HEAP = 1ull << 13,
    TYPE_MEMBER_SET = 1ull << 14,
    TYPE_MEMBER_FUNCTION = 1ull << 15,
    TYPE_MEMBER_BUILTIN = 1ull << 16,
    TYPE_MEMBER_CALLABLE = 1ull << 17,
    TYPE_MEMBER_GENERATOR = 1ull << 18,
    TYPE_MEMBER_TASK = 1ull << 19,
    TYPE_MEMBER_RESULT = 1ull << 20,
    TYPE_MEMBER_ERROR = 1ull << 21,
    TYPE_MEMBER_USERDATA = 1ull << 22,
    TYPE_MEMBER_ALL = ~0ull
};

/* Kind mask of a runtime value; 0 means "unknown, do not prefilter". */
std::uint64_t type_value_member_mask(const struct value_t *value);
/* If `name` is a visible type, report that it is not a value (with a
 * constructor or variant hint) and return true. */
bool report_type_name_as_value(const char *package, const char *name);

struct type_constraint {
    enum type_constraint_kind kind = TYPE_ANY;
    /* Interned; used by TYPE_NAMED and the inner type of ref/weak. */
    const char *name = NULL;
    const char *source = NULL;
    bool nullable = false;
    /*
     * Runtime arity for pair/tuple constraints; zero means "not fixed" (or
     * not applicable).  The runtime cannot inspect the static detail graph,
     * so this small piece of shape information is copied onto the
     * constraint itself.
     */
    int arity = 0;
    /*
     * Static-checker metadata.  Both pointers are interned and non-owning;
     * the runtime never interprets detail and only uses display for
     * diagnostics/meta output.  Plain annotations leave them NULL.
     */
    const char *display = NULL;
    const void *detail = NULL;
    /* Union member-kind summary; 0 disables the runtime prefilter. */
    std::uint64_t member_mask = 0;
    /* Members whose runtime test is exactly the kind test: a hit accepts. */
    std::uint64_t exact_mask = 0;
};

struct symbol {
    char *name;
    size_t name_len;
    struct value_t *val;
    struct type_constraint type;
    bool exported;
    bool is_const;
    /* True for a parameter bound without a value while evaluating defaults. */
    bool is_uninitialized;
    /* Stable index in scope_context::global_slots, or UINT32_MAX. */
    uint32_t global_slot = UINT32_MAX;
    /* True when a scope owns this symbol and will free it on pop. */
    bool scope_owned = false;
};

struct symlist {
    struct symbol *sym;
    struct type_constraint *type;
    struct symlist *next;
    bool variadic;
    /* True for an `&self` inout receiver. */
    bool inout_receiver;
    /* Static owner type of an `&self` receiver (interned).  The runtime type
     * stays unconstrained so both T and ref T values bind. */
    const char *receiver_type_name;
    const char *receiver_type_source;
    /* True when this parameter has a default expression. */
    bool has_default;
    /* True when this parameter has a destructuring pattern. */
    bool has_pattern;
};

struct symbol *newsym(const char *name);
struct symlist *newsymlist(struct symbol *sym, struct type_constraint *type,
                           struct symlist *next, bool variadic = false);
void symlistfree(struct symlist *sl);

struct type_constraint *new_type_constraint(enum type_constraint_kind kind);
struct type_constraint *new_named_type_constraint(const char *name,
                                                  const char *source);
void type_constraint_assign(struct type_constraint *dst,
                            const struct type_constraint *src);
void type_constraint_set_any(struct type_constraint *dst);

/* Built-in type names accepted in annotations, including aliases such as
 * str -> string and func -> function. */
bool type_constraint_kind_for_builtin_name(const char *name,
                                           enum type_constraint_kind &kind);
const char *type_constraint_canonical_builtin_name(const char *name);
void free_type_constraint(struct type_constraint *type);
bool type_constraint_matches(const struct type_constraint *type,
                             const struct value_t *value,
                             bool deref_ref = false);
bool type_constraint_equal(const struct type_constraint *a,
                           const struct type_constraint *b);
const char *type_constraint_name(const struct type_constraint *type);

#endif