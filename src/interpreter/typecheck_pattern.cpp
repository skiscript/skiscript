#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

void Checker::bind_pattern_types(const struct ast *node, const TypeNode *value, Env &env, bool fixed, bool allow_unproven_tuple){
    if (!node)
        return;
    const struct pattern_node *pattern =
        (const struct pattern_node *)node;
    switch (pattern->nodetype) {
        case NODE_PATTERN_BINDING:
        case NODE_PATTERN_REST:
            if (pattern->name && *pattern->name &&
                std::strcmp(pattern->name, "_") != 0)
                env.define(pattern->name, value ? value : type_any(),
                           fixed);
            return;
        case NODE_PATTERN_AS: {
            if (pattern->items)
                bind_pattern_types(pattern->items, value, env, fixed,
                                   allow_unproven_tuple);
            if (pattern->name && *pattern->name &&
                std::strcmp(pattern->name, "_") != 0) {
                const struct pattern_node *inner =
                    (const struct pattern_node *)pattern->items;
                if (inner &&
                    inner->nodetype == NODE_PATTERN_TYPE) {
                    const TypeNode *type =
                        type_from_constraint(inner->type);
                    if (value &&
                        match_type(value, type) !=
                            MatchResult::Mismatch)
                        type = value;
                    env.define(pattern->name, type, true);
                } else {
                    env.define(pattern->name,
                               value ? value : type_any(), fixed);
                }
            }
            return;
        }
        case NODE_PATTERN_TUPLE: {
            std::size_t arity = 0;
            for (const struct pattern_node *item =
                     (const struct pattern_node *)pattern->items;
                 item; item = (const struct pattern_node *)item->next)
                ++arity;
            /*
             * A nullable pair/tuple (union[T, null]) still has a unique
             * tuple shape.  A union with another non-null member is not
             * proven at this point and stays rejected.
             */
            const TypeNode *tuple_value = value;
            if (tuple_value && tuple_value->kind == TYPE_UNION) {
                const TypeNode *found = nullptr;
                bool ambiguous = false;
                for (const TypeNode *member : tuple_value->args) {
                    if (!member || member->kind == TYPE_NULL)
                        continue;
                    if (member->kind == TYPE_PAIR ||
                        member->kind == TYPE_TUPLE) {
                        if (found) {
                            ambiguous = true;
                            break;
                        }
                        found = member;
                    } else {
                        ambiguous = true;
                        break;
                    }
                }
                tuple_value = ambiguous ? nullptr : found;
            }
            const bool proven =
                tuple_value && (tuple_value->kind == TYPE_PAIR ||
                                tuple_value->kind == TYPE_TUPLE);
            if (!proven && !allow_unproven_tuple) {
                char message[192];
                std::snprintf(
                    message, sizeof(message),
                    "tuple pattern requires a pair or tuple, got %s",
                    value ? type_display(value) : "null");
                report_error(node->line, node->column, message);
            }
            if (proven && tuple_value->args.size() != arity) {
                char message[192];
                std::snprintf(
                    message, sizeof(message),
                    "tuple pattern expects %zu element(s), got %zu",
                    arity, tuple_value->args.size());
                report_error(node->line, node->column, message);
            }
            std::size_t index = 0;
            for (const struct pattern_node *item =
                     (const struct pattern_node *)pattern->items;
                 item;
                 item = (const struct pattern_node *)item->next,
                 ++index) {
                const TypeNode *element =
                    proven && index < tuple_value->args.size()
                        ? tuple_value->args[index]
                        : type_any();
                bind_pattern_types((const struct ast *)item, element,
                                   env, fixed, allow_unproven_tuple);
            }
            return;
        }
        case NODE_PATTERN_LIST: {
            if (value && (value->kind == TYPE_PAIR ||
                          value->kind == TYPE_TUPLE)) {
                std::size_t index = 0;
                const TypeNode *rest_element =
                    type_element(value, 0);
                for (std::size_t i = 1; i < value->args.size(); ++i)
                    rest_element =
                        join_types(rest_element, value->args[i]);
                const TypeNode *rest =
                    type_container(TYPE_LIST, {rest_element});
                for (const struct pattern_node *item =
                         (const struct pattern_node *)pattern->items;
                     item;
                     item = (const struct pattern_node *)item->next) {
                    if (item->nodetype == NODE_PATTERN_REST) {
                        bind_pattern_types((const struct ast *)item,
                                           rest, env, fixed,
                                           allow_unproven_tuple);
                    } else {
                        const TypeNode *element =
                            index < value->args.size()
                                ? value->args[index]
                                : type_any();
                        bind_pattern_types((const struct ast *)item,
                                           element, env, fixed,
                                           allow_unproven_tuple);
                        ++index;
                    }
                }
                return;
            }
            const TypeNode *element = type_any();
            const TypeNode *rest = value ? value : type_any();
            if (value && value->kind == TYPE_LIST) {
                element = value->args.empty() ? type_any()
                                              : value->args[0];
                rest = value;
            }
            for (const struct pattern_node *item =
                     (const struct pattern_node *)pattern->items;
                 item; item = (const struct pattern_node *)item->next) {
                if (item->nodetype == NODE_PATTERN_REST)
                    bind_pattern_types((const struct ast *)item, rest,
                                       env, fixed,
                                       allow_unproven_tuple);
                else
                    bind_pattern_types((const struct ast *)item, element,
                                       env, fixed,
                                       allow_unproven_tuple);
            }
            return;
        }
        case NODE_PATTERN_CONTAINER: {
            const char *pattern_name = pattern->name;
            const char *pattern_source = pattern->source;
            const char *pattern_variant = pattern->variant;
            qualified_literal_type qualified;
            std::string fallback_name;
            std::string fallback_variant;
            if (pattern->qualified) {
                if (resolve_qualified_literal_type(
                        pattern->source, pattern->name, qualified)) {
                    if (qualified.structure) {
                        pattern_name = qualified.structure->name.c_str();
                        pattern_source =
                            qualified.structure->source.c_str();
                        pattern_variant = nullptr;
                    } else if (qualified.enumeration) {
                        pattern_name =
                            qualified.enumeration->name.c_str();
                        pattern_source =
                            qualified.enumeration->source.c_str();
                        pattern_variant =
                            qualified.variant_name.c_str();
                    }
                } else {
                    std::string text =
                        pattern->name ? pattern->name : "";
                    const std::size_t dot = text.rfind('.');
                    if (dot != std::string::npos && dot > 0 &&
                        dot + 1 < text.size()) {
                        fallback_name = text.substr(0, dot);
                        fallback_variant = text.substr(dot + 1);
                        pattern_name = fallback_name.c_str();
                        pattern_variant = fallback_variant.c_str();
                    }
                }
            }
            if (pattern_name) {
                const TypeNode *pattern_type =
                    type_named(pattern_source, pattern_name);
                structtype_lookup_result lookup;
                ConstTypeMap *static_fields = NULL;
                StaticTypeInfo *info =
                    find_static_info(pattern_type);
                struct variant_def *variant = NULL;
                struct_def *structure = NULL;

                if (lookup_named_type(pattern_type, lookup)) {
                    if (lookup.enumeration && pattern_variant) {
                        auto vit =
                            lookup.enumeration->variant_index.find(
                                pattern_variant);
                        if (vit !=
                            lookup.enumeration->variant_index.end())
                            variant = &lookup.enumeration->variants[
                                (size_t)vit->second];
                        else if (info && info->is_enum)
                            static_fields = &info->variants[
                                pattern_variant];
                    } else if (lookup.structure) {
                        structure = lookup.structure;
                    }
                } else if (info) {
                    if (info->is_enum && pattern_variant) {
                        auto vit = info->variants.find(
                            pattern_variant);
                        if (vit != info->variants.end())
                            static_fields = &vit->second;
                    } else if (!info->is_enum) {
                        static_fields = &info->fields;
                    }
                }

                /* The pattern names a generic type without arguments; take
                 * the arguments from the matched value so `Box { value }`
                 * over `Box[int]` binds `value` as int. */
                TypeBindings pattern_bindings;
                const bool has_pattern_bindings =
                    value && generic_bindings_for(value, pattern_bindings);
                for (struct pattern_field *field = pattern->fields;
                     field; field = field->next) {
                    const TypeNode *field_type = type_any();
                    if (field->pattern && field->key) {
                        if (variant) {
                            auto fit = variant->field_index.find(
                                field->key);
                            if (fit != variant->field_index.end())
                                field_type = type_from_constraint(
                                    &variant->fields[
                                         (size_t)fit->second]
                                         .type);
                        } else if (structure) {
                            auto fit = structure->field_index.find(
                                field->key);
                            if (fit != structure->field_index.end())
                                field_type = type_from_constraint(
                                    &structure->fields[
                                         (size_t)fit->second]
                                         .type);
                        } else if (static_fields) {
                            auto fit = static_fields->find(field->key);
                            if (fit != static_fields->end())
                                field_type = fit->second;
                        }
                        if (has_pattern_bindings && field_type)
                            field_type = instantiate_type(
                                field_type, pattern_bindings);
                        bind_pattern_types(field->pattern, field_type,
                                           env, fixed,
                                           allow_unproven_tuple);
                    } else if (field->rest_name) {
                        env.define(field->rest_name, type_any(), fixed);
                    }
                }
                break;
            }

            const TypeNode *field_type = type_any();
            const TypeNode *rest_type = value ? value : type_any();
            if (value && value->kind == TYPE_DICT) {
                field_type = value->args.size() < 2
                                 ? type_any()
                                 : value->args[1];
                rest_type = value;
            }
            for (struct pattern_field *field = pattern->fields; field;
                 field = field->next) {
                if (field->pattern)
                    bind_pattern_types(field->pattern, field_type, env,
                                       fixed, allow_unproven_tuple);
                else if (field->rest_name)
                    env.define(field->rest_name, rest_type, fixed);
            }
            return;
        }
        case NODE_PATTERN_OR:
            for (const struct pattern_node *item =
                     (const struct pattern_node *)pattern->items;
                 item; item = (const struct pattern_node *)item->next)
                bind_pattern_types((const struct ast *)item, value, env,
                                   fixed, allow_unproven_tuple);
            return;
        case NODE_PATTERN_TYPE:
        case NODE_PATTERN_LITERAL:
        case NODE_PATTERN_RANGE:
        case NODE_PATTERN_NEVER:
        default:
            return;
    }
}


} // namespace detail
} // namespace typecheck
} // namespace ski
