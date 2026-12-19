#include "static_type.h"

#include "diagnostics.h"
#include "runtime_state.h"
#include "typecheck_state.h"

#include <cstdio>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace ski {
namespace typecheck {

namespace {



const char *builtin_kind_name(enum type_constraint_kind kind) {
    switch (kind) {
        case TYPE_ANY: return "any";
        case TYPE_INT: return "int";
        case TYPE_FLOAT: return "float";
        case TYPE_NUMBER: return "number";
        case TYPE_BOOL: return "bool";
        case TYPE_STRING: return "string";
        case TYPE_CHAR: return "char";
        case TYPE_BYTE: return "byte";
        case TYPE_BYTES: return "bytes";
        case TYPE_LIST: return "list";
        case TYPE_DICT: return "dict";
        case TYPE_DEQUE: return "deque";
        case TYPE_HEAP: return "heap";
        case TYPE_SET: return "set";
        case TYPE_FUNCTION: return "function";
        case TYPE_BUILTIN: return "builtin";
        case TYPE_CALLABLE: return "callable";
        case TYPE_NULL: return "null";
        case TYPE_VOID: return "void";
        case TYPE_USERDATA: return "userdata";
        case TYPE_RESULT: return "result";
        case TYPE_ERROR: return "error";
        case TYPE_NAMED: return "invalid";
        case TYPE_REF: return "ref";
        case TYPE_WEAK: return "weak";
        case TYPE_VAR: return "T";
        case TYPE_TASK: return "task";
        case TYPE_GENERATOR: return "generator";
        case TYPE_TCP_SOCKET: return "tcp_socket";
        case TYPE_TCP_LISTENER: return "tcp_listener";
        case TYPE_UDP_SOCKET: return "udp_socket";
        case TYPE_WEBSOCKET: return "websocket";
        case TYPE_SOCKET: return "socket";
        case TYPE_LISTENER: return "listener";
        case TYPE_STREAM: return "stream";
        case TYPE_WORKER_POOL: return "worker_pool";
        case TYPE_WORKER_JOB: return "worker_job";
        case TYPE_THREAD: return "thread";
        case TYPE_THREAD_MESSAGE: return "thread_message";
        case TYPE_THREAD_ENDPOINT: return "thread_endpoint";
        case TYPE_THREAD_POOL: return "thread_pool";
        case TYPE_THREAD_FUTURE: return "thread_future";
        case TYPE_ENDPOINT: return "endpoint";
        case TYPE_JOB: return "job";
        case TYPE_PROCESS: return "process";
        case TYPE_PROCESS_IO: return "process_io";
        case TYPE_PROCESS_PIPE: return "process_pipe";
        case TYPE_PROCESS_HANDLE: return "process_handle";
        case TYPE_FILE: return "file";
        case TYPE_FS_WATCHER: return "watcher";
        case TYPE_PAIR: return "pair";
        case TYPE_UNION: return "union";
        case TYPE_INTERSECTION: return "intersection";
        case TYPE_TUPLE: return "tuple";
        case TYPE_TENSOR: return "tensor";
        case TYPE_INVALID:
        default: return "invalid";
    }
}

/*
 * Interned nodes are referenced by type constraints that can outlive the
 * thread that created them.  Worker threads parse and typecheck scripts with
 * their own runtime state, but symbols, generic defaults, and transferred
 * function definitions keep non-owning TypeNode pointers in process-wide
 * tables.  The pool therefore has process lifetime, not thread lifetime.
 * Parser work is already serialized by parser_mutex; the mutex here also
 * covers runtime type_from_constraint() calls from other threads.
 */
std::unordered_map<std::string, std::unique_ptr<TypeNode>> &type_pool() {
    static std::unordered_map<std::string, std::unique_ptr<TypeNode>> pool;
    return pool;
}

std::mutex &type_pool_mutex() {
    static std::mutex mutex;
    return mutex;
}

std::string node_key(enum type_constraint_kind kind, const std::string &name,
                     const std::string &source, bool nullable,
                     const std::vector<const TypeNode *> &args,
                     int optional_params, bool variadic,
                     const TypeNode *rest) {
    std::string key;
    key.reserve(32);
    key += std::to_string(static_cast<int>(kind));
    key += '|';
    key += source;
    key += '|';
    key += name;
    key += nullable ? "|1" : "|0";
    key += '|';
    key += std::to_string(optional_params);
    key += variadic ? "|v1" : "|v0";
    key += '|';
    key += rest ? node_key(rest->kind, rest->name, rest->source,
                           rest->nullable, rest->args,
                           rest->optional_params, rest->variadic,
                           rest->rest)
                : std::string("-");
    for (const TypeNode *arg : args) {
        key += '|';
        key += arg ? node_key(arg->kind, arg->name, arg->source,
                              arg->nullable, arg->args,
                              arg->optional_params, arg->variadic,
                              arg->rest)
                   : std::string("any");
    }
    return key;
}

std::string function_arg_display(const TypeNode *type) {
    if (!type)
        return "any";
    if (type_is_function_signature(type))
        return "(" + type->display + ")";
    return type->display;
}

std::string node_display(enum type_constraint_kind kind,
                         const std::string &name,
                         const std::vector<const TypeNode *> &args,
                         bool nullable, bool variadic,
                         const TypeNode *rest) {
    std::string text;
    if (kind == TYPE_VAR) {
        text = name.empty() ? "T" : name;
    } else if (kind == TYPE_NAMED) {
        text = name.empty() ? "invalid" : name;
        if (!args.empty()) {
            text += '[';
            for (std::size_t i = 0; i < args.size(); ++i) {
                if (i != 0)
                    text += ", ";
                text += function_arg_display(args[i]);
            }
            text += ']';
        }
        if (nullable)
            text += '?';
        return text;
    } else if ((kind == TYPE_CALLABLE || kind == TYPE_FUNCTION ||
                kind == TYPE_BUILTIN) && !args.empty()) {
        if (!variadic && args.size() == 2 && args[0] &&
            type_is_function_signature(args[0])) {
            text = function_arg_display(args[0]);
        } else {
            text = "(";
            std::size_t fixed = args.size() - 1;
            for (std::size_t i = 0; i < fixed; ++i) {
                if (i != 0) text += ", ";
                text += function_arg_display(args[i]);
            }
            if (variadic) {
                if (fixed != 0) text += ", ";
                text += "...";
                if (rest)
                    text += function_arg_display(rest);
            }
            text += ")";
        }
        text += " -> ";
        text += function_arg_display(args.back());
        if (nullable)
            text = "(" + text + ")?";
        return text;
    } else if (kind == TYPE_UNION && args.size() == 2 && args[0] &&
               args[1] &&
               ((args[0]->kind == TYPE_NULL) !=
                (args[1]->kind == TYPE_NULL))) {
        const TypeNode *inner =
            args[0]->kind == TYPE_NULL ? args[1] : args[0];
        text = function_arg_display(inner);
        text += '?';
        return text;
    } else if (kind == TYPE_INTERSECTION && !args.empty()) {
        text.clear();
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (i != 0)
                text += " & ";
            const TypeNode *arg = args[i];
            const bool parenthesize = arg && arg->kind == TYPE_UNION;
            if (parenthesize)
                text += '(';
            text += function_arg_display(arg);
            if (parenthesize)
                text += ')';
        }
        if (nullable)
            text = '(' + text + ")?";
        return text;
    } else if ((kind == TYPE_REF || kind == TYPE_WEAK) && !args.empty()) {
        text = builtin_kind_name(kind);
        text += ' ';
        text += function_arg_display(args[0]);
        if (nullable)
            text += '?';
        return text;
    } else if (type_container_arity(kind) > 0 && !args.empty()) {
        text = builtin_kind_name(kind);
        text += '[';
        std::size_t count =
            (kind == TYPE_GENERATOR && args.size() == 2 &&
             type_is_any(args[1]))
                ? 1
                : args.size();
        for (std::size_t i = 0; i < count; ++i) {
            if (i != 0) text += ", ";
            text += args[i] ? args[i]->display : "any";
        }
        text += ']';
    } else {
        text = builtin_kind_name(kind);
    }
    if (nullable)
        text += '?';
    return text;
}

/*
 * The runtime cannot walk TypeNode, so it keeps only the pair/tuple arity
 * needed to reject values whose shape contradicts the annotation.
 */
void attach_type_detail(struct type_constraint *type, const TypeNode *node) {
    if (!type)
        return;
    type->detail = node;
    type->arity = 0;
    if (!node)
        return;
    /*
     * Nullable pair/tuple annotations keep their runtime kind (the nullable
     * flag handles null), so look through the union wrapper to recover the
     * shape.  Genuine unions are validated statically and stay permissive at
     * runtime, so their arity is irrelevant.
     */
    const TypeNode *shape = node;
    if (node->kind == TYPE_UNION) {
        for (const TypeNode *member : node->args) {
            if (member && member->kind != TYPE_NULL) {
                shape = member;
                break;
            }
        }
    }
    if (shape->kind == TYPE_PAIR || shape->kind == TYPE_TUPLE)
        type->arity = static_cast<int>(shape->args.size());
}

const TypeNode *intern_type(enum type_constraint_kind kind,
                            const std::string &name,
                            const std::string &source, bool nullable,
                            const std::vector<const TypeNode *> &args,
                            int optional_params = 0,
                            bool variadic = false,
                            const TypeNode *rest = nullptr) {
    /*
     * Consecutive identical requests are common while checking one
     * expression (field reads, coercions), so remember the last result per
     * thread before paying for the key string, the pool lock and the hash.
     */
    struct memo_entry {
        enum type_constraint_kind kind = TYPE_ANY;
        std::string name;
        std::string source;
        bool nullable = false;
        std::vector<const TypeNode *> args;
        int optional_params = 0;
        bool variadic = false;
        const TypeNode *rest = nullptr;
        const TypeNode *node = nullptr;
    };
    static thread_local memo_entry memo;
    if (memo.node && memo.kind == kind && memo.nullable == nullable &&
        memo.optional_params == optional_params &&
        memo.variadic == variadic && memo.rest == rest &&
        memo.name == name && memo.source == source &&
        memo.args == args) {
        return memo.node;
    }
    std::string key = node_key(kind, name, source, nullable, args,
                               optional_params, variadic, rest);
    std::lock_guard<std::mutex> lock(type_pool_mutex());
    auto &pool = type_pool();
    auto it = pool.find(key);
    if (it != pool.end()) {
        memo.kind = kind;
        memo.name = name;
        memo.source = source;
        memo.nullable = nullable;
        memo.args = args;
        memo.optional_params = optional_params;
        memo.variadic = variadic;
        memo.rest = rest;
        memo.node = it->second.get();
        return it->second.get();
    }

    std::unique_ptr<TypeNode> node(new TypeNode());
    node->kind = kind;
    node->name = name;
    node->source = source;
    node->nullable = nullable;
    node->args = args;
    node->optional_params = optional_params;
    node->variadic = variadic;
    node->rest = rest;
    node->display = node_display(kind, name, args, nullable, variadic, rest);
    const TypeNode *raw = node.get();
    pool.emplace(std::move(key), std::move(node));
    memo.kind = kind;
    memo.name = name;
    memo.source = source;
    memo.nullable = nullable;
    memo.args = args;
    memo.optional_params = optional_params;
    memo.variadic = variadic;
    memo.rest = rest;
    memo.node = raw;
    return raw;
}

/*
 * Nullable types are normalized to union[T, null] in the static type graph.
 * Keep the nullable flag only for internal type variables, where generic
 * binding needs to distinguish T? from T.
 */
const TypeNode *strip_nullable_node(const TypeNode *type) {
    if (!type || !type->nullable)
        return type;
    return intern_type(type->kind, type->name, type->source, false,
                       type->args, type->optional_params, type->variadic,
                       type->rest);
}

bool union_has_null(const TypeNode *type) {
    if (!type || type->kind != TYPE_UNION)
        return false;
    for (const TypeNode *arg : type->args) {
        if (arg && arg->kind == TYPE_NULL)
            return true;
    }
    return false;
}

namespace {

std::uint64_t type_node_member_mask(const TypeNode *type) {
    if (!type)
        return 0;
    switch (type->kind) {
        case TYPE_ANY: return TYPE_MEMBER_ALL;
        case TYPE_INT: return TYPE_MEMBER_INT;
        case TYPE_FLOAT: return TYPE_MEMBER_FLOAT;
        case TYPE_NUMBER: return TYPE_MEMBER_NUMBER;
        case TYPE_BOOL: return TYPE_MEMBER_BOOL;
        case TYPE_STRING: return TYPE_MEMBER_STRING;
        case TYPE_CHAR: return TYPE_MEMBER_CHAR;
        case TYPE_BYTE: return TYPE_MEMBER_BYTE;
        case TYPE_BYTES: return TYPE_MEMBER_BYTES;
        case TYPE_TENSOR: return TYPE_MEMBER_TENSOR;
        case TYPE_LIST: return TYPE_MEMBER_LIST;
        case TYPE_DICT: return TYPE_MEMBER_DICT;
        case TYPE_DEQUE: return TYPE_MEMBER_DEQUE;
        case TYPE_HEAP: return TYPE_MEMBER_HEAP;
        case TYPE_SET: return TYPE_MEMBER_SET;
        case TYPE_FUNCTION: return TYPE_MEMBER_FUNCTION;
        case TYPE_BUILTIN: return TYPE_MEMBER_BUILTIN;
        case TYPE_CALLABLE: return TYPE_MEMBER_CALLABLE;
        case TYPE_NULL:
        case TYPE_VOID: return TYPE_MEMBER_NULL;
        case TYPE_RESULT: return TYPE_MEMBER_RESULT;
        case TYPE_ERROR: return TYPE_MEMBER_ERROR;
        case TYPE_GENERATOR: return TYPE_MEMBER_GENERATOR;
        case TYPE_TASK: return TYPE_MEMBER_TASK;
        case TYPE_USERDATA: return TYPE_MEMBER_USERDATA;
        default: return 0;
    }
}

/* Members whose runtime check is exactly the kind test; a hit is a match. */
std::uint64_t type_node_exact_mask(const TypeNode *type) {
    if (!type)
        return 0;
    switch (type->kind) {
        case TYPE_ANY:
        case TYPE_VAR: return TYPE_MEMBER_ALL;
        case TYPE_INT: return TYPE_MEMBER_INT;
        case TYPE_FLOAT: return TYPE_MEMBER_FLOAT;
        case TYPE_NUMBER: return TYPE_MEMBER_NUMBER;
        case TYPE_BOOL: return TYPE_MEMBER_BOOL;
        case TYPE_STRING: return TYPE_MEMBER_STRING;
        case TYPE_CHAR: return TYPE_MEMBER_CHAR;
        case TYPE_BYTE: return TYPE_MEMBER_BYTE;
        case TYPE_BYTES: return TYPE_MEMBER_BYTES;
        case TYPE_TENSOR: return TYPE_MEMBER_TENSOR;
        case TYPE_LIST: return TYPE_MEMBER_LIST;
        case TYPE_DICT: return TYPE_MEMBER_DICT;
        case TYPE_DEQUE: return TYPE_MEMBER_DEQUE;
        case TYPE_HEAP: return TYPE_MEMBER_HEAP;
        case TYPE_SET: return TYPE_MEMBER_SET;
        case TYPE_FUNCTION: return TYPE_MEMBER_FUNCTION;
        case TYPE_BUILTIN: return TYPE_MEMBER_BUILTIN;
        case TYPE_CALLABLE: return TYPE_MEMBER_CALLABLE;
        case TYPE_NULL:
        case TYPE_VOID: return TYPE_MEMBER_NULL;
        case TYPE_RESULT: return TYPE_MEMBER_RESULT;
        case TYPE_ERROR: return TYPE_MEMBER_ERROR;
        case TYPE_GENERATOR: return TYPE_MEMBER_GENERATOR;
        case TYPE_TASK: return TYPE_MEMBER_TASK;
        case TYPE_USERDATA: return TYPE_MEMBER_USERDATA;
        default: return 0;
    }
}

std::uint64_t union_exact_mask(
    const std::vector<const TypeNode *> &members) {
    std::uint64_t mask = 0;
    for (const TypeNode *member : members)
        mask |= type_node_exact_mask(member);
    return mask;
}

/* A union mask is usable only when every member has a kind bit; otherwise a
 * miss would not prove anything. */
std::uint64_t union_member_mask(
    const std::vector<const TypeNode *> &members) {
    std::uint64_t mask = 0;
    for (const TypeNode *member : members) {
        const std::uint64_t bit = type_node_member_mask(member);
        if (bit == 0)
            return 0;
        mask |= bit;
    }
    return mask;
}

} // namespace

struct type_constraint *finish_union_constraint(
    struct type_constraint *base,
    const std::vector<const TypeNode *> &members) {
    bool has_any = false;
    bool has_null = false;
    std::vector<const TypeNode *> kept;
    kept.reserve(members.size());
    for (const TypeNode *member : members) {
        if (!member) {
            member = type_any();
        }
        if (member->kind == TYPE_ANY) {
            has_any = true;
        }
        if (member->kind == TYPE_NULL) {
            has_null = true;
            continue;
        }
        kept.push_back(member);
    }
    if (has_any) {
        const TypeNode *any = type_any();
        base->kind = TYPE_ANY;
        base->name = NULL;
        base->source = NULL;
        base->nullable = false;
        base->display = any->display.c_str();
        attach_type_detail(base, any);
        return base;
    }

    /* Null is never kept as a union member: it lives in the nullable flag.
     * This makes union[T, S, null] and (T | S)? the same type. */
    const bool nullable = base->nullable || has_null;
    if (kept.empty()) {
        const TypeNode *null_type = type_builtin(TYPE_NULL);
        base->kind = TYPE_NULL;
        base->name = NULL;
        base->source = NULL;
        base->nullable = false;
        base->display = null_type->display.c_str();
        attach_type_detail(base, null_type);
        return base;
    }

    /* Canonicalize duplicate members (`union[int, int]`).  Subsumption
     * (`int | number` -> `number`) stays out of annotations: the runtime
     * uses the member list for ref unwrapping, so collapsing it would
     * change store behavior. */
    if (kept.size() > 1) {
        std::vector<const TypeNode *> unique;
        unique.reserve(kept.size());
        for (const TypeNode *member : kept) {
            bool seen = false;
            for (const TypeNode *existing : unique) {
                if (existing == member) {
                    seen = true;
                    break;
                }
            }
            if (!seen)
                unique.push_back(member);
        }
        kept.swap(unique);
    }

    const TypeNode *node = type_container(TYPE_UNION, kept, nullable);
    if (kept.size() == 1 && kept[0]->kind != TYPE_VAR &&
        kept[0]->kind != TYPE_INVALID) {
        const TypeNode *sole = kept[0];
        node = nullable ? type_nullable(sole) : sole;
        base->kind = sole->kind;
        base->name = sole->kind == TYPE_NAMED ? sole->name.c_str() : NULL;
        base->source = sole->kind == TYPE_NAMED ? sole->source.c_str() : NULL;
    }
    base->nullable = nullable;
    base->display = node->display.c_str();
    attach_type_detail(base, node);
    if (base->kind == TYPE_UNION) {
        base->member_mask = union_member_mask(kept);
        base->exact_mask = union_exact_mask(kept);
    }
    return base;
}

} // namespace

const TypeNode *type_any() {
    return type_builtin(TYPE_ANY);
}

const TypeNode *type_builtin(enum type_constraint_kind kind, bool nullable) {
    /*
     * Builtin leaf types repeat constantly while checking; memoize per thread
     * so the intern key (string building plus pool lock) is paid only once
     * per kind.  Interned nodes are process-wide and immutable.
     */
    constexpr std::size_t kSlots = 512;
    static thread_local const TypeNode *cache[kSlots] = {};
    const std::size_t index =
        static_cast<std::size_t>(kind) * 2 + (nullable ? 1 : 0);
    if (index < kSlots && cache[index])
        return cache[index];
    const TypeNode *node =
        intern_type(kind, std::string(), std::string(), nullable,
                    std::vector<const TypeNode *>());
    if (index < kSlots)
        cache[index] = node;
    return node;
}

const TypeNode *type_named(const char *source, const char *name,
                           bool nullable) {
    return intern_type(TYPE_NAMED, name ? name : "",
                       source ? source : "", nullable,
                       std::vector<const TypeNode *>());
}

const TypeNode *type_named_generic(
    const char *source, const char *name,
    const std::vector<const TypeNode *> &args, bool nullable) {
    return intern_type(TYPE_NAMED, name ? name : "",
                       source ? source : "", nullable, args);
}

const TypeNode *type_variable(const char *name) {
    return intern_type(TYPE_VAR, name ? name : "", std::string(), false,
                       std::vector<const TypeNode *>());
}

const TypeNode *type_container(enum type_constraint_kind kind,
                               const std::vector<const TypeNode *> &args,
                               bool nullable) {
    return intern_type(kind, std::string(), std::string(), nullable, args);
}

const TypeNode *make_function_type(
    enum type_constraint_kind kind,
    const std::vector<const TypeNode *> &args, int optional_params,
    bool variadic, bool nullable, const TypeNode *rest) {
    return intern_type(kind, std::string(), std::string(), nullable, args,
                       optional_params, variadic, rest);
}

const TypeNode *type_nullable(const TypeNode *type) {
    if (!type)
        return type_any();
    if (type->nullable)
        type = strip_nullable_node(type);
    if (type->kind == TYPE_ANY || type->kind == TYPE_NULL)
        return type;
    if (type->kind == TYPE_VAR) {
        return intern_type(TYPE_VAR, type->name, type->source, true,
                           type->args, type->optional_params, type->variadic,
                           type->rest);
    }
    if (type->kind == TYPE_UNION) {
        if (union_has_null(type))
            return type;
        std::vector<const TypeNode *> members = type->args;
        members.push_back(type_builtin(TYPE_NULL));
        return type_container(TYPE_UNION, members);
    }
    std::vector<const TypeNode *> members;
    members.push_back(type);
    members.push_back(type_builtin(TYPE_NULL));
    return type_container(TYPE_UNION, members);
}

const TypeNode *type_rebuild(const TypeNode *node,
                             const std::vector<const TypeNode *> &args,
                             const TypeNode *rest) {
    if (!node)
        return type_any();
    return intern_type(node->kind, node->name, node->source, node->nullable,
                       args, node->optional_params, node->variadic, rest);
}

struct type_constraint *type_constraint_from_node(const TypeNode *node) {
    if (!node)
        return NULL;
    struct type_constraint *type = new_named_type_constraint(
        node->name.empty() ? NULL : node->name.c_str(),
        node->source.empty() ? NULL : node->source.c_str());
    type->kind = node->kind;
    type->nullable = node->nullable;
    type->display = node->display.c_str();
    attach_type_detail(type, node);
    type->member_mask =
        node->kind == TYPE_UNION ? union_member_mask(node->args) : 0;
    type->exact_mask =
        node->kind == TYPE_UNION ? union_exact_mask(node->args) : 0;
    return type;
}

static const TypeNode *expand_generic_defaults(const TypeNode *node) {
    if (!node || node->kind != TYPE_NAMED || !node->args.empty())
        return node;
    std::string key = detail::generic_defaults_key(
        node->source.c_str(), node->name.c_str());
    auto it = detail::g_generic_default_types.find(key);
    if (it == detail::g_generic_default_types.end() ||
        it->second.empty())
        return node;
    return type_named_generic(node->source.c_str(), node->name.c_str(),
                              it->second, node->nullable);
}

const TypeNode *type_from_constraint(const struct type_constraint *type) {
    if (!type)
        return type_any();
    if (type->detail) {
        const TypeNode *node =
            expand_generic_defaults(
                static_cast<const TypeNode *>(type->detail));
        if (type->nullable)
            return type_nullable(node);
        return node;
    }
    const bool named =
        type->kind == TYPE_NAMED || type->kind == TYPE_VAR;
    const TypeNode *node =
        intern_type(type->kind, named && type->name ? type->name : "",
                    named && type->source ? type->source : "", false,
                    std::vector<const TypeNode *>());
    node = expand_generic_defaults(node);
    return type->nullable ? type_nullable(node) : node;
}

bool type_is_any(const TypeNode *type) {
    return !type || type->kind == TYPE_ANY;
}

int type_container_arity(enum type_constraint_kind kind) {
    switch (kind) {
        case TYPE_LIST:
        case TYPE_SET:
        case TYPE_DEQUE:
        case TYPE_HEAP:
        case TYPE_TASK:
        case TYPE_REF:
        case TYPE_WEAK:
            return 1;
        case TYPE_DICT:
        case TYPE_RESULT:
            return 2;
        case TYPE_GENERATOR:
        case TYPE_PAIR:
        case TYPE_UNION:
        case TYPE_TUPLE:
            return 2;
        default:
            return -1;
    }
}

bool type_is_container(const TypeNode *type) {
    return type && type_container_arity(type->kind) > 0;
}

bool type_is_function_signature(const TypeNode *type) {
    return type && (type->kind == TYPE_CALLABLE ||
                    type->kind == TYPE_FUNCTION ||
                    type->kind == TYPE_BUILTIN) &&
           !type->args.empty();
}

int type_function_param_count(const TypeNode *type) {
    if (!type_is_function_signature(type))
        return -1;
    return static_cast<int>(type->args.size() - 1);
}

int type_function_optional_params(const TypeNode *type) {
    if (!type_is_function_signature(type))
        return 0;
    return type->optional_params;
}

bool type_function_is_variadic(const TypeNode *type) {
    return type_is_function_signature(type) && type->variadic;
}

const TypeNode *type_function_rest(const TypeNode *type) {
    if (!type_is_function_signature(type) || !type->variadic)
        return type_any();
    return type->rest ? type->rest : type_any();
}

const TypeNode *type_function_param(const TypeNode *type,
                                     std::size_t index) {
    if (!type_is_function_signature(type) || index + 1 >= type->args.size())
        return type_any();
    return type->args[index];
}

const TypeNode *type_function_result(const TypeNode *type) {
    if (!type_is_function_signature(type))
        return type_any();
    return type->args.back();
}

bool type_constraint_has_arguments(const struct type_constraint *type) {
    if (!type || !type->detail)
        return false;
    const TypeNode *node = static_cast<const TypeNode *>(type->detail);
    return !node->args.empty();
}

bool type_constraint_is_function_type(const struct type_constraint *type) {
    if (!type || !type->detail)
        return false;
    const TypeNode *node = static_cast<const TypeNode *>(type->detail);
    return node->kind == TYPE_CALLABLE && !node->args.empty();
}

const TypeNode *type_element(const TypeNode *type, std::size_t index) {
    if (!type || index >= type->args.size())
        return type_any();
    return type->args[index] ? type->args[index] : type_any();
}

const char *type_display(const TypeNode *type) {
    return type ? type->display.c_str() : "any";
}

bool type_equal(const TypeNode *a, const TypeNode *b) {
    return a == b;
}

struct type_constraint *type_apply_generic(struct type_constraint *base,
                                           struct type_constraint *arg1,
                                           struct type_constraint *arg2) {
    if (!base) {
        free_type_constraint(arg1);
        free_type_constraint(arg2);
        return NULL;
    }

    if (base->kind == TYPE_GENERATOR) {
        if (!arg1) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "type generator expects 1 or 2 type argument(s)");
            diag_report(g_token_line, g_token_column, "type error", message);
            g_statement_invalid = true;
            free_type_constraint(arg1);
            free_type_constraint(arg2);
            return base;
        }
        std::vector<const TypeNode *> args;
        args.push_back(type_from_constraint(arg1));
        args.push_back(arg2 ? type_from_constraint(arg2) : type_any());
        free_type_constraint(arg1);
        free_type_constraint(arg2);
        const TypeNode *node =
            type_container(TYPE_GENERATOR, args, base->nullable);
        base->display = node->display.c_str();
        attach_type_detail(base, node);
        return base;
    }

    if (base->kind == TYPE_TUPLE) {
        std::vector<const TypeNode *> args;
        if (arg1)
            args.push_back(type_from_constraint(arg1));
        if (arg2)
            args.push_back(type_from_constraint(arg2));
        free_type_constraint(arg1);
        free_type_constraint(arg2);
        const TypeNode *node =
            type_container(TYPE_TUPLE, args, base->nullable);
        base->display = node->display.c_str();
        attach_type_detail(base, node);
        return base;
    }

    int arity = type_container_arity(base->kind);
    if (arity < 0) {
        char message[256];
        std::snprintf(message, sizeof(message),
                      "type %s does not accept type arguments",
                      type_constraint_name(base));
        diag_report(g_token_line, g_token_column, "type error", message);
        g_statement_invalid = true;
        free_type_constraint(arg1);
        free_type_constraint(arg2);
        return base;
    }
    if ((arity == 1 && (!arg1 || arg2)) ||
        (arity == 2 && (!arg1 || !arg2))) {
        char message[256];
        std::snprintf(message, sizeof(message),
                      "type %s expects %d type argument(s)",
                      type_constraint_name(base), arity);
        diag_report(g_token_line, g_token_column, "type error", message);
        g_statement_invalid = true;
        free_type_constraint(arg1);
        free_type_constraint(arg2);
        return base;
    }

    std::vector<const TypeNode *> args;
    args.push_back(type_from_constraint(arg1));
    if (arity == 2)
        args.push_back(type_from_constraint(arg2));
    free_type_constraint(arg1);
    free_type_constraint(arg2);

    if (base->kind == TYPE_UNION) {
        std::vector<const TypeNode *> members;
        std::function<void(const TypeNode *)> append =
            [&](const TypeNode *type) {
                if (type && type->kind == TYPE_UNION) {
                    for (const TypeNode *member : type->args)
                        append(member);
                    return;
                }
                members.push_back(type ? type : type_any());
            };
        for (const TypeNode *arg : args)
            append(arg);
        return finish_union_constraint(base, members);
    }

    const TypeNode *node = type_container(base->kind, args, base->nullable);
    base->display = node->display.c_str();
    attach_type_detail(base, node);
    return base;
}

struct type_constraint *type_apply_generic_list(
    struct type_constraint *base,
    const std::vector<struct type_constraint *> &args) {
    if (!base) {
        for (struct type_constraint *arg : args)
            free_type_constraint(arg);
        return NULL;
    }

    if (base->kind == TYPE_TUPLE) {
        std::vector<const TypeNode *> members;
        members.reserve(args.size());
        for (struct type_constraint *arg : args)
            members.push_back(type_from_constraint(arg));
        for (struct type_constraint *arg : args)
            free_type_constraint(arg);
        const TypeNode *node =
            type_container(TYPE_TUPLE, members, base->nullable);
        base->display = node->display.c_str();
        attach_type_detail(base, node);
        return base;
    }

    if (base->kind == TYPE_UNION) {
        if (args.size() < 2) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "type union expects at least 2 type argument(s)");
            diag_report(g_token_line, g_token_column, "type error", message);
            g_statement_invalid = true;
            for (struct type_constraint *arg : args)
                free_type_constraint(arg);
            return base;
        }
        std::vector<const TypeNode *> members;
        std::function<void(const TypeNode *)> append =
            [&](const TypeNode *type) {
                if (type && type->kind == TYPE_UNION) {
                    for (const TypeNode *member : type->args)
                        append(member);
                    return;
                }
                members.push_back(type ? type : type_any());
            };
        for (struct type_constraint *arg : args)
            append(type_from_constraint(arg));
        for (struct type_constraint *arg : args)
            free_type_constraint(arg);
        return finish_union_constraint(base, members);
    }

    int arity = type_container_arity(base->kind);
    if (arity < 0 || args.size() != static_cast<std::size_t>(arity)) {
        char message[256];
        if (arity < 0) {
            std::snprintf(message, sizeof(message),
                          "type %s does not accept type arguments",
                          type_constraint_name(base));
        } else {
            std::snprintf(message, sizeof(message),
                          "type %s expects %d type argument(s)",
                          type_constraint_name(base), arity);
        }
        diag_report(g_token_line, g_token_column, "type error", message);
        g_statement_invalid = true;
        for (struct type_constraint *arg : args)
            free_type_constraint(arg);
        return base;
    }

    std::vector<const TypeNode *> members;
    members.reserve(args.size());
    for (struct type_constraint *arg : args)
        members.push_back(type_from_constraint(arg));
    for (struct type_constraint *arg : args)
        free_type_constraint(arg);
    const TypeNode *node =
        type_container(base->kind, members, base->nullable);
    base->display = node->display.c_str();
    attach_type_detail(base, node);
    return base;
}

struct type_constraint *type_apply_named_generic(
    struct type_constraint *base,
    const std::vector<struct type_constraint *> &args) {
    if (!base) {
        for (struct type_constraint *arg : args)
            free_type_constraint(arg);
        return NULL;
    }
    std::vector<const TypeNode *> type_args;
    type_args.reserve(args.size());
    for (struct type_constraint *arg : args)
        type_args.push_back(type_from_constraint(arg));
    for (struct type_constraint *arg : args)
        free_type_constraint(arg);
    const TypeNode *node = intern_type(
        TYPE_NAMED, base->name ? base->name : "",
        base->source ? base->source : "", base->nullable, type_args);
    base->display = node->display.c_str();
    attach_type_detail(base, node);
    return base;
}

struct type_constraint *type_apply_function(
    const std::vector<struct type_constraint *> &params,
    struct type_constraint *result) {
    std::vector<const TypeNode *> args;
    args.reserve(params.size() + 1);
    for (struct type_constraint *param : params)
        args.push_back(type_from_constraint(param));
    args.push_back(type_from_constraint(result));

    const TypeNode *node = type_container(TYPE_CALLABLE, args);
    struct type_constraint *type = new_type_constraint(TYPE_CALLABLE);
    type->display = node->display.c_str();
    attach_type_detail(type, node);

    for (struct type_constraint *param : params)
        free_type_constraint(param);
    free_type_constraint(result);
    return type;
}

struct type_constraint *type_apply_prefix(enum type_constraint_kind kind,
                                          struct type_constraint *inner) {
    if (!inner)
        return NULL;
    const TypeNode *inner_node = type_from_constraint(inner);
    const TypeNode *node =
        type_container(kind, std::vector<const TypeNode *>{inner_node});
    struct type_constraint *type = new_type_constraint(kind);
    type->name = inner->name;
    type->source = inner->source;
    type->display = node->display.c_str();
    attach_type_detail(type, node);
    free_type_constraint(inner);
    return type;
}

struct type_constraint *type_apply_nullable(struct type_constraint *base) {
    if (!base)
        return NULL;
    const TypeNode *node = type_from_constraint(base);
    const TypeNode *nullable = type_nullable(node);
    base->nullable = true;
    base->display = nullable->display.c_str();
    attach_type_detail(base, nullable);
    return base;
}

struct type_constraint *type_make_union(struct type_constraint *left,
                                        struct type_constraint *right) {
    struct type_constraint *base = new_type_constraint(TYPE_UNION);
    std::vector<struct type_constraint *> args;
    if (left)
        args.push_back(left);
    if (right)
        args.push_back(right);
    return type_apply_generic_list(base, args);
}

struct type_constraint *type_make_intersection(
    struct type_constraint *left, struct type_constraint *right) {
    struct type_constraint *base = new_type_constraint(TYPE_INTERSECTION);
    std::vector<const TypeNode *> members;
    std::function<void(const TypeNode *)> append =
        [&](const TypeNode *type) {
            if (!type) {
                members.push_back(type_any());
                return;
            }
            if (type->kind == TYPE_INTERSECTION) {
                for (const TypeNode *member : type->args)
                    append(member);
                return;
            }
            members.push_back(type);
        };
    append(type_from_constraint(left));
    append(type_from_constraint(right));
    free_type_constraint(left);
    free_type_constraint(right);
    std::vector<const TypeNode *> unique;
    for (const TypeNode *member : members) {
        bool seen = false;
        for (const TypeNode *existing : unique) {
            if (existing == member) {
                seen = true;
                break;
            }
        }
        if (!seen)
            unique.push_back(member);
    }
    const TypeNode *node = unique.size() == 1
                               ? unique[0]
                               : type_container(TYPE_INTERSECTION, unique,
                                                base->nullable);
    base->display = node->display.c_str();
    attach_type_detail(base, node);
    return base;
}

} // namespace typecheck
} // namespace ski
