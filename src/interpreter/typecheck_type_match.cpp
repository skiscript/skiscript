#include "typecheck_types.h"

#include "diagnostics.h"
#include "eval_context.h"
#include "refvalue.h"
#include "static_type.h"
#include "structtype.h"
#include "type_text_parser.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace ski {
namespace typecheck {
namespace detail {

namespace {

MatchResult combine_result(MatchResult a, MatchResult b) {
    if (a == MatchResult::Mismatch || b == MatchResult::Mismatch)
        return MatchResult::Mismatch;
    if (a == MatchResult::Unknown || b == MatchResult::Unknown)
        return MatchResult::Unknown;
    return MatchResult::Ok;
}
MatchResult match_function_signature(const TypeNode *actual,
                                     const TypeNode *expected) {
    std::size_t actual_params = actual->args.size() - 1;
    std::size_t expected_params = expected->args.size() - 1;
    if (actual_params > expected_params) {
        /*
         * Optional trailing parameters are static-only metadata: a template
         * can be assigned to a shorter function type when the extra
         * parameters may be omitted.  Required parameter counts must still
         * agree.
         */
        std::size_t optional =
            static_cast<std::size_t>(type_function_optional_params(actual));
        if (actual_params - expected_params > optional)
            return MatchResult::Mismatch;
    }

    MatchResult result = MatchResult::Ok;
    std::size_t common =
        actual_params < expected_params ? actual_params : expected_params;
    for (std::size_t i = 0; i < common; ++i) {
        /* Parameters are contravariant: every expected input must be
         * accepted by the actual function. */
        result = combine_result(
            result, match_type(expected->args[i], actual->args[i]));
        if (result == MatchResult::Mismatch)
            return result;
    }
    if (expected_params > actual_params) {
        if (!actual->variadic)
            return MatchResult::Mismatch;
        const TypeNode *rest = type_function_rest(actual);
        for (std::size_t i = actual_params; i < expected_params; ++i) {
            result = combine_result(
                result, match_type(expected->args[i], rest));
            if (result == MatchResult::Mismatch)
                return result;
        }
    }
    result = combine_result(
        result, match_type(actual->args.back(), expected->args.back()));
    return result;
}

} // namespace

MatchResult match_type(const TypeNode *actual, const TypeNode *expected) {
    TypeMatchDepthGuard depth_guard;
    if (g_type_match_depth > 512)
        return MatchResult::Unknown;
    if (!expected)
        expected = type_any();
    if (!actual)
        actual = type_any();
    expected = normalize_nullable(expected);
    actual = normalize_nullable(actual);
    if (expected->kind == TYPE_ANY)
        return MatchResult::Ok;
    if (actual->kind == TYPE_ANY || actual->kind == TYPE_INVALID)
        return MatchResult::Unknown;

    if (type_contains_vars(expected) || type_contains_vars(actual)) {
        if (type_contains_vars(expected) && type_contains_vars(actual))
            return MatchResult::Unknown;
        TypeBindings bindings;
        if (type_contains_vars(expected)) {
            if (!bind_type(actual, expected, bindings))
                return MatchResult::Mismatch;
            const TypeNode *instantiated =
                instantiate_type(expected, bindings);
            if (instantiated != expected)
                return match_type(actual, instantiated);
            return MatchResult::Ok;
        }
        if (!bind_type(expected, actual, bindings))
            return MatchResult::Mismatch;
        const TypeNode *instantiated = instantiate_type(actual, bindings);
        if (instantiated != actual)
            return match_type(instantiated, expected);
        return MatchResult::Unknown;
    }

    if (actual->kind == TYPE_UNION) {
        MatchResult result = MatchResult::Ok;
        for (const TypeNode *member : actual->args) {
            result = combine_result(result,
                                    match_type(member, expected));
            if (result == MatchResult::Mismatch)
                return MatchResult::Mismatch;
        }
        return result;
    }
    if (expected->kind == TYPE_UNION) {
        bool unknown = false;
        for (const TypeNode *member : expected->args) {
            MatchResult result = match_type(actual, member);
            if (result == MatchResult::Ok)
                return MatchResult::Ok;
            if (result == MatchResult::Unknown)
                unknown = true;
        }
        return unknown ? MatchResult::Unknown : MatchResult::Mismatch;
    }
    if (expected->kind == TYPE_INTERSECTION) {
        MatchResult result = MatchResult::Ok;
        for (const TypeNode *member : expected->args) {
            result = combine_result(result, match_type(actual, member));
            if (result == MatchResult::Mismatch)
                return MatchResult::Mismatch;
        }
        return result;
    }
    if (actual->kind == TYPE_INTERSECTION) {
        bool unknown = false;
        for (const TypeNode *member : actual->args) {
            MatchResult result = match_type(member, expected);
            if (result == MatchResult::Ok)
                return MatchResult::Ok;
            if (result == MatchResult::Unknown)
                unknown = true;
        }
        return unknown ? MatchResult::Unknown : MatchResult::Mismatch;
    }

    if (expected->nullable) {
        if (actual->kind == TYPE_NULL)
            return MatchResult::Ok;
        const TypeNode *a = actual->nullable ? strip_nullable(actual)
                                             : actual;
        const TypeNode *e = strip_nullable(expected);
        return match_type(a, e);
    }
    if (actual->nullable)
        return MatchResult::Mismatch;
    if (actual->kind == TYPE_NULL || actual->kind == TYPE_VOID) {
        return expected->kind == TYPE_NULL || expected->kind == TYPE_VOID
                   ? MatchResult::Ok
                   : MatchResult::Mismatch;
    }
    if (expected->kind == TYPE_VOID)
        return MatchResult::Mismatch;

    if (expected->kind == TYPE_NUMBER) {
        if (actual->kind == TYPE_INT || actual->kind == TYPE_FLOAT ||
            actual->kind == TYPE_NUMBER || actual->kind == TYPE_BYTE)
            return MatchResult::Ok;
        return MatchResult::Mismatch;
    }
    if (expected->kind == TYPE_CALLABLE) {
        if (expected->args.empty()) {
            if (actual->kind == TYPE_FUNCTION ||
                actual->kind == TYPE_BUILTIN ||
                actual->kind == TYPE_CALLABLE)
                return MatchResult::Ok;
            return MatchResult::Mismatch;
        }
        if (type_is_function_signature(actual))
            return match_function_signature(actual, expected);
        if (actual->kind == TYPE_FUNCTION ||
            actual->kind == TYPE_BUILTIN ||
            actual->kind == TYPE_CALLABLE)
            return MatchResult::Unknown;
        return MatchResult::Mismatch;
    }
    if (expected->kind == TYPE_FUNCTION) {
        if (actual->kind == TYPE_FUNCTION ||
            actual->kind == TYPE_CALLABLE)
            return MatchResult::Ok;
        return MatchResult::Mismatch;
    }
    if (expected->kind == TYPE_BUILTIN) {
        if (actual->kind == TYPE_BUILTIN)
            return MatchResult::Ok;
        if (actual->kind == TYPE_CALLABLE)
            return MatchResult::Unknown;
        return MatchResult::Mismatch;
    }
    /* Concrete handles satisfy capability types; the reverse is not true. */
    if (expected->kind == TYPE_SOCKET &&
        (actual->kind == TYPE_TCP_SOCKET || actual->kind == TYPE_TCP_LISTENER ||
         actual->kind == TYPE_UDP_SOCKET || actual->kind == TYPE_LISTENER))
        return MatchResult::Ok;
    if (expected->kind == TYPE_LISTENER &&
        actual->kind == TYPE_TCP_LISTENER)
        return MatchResult::Ok;
    if (expected->kind == TYPE_STREAM && actual->kind == TYPE_TCP_SOCKET)
        return MatchResult::Ok;
    if (expected->kind == TYPE_STREAM && actual->kind == TYPE_FILE)
        return MatchResult::Ok;
    if (expected->kind == TYPE_ENDPOINT &&
        actual->kind == TYPE_THREAD_ENDPOINT)
        return MatchResult::Ok;
    if (expected->kind == TYPE_JOB &&
        (actual->kind == TYPE_THREAD_FUTURE ||
         actual->kind == TYPE_WORKER_JOB))
        return MatchResult::Ok;
    if (expected->kind == TYPE_PROCESS_HANDLE &&
        actual->kind == TYPE_PROCESS)
        return MatchResult::Ok;
    if (expected->kind == TYPE_STREAM &&
        actual->kind == TYPE_PROCESS_PIPE)
        return MatchResult::Ok;
    if (expected->kind == TYPE_SOCKET && actual->kind == TYPE_LISTENER)
        return MatchResult::Ok;
    if ((expected->kind == TYPE_PAIR &&
         actual->kind == TYPE_TUPLE) ||
        (expected->kind == TYPE_TUPLE &&
         actual->kind == TYPE_PAIR)) {
        if (actual->args.size() != expected->args.size())
            return MatchResult::Mismatch;
        MatchResult result = MatchResult::Ok;
        for (std::size_t i = 0; i < expected->args.size(); ++i) {
            result = combine_result(
                result, match_type(actual->args[i], expected->args[i]));
            if (result == MatchResult::Mismatch)
                return result;
        }
        return result;
    }
    if (actual->kind == TYPE_REF && expected->kind == TYPE_WEAK) {
        /* A weak target may be initialized from a strong ref; runtime
         * converts the handle while keeping the target type. */
        const TypeNode *actual_inner = type_element(actual, 0);
        if ((!actual_inner || actual_inner->kind == TYPE_ANY) &&
            !actual->name.empty())
            actual_inner =
                type_named(actual->source.c_str(), actual->name.c_str());
        const TypeNode *expected_inner = type_element(expected, 0);
        if (actual_inner && expected_inner)
            return match_type(actual_inner, expected_inner);
        return MatchResult::Ok;
    }
    if (actual->kind == TYPE_REF && expected->kind == TYPE_REF &&
        !actual->args.empty() && !expected->args.empty()) {
        const TypeNode *actual_inner = type_element(actual, 0);
        const TypeNode *expected_inner = type_element(expected, 0);
        if (expected_inner && expected_inner->kind == TYPE_NAMED &&
            actual_inner && actual_inner->kind == TYPE_NAMED) {
            structtype_lookup_result expected_lookup;
            if (lookup_named_type(expected_inner, expected_lookup) &&
                expected_lookup.protocol) {
                structtype_lookup_result actual_lookup;
                if (!lookup_named_type(actual_inner, actual_lookup))
                    return MatchResult::Unknown;
                const type_def *actual_type =
                    actual_lookup.structure
                        ? static_cast<const type_def *>(actual_lookup.structure)
                        : static_cast<const type_def *>(
                              actual_lookup.enumeration);
                if (!actual_type)
                    return MatchResult::Unknown;
                return structtype_satisfies_protocol(actual_type,
                                                     expected_lookup.protocol)
                           ? MatchResult::Ok
                           : MatchResult::Mismatch;
            }
        }
    }
    if (expected->kind == TYPE_NAMED) {
        structtype_lookup_result expected_lookup;
        if (lookup_named_type(expected, expected_lookup) &&
            expected_lookup.protocol) {
            if (actual->kind == TYPE_NAMED &&
                structtype_named_types_equal(
                    actual->source.c_str(), actual->name.c_str(),
                    expected->source.c_str(), expected->name.c_str()))
                return MatchResult::Ok;
            /* Bindings are only consumed for builtin-kind protocols with
             * explicit arguments; skip filling them otherwise. */
            const bool want_bindings =
                expected_lookup.protocol->builtin_kind !=
                    PROTOCOL_BUILTIN_NONE &&
                !expected->args.empty();
            std::unordered_map<std::string, struct type_constraint> bindings;
            ProtocolMatch matched = match_protocol(
                actual, expected_lookup.protocol,
                want_bindings ? &bindings : nullptr);
            if (matched == ProtocolMatch::No)
                return MatchResult::Mismatch;
            if (matched == ProtocolMatch::Unknown)
                return MatchResult::Unknown;
            if (want_bindings) {
                if (expected->args.size() !=
                    expected_lookup.protocol->generic_params.size())
                    return MatchResult::Mismatch;
                MatchResult result = MatchResult::Ok;
                for (std::size_t i = 0; i < expected->args.size(); ++i) {
                    auto binding = bindings.find(
                        expected_lookup.protocol->generic_params[i]);
                    if (binding == bindings.end())
                        return MatchResult::Unknown;
                    const TypeNode *bound =
                        type_from_constraint(&binding->second);
                    result = combine_result(
                        result, match_type(bound, expected->args[i]));
                    if (result == MatchResult::Mismatch)
                        return result;
                }
                return result;
            }
            return MatchResult::Ok;
        }
    }
    if (actual->kind != expected->kind)
        return MatchResult::Mismatch;

    if (actual->kind == TYPE_NAMED) {
        /* Named types built from annotations may carry the importing file as
         * their source (selective imports).  Resolve both sides to their
         * declared definitions before comparing identities. */
        structtype_lookup_result actual_lookup;
        structtype_lookup_result expected_lookup_named;
        const bool actual_known = lookup_named_type(actual, actual_lookup);
        const bool expected_known =
            lookup_named_type(expected, expected_lookup_named);
        if (actual_known && expected_known &&
            actual_lookup.structure && expected_lookup_named.structure) {
            if (actual_lookup.structure != expected_lookup_named.structure)
                return MatchResult::Mismatch;
            /* A bare generic name is an erased wildcard, matching how
             * `list` / `dict` without arguments match any element type. */
            if (expected->args.empty())
                return MatchResult::Ok;
            if (actual->args.size() != expected->args.size())
                return MatchResult::Mismatch;
            MatchResult args_result = MatchResult::Ok;
            for (std::size_t i = 0; i < actual->args.size(); ++i) {
                args_result = combine_result(
                    args_result,
                    match_type(actual->args[i], expected->args[i]));
                if (args_result == MatchResult::Mismatch)
                    return args_result;
            }
            return args_result;
        }
        if (structtype_named_types_equal(actual->source.c_str(),
                                         actual->name.c_str(),
                                         expected->source.c_str(),
                                         expected->name.c_str())) {
            if (expected->args.empty())
                return MatchResult::Ok;
            if (actual->args.size() != expected->args.size())
                return MatchResult::Mismatch;
            MatchResult args_result = MatchResult::Ok;
            for (std::size_t i = 0; i < actual->args.size(); ++i) {
                args_result = combine_result(
                    args_result,
                    match_type(actual->args[i], expected->args[i]));
                if (args_result == MatchResult::Mismatch)
                    return args_result;
            }
            return args_result;
        }
        structtype_lookup_result expected_lookup;
        if (lookup_named_type(expected, expected_lookup) &&
            expected_lookup.protocol) {
            structtype_lookup_result actual_lookup;
            if (!lookup_named_type(actual, actual_lookup))
                return MatchResult::Unknown;
            const type_def *actual_type =
                actual_lookup.structure
                    ? static_cast<const type_def *>(actual_lookup.structure)
                    : static_cast<const type_def *>(actual_lookup.enumeration);
            if (!actual_type)
                return MatchResult::Unknown;
            if (structtype_satisfies_protocol(actual_type,
                                              expected_lookup.protocol))
                return MatchResult::Ok;
            return MatchResult::Mismatch;
        }
        /* An unresolved named type (an unknown annotation or an import source
         * not visible here) is uncertain: defer to runtime validation instead
         * of reporting a misleading same-name mismatch. */
        if (!actual_known || !expected_known)
            return MatchResult::Unknown;
        return MatchResult::Mismatch;
    }

    int arity = type_container_arity(expected->kind);
    if (arity > 0) {
        if (expected->args.empty())
            return MatchResult::Ok;
        if (actual->args.empty()) {
            MatchResult result = MatchResult::Ok;
            for (const TypeNode *arg : expected->args) {
                if (arg && arg->kind != TYPE_ANY)
                    result = combine_result(result, MatchResult::Unknown);
            }
            return result;
        }
        if (actual->args.size() != expected->args.size())
            return MatchResult::Mismatch;
        MatchResult result = MatchResult::Ok;
        for (std::size_t i = 0; i < expected->args.size(); ++i) {
            result = combine_result(
                result, match_type(actual->args[i], expected->args[i]));
            if (result == MatchResult::Mismatch)
                return result;
        }
        return result;
    }

    return MatchResult::Ok;
}

namespace {

const struct type_instance *stored_value_instance(
    const struct value_t *value) {
    if (!value)
        return nullptr;
    if (value->type == T_struct)
        return ((const struct struct_value_t *)value)->instance;
    if (value->type == T_enum)
        return ((const struct enum_value_t *)value)->instance;
    /* Ref and weak handles keep the instantiation after their target is
     * gone; it still identifies the type of the reference. */
    if (is_ref_like_value(value))
        return ref_value_instance(value);
    return nullptr;
}

/* Per-frame memo for type-variable substitution.  Frames are immutable once
 * pushed, so a resolved node stays valid for the frame's lifetime. */
struct resolution_memo {
    std::uint64_t frame_id = 0;
    std::unordered_map<const TypeNode *, const TypeNode *> entries;
};

thread_local std::vector<resolution_memo> g_resolution_memos;

std::unordered_map<const TypeNode *, const TypeNode *> *resolution_cache() {
    const std::size_t depth = type_env_depth();
    if (depth == 0)
        return nullptr;
    if (g_resolution_memos.size() != depth)
        g_resolution_memos.resize(depth);
    resolution_memo &memo = g_resolution_memos[depth - 1];
    const std::uint64_t id = type_env_frame_id();
    if (memo.frame_id != id) {
        memo.frame_id = id;
        memo.entries.clear();
    }
    return &memo.entries;
}

const TypeNode *resolve_type_node(const TypeNode *node);

const TypeNode *resolve_type_node_uncached(const TypeNode *node) {
    if (!node)
        return node;
    if (node->kind == TYPE_VAR ||
        (node->kind == TYPE_NAMED && !node->name.empty())) {
        std::shared_ptr<const struct type_constraint> bound =
            type_env_lookup(node->name.c_str());
        if (bound) {
            const TypeNode *resolved = type_from_constraint(bound.get());
            return node->nullable ? type_nullable(resolved) : resolved;
        }
        if (node->kind == TYPE_VAR)
            return node;
    }
    std::vector<const TypeNode *> args;
    args.reserve(node->args.size());
    bool changed = false;
    for (const TypeNode *arg : node->args) {
        const TypeNode *resolved = resolve_type_node(arg);
        changed = changed || resolved != arg;
        args.push_back(resolved);
    }
    const TypeNode *rest = resolve_type_node(node->rest);
    changed = changed || rest != node->rest;
    if (!changed)
        return node;
    return type_rebuild(node, args, rest);
}

/* Substitute the bindings of the current call frame into a static type
 * node.  Unbound variables stay as they are (erased semantics). */
const TypeNode *resolve_type_node(const TypeNode *node) {
    if (!node)
        return node;
    std::unordered_map<const TypeNode *, const TypeNode *> *cache =
        resolution_cache();
    if (!cache)
        return resolve_type_node_uncached(node);
    auto it = cache->find(node);
    if (it != cache->end())
        return it->second;
    const TypeNode *result = resolve_type_node_uncached(node);
    /* Bound the memo: one long-lived frame must not grow it forever. */
    if (cache->size() < 512)
        (*cache)[node] = result;
    return result;
}

/* Named member of a union / intersection detail that stands for the
 * instance's base definition. */
const TypeNode *detail_member_for(const TypeNode *node,
                                  const struct type_instance *instance) {
    if (!node || !instance || !instance->def)
        return nullptr;
    for (const TypeNode *member : node->args) {
        if (!member || member->kind != TYPE_NAMED)
            continue;
        structtype_lookup_result lookup;
        if (!lookup_named_type(member, lookup))
            continue;
        const type_def *def =
            lookup.structure
                ? static_cast<const type_def *>(lookup.structure)
                : static_cast<const type_def *>(lookup.enumeration);
        if (def == instance->def)
            return member;
    }
    return nullptr;
}

bool instance_arg_matches(const TypeNode *expected,
                          const struct type_constraint *actual) {
    if (!expected || expected->kind == TYPE_ANY ||
        expected->kind == TYPE_VAR)
        return true;
    const TypeNode *actual_node = type_from_constraint(actual);
    MatchResult result = match_type(actual_node, expected);
    if (result == MatchResult::Mismatch)
        return false;
    /* An explicit `any` argument is not a wildcard: it cannot narrow into
     * a concrete expected argument.  Erased values are handled by the
     * caller (no instance at all). */
    if (result == MatchResult::Unknown && actual_node &&
        actual_node->kind == TYPE_ANY)
        return false;
    return true;
}

/* Covariant compatibility of an instance's argument list with the type
 * arguments of an expected named type. */
bool instance_compatible(const TypeNode *expected,
                         const struct value_t *value) {
    const struct type_instance *instance = stored_value_instance(value);
    if (!instance || instance->args.empty())
        return true;
    if (!expected)
        return true;
    if (expected->kind == TYPE_UNION ||
        expected->kind == TYPE_INTERSECTION) {
        expected = detail_member_for(expected, instance);
        if (!expected)
            return true;
    }
    if (expected->kind != TYPE_NAMED || expected->args.empty())
        return true;
    /* Only the value's own base type compares its instance arguments; a
     * protocol target's arguments describe the protocol, not the instance. */
    structtype_lookup_result lookup;
    if (lookup_named_type(expected, lookup)) {
        const type_def *def =
            lookup.structure
                ? static_cast<const type_def *>(lookup.structure)
                : (lookup.enumeration
                       ? static_cast<const type_def *>(lookup.enumeration)
                       : nullptr);
        if (!def || def != instance->def)
            return true;
    }
    std::size_t count = expected->args.size() < instance->args.size()
                            ? expected->args.size()
                            : instance->args.size();
    for (std::size_t i = 0; i < count; ++i) {
        if (!instance_arg_matches(expected->args[i],
                                  instance->args[i].get()))
            return false;
    }
    return true;
}

bool detail_instance_matches(const void *detail,
                             const struct value_t *value) {
    if (!detail || !value)
        return true;
    return instance_compatible(
        resolve_type_node(static_cast<const TypeNode *>(detail)), value);
}

/* Full runtime match of a value against a static type node (no instance
 * comparison).  Mirrors the `is` matcher in the evaluator. */
bool node_matches_value(const TypeNode *type, const struct value_t *value) {
    if (!type)
        return true;
    if (type->kind == TYPE_UNION) {
        for (const TypeNode *member : type->args) {
            if (node_matches_value(member, value))
                return true;
        }
        return false;
    }
    if (type->kind == TYPE_INTERSECTION) {
        for (const TypeNode *member : type->args) {
            if (!node_matches_value(member, value))
                return false;
        }
        return true;
    }
    struct type_constraint constraint{};
    constraint.kind = type->kind;
    constraint.name = type->name.empty() ? nullptr : type->name.c_str();
    constraint.source =
        type->source.empty() ? nullptr : type->source.c_str();
    constraint.nullable = type->nullable;
    constraint.display = type->display.c_str();
    constraint.detail = type;
    return type_constraint_matches(&constraint, value, true);
}

bool type_var_store_check(const char *name, const struct value_t *value) {
    if (!name)
        return true;
    std::shared_ptr<const struct type_constraint> bound =
        type_env_lookup(name);
    if (!bound)
        return true;
    const TypeNode *resolved = type_from_constraint(bound.get());
    if (!node_matches_value(resolved, value)) {
        yyerror("type mismatch: %s is not %s", typename_of(value),
                type_display(resolved));
        return false;
    }
    if (!instance_compatible(resolved, value)) {
        yyerror("type argument mismatch: %s is not %s", typename_of(value),
                type_display(resolved));
        return false;
    }
    return true;
}

struct type_instance_installer {
    type_instance_installer() {
        set_type_detail_instance_matcher(&detail_instance_matches);
        set_type_var_store_checker(&type_var_store_check);
    }
} g_type_instance_installer;

/* ---- runtime generic constraint validation ---- */

/* Parse a declared constraint text, keeping generic parameter names as type
 * variables.  Interned TypeNodes make the result stable for the process, so
 * the parsed form is cached per (text, variable set). */
const TypeNode *parse_constraint_text(const std::string &text,
                                      const std::vector<std::string> &vars,
                                      const char *source) {
    static std::unordered_map<std::string, const TypeNode *> cache;
    std::string key = text;
    key += '\x1e';
    key += source ? source : "";
    for (const std::string &var : vars) {
        key += '\x1f';
        key += var;
    }
    auto found = cache.find(key);
    if (found != cache.end())
        return found->second;
    std::unordered_set<std::string> var_set(vars.begin(), vars.end());
    std::vector<struct type_constraint *> parsed;
    std::string error;
    const TypeNode *node = nullptr;
    if (parse_type_list_text(text, source, parsed, error, true, &var_set) &&
        !parsed.empty()) {
        node = type_from_constraint(parsed[0]);
    }
    for (struct type_constraint *item : parsed)
        free_type_constraint(item);
    cache[key] = node;
    return node;
}

enum class ConstraintMatch { Ok, Unknown, Mismatch };

/* Runtime `is`/type-constant matching: resolve the constraint's type
 * variables through the active environment first. */
const struct type_constraint *resolve_runtime_constraint_impl(
    const struct type_constraint *type, struct type_constraint &storage) {
    if (!type || type_env_depth() == 0)
        return type;
    const TypeNode *node = type_from_constraint(type);
    if (!node)
        return type;
    const TypeNode *resolved = resolve_type_node(node);
    if (resolved == node)
        return type;
    struct type_constraint *built = type_constraint_from_node(resolved);
    if (!built)
        return type;
    storage = *built;
    free_type_constraint(built);
    return &storage;
}

ConstraintMatch constraint_match(const TypeNode *actual,
                                 const TypeNode *declared) {
    if (!actual || !declared)
        return ConstraintMatch::Unknown;
    if (actual->kind == TYPE_ANY || declared->kind == TYPE_ANY)
        return ConstraintMatch::Ok;
    /* Unresolved type variable: the environment does not know it. */
    if (declared->kind == TYPE_VAR)
        return ConstraintMatch::Unknown;
    if (actual->kind == TYPE_UNION) {
        ConstraintMatch result = ConstraintMatch::Ok;
        for (const TypeNode *member : actual->args) {
            ConstraintMatch match = constraint_match(member, declared);
            if (match == ConstraintMatch::Mismatch)
                return ConstraintMatch::Mismatch;
            if (match == ConstraintMatch::Unknown)
                result = ConstraintMatch::Unknown;
        }
        return result;
    }
    /* Intersection constraint: every member must hold. */
    if (declared->kind == TYPE_INTERSECTION) {
        ConstraintMatch result = ConstraintMatch::Ok;
        for (const TypeNode *member : declared->args) {
            ConstraintMatch match = constraint_match(actual, member);
            if (match == ConstraintMatch::Mismatch)
                return ConstraintMatch::Mismatch;
            if (match == ConstraintMatch::Unknown)
                result = ConstraintMatch::Unknown;
        }
        return result;
    }
    /* Union constraint: one member suffices. */
    if (declared->kind == TYPE_UNION) {
        ConstraintMatch result = ConstraintMatch::Mismatch;
        for (const TypeNode *member : declared->args) {
            ConstraintMatch match = constraint_match(actual, member);
            if (match == ConstraintMatch::Ok)
                return ConstraintMatch::Ok;
            if (match == ConstraintMatch::Unknown)
                result = ConstraintMatch::Unknown;
        }
        return result;
    }
    /* User types are matched structurally against a protocol: the static
     * checker stays lenient for builtin-kind protocols, but at runtime the
     * registry knows whether the type really conforms. */
    if (declared->kind == TYPE_NAMED && actual->kind == TYPE_NAMED) {
        structtype_lookup_result declared_lookup;
        if (lookup_named_type(declared, declared_lookup) &&
            declared_lookup.protocol) {
            structtype_lookup_result actual_lookup;
            if (lookup_named_type(actual, actual_lookup)) {
                const type_def *actual_def =
                    actual_lookup.structure
                        ? static_cast<const type_def *>(
                              actual_lookup.structure)
                        : static_cast<const type_def *>(
                              actual_lookup.enumeration);
                if (actual_def)
                    return structtype_satisfies_protocol(
                               actual_def, declared_lookup.protocol)
                               ? ConstraintMatch::Ok
                               : ConstraintMatch::Mismatch;
            }
        }
    }
    switch (match_type(actual, declared)) {
        case MatchResult::Ok:
            return ConstraintMatch::Ok;
        case MatchResult::Mismatch:
            return ConstraintMatch::Mismatch;
        default:
            return ConstraintMatch::Unknown;
    }
}

bool check_type_arg_satisfies_constraint(
    const struct type_constraint *arg, const char *constraint_text,
    const std::vector<std::string> &type_vars, const char *source,
    std::string &error) {
    if (!arg || !constraint_text || !*constraint_text)
        return true;
    const TypeNode *declared =
        parse_constraint_text(constraint_text, type_vars, source);
    if (!declared)
        return true;
    const TypeNode *actual = type_from_constraint(arg);
    if (!actual)
        return true;
    /* Resolve type variables through the active environment.  Self-referential
     * constraints (T: Add[int, T]) see the binding being validated because
     * the frame is already pushed. */
    declared = resolve_type_node(declared);
    if (constraint_match(actual, declared) != ConstraintMatch::Mismatch)
        return true;
    error = std::string("type argument ") + type_display(actual) +
            " does not satisfy constraint " + type_display(declared);
    return false;
}

} // namespace

} // namespace detail

bool type_arg_satisfies_constraint(const struct type_constraint *arg,
                                   const char *constraint_text,
                                   const std::vector<std::string> &type_vars,
                                   const char *source, std::string &error) {
    return detail::check_type_arg_satisfies_constraint(
        arg, constraint_text, type_vars, source, error);
}

const struct type_constraint *resolve_runtime_constraint(
    const struct type_constraint *type, struct type_constraint &storage) {
    return detail::resolve_runtime_constraint_impl(type, storage);
}

std::shared_ptr<const struct type_constraint> resolve_runtime_type_arg(
    const std::shared_ptr<const struct type_constraint> &arg) {
    if (!arg)
        return arg;
    struct type_constraint storage{};
    const struct type_constraint *resolved =
        resolve_runtime_constraint(arg.get(), storage);
    if (!resolved || resolved == arg.get())
        return arg;
    return std::make_shared<const struct type_constraint>(*resolved);
}

std::vector<std::shared_ptr<const struct type_constraint>>
resolve_runtime_type_args(
    const std::vector<std::shared_ptr<const struct type_constraint>> &args) {
    std::vector<std::shared_ptr<const struct type_constraint>> out;
    out.reserve(args.size());
    bool changed = false;
    for (const std::shared_ptr<const struct type_constraint> &arg : args) {
        std::shared_ptr<const struct type_constraint> resolved =
            resolve_runtime_type_arg(arg);
        changed = changed || resolved != arg;
        out.push_back(std::move(resolved));
    }
    return changed ? out : args;
}

namespace {

/* The frame type environment lives in the value-runtime library, which must
 * not depend on the interpreter.  Install the constraint check here, where
 * both the type graph and the matcher are available. */
struct type_arg_constraint_installer {
    type_arg_constraint_installer() {
        set_type_arg_constraint_checker(&type_arg_satisfies_constraint);
        set_runtime_type_resolvers(&resolve_runtime_constraint,
                                   &resolve_runtime_type_args);
    }
} g_type_arg_constraint_installer;

} // namespace

} // namespace typecheck
} // namespace ski
