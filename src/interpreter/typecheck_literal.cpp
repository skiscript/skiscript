#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

/* True when a type has no wildcard or type-variable component, so it can be
 * recorded on a runtime instance without narrowing the value. */
static bool type_is_fully_known(const TypeNode *type) {
    if (!type)
        return false;
    if (type->kind == TYPE_ANY || type->kind == TYPE_VAR)
        return false;
    for (const TypeNode *arg : type->args) {
        if (!type_is_fully_known(arg))
            return false;
    }
    return true;
}

bool Checker::check_struct_literal(struct ast *expr, Env &env){
    const char *name = nullptr;
    const char *source = nullptr;
    struct struct_init *fields = nullptr;
    struct_def *def = nullptr;
    enum_def *edef = nullptr;
    struct variant_def *variant = nullptr;
    const char *variant_name = nullptr;
    bool has_type_args = false;
    struct generic_type_arg *type_args = nullptr;
    char *type_args_error = nullptr;
    qualified_literal_type qualified;

    if (expr->nodetype == 'y') {
        struct struct_lit_node *lit =
            (struct struct_lit_node *)expr;
        name = lit->name;
        source = lit->source;
        fields = lit->fields;
        has_type_args = lit->has_type_args;
        type_args = lit->type_args;
        type_args_error = lit->type_args_error;
        if (lit->qualified) {
            if (!resolve_qualified_literal_type(lit->source, lit->name,
                                                qualified)) {
                /* Local enums are registered during evaluation, after
                 * their function body is typechecked.  Fall back to the
                 * syntactic enum.variant split; static type metadata and
                 * the runtime resolver will validate it later. */
                name = qualified.enum_path.empty()
                           ? lit->name
                           : qualified.enum_path.c_str();
                variant_name = qualified.variant_name.empty()
                                   ? nullptr
                                   : qualified.variant_name.c_str();
            } else if (qualified.structure) {
                def = qualified.structure;
                name = def->name.c_str();
                source = def->source.c_str();
            } else {
                edef = qualified.enumeration;
                name = edef->name.c_str();
                source = edef->source.c_str();
                variant_name = qualified.variant_name.c_str();
                if (qualified.variant_index >= 0 &&
                    (size_t)qualified.variant_index <
                        edef->variants.size())
                    variant = &edef->variants[
                        (size_t)qualified.variant_index];
            }
        } else {
            def = structtype_find_struct(source, name);
        }
    } else if (expr->nodetype == '?') {
        struct enum_lit_node *lit = (struct enum_lit_node *)expr;
        name = lit->name;
        source = lit->source;
        fields = lit->fields;
        variant_name = lit->variant;
        has_type_args = lit->has_type_args;
        type_args = lit->type_args;
        type_args_error = lit->type_args_error;
        edef = structtype_find_enum(source, name);
        if (edef && lit->variant) {
            auto it = edef->variant_index.find(lit->variant);
            if (it != edef->variant_index.end())
                variant = &edef->variants[(size_t)it->second];
        }
    }

    const TypeNode *literal_type = type_named(source, name);
    StaticTypeInfo *info = find_static_info(literal_type);
    ConstTypeMap *static_fields = NULL;
    const std::vector<std::string> *generic_params = NULL;
    const std::vector<const TypeNode *> *generic_defaults = NULL;
    if (info) {
        if (info->is_enum && variant_name) {
            auto it = info->variants.find(variant_name);
            if (it != info->variants.end())
                static_fields = &it->second;
        } else if (!info->is_enum) {
            static_fields = &info->fields;
        }
        if (!info->generic_params.empty()) {
            generic_params = &info->generic_params;
            generic_defaults = &info->generic_defaults;
        }
    }
    if (!static_fields || !generic_params) {
        auto meta = g_generic_type_meta.find(
            static_type_key(source, name));
        if (meta != g_generic_type_meta.end()) {
            if (!static_fields) {
                if (variant_name) {
                    auto variant_fields =
                        meta->second.variants.find(variant_name);
                    if (variant_fields != meta->second.variants.end())
                        static_fields = &variant_fields->second;
                } else if (!meta->second.fields.empty()) {
                    static_fields = &meta->second.fields;
                }
            }
            if (!meta->second.params.empty()) {
                generic_params = &meta->second.params;
                generic_defaults = &meta->second.defaults;
            }
        }
    }

    const bool generic_literal =
        generic_params && !generic_params->empty();
    TypeBindings bindings;
    std::vector<const TypeNode *> explicit_args;
    bool explicit_bindings = false;
    if (has_type_args) {
        if (!generic_params) {
            std::string message =
                std::string("type ") + (name ? name : "invalid") +
                " does not accept type arguments";
            report_error(expr->line, expr->column, message.c_str());
            return false;
        }
        if (type_args_error) {
            report_error(expr->line, expr->column, type_args_error);
            return false;
        }
        std::vector<struct type_constraint *> constraints =
            generic_type_arg_constraints(type_args);
        if (constraints.size() != generic_params->size()) {
            std::string message =
                std::string("type ") + (name ? name : "invalid") +
                " expects " + std::to_string(generic_params->size()) +
                " type argument(s), got " +
                std::to_string(constraints.size());
            report_error(expr->line, expr->column, message.c_str());
            return false;
        }
        for (std::size_t i = 0; i < constraints.size(); ++i) {
            const TypeNode *arg = type_from_constraint(constraints[i]);
            if (!check_type_argument_is_type(arg, expr->line,
                                             expr->column))
                return false;
            explicit_args.push_back(arg);
            bindings[(*generic_params)[i]] = arg;
        }
        explicit_bindings = true;
    }
    auto check_initializer = [&](struct ast *value,
                                 const TypeNode *expected) -> bool {
        if (!value)
            return true;
        if (!expected) {
            infer(value, env);
            return true;
        }
        const TypeNode *actual = infer(value, env);
        if (generic_literal && !explicit_bindings &&
            type_contains_vars(expected)) {
            if (!bind_type(actual, expected, bindings)) {
                char message[512];
                std::snprintf(
                    message, sizeof(message), "expected %s, got %s",
                    type_display(instantiate_type(expected, bindings)),
                    type_display(actual));
                report_error(value->line, value->column, message);
                return false;
            }
            expected = instantiate_type(expected, bindings);
        } else if (explicit_bindings && type_contains_vars(expected)) {
            expected = instantiate_type(expected, bindings);
        }
        if (explicit_bindings)
            return warn_or_error(actual, expected, value->line,
                                 value->column, false, true, true);
        return check_coerced_expr(value, expected, env,
                                  needs_static_check(expected));
    };

    for (struct struct_init *init = fields; init; init = init->next) {
        if (!init->name) {
            if (init->value)
                infer(init->value, env);
            continue;
        }
        const struct type_constraint *field_type = nullptr;
        if (def) {
            auto it = def->field_index.find(init->name);
            if (it != def->field_index.end())
                field_type =
                    &def->fields[(size_t)it->second].type;
        } else if (variant) {
            auto it = variant->field_index.find(init->name);
            if (it != variant->field_index.end())
                field_type =
                    &variant->fields[(size_t)it->second].type;
        }
        if (field_type) {
            if (!check_initializer(
                    init->value, type_from_constraint(field_type)))
                return false;
            continue;
        }
        if (static_fields) {
            auto it = static_fields->find(init->name);
            if (it != static_fields->end()) {
                if (!check_initializer(init->value, it->second))
                    return false;
                continue;
            }
        }
        if (init->value)
            infer(init->value, env);
    }

    if (generic_literal) {
        std::vector<const TypeNode *> args;
        if (explicit_bindings) {
            args = explicit_args;
        } else {
            for (std::size_t i = 0; i < generic_params->size(); ++i) {
                const std::string &param = (*generic_params)[i];
                auto it = bindings.find(param);
                if (it != bindings.end()) {
                    args.push_back(it->second);
                } else if (generic_defaults &&
                           i < generic_defaults->size() &&
                           (*generic_defaults)[i]) {
                    args.push_back((*generic_defaults)[i]);
                } else {
                    args.push_back(type_any());
                }
            }
        }
        if (!check_generic_type_arguments(literal_type, args,
                                          expr->line, expr->column))
            return false;
        generic_literal_args[expr] = args;
        /* Record inferred arguments on the node so both construction
         * backends can attach the interned instance at runtime.  Arguments
         * that are not fully known are kept as `any`: the runtime treats
         * them as wildcards, so the known arguments still describe the
         * value without rejecting anything the erased form accepted. */
        if (!has_type_args) {
            struct generic_type_arg *inferred = nullptr;
            struct generic_type_arg **tail = &inferred;
            for (const TypeNode *arg : args) {
                *tail = newgenerictypearg(type_constraint_from_node(
                    type_is_fully_known(arg) ? arg : type_any()));
                tail = &(*tail)->next;
            }
            /* The latest check wins: an unknown argument clears any earlier
             * narrower instance instead of keeping a stale one. */
            if (expr->nodetype == 'y') {
                struct struct_lit_node *lit = (struct struct_lit_node *)expr;
                freegenerictypeargs(lit->inferred_type_args);
                lit->inferred_type_args = inferred;
            } else if (expr->nodetype == '?') {
                struct enum_lit_node *lit = (struct enum_lit_node *)expr;
                freegenerictypeargs(lit->inferred_type_args);
                lit->inferred_type_args = inferred;
            } else {
                freegenerictypeargs(inferred);
            }
        }
    }
    return true;
}

bool Checker::check_type_contracts(const TypeNode *type, int line, int column){
    if (!type)
        return true;

    bool ok = true;
    if (type->kind == TYPE_NAMED && !type->args.empty()) {
        std::string key =
            static_type_key(type->source.c_str(), type->name.c_str());
        const std::vector<std::string> *params = NULL;
        auto it = static_types.find(key);
        if (it != static_types.end())
            params = &it->second.generic_params;
        else {
            auto meta = g_generic_type_meta.find(key);
            if (meta != g_generic_type_meta.end())
                params = &meta->second.params;
        }
        if (params) {
            if (params->empty()) {
                std::string message =
                    std::string("type ") + type->name +
                    " does not accept type arguments";
                report_error(line, column, message.c_str());
                ok = false;
            } else if (type->args.size() != params->size()) {
                std::string message =
                    std::string("type ") + type->name + " expects " +
                    std::to_string(params->size()) +
                    " type argument(s), got " +
                    std::to_string(type->args.size());
                report_error(line, column, message.c_str());
                ok = false;
            } else {
                ok = check_generic_type_arguments(
                         type, type->args, line, column) &&
                     ok;
            }
        }
    }
    if (type->kind == TYPE_DICT && !type->args.empty()) {
        const TypeNode *key = type->args[0];
        if (key_contract(key) == KeyContract::No) {
            std::string message =
                std::string("dict key type ") + type_display(key) +
                " is not hashable; remove mutable fields or implement "
                "std.dict_key.DictHashable";
            report_error(line, column, message.c_str());
            ok = false;
        }
    } else if (type->kind == TYPE_SET && !type->args.empty()) {
        const TypeNode *element = type->args[0];
        if (key_contract(element) == KeyContract::No) {
            std::string message =
                std::string("set element type ") + type_display(element) +
                " is not hashable; remove mutable fields or implement "
                "std.dict_key.DictHashable";
            report_error(line, column, message.c_str());
            ok = false;
        }
    }

    for (const TypeNode *arg : type->args) {
        if (!check_type_contracts(arg, line, column))
            ok = false;
    }
    return ok;
}


} // namespace detail
} // namespace typecheck
} // namespace ski
