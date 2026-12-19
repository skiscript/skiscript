#ifndef SKI_TYPECHECK_TYPES_H
#define SKI_TYPECHECK_TYPES_H

#include "static_type.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

struct ast;
struct funcdef;
struct function_code;
struct protocol_def;
struct structtype_lookup_result;
struct symlist;
struct value_t;

namespace ski {
namespace typecheck {
namespace detail {

inline thread_local int g_type_match_depth = 0;

struct TypeMatchDepthGuard {
    TypeMatchDepthGuard() { ++g_type_match_depth; }
    ~TypeMatchDepthGuard() { --g_type_match_depth; }
};

inline const TypeNode *strip_nullable(const TypeNode *type) {
    if (!type || !type->nullable)
        return type;
    if (type_container_arity(type->kind) > 0)
        return type_container(type->kind, type->args, false);
    if (type->kind == TYPE_NAMED)
        return type_named(type->source.c_str(), type->name.c_str(), false);
    if (type->kind == TYPE_VAR)
        return type_variable(type->name.c_str());
    if (type_is_function_signature(type))
        return make_function_type(type->kind, type->args,
                                  type->optional_params, type->variadic,
                                  false, type->rest);
    return type_builtin(type->kind, false);
}

inline const TypeNode *normalize_nullable(const TypeNode *type) {
    if (type && type->nullable)
        return type_nullable(type);
    return type;
}

struct FunctionSig {
    std::vector<const TypeNode *> params;
    bool variadic = false;
    bool is_generator = false;
    int optional_params = 0;
    const TypeNode *rest = nullptr;
    const TypeNode *result = nullptr;
    const TypeNode *generator_send = nullptr;
};

enum class MatchResult {
    Ok,
    Unknown,
    Mismatch,
};

const TypeNode *value_static_type(const struct value_t *value);
enum class ByteLiteralKind { NotLiteral, InRange, OutOfRange };
ByteLiteralKind byte_literal_kind(const struct ast *expr, long long &value);
bool scalar_implicit_conversion(const TypeNode *actual,
                                const TypeNode *expected);
/* A strong ref stored into an explicit concrete named type is read as its
 * target snapshot at the store boundary. */
bool ref_unwrap_matches(const TypeNode *actual, const TypeNode *expected);
bool needs_static_check(const TypeNode *type);

/* How a value of static type `actual` may be stored into `expected`:
 *   Same     - contained (match / subtyping),
 *   Convert  - implicit conversion at the boundary,
 *   Unwrap   - implicit ref unwrapping (store boundaries only),
 *   Narrow   - only a runtime narrowing (as) could make it fit,
 *   Mismatch - definitely rejected,
 *   Unknown  - cannot be decided statically; the runtime is the authority. */
enum class StoreRelation { Same, Convert, Unwrap, Narrow, Mismatch, Unknown };
StoreRelation type_store_relation(const TypeNode *actual,
                                  const TypeNode *expected,
                                  bool allow_unwrap = true);
const TypeNode *join_types(const TypeNode *a, const TypeNode *b);

/* Flatten a union, drop duplicates and members accepted by a more general
 * member, let `any` absorb it, and unwrap a single remaining member. */
const TypeNode *minimize_union(const TypeNode *type);

/*
 * Apply a type rule member-wise over union operands and minimize the
 * joined result.  A rule returns nullptr when it does not apply; an `any`
 * result absorbs the whole union (an open operand makes the answer
 * unknown).  Non-union inputs run the rule exactly once.
 */
template <typename Rule>
const TypeNode *map_union(const TypeNode *type, Rule rule) {
    if (!type || type->kind != TYPE_UNION)
        return rule(type);
    std::vector<const TypeNode *> results;
    for (const TypeNode *member : type->args) {
        const TypeNode *result = rule(member);
        if (!result)
            continue;
        if (result->kind == TYPE_ANY)
            return type_any();
        if (result->kind == TYPE_UNION) {
            for (const TypeNode *inner : result->args)
                results.push_back(inner);
        } else {
            results.push_back(result);
        }
    }
    if (results.empty())
        return nullptr;
    return minimize_union(type_container(TYPE_UNION, results));
}

template <typename Rule>
const TypeNode *map_union_binary(const TypeNode *left,
                                const TypeNode *right, Rule rule) {
    const bool left_union = left && left->kind == TYPE_UNION;
    const bool right_union = right && right->kind == TYPE_UNION;
    if (!left_union && !right_union)
        return rule(left, right);
    std::vector<const TypeNode *> results;
    bool absorbed = false;
    auto apply_right = [&](const TypeNode *l) {
        auto apply = [&](const TypeNode *r) {
            const TypeNode *result = rule(l, r);
            if (!result)
                return true;
            if (result->kind == TYPE_ANY) {
                absorbed = true;
                return false;
            }
            if (result->kind == TYPE_UNION) {
                for (const TypeNode *inner : result->args)
                    results.push_back(inner);
            } else {
                results.push_back(result);
            }
            return true;
        };
        if (right_union) {
            for (const TypeNode *r : right->args)
                if (!apply(r))
                    return false;
            return true;
        }
        return apply(right);
    };
    if (left_union) {
        for (const TypeNode *l : left->args)
            if (!apply_right(l))
                break;
    } else {
        apply_right(left);
    }
    if (absorbed)
        return type_any();
    if (results.empty())
        return nullptr;
    return minimize_union(type_container(TYPE_UNION, results));
}

bool flatten_path(const struct ast *node, std::string &out);
void collect_call_args(struct ast *args, std::vector<struct ast *> &out);
std::string last_path_component(const std::string &path);
std::string canonical_builtin_path(const std::string &path,
                                   const std::string &source);

FunctionSig signature_from_symlist(struct symlist *sl,
                                   bool skip_self = false);
/* Type implied by an unannotated tuple parameter pattern, or null. */
const TypeNode *tuple_pattern_param_type(struct symlist *item);
const TypeNode *signature_result_type(const FunctionSig &sig);
FunctionSig method_signature_from_code(const struct function_code *code);
FunctionSig method_signature_from_def(const struct funcdef *def);
struct ast *find_single_return(struct ast *node, int &count);

bool lookup_named_type(const TypeNode *type,
                       struct structtype_lookup_result &out);
MatchResult match_type(const TypeNode *actual, const TypeNode *expected);

/*
 * Whether a static type can be used as a dict key or set element.
 * Yes/No are definitive; Unknown means the value is dynamic (any, type
 * variables, unresolved protocol types) and must be checked at runtime.
 */
enum class KeyContract {
    Yes,
    No,
    Unknown,
};

KeyContract key_contract(const TypeNode *type);

/*
 * Structural/static protocol conformance.  Built-in types participate
 * through the std.traits conformance table (Hashable/Iterable); user
 * structs/enums use the normal structural method matching.
 */
enum class ProtocolMatch {
    No,
    Yes,
    Unknown,
};

ProtocolMatch match_protocol(
    const TypeNode *actual, const struct protocol_def *protocol,
    std::unordered_map<std::string, struct type_constraint> *bindings =
        nullptr);

/*
 * Builtin polymorphic values use static-only type variables (for example
 * list.append has type (list[T], T) -> list[T]).  bind_type unifies an
 * inferred concrete type with a template, and instantiate_type replaces
 * variables with the bound types.
 */
using TypeBindings = std::unordered_map<std::string, const TypeNode *>;
bool type_contains_vars(const TypeNode *type);
bool bind_type(const TypeNode *actual, const TypeNode *pattern,
               TypeBindings &bindings);
const TypeNode *instantiate_type(const TypeNode *type,
                                 const TypeBindings &bindings);

} // namespace detail

/* Resolve type variables of a runtime type constant against the active type
 * environment (`x is T`).  Returns the original pointer when nothing changed,
 * otherwise fills `storage` with the resolved constraint and returns it. */
const struct type_constraint *resolve_runtime_constraint(
    const struct type_constraint *type, struct type_constraint &storage);

/* Resolve one construction type argument (and a list of them) through the
 * active type environment before an instance is built or attached. */
std::shared_ptr<const struct type_constraint> resolve_runtime_type_arg(
    const std::shared_ptr<const struct type_constraint> &arg);
std::vector<std::shared_ptr<const struct type_constraint>>
resolve_runtime_type_args(
    const std::vector<std::shared_ptr<const struct type_constraint>> &args);

/*
 * Conservative runtime check that a bound type argument satisfies a declared
 * generic constraint.  The constraint text is parsed with `type_vars` treated
 * as type variables and resolved through the active type environment, so
 * self-referential constraints (T: Add[int, T]) see the binding being
 * validated.  Returns false only on a definite mismatch.
 */
bool type_arg_satisfies_constraint(const struct type_constraint *arg,
                                   const char *constraint_text,
                                   const std::vector<std::string> &type_vars,
                                   const char *source, std::string &error);

} // namespace typecheck
} // namespace ski

#endif
