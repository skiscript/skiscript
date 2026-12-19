#include "symbol.h"

#include "refvalue.h"
#include "structtype.h"

#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_set>

struct symbol *newsym(const char *name) {
    if (!name) name = "";
    size_t len = std::strlen(name);
    struct symbol *s =
        (struct symbol *)std::malloc(sizeof(struct symbol) + len + 1);
    if (!s) {
        yyerror("out of space");
        std::exit(0);
    }
    s->name = (char *)(s + 1);
    std::memcpy(s->name, name, len + 1);
    s->name_len = len;
    s->val = NULL;
    s->type.kind = TYPE_ANY;
    s->type.name = NULL;
    s->type.source = NULL;
    s->type.nullable = false;
    s->type.member_mask = 0;
    s->type.exact_mask = 0;
    s->type.arity = 0;
    s->type.display = NULL;
    s->type.detail = NULL;
    s->exported = false;
    s->is_const = false;
    s->is_uninitialized = false;
    s->global_slot = UINT32_MAX;
    s->scope_owned = false;
    return s;
}

static const char *intern_type_name(const char *name) {
    static thread_local std::unordered_set<std::string> names;
    if (!name) name = "";
    std::unordered_set<std::string>::iterator it = names.find(name);
    if (it == names.end()) it = names.insert(name).first;
    return it->c_str();
}

struct symlist *newsymlist(struct symbol *sym, struct type_constraint *type,
                           struct symlist *next, bool variadic) {
    struct symlist *sl = (struct symlist *)std::malloc(sizeof(struct symlist));
    if (!sl) {
        yyerror("out of space");
        std::exit(0);
    }
    sl->sym = sym;
    sl->type = type;
    sl->next = next;
    sl->variadic = variadic;
    sl->inout_receiver = false;
    sl->receiver_type_name = nullptr;
    sl->receiver_type_source = nullptr;
    sl->has_default = false;
    sl->has_pattern = false;
    return sl;
}

void symlistfree(struct symlist *sl) {
    while (sl) {
        struct symlist *next = sl->next;
        if (sl->sym) {
            std::free(sl->sym);
        }
        free_type_constraint(sl->type);
        std::free(sl);
        sl = next;
    }
}

struct type_constraint *new_type_constraint(enum type_constraint_kind kind) {
    struct type_constraint *type =
        (struct type_constraint *)std::malloc(sizeof(struct type_constraint));
    if (!type) {
        yyerror("out of space");
        std::exit(0);
    }
    type->kind = kind;
    type->name = NULL;
    type->source = NULL;
    type->nullable = false;
    type->arity = 0;
    type->display = NULL;
    type->detail = NULL;
    type->member_mask = 0;
    type->exact_mask = 0;
    return type;
}

struct type_constraint *new_named_type_constraint(const char *name,
                                                  const char *source) {
    struct type_constraint *type = new_type_constraint(TYPE_NAMED);
    type->name = intern_type_name(name);
    type->source = intern_type_name(source);
    return type;
}

void type_constraint_assign(struct type_constraint *dst,
                            const struct type_constraint *src) {
    if (!dst)
        return;
    if (!src) {
        type_constraint_set_any(dst);
        return;
    }
    dst->kind = src->kind;
    dst->name = src->name;
    dst->source = src->source;
    dst->nullable = src->nullable;
    dst->arity = src->arity;
    dst->display = src->display;
    dst->detail = src->detail;
    dst->member_mask = src->member_mask;
    dst->exact_mask = src->exact_mask;
}

void type_constraint_set_any(struct type_constraint *dst) {
    if (!dst)
        return;
    dst->kind = TYPE_ANY;
    dst->name = NULL;
    dst->source = NULL;
    dst->nullable = false;
    dst->arity = 0;
    dst->display = NULL;
    dst->detail = NULL;
    dst->member_mask = 0;
    dst->exact_mask = 0;
}

namespace {

struct builtin_type_name {
    const char *name;
    const char *canonical;
    enum type_constraint_kind kind;
};

const builtin_type_name kBuiltinTypeNames[] = {
    {"any", "any", TYPE_ANY},
    {"int", "int", TYPE_INT},
    {"float", "float", TYPE_FLOAT},
    {"number", "number", TYPE_NUMBER},
    {"bool", "bool", TYPE_BOOL},
    {"string", "string", TYPE_STRING},
    {"str", "string", TYPE_STRING},
    {"char", "char", TYPE_CHAR},
    {"byte", "byte", TYPE_BYTE},
    {"bytes", "bytes", TYPE_BYTES},
    {"list", "list", TYPE_LIST},
    {"dict", "dict", TYPE_DICT},
    {"deque", "deque", TYPE_DEQUE},
    {"heap", "heap", TYPE_HEAP},
    {"set", "set", TYPE_SET},
    {"function", "function", TYPE_FUNCTION},
    {"func", "function", TYPE_FUNCTION},
    {"builtin", "builtin", TYPE_BUILTIN},
    {"null", "null", TYPE_NULL},
    {"void", "void", TYPE_VOID},
    {"userdata", "userdata", TYPE_USERDATA},
    {"result", "result", TYPE_RESULT},
    {"error", "error", TYPE_ERROR},
    {"task", "task", TYPE_TASK},
    {"generator", "generator", TYPE_GENERATOR},
    {"tcp_socket", "tcp_socket", TYPE_TCP_SOCKET},
    {"tcp_listener", "tcp_listener", TYPE_TCP_LISTENER},
    {"udp_socket", "udp_socket", TYPE_UDP_SOCKET},
    {"websocket", "websocket", TYPE_WEBSOCKET},
    {"socket", "socket", TYPE_SOCKET},
    {"listener", "listener", TYPE_LISTENER},
    {"stream", "stream", TYPE_STREAM},
    {"worker_pool", "worker_pool", TYPE_WORKER_POOL},
    {"worker_job", "worker_job", TYPE_WORKER_JOB},
    {"thread", "thread", TYPE_THREAD},
    {"thread_message", "thread_message", TYPE_THREAD_MESSAGE},
    {"thread_endpoint", "thread_endpoint", TYPE_THREAD_ENDPOINT},
    {"thread_pool", "thread_pool", TYPE_THREAD_POOL},
    {"thread_future", "thread_future", TYPE_THREAD_FUTURE},
    {"endpoint", "endpoint", TYPE_ENDPOINT},
    {"job", "job", TYPE_JOB},
    {"process", "process", TYPE_PROCESS},
    {"process_io", "process_io", TYPE_PROCESS_IO},
    {"process_pipe", "process_pipe", TYPE_PROCESS_PIPE},
    {"process_handle", "process_handle", TYPE_PROCESS_HANDLE},
    {"file", "file", TYPE_FILE},
    {"watcher", "watcher", TYPE_FS_WATCHER},
    {"pair", "pair", TYPE_PAIR},
    {"union", "union", TYPE_UNION},
    {"tuple", "tuple", TYPE_TUPLE},
    {"tensor", "tensor", TYPE_TENSOR},
};

const builtin_type_name *find_builtin_type_name(const char *name) {
    if (!name)
        return NULL;
    for (const builtin_type_name &entry : kBuiltinTypeNames) {
        if (std::strcmp(name, entry.name) == 0)
            return &entry;
    }
    return NULL;
}

} // namespace

bool type_constraint_kind_for_builtin_name(const char *name,
                                           enum type_constraint_kind &kind) {
    const builtin_type_name *entry = find_builtin_type_name(name);
    if (!entry)
        return false;
    kind = entry->kind;
    return true;
}

const char *type_constraint_canonical_builtin_name(const char *name) {
    const builtin_type_name *entry = find_builtin_type_name(name);
    return entry ? entry->canonical : NULL;
}

void free_type_constraint(struct type_constraint *type) {
    std::free(type);
}

/*
 * Runtime field/parameter checks see generic type parameters as named types in
 * nested positions such as `ref T`.  The static checker has already validated
 * them; at runtime a name that is not a declared type is an erased type
 * parameter and matches any target.
 */
static bool type_name_is_known(const char *source, const char *name) {
    if (!source || !name)
        return false;
    if (structtype_find_struct(source, name))
        return true;
    if (structtype_find_enum(source, name))
        return true;
    if (structtype_find_protocol(source, name))
        return true;
    enum type_constraint_kind kind;
    return type_constraint_kind_for_builtin_name(name, kind);
}

namespace {

type_detail_match_fn g_type_detail_matcher = nullptr;
type_detail_unique_fn g_type_detail_unique_matcher = nullptr;
type_detail_validate_fn g_type_detail_validator = nullptr;
type_detail_instance_fn g_type_detail_instance_matcher = nullptr;
type_var_store_fn g_type_var_store_checker = nullptr;
type_arg_constraint_fn g_type_arg_constraint_checker = nullptr;
runtime_constraint_resolve_fn g_runtime_constraint_resolver = nullptr;
runtime_type_args_resolve_fn g_runtime_type_args_resolver = nullptr;

} // namespace

void set_type_detail_matcher(type_detail_match_fn matcher) {
    g_type_detail_matcher = matcher;
}

type_detail_match_fn type_detail_matcher() {
    return g_type_detail_matcher;
}

void set_type_detail_unique_matcher(type_detail_unique_fn matcher) {
    g_type_detail_unique_matcher = matcher;
}

type_detail_unique_fn type_detail_unique_matcher() {
    return g_type_detail_unique_matcher;
}

void set_type_detail_validator(type_detail_validate_fn validator) {
    g_type_detail_validator = validator;
}

type_detail_validate_fn type_detail_validator() {
    return g_type_detail_validator;
}

void set_type_detail_instance_matcher(type_detail_instance_fn matcher) {
    g_type_detail_instance_matcher = matcher;
}

type_detail_instance_fn type_detail_instance_matcher() {
    return g_type_detail_instance_matcher;
}

void set_type_var_store_checker(type_var_store_fn checker) {
    g_type_var_store_checker = checker;
}

type_var_store_fn type_var_store_checker() {
    return g_type_var_store_checker;
}

void set_type_arg_constraint_checker(type_arg_constraint_fn checker) {
    g_type_arg_constraint_checker = checker;
}

type_arg_constraint_fn type_arg_constraint_checker() {
    return g_type_arg_constraint_checker;
}

void set_runtime_type_resolvers(runtime_constraint_resolve_fn constraint_fn,
                                runtime_type_args_resolve_fn args_fn) {
    g_runtime_constraint_resolver = constraint_fn;
    g_runtime_type_args_resolver = args_fn;
}

const struct type_constraint *runtime_resolve_constraint(
    const struct type_constraint *type, struct type_constraint &storage) {
    return g_runtime_constraint_resolver
               ? g_runtime_constraint_resolver(type, storage)
               : type;
}

std::vector<std::shared_ptr<const struct type_constraint>>
runtime_resolve_type_args(
    const std::vector<std::shared_ptr<const struct type_constraint>> &args) {
    return g_runtime_type_args_resolver
               ? g_runtime_type_args_resolver(args)
               : args;
}

std::uint64_t type_value_member_mask(const struct value_t *value) {
    if (!value)
        return 0;
    switch (value->type) {
        case T_null: return TYPE_MEMBER_NULL;
        case T_int: return TYPE_MEMBER_INT | TYPE_MEMBER_NUMBER;
        case T_float: return TYPE_MEMBER_FLOAT | TYPE_MEMBER_NUMBER;
        case T_byte: return TYPE_MEMBER_BYTE | TYPE_MEMBER_NUMBER;
        case T_bool: return TYPE_MEMBER_BOOL;
        case T_string: return TYPE_MEMBER_STRING;
        case T_char: return TYPE_MEMBER_CHAR;
        case T_bytes: return TYPE_MEMBER_BYTES;
        case T_tensor: return TYPE_MEMBER_TENSOR;
        case T_list: return TYPE_MEMBER_LIST;
        case T_dict: return TYPE_MEMBER_DICT;
        case T_deque: return TYPE_MEMBER_DEQUE;
        case T_heap: return TYPE_MEMBER_HEAP;
        case T_set: return TYPE_MEMBER_SET;
        case T_func: return TYPE_MEMBER_FUNCTION | TYPE_MEMBER_CALLABLE;
        case T_builtin: return TYPE_MEMBER_BUILTIN | TYPE_MEMBER_CALLABLE;
        case T_method: return TYPE_MEMBER_CALLABLE;
        case T_native: return TYPE_MEMBER_CALLABLE;
        case T_result: return TYPE_MEMBER_RESULT;
        case T_error: return TYPE_MEMBER_ERROR;
        case T_userdata: {
            const struct userdata_value_t *userdata =
                (const struct userdata_value_t *)value;
            const char *name =
                userdata->meta ? userdata->meta->name : nullptr;
            std::uint64_t mask = TYPE_MEMBER_USERDATA;
            if (name && std::strcmp(name, "generator") == 0)
                mask |= TYPE_MEMBER_GENERATOR;
            else if (name && std::strcmp(name, "task") == 0)
                mask |= TYPE_MEMBER_TASK;
            return mask;
        }
        default:
            return 0;
    }
}

bool report_type_name_as_value(const char *package, const char *name) {
    if (!name)
        return false;
    struct_def *structure =
        structtype_find_struct_by_name(package, name, nullptr);
    if (!structure)
        structure = structtype_find_struct_by_name(nullptr, name, nullptr);
    enum_def *enumeration = nullptr;
    if (!structure)
        enumeration = structtype_find_enum_by_name(nullptr, name, nullptr);
    if (structure) {
        std::shared_ptr<function_def> constructor =
            structtype_constructor(structure);
        if (constructor) {
            bool zero_arg = false;
            if (constructor->code) {
                zero_arg = true;
                for (struct symlist *sl = constructor->code->sl; sl;
                     sl = sl->next) {
                    if (!sl->has_default) {
                        zero_arg = false;
                        break;
                    }
                }
            }
            if (zero_arg) {
                yyerror("type %s is not a value; use %s() or %s.new(...)",
                        name, name, name);
            } else {
                yyerror("type %s is not a value; use %s.new(...) or "
                        "%s { ... }", name, name, name);
            }
        } else {
            yyerror("type %s is not a value", name);
        }
        return true;
    }
    if (enumeration) {
        yyerror("type %s is not a value; use %s.Variant { ... }", name, name);
        return true;
    }
    return false;
}

bool type_constraint_matches(const struct type_constraint *type,
                             const struct value_t *value, bool deref_ref) {
    if (!type || !value)
        return true;
    if (type->nullable && value->type == T_null)
        return true;
    const type_detail_match_fn detail_matcher = type_detail_matcher();
    if (value->type == T_null) {
        /* Null is valid for nullable types, `null`, `any` and erased type
         * variables.  Union / intersection members are checked when a
         * detail matcher is installed; otherwise intersections stay loose. */
        if (type->kind == TYPE_NULL || type->kind == TYPE_ANY ||
            type->kind == TYPE_VAR)
            return true;
        if ((type->kind == TYPE_UNION ||
             type->kind == TYPE_INTERSECTION) &&
            type->detail && detail_matcher)
            return detail_matcher(type->detail, value);
        return type->kind == TYPE_INTERSECTION;
    }

    /* `is` queries the target behind a strong ref for ordinary types.  Ref
     * and weak annotations still inspect the handle, and named types go
     * through named_type_matches, which applies the protocol rules. */
    if (deref_ref && is_ref_value(value) &&
        type->kind != TYPE_REF && type->kind != TYPE_WEAK &&
        type->kind != TYPE_NAMED) {
        struct value_t *target = ref_iteration_target(
            const_cast<struct value_t *>(value));
        if (!target)
            return false;
        const bool matched = type_constraint_matches(type, target, true);
        freeval(target);
        return matched;
    }

    const char *userdata_name = NULL;
    const struct native_type *meta = NULL;
    if (value->type == T_userdata) {
        const struct userdata_value_t *userdata =
            (const struct userdata_value_t *)value;
        meta = userdata->meta;
        if (meta)
            userdata_name = meta->name;
    }

    switch (type->kind) {
        case TYPE_ANY:
            return true;
        case TYPE_INT:
            return value->type == T_int;
        case TYPE_FLOAT:
            return value->type == T_float;
        case TYPE_NUMBER:
            return value->type == T_int || value->type == T_float;
        case TYPE_BOOL:
            return value->type == T_bool;
        case TYPE_STRING:
            return value->type == T_string;
        case TYPE_CHAR:
            return value->type == T_char;
        case TYPE_BYTE:
            return value->type == T_byte;
        case TYPE_BYTES:
            return value->type == T_bytes;
        case TYPE_TENSOR:
            return value->type == T_tensor;
        case TYPE_LIST:
            return value->type == T_list;
        case TYPE_DICT:
            return value->type == T_dict;
        case TYPE_DEQUE:
            return value->type == T_deque;
        case TYPE_HEAP:
            return value->type == T_heap;
        case TYPE_SET:
            return value->type == T_set;
        case TYPE_FUNCTION:
            return value->type == T_func;
        case TYPE_BUILTIN:
            return value->type == T_builtin;
        case TYPE_CALLABLE:
            return value->type == T_func || value->type == T_builtin ||
                   value->type == T_method || value->type == T_native;
        case TYPE_NULL:
        case TYPE_VOID:
            return value->type == T_null;
        case TYPE_USERDATA:
            return value->type == T_userdata;
        case TYPE_RESULT:
            return value->type == T_result;
        case TYPE_ERROR:
            return value->type == T_error;
        case TYPE_NAMED: {
            if (!named_type_matches(type->source, type->name, value))
                return false;
            /* Strict generic arguments: a bare name only checks that the
             * value satisfies the generic type, while Box[int] also
             * compares the value's interned instance arguments. */
            if (type->detail) {
                const type_detail_instance_fn instance_matcher =
                    type_detail_instance_matcher();
                if (instance_matcher &&
                    !instance_matcher(type->detail, value))
                    return false;
            }
            return true;
        }
        case TYPE_REF: {
            if (!is_ref_value(value))
                return false;
            struct_def *def = ref_value_def(value);
            if (!type->name || !def)
                return true;
            struct value_t *plain = newstructval(def, nullptr);
            bool matched = named_type_matches(type->source, type->name, plain);
            freeval(plain);
            return matched || !type_name_is_known(type->source, type->name);
        }
        case TYPE_WEAK: {
            struct_def *def = ref_value_def(value);
            if (!is_weak_value(value) && !is_ref_value(value))
                return false;
            if (!type->name || !def)
                return true;
            struct value_t *plain = newstructval(def, nullptr);
            bool matched = named_type_matches(type->source, type->name, plain);
            freeval(plain);
            return matched || !type_name_is_known(type->source, type->name);
        }
        case TYPE_TASK:
            return userdata_name && std::strcmp(userdata_name, "task") == 0;
        case TYPE_GENERATOR:
            return userdata_name && std::strcmp(userdata_name, "generator") == 0;
        case TYPE_TCP_SOCKET:
            return userdata_name &&
                   std::strcmp(userdata_name, "tcp_socket") == 0;
        case TYPE_TCP_LISTENER:
            return userdata_name &&
                   std::strcmp(userdata_name, "tcp_listener") == 0;
        case TYPE_UDP_SOCKET:
            return userdata_name &&
                   std::strcmp(userdata_name, "udp_socket") == 0;
        case TYPE_WEBSOCKET:
            return userdata_name && std::strcmp(userdata_name, "websocket") == 0;
        case TYPE_WORKER_POOL:
            return userdata_name &&
                   std::strcmp(userdata_name, "worker_pool") == 0;
        case TYPE_WORKER_JOB:
            return userdata_name &&
                   std::strcmp(userdata_name, "worker_job") == 0;
        case TYPE_THREAD:
            return userdata_name && std::strcmp(userdata_name, "thread") == 0;
        case TYPE_THREAD_MESSAGE:
            return userdata_name &&
                   std::strcmp(userdata_name, "thread_message") == 0;
        case TYPE_THREAD_ENDPOINT:
            return userdata_name &&
                   std::strcmp(userdata_name, "thread_endpoint") == 0;
        case TYPE_THREAD_POOL:
            return userdata_name &&
                   std::strcmp(userdata_name, "thread_pool") == 0;
        case TYPE_THREAD_FUTURE:
            return userdata_name &&
                   std::strcmp(userdata_name, "thread_future") == 0;
        case TYPE_ENDPOINT:
            return value->type == T_userdata && meta && meta->endpoint_ops;
        case TYPE_JOB:
            return value->type == T_userdata && meta && meta->job_ops;
        case TYPE_PROCESS:
            return userdata_name &&
                   std::strcmp(userdata_name, "process") == 0;
        case TYPE_PROCESS_IO:
            return userdata_name &&
                   std::strcmp(userdata_name, "process_io") == 0;
        case TYPE_PROCESS_PIPE:
            return userdata_name &&
                   std::strcmp(userdata_name, "process_pipe") == 0;
        case TYPE_PROCESS_HANDLE:
            return value->type == T_userdata && meta && meta->process_ops;
        case TYPE_SOCKET:
            return value->type == T_userdata && meta && meta->socket_ops;
        case TYPE_LISTENER:
            return value->type == T_userdata && meta && meta->listener_ops;
        case TYPE_STREAM:
            return value->type == T_userdata &&
                   ((const struct userdata_value_t *)value)->meta &&
                   ((const struct userdata_value_t *)value)->meta->stream;
        case TYPE_FILE:
            return value->type == T_userdata && userdata_name &&
                   std::strcmp(userdata_name, "file") == 0;
        case TYPE_FS_WATCHER:
            return value->type == T_userdata && userdata_name &&
                   std::strcmp(userdata_name, "watcher") == 0;
        case TYPE_PAIR:
        case TYPE_TUPLE: {
            if (value->type != T_list)
                return false;
            const struct list_value_t *list =
                (const struct list_value_t *)value;
            if (!list->payload || !list->payload->frozen)
                return false;
            if (type->arity > 0 &&
                list->payload->items.size() !=
                    static_cast<std::size_t>(type->arity))
                return false;
            return true;
        }
        case TYPE_UNION: {
            const std::uint64_t value_mask =
                type_value_member_mask(value);
            /* A hit on an exact member accepts; a miss on a complete mask
             * proves no member can match. */
            if ((value_mask & type->exact_mask) != 0)
                return true;
            /* value_mask 0 means an unclassified value: no prefilter. */
            if (value_mask != 0 && type->member_mask != 0 &&
                (value_mask & type->member_mask) == 0)
                return false;
            if (type->detail && detail_matcher)
                return detail_matcher(type->detail, value);
            return true;
        }
        case TYPE_INTERSECTION:
            /* Members live in the interpreter-owned detail graph; use the
             * registered matcher when available, otherwise stay loose. */
            if (type->detail && detail_matcher)
                return detail_matcher(type->detail, value);
            return true;
        case TYPE_VAR:
            /* Type parameters are static-only; erased before runtime. */
            return true;
        case TYPE_INVALID:
        default:
            return false;
    }
}

bool type_constraint_equal(const struct type_constraint *a,
                           const struct type_constraint *b) {
    if (!a || !b)
        return !a && !b;
    if (a->kind != b->kind)
        return false;
    if (a->nullable != b->nullable)
        return false;
    if ((a->kind == TYPE_PAIR || a->kind == TYPE_TUPLE) &&
        a->arity != b->arity)
        return false;
    if (a->kind == TYPE_NAMED || a->kind == TYPE_REF ||
        a->kind == TYPE_WEAK) {
        if (!a->name || !b->name)
            return a->name == b->name;
        return structtype_named_types_equal(a->source, a->name, b->source,
                                            b->name);
    }
    if (a->kind == TYPE_VAR)
        return a->name && b->name && std::strcmp(a->name, b->name) == 0;
    return true;
}

const char *type_constraint_name(const struct type_constraint *type) {
    if (!type)
        return "any";
    if (type->display)
        return type->display;
    const char *base = "invalid";
    switch (type->kind) {
        case TYPE_ANY: base = "any"; break;
        case TYPE_INT: base = "int"; break;
        case TYPE_FLOAT: base = "float"; break;
        case TYPE_NUMBER: base = "number"; break;
        case TYPE_BOOL: base = "bool"; break;
        case TYPE_STRING: base = "string"; break;
        case TYPE_CHAR: base = "char"; break;
        case TYPE_BYTE: base = "byte"; break;
        case TYPE_BYTES: base = "bytes"; break;
        case TYPE_TENSOR: base = "tensor"; break;
        case TYPE_LIST: base = "list"; break;
        case TYPE_DICT: base = "dict"; break;
        case TYPE_DEQUE: base = "deque"; break;
        case TYPE_HEAP: base = "heap"; break;
        case TYPE_SET: base = "set"; break;
        case TYPE_FUNCTION: base = "function"; break;
        case TYPE_BUILTIN: base = "builtin"; break;
        case TYPE_CALLABLE: base = "callable"; break;
        case TYPE_NULL: base = "null"; break;
        case TYPE_VOID: base = "void"; break;
        case TYPE_USERDATA: base = "userdata"; break;
        case TYPE_RESULT: base = "result"; break;
        case TYPE_ERROR: base = "error"; break;
        case TYPE_TASK: base = "task"; break;
        case TYPE_GENERATOR: base = "generator"; break;
        case TYPE_TCP_SOCKET: base = "tcp_socket"; break;
        case TYPE_TCP_LISTENER: base = "tcp_listener"; break;
        case TYPE_UDP_SOCKET: base = "udp_socket"; break;
        case TYPE_WEBSOCKET: base = "websocket"; break;
        case TYPE_WORKER_POOL: base = "worker_pool"; break;
        case TYPE_WORKER_JOB: base = "worker_job"; break;
        case TYPE_THREAD: base = "thread"; break;
        case TYPE_THREAD_MESSAGE: base = "thread_message"; break;
        case TYPE_THREAD_ENDPOINT: base = "thread_endpoint"; break;
        case TYPE_THREAD_POOL: base = "thread_pool"; break;
        case TYPE_THREAD_FUTURE: base = "thread_future"; break;
        case TYPE_ENDPOINT: base = "endpoint"; break;
        case TYPE_JOB: base = "job"; break;
        case TYPE_PROCESS: base = "process"; break;
        case TYPE_PROCESS_IO: base = "process_io"; break;
        case TYPE_PROCESS_PIPE: base = "process_pipe"; break;
        case TYPE_PROCESS_HANDLE: base = "process_handle"; break;
        case TYPE_SOCKET: base = "socket"; break;
        case TYPE_LISTENER: base = "listener"; break;
        case TYPE_STREAM: base = "stream"; break;
        case TYPE_FILE: base = "file"; break;
        case TYPE_FS_WATCHER: base = "watcher"; break;
        case TYPE_PAIR: base = "pair"; break;
        case TYPE_UNION:
            if (type->display && *type->display)
                return type->display;
            base = "union";
            break;
        case TYPE_INTERSECTION: base = "intersection"; break;
        case TYPE_TUPLE: base = "tuple"; break;
        case TYPE_NAMED:
            base = type->name ? type->name : "invalid";
            break;
        case TYPE_REF: {
            static thread_local std::string ref_name;
            ref_name = type->name ? std::string("ref ") + type->name : "ref";
            base = ref_name.c_str();
            break;
        }
        case TYPE_WEAK: {
            static thread_local std::string weak_name;
            weak_name = type->name ? std::string("weak ") + type->name : "weak";
            base = weak_name.c_str();
            break;
        }
        case TYPE_VAR:
            base = type->name ? type->name : "T";
            break;
        case TYPE_INVALID:
        default:
            base = "invalid";
            break;
    }
    if (!type->nullable)
        return base;
    static std::string nullable_name;
    nullable_name = std::string(base) + "?";
    return nullable_name.c_str();
}
