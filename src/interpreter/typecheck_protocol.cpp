#include "typecheck_types.h"

#include "static_type.h"
#include "structtype.h"

#include <string>
#include <unordered_map>

namespace ski {
namespace typecheck {
namespace detail {

namespace {

struct type_constraint constraint_from_static_type(const TypeNode *type) {
    struct type_constraint result;
    result.kind = type ? type->kind : TYPE_ANY;
    result.name = (type && !type->name.empty()) ? type->name.c_str() : NULL;
    result.source =
        (type && !type->source.empty()) ? type->source.c_str() : NULL;
    result.nullable = type ? type->nullable : false;
    result.arity = (type && (type->kind == TYPE_PAIR ||
                             type->kind == TYPE_TUPLE))
                       ? static_cast<int>(type->args.size())
                       : 0;
    result.display = NULL;
    result.detail = type;
    return result;
}

using TypeBindingMap =
    std::unordered_map<std::string, struct type_constraint>;

/* Union members each satisfy a generic protocol with their own binding; the
 * union's binding is the minimal join of those member bindings.  Keys carried
 * by only some members are dropped so callers treat them as unresolved. */
void merge_protocol_bindings(TypeBindingMap &merged, bool &first,
                             const TypeBindingMap &next) {
    if (first) {
        merged = next;
        first = false;
        return;
    }
    for (auto it = merged.begin(); it != merged.end();) {
        auto found = next.find(it->first);
        if (found == next.end()) {
            it = merged.erase(it);
            continue;
        }
        const TypeNode *left = type_from_constraint(&it->second);
        const TypeNode *right = type_from_constraint(&found->second);
        const TypeNode *joined = minimize_union(join_types(left, right));
        it->second = constraint_from_static_type(joined);
        ++it;
    }
}

void bind_protocol_param(
    std::unordered_map<std::string, struct type_constraint> *bindings,
    const struct protocol_def *protocol, std::size_t index,
    const TypeNode *type) {
    if (!bindings || !protocol || index >= protocol->generic_params.size())
        return;
    (*bindings)[protocol->generic_params[index]] =
        constraint_from_static_type(type);
}

/* Protocol parameters implied by builtin conformance (for example int's
 * op_pow takes a number and yields a number). */
void bind_builtin_protocol_params(
    const TypeNode *actual, const struct protocol_def *protocol,
    std::unordered_map<std::string, struct type_constraint> *bindings) {
    if (!bindings || !actual || !protocol)
        return;
    const TypeNode *first = type_any();
    const TypeNode *second = type_any();
    const std::string &name = protocol->name;
    if (name == "Indexable" || name == "MutableIndexable") {
        const TypeNode *key = type_any();
        const TypeNode *value = type_any();
        switch (actual->kind) {
            case TYPE_LIST:
            case TYPE_DEQUE:
            case TYPE_HEAP:
                key = type_builtin(TYPE_INT);
                value = actual->args.empty() ? type_any() : actual->args[0];
                break;
            case TYPE_DICT:
                key = actual->args.empty() ? type_any() : actual->args[0];
                value = actual->args.size() > 1 ? actual->args[1]
                                               : type_any();
                break;
            case TYPE_STRING:
                key = type_builtin(TYPE_INT);
                value = type_builtin(TYPE_CHAR);
                break;
            case TYPE_BYTES:
                key = type_builtin(TYPE_INT);
                value = type_builtin(TYPE_BYTE);
                break;
            default:
                break;
        }
        if (name == "MutableIndexable") {
            bind_protocol_param(bindings, protocol, 0, actual);
            bind_protocol_param(bindings, protocol, 1, key);
            bind_protocol_param(bindings, protocol, 2, value);
        } else {
            bind_protocol_param(bindings, protocol, 0, key);
            bind_protocol_param(bindings, protocol, 1, value);
        }
        return;
    }
    if (actual->kind == TYPE_STRING || actual->kind == TYPE_CHAR) {
        first = actual;
        second = actual;
    } else {
        first = actual;
        second = type_builtin(TYPE_NUMBER);
    }
    bind_protocol_param(bindings, protocol, 0, first);
    bind_protocol_param(bindings, protocol, 1, second);
}

/* Pure hash capability for a static type: key-compatible types plus
 * function-like values (identity hash). */
static bool type_is_hashable(const TypeNode *type) {
    if (!type)
        return false;
    if (type->kind == TYPE_FUNCTION || type->kind == TYPE_BUILTIN ||
        type->kind == TYPE_CALLABLE)
        return true;
    return key_contract(type) != KeyContract::No;
}

ProtocolMatch iterable_protocol_match(
    const TypeNode *actual, const struct protocol_def *protocol,
    std::unordered_map<std::string, struct type_constraint> *bindings) {
    if (!actual)
        return ProtocolMatch::No;
    if (actual->kind == TYPE_ANY || actual->kind == TYPE_VAR)
        return ProtocolMatch::Unknown;
    if (actual->kind == TYPE_UNION) {
        bool unknown = false;
        TypeBindingMap merged;
        bool first = true;
        for (const TypeNode *member : actual->args) {
            TypeBindingMap local;
            ProtocolMatch item = iterable_protocol_match(
                member, protocol, bindings ? &local : nullptr);
            if (item == ProtocolMatch::No)
                return ProtocolMatch::No;
            if (item == ProtocolMatch::Unknown) {
                unknown = true;
                continue;
            }
            if (bindings)
                merge_protocol_bindings(merged, first, local);
        }
        if (unknown)
            return ProtocolMatch::Unknown;
        if (bindings && !first)
            *bindings = std::move(merged);
        return ProtocolMatch::Yes;
    }
    switch (actual->kind) {
        case TYPE_LIST:
        case TYPE_SET:
        case TYPE_DEQUE:
        case TYPE_HEAP:
        case TYPE_GENERATOR:
            bind_protocol_param(bindings, protocol, 0,
                                !actual->args.empty() ? actual->args[0]
                                                      : type_any());
            return ProtocolMatch::Yes;

        case TYPE_DICT: {
            const TypeNode *key =
                !actual->args.empty() ? actual->args[0] : type_any();
            const TypeNode *value =
                actual->args.size() > 1 ? actual->args[1] : type_any();
            bind_protocol_param(bindings, protocol, 0,
                                type_container(TYPE_PAIR, {key, value}));
            return ProtocolMatch::Yes;
        }

        case TYPE_STRING:
            bind_protocol_param(bindings, protocol, 0,
                                type_builtin(TYPE_CHAR));
            return ProtocolMatch::Yes;

        case TYPE_BYTES:
            bind_protocol_param(bindings, protocol, 0,
                                type_builtin(TYPE_BYTE));
            return ProtocolMatch::Yes;

        case TYPE_PAIR:
        case TYPE_TUPLE:
            bind_protocol_param(bindings, protocol, 0, type_any());
            return ProtocolMatch::Yes;

        case TYPE_INTERSECTION: {
            bool unknown = false;
            for (const TypeNode *member : actual->args) {
                ProtocolMatch item =
                    iterable_protocol_match(member, protocol, nullptr);
                if (item == ProtocolMatch::Yes)
                    return iterable_protocol_match(member, protocol,
                                                   bindings);
                if (item == ProtocolMatch::Unknown)
                    unknown = true;
            }
            return unknown ? ProtocolMatch::Unknown : ProtocolMatch::No;
        }

        case TYPE_REF:
            return iterable_protocol_match(type_element(actual, 0),
                                           protocol, bindings);

        default:
            break;
    }

    if (actual->kind != TYPE_NAMED)
        return ProtocolMatch::No;
    structtype_lookup_result lookup;
    if (!lookup_named_type(actual, lookup))
        return ProtocolMatch::Unknown;
    if (lookup.kind == STRUCTTYPE_LOOKUP_PROTOCOL)
        return ProtocolMatch::Unknown;
    const type_def *def =
        lookup.kind == STRUCTTYPE_LOOKUP_STRUCT
            ? static_cast<const type_def *>(lookup.structure)
            : static_cast<const type_def *>(lookup.enumeration);
    if (!def)
        return ProtocolMatch::Unknown;
    std::shared_ptr<function_def> method = structtype_method(def, "iter");
    if (!method || !method->code || method->code->nparams != 1)
        return ProtocolMatch::No;
    if (!method->code->ret_type)
        return ProtocolMatch::Unknown;
    const TypeNode *result =
        type_from_constraint(method->code->ret_type.get());
    if (!result || result->kind != TYPE_GENERATOR || result->args.empty())
        return ProtocolMatch::No;
    if (bindings) {
        const TypeNode *element = result->args[0];
        if (!actual->args.empty() && !def->generic_params.empty() &&
            actual->args.size() == def->generic_params.size()) {
            TypeBindings type_bindings;
            for (std::size_t i = 0; i < def->generic_params.size(); ++i)
                type_bindings[def->generic_params[i]] = actual->args[i];
            element = instantiate_type(element, type_bindings);
        }
        bind_protocol_param(bindings, protocol, 0, element);
    }
    return ProtocolMatch::Yes;
}

} // namespace

ProtocolMatch match_protocol(
    const TypeNode *actual, const struct protocol_def *protocol,
    std::unordered_map<std::string, struct type_constraint> *bindings) {
    if (!actual || !protocol)
        return ProtocolMatch::No;
    if (actual->kind == TYPE_ANY || actual->kind == TYPE_VAR)
        return ProtocolMatch::Unknown;
    if (actual->kind == TYPE_UNION) {
        bool unknown = false;
        TypeBindingMap merged;
        bool first = true;
        for (const TypeNode *member : actual->args) {
            TypeBindingMap local;
            ProtocolMatch item = match_protocol(
                member, protocol, bindings ? &local : nullptr);
            if (item == ProtocolMatch::No)
                return ProtocolMatch::No;
            if (item == ProtocolMatch::Unknown) {
                unknown = true;
                continue;
            }
            if (bindings)
                merge_protocol_bindings(merged, first, local);
        }
        if (unknown)
            return ProtocolMatch::Unknown;
        if (bindings && !first)
            *bindings = std::move(merged);
        return ProtocolMatch::Yes;
    }

    switch (protocol->builtin_kind) {
        case PROTOCOL_BUILTIN_HASHABLE: {
            const TypeNode *checked = actual;
            if (checked->kind == TYPE_REF)
                checked = type_element(checked, 0);
            return type_is_hashable(checked) ? ProtocolMatch::Yes
                                             : ProtocolMatch::No;
        }
        case PROTOCOL_BUILTIN_KEYABLE: {
            const TypeNode *checked = actual;
            if (checked->kind == TYPE_REF)
                checked = type_element(checked, 0);
            return key_contract(checked) == KeyContract::No
                       ? ProtocolMatch::No
                       : ProtocolMatch::Yes;
        }
        case PROTOCOL_BUILTIN_ITERABLE:
            return iterable_protocol_match(actual, protocol, bindings);
        case PROTOCOL_BUILTIN_CALLABLE:
            if (actual->kind == TYPE_REF) {
                const TypeNode *inner = type_element(actual, 0);
                return inner ? match_protocol(inner, protocol, bindings)
                             : ProtocolMatch::Unknown;
            }
            switch (actual->kind) {
                case TYPE_FUNCTION:
                case TYPE_BUILTIN:
                case TYPE_CALLABLE:
                    return ProtocolMatch::Yes;
                default:
                    return ProtocolMatch::No;
            }
        case PROTOCOL_BUILTIN_RPC_CLIENT:
        case PROTOCOL_BUILTIN_RPC_JOB:
        case PROTOCOL_BUILTIN_RPC_SERVER:
            break;
        case PROTOCOL_BUILTIN_LOCKABLE:
        case PROTOCOL_BUILTIN_NONE:
            break;
    }

    /* Builtin conformance for operator protocols: it only affects type
     * checking; the runtime keeps its kind-based fast paths. */
    if (protocol->package == "std.ops" &&
        builtin_protocol_accepts_kind(protocol->name.c_str(),
                                      actual->kind)) {
        bind_builtin_protocol_params(actual, protocol, bindings);
        return ProtocolMatch::Yes;
    }

    if (actual->kind == TYPE_REF || actual->kind == TYPE_WEAK) {
        const TypeNode *inner = type_element(actual, 0);
        return inner ? match_protocol(inner, protocol, bindings)
                     : ProtocolMatch::Unknown;
    }
    if (actual->kind == TYPE_INTERSECTION) {
        bool unknown = false;
        for (const TypeNode *member : actual->args) {
            TypeBindingMap local;
            ProtocolMatch item = match_protocol(
                member, protocol, bindings ? &local : nullptr);
            if (item == ProtocolMatch::Yes) {
                if (bindings)
                    *bindings = std::move(local);
                return ProtocolMatch::Yes;
            }
            if (item == ProtocolMatch::Unknown)
                unknown = true;
        }
        return unknown ? ProtocolMatch::Unknown : ProtocolMatch::No;
    }
    if (actual->kind != TYPE_NAMED)
        return ProtocolMatch::No;
    structtype_lookup_result lookup;
    if (!lookup_named_type(actual, lookup))
        return ProtocolMatch::Unknown;
    if (lookup.kind == STRUCTTYPE_LOOKUP_PROTOCOL)
        return ProtocolMatch::Unknown;
    const type_def *def =
        lookup.kind == STRUCTTYPE_LOOKUP_STRUCT
            ? static_cast<const type_def *>(lookup.structure)
            : static_cast<const type_def *>(lookup.enumeration);
    if (!def)
        return ProtocolMatch::Unknown;
    std::unordered_map<std::string, struct type_constraint> local;
    if (!structtype_satisfies_protocol(def, protocol, &local))
        return ProtocolMatch::No;
    if (bindings)
        *bindings = std::move(local);
    return ProtocolMatch::Yes;
}

} // namespace detail
} // namespace typecheck
} // namespace ski
