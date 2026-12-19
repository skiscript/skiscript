#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

bool Checker::lookup_type_node(const TypeNode *type, structtype_lookup_result &out){
    return lookup_named_type(type, out);
}

std::string Checker::static_type_key(const char *source, const char *name){
    return detail::generic_defaults_key(source, name);
}

StaticTypeInfo *Checker::find_static_info(const TypeNode *type){
    return ::ski::typecheck::find_static_info(static_types, type);
}

const TypeNode *Checker::static_field_type(const TypeNode *type, const char *field){
    return ::ski::typecheck::static_field_type(static_types, type, field);
}

bool Checker::type_is_protocol_name(const TypeNode *type){
    if (!type || type->kind != TYPE_NAMED)
        return false;
    structtype_lookup_result lookup;
    return lookup_named_type(type, lookup) && lookup.protocol;
}

bool Checker::check_type_argument_is_type(const TypeNode *arg, int line, int column){
    if (!type_is_protocol_name(arg))
        return true;
    std::string message =
        std::string("proto ") + type_display(arg) +
        " cannot be used as a type argument";
    report_error(line, column, message.c_str());
    return false;
}

struct funcdef *Checker::static_method(const TypeNode *type, const char *name){
    StaticTypeInfo *info = find_static_info(type);
    if (!info)
        return NULL;
    auto it = info->methods.find(name ? name : "");
    if (it == info->methods.end())
        return NULL;
    struct funcdef *method = it->second;
    if (method && method->name && std::strcmp(method->name, "new") == 0)
        return NULL;
    return method;
}

const TypeNode *Checker::method_value_type(const TypeNode *base_type, const char *name){
    if (!name)
        return NULL;
    if (const TypeNode *native = native_handle_field_type(base_type, name))
        return native;
    if (base_type && base_type->kind == TYPE_TASK) {
        const TypeNode *element = type_element(base_type, 0);
        const TypeNode *result_type = type_container(
            TYPE_RESULT, {element, type_builtin(TYPE_ERROR)});
        if (std::strcmp(name, "wait") == 0)
            return make_function_type(TYPE_CALLABLE,
                                      {type_builtin(TYPE_INT), element},
                                      1);
        if (std::strcmp(name, "try_wait") == 0)
            return make_function_type(
                TYPE_CALLABLE, {type_builtin(TYPE_INT), result_type}, 1);
        if (std::strcmp(name, "detach") == 0)
            return make_function_type(TYPE_CALLABLE, {base_type});
        if (std::strcmp(name, "detached") == 0 ||
            std::strcmp(name, "done") == 0 ||
            std::strcmp(name, "cancel") == 0)
            return make_function_type(TYPE_CALLABLE,
                                      {type_builtin(TYPE_BOOL)});
        if (std::strcmp(name, "catch") == 0)
            return make_function_type(
                TYPE_CALLABLE,
                {type_container(TYPE_TASK, {result_type})});
        return NULL;
    }
    base_type = unwrap_ref_type(base_type);
    if (base_type && base_type->kind == TYPE_UNION) {
        return map_union(
            base_type,
            [&](const TypeNode *member) -> const TypeNode * {
                if (!member || member->kind == TYPE_NULL)
                    return nullptr;
                const TypeNode *found = method_value_type(member, name);
                /* A union member without the method keeps the whole result
                 * open instead of silently narrowing to another member. */
                return found ? found : type_any();
            });
    }
    if (base_type && base_type->kind == TYPE_VAR) {
        if (const GenericConstraintMeta *constraint =
                generic_var_constraint(base_type->name))
            return method_from_generic_constraint(*constraint, name);
        return NULL;
    }
    if (base_type && base_type->kind == TYPE_INTERSECTION) {
        for (const TypeNode *member : base_type->args) {
            const TypeNode *found = method_value_type(member, name);
            if (found)
                return found;
        }
        return NULL;
    }
    if (!base_type || base_type->kind != TYPE_NAMED)
        return NULL;

    structtype_lookup_result lookup;
    if (lookup_type_node(base_type, lookup)) {
        const type_def *def =
            lookup.structure
                ? static_cast<const type_def *>(lookup.structure)
                : static_cast<const type_def *>(lookup.enumeration);
        if (def) {
            std::shared_ptr<function_def> method =
                structtype_method(def, name);
            if (method && method->code &&
                !structtype_is_constructor(method.get())) {
                FunctionSig sig =
                    method_signature_from_code(method->code.get());
                adjust_generator_result(sig, NULL, method->code.get());
                TypeBindings bindings;
                if (generic_bindings_for(base_type, bindings)) {
                    for (const TypeNode *&param : sig.params)
                        param = instantiate_type(param, bindings);
                    if (sig.result)
                        sig.result =
                            instantiate_type(sig.result, bindings);
                    if (sig.generator_send)
                        sig.generator_send = instantiate_type(
                            sig.generator_send, bindings);
                    if (sig.rest)
                        sig.rest = instantiate_type(sig.rest, bindings);
                }
                return function_type_from_sig(sig);
            }
        }
        if (lookup.protocol) {
            for (const method_sig &sig : lookup.protocol->methods) {
                if (sig.name != name)
                    continue;
                FunctionSig function_sig;
                for (size_t i = 1; i < sig.params.size(); ++i)
                    function_sig.params.push_back(
                        type_from_constraint(&sig.params[i]));
                function_sig.result =
                    sig.return_type
                        ? type_from_constraint(sig.return_type.get())
                        : type_any();
                return function_type_from_sig(function_sig);
            }
        }
    }

    struct funcdef *method = static_method(base_type, name);
    if (method) {
        FunctionSig sig = method_signature_from_def(method);
        adjust_generator_result(sig, method, NULL);
        return function_type_from_sig(sig);
    }
    return NULL;
}

const TypeNode *Checker::field_type(const TypeNode *base_type, const struct ast *field_node, Env &env){
    (void)env;
    base_type = unwrap_ref_type(base_type);
    const struct ast *right = field_node->r;
    if (!right || right->nodetype != 'V')
        return type_any();
    const struct value_t *value = ((const struct val *)right)->val;
    if (!value || value->type != T_string)
        return type_any();
    const char *field =
        ((const struct string_value_t *)value)->value;
    if (base_type && base_type->kind == TYPE_UNION) {
        /* A nullable or union base keeps the members that can have the
         * field; null is the error path and does not widen the result. */
        const TypeNode *joined = map_union(
            base_type,
            [&](const TypeNode *member) -> const TypeNode * {
                if (!member || member->kind == TYPE_NULL)
                    return nullptr;
                return field_type(member, field_node, env);
            });
        return joined ? joined : type_any();
    }
    if (base_type && base_type->kind == TYPE_INTERSECTION) {
        for (const TypeNode *member : base_type->args) {
            const TypeNode *found = field_type(member, field_node, env);
            if (found && found->kind != TYPE_ANY)
                return found;
        }
        return type_any();
    }
    if (const TypeNode *native =
            native_handle_field_type(base_type, field))
        return native;
    if (!base_type || base_type->kind != TYPE_NAMED)
        return type_any();
    /* Static metadata keeps generic field types (Holder[T].value: T); the
     * runtime struct definition may have erased them to any. */
    if (const TypeNode *known = static_field_type(base_type, field)) {
        if (known->kind != TYPE_ANY)
            return known;
    }
    structtype_lookup_result lookup;
    if (!lookup_type_node(base_type, lookup) || !lookup.structure)
        return static_field_type(base_type, field);
    struct_def *def = lookup.structure;
    auto it = def->field_index.find(field);
    if (it == def->field_index.end())
        return static_field_type(base_type, field);
    return type_from_constraint(&def->fields[(size_t)it->second].type);
}


} // namespace detail
} // namespace typecheck
} // namespace ski
