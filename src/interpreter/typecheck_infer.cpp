#include "typecheck_checker.h"
#include "typecheck_builtins.h"

namespace ski {
namespace typecheck {
namespace detail {

const TypeNode *Checker::infer(struct ast *expr, Env &env){
    if (!expr)
        return type_any();
    switch (expr->nodetype) {
        case 'V': {
            struct value_t *value = ((struct val *)expr)->val;
            const char *conversion = type_conversion_name(value);
            if (conversion && !g_type_callee_nodes.contains((const void *)expr)) {
                std::string message = std::string("type ") + conversion +
                    " is not a value; call it as " + conversion + "(...)";
                report_error(expr->line, expr->column, message.c_str());
                return type_any();
            }
            if (value && value->type == T_builtin) {
                struct builtin_value_t *builtin =
                    (struct builtin_value_t *)value;
                if (const TypeNode *signature =
                        builtin_function_type(builtin->functype))
                    return signature;
            }
            return value_static_type(value);
        }
        case 'N': {
            const char *name = ((struct symref *)expr)->name;
            if (name && std::strcmp(name, "ref") == 0 &&
                !env.lookup(name) && !lookupsym(name) &&
                !g_type_callee_nodes.contains((const void *)expr)) {
                report_error(expr->line, expr->column,
                             "ref is a type modifier; use ref(value)");
                return type_any();
            }
            if (name && std::strcmp(name, "weak") == 0 &&
                !env.lookup(name) && !lookupsym(name)) {
                report_error(expr->line, expr->column,
                             "weak is a type modifier; use weak(value) or "
                             "a weak-typed binding");
                return type_any();
            }
            const char *conversion = type_conversion_name(name);
            std::string key = name ? name : "";
            const VarInfo *binding = env.lookup(key);
            const bool conversion_binding =
                !binding || !binding->type ||
                type_is_function_signature(binding->type) ||
                binding->type->kind == TYPE_BUILTIN ||
                binding->type->kind == TYPE_CALLABLE;
            if (conversion && conversion_binding &&
                !g_type_callee_nodes.contains((const void *)expr)) {
                std::string message = std::string("type ") + conversion +
                    " is not a value; call it as " + conversion + "(...)";
                report_error(expr->line, expr->column, message.c_str());
                return type_any();
            }
            if (name && !g_type_member_base_nodes.contains((const void *)expr)) {
                bool import_binding = false;
                auto imports = g_selective_imports.find(source);
                if (imports != g_selective_imports.end())
                    import_binding = imports->second.contains(name);
                if ((!binding || import_binding) &&
                    !functions.contains(name) && !lookupsym(name)) {
                    structtype_lookup_result lookup;
                    if (lookup_named_type(type_named(source.c_str(), name),
                                          lookup)) {
                        if (lookup.structure) {
                            std::string message = std::string("type ") +
                                name + " is not a value; use " + name +
                                ".new(...) or " + name + " { ... }";
                            report_error(expr->line, expr->column,
                                         message.c_str());
                            return type_any();
                        }
                        if (lookup.enumeration) {
                            std::string message = std::string("type ") +
                                name + " is not a value; use " + name +
                                ".Variant { ... }";
                            report_error(expr->line, expr->column,
                                         message.c_str());
                            return type_any();
                        }
                    }
                }
            }
            /* A scoped variable shadows any same-named function, even
             * when its inferred type has degraded to any. */
            if (const VarInfo *scoped = env.lookup(key))
                return scoped->type ? scoped->type : type_any();
            VarInfo info = lookup_var(key, env);
            if (info.type &&
                (info.type->kind != TYPE_ANY || info.fixed))
                return info.type;
            auto it = functions.find(key);
            if (it != functions.end())
                return function_type_from_sig(it->second);
            struct symbol *sym = lookupsym(key.c_str());
            if (sym && sym->val && sym->val->type == T_func) {
                struct func_value_t *fn =
                    (struct func_value_t *)sym->val;
                if (fn->def && fn->def->code)
                    return function_type_from_code(
                        fn->def->code.get());
            }
            if (sym && sym->val && sym->val->type == T_builtin) {
                struct builtin_value_t *builtin =
                    (struct builtin_value_t *)sym->val;
                if (const TypeNode *signature =
                        builtin_function_type(builtin->functype))
                    return signature;
                return type_builtin(TYPE_BUILTIN);
            }
            return info.type ? info.type : type_any();
        }
        case NODE_TUPLE: {
            std::vector<const TypeNode *> args;
            for (struct list_node *item = (struct list_node *)expr;
                 item; item = (struct list_node *)item->next) {
                /* The empty tuple is represented by a sentinel node. */
                if (!item->value)
                    continue;
                args.push_back(infer(item->value, env));
            }
            if (args.size() == 2)
                return type_container(TYPE_PAIR, args);
            /* Empty and single-element tuples have no pair form. */
            return type_container(TYPE_TUPLE, args);
        }
        case 'l': {
            const TypeNode *element = nullptr;
            for (struct list_node *item = (struct list_node *)expr;
                 item; item = (struct list_node *)item->next) {
                element = join_types(element, infer(item->value, env));
            }
            return type_container(TYPE_LIST,
                                  {element ? element : type_any()});
        }
        case 'd': {
            const TypeNode *key = nullptr;
            const TypeNode *value = nullptr;
            for (struct dict_node *entry = (struct dict_node *)expr;
                 entry; entry = (struct dict_node *)entry->next) {
                key = join_types(key, infer(entry->key, env));
                value = join_types(value, infer(entry->value, env));
            }
            return type_container(
                TYPE_DICT,
                {key ? key : type_any(), value ? value : type_any()});
        }
        case 'G': {
            struct index_node *index = (struct index_node *)expr;
            if (index->generic_function_value) {
                std::string name;
                if (!flatten_path(index->l, name) ||
                    name.find('.') != std::string::npos) {
                    report_error(expr->line, expr->column,
                                 "explicit generic instantiation "
                                 "requires a function name");
                    return type_any();
                }
                auto generic = g_generic_function_params.find(name);
                if (generic == g_generic_function_params.end()) {
                    auto local = generic_functions.find(name);
                    if (local != generic_functions.end())
                        generic = g_generic_function_params
                                      .emplace(name, local->second)
                                      .first;
                }
                const TypeNode *callee = infer(index->l, env);
                if (generic == g_generic_function_params.end() ||
                    !type_is_function_signature(callee)) {
                    report_error(expr->line, expr->column,
                                 "explicit type arguments require a "
                                 "generic function");
                    return type_any();
                }
                if (index->type_args_error) {
                    report_error(expr->line, expr->column,
                                 index->type_args_error);
                    return type_any();
                }
                std::vector<struct type_constraint *> constraints =
                    generic_type_arg_constraints(index->type_args);
                if (constraints.size() !=
                    generic->second.params.size()) {
                    std::string message =
                        "function " + name + " expects " +
                        std::to_string(generic->second.params.size()) +
                        " type argument(s), got " +
                        std::to_string(constraints.size());
                    report_error(expr->line, expr->column,
                                 message.c_str());
                    return type_any();
                }
                TypeBindings bindings;
                for (std::size_t i = 0; i < constraints.size(); ++i) {
                    const TypeNode *arg =
                        type_from_constraint(constraints[i]);
                    bindings[generic->second.params[i]] = arg;
                    if (!check_type_argument_is_type(
                            arg, expr->line, expr->column))
                        return type_any();
                    if (i < generic->second.constraints.size() &&
                        !type_satisfies_generic_constraint(
                            arg, generic->second.constraints[i])) {
                        std::string message =
                            std::string("type argument ") +
                            type_display(arg) +
                            " does not satisfy generic constraint "
                            "for " + name;
                        report_error(expr->line, expr->column,
                                     message.c_str());
                        return type_any();
                    }
                }
                return instantiate_type(callee, bindings);
            }
            const TypeNode *base =
                unwrap_ref_type(infer(expr->l, env));
            infer(expr->r, env);
            auto index_type =
                [&](const TypeNode *type) -> const TypeNode * {
                if (!type || type->kind == TYPE_NULL)
                    return nullptr;
                if (type->kind == TYPE_PAIR ||
                    type->kind == TYPE_TUPLE) {
                    const struct ast *index_node = expr->r;
                    if (index_node && index_node->nodetype == 'V') {
                        const struct value_t *value =
                            ((const struct val *)index_node)->val;
                        if (value && value->type == T_int) {
                            long long index =
                                ((const struct int_value_t *)value)->value;
                            if (index >= 0 &&
                                static_cast<std::size_t>(index) <
                                    type->args.size())
                                return type->args[(std::size_t)index];
                            return type_any();
                        }
                    }
                    const TypeNode *joined = type_element(type, 0);
                    for (std::size_t i = 1; i < type->args.size(); ++i)
                        joined = join_types(joined, type->args[i]);
                    return joined;
                }
                if (type->kind == TYPE_LIST ||
                    type->kind == TYPE_DEQUE)
                    return type->args.empty() ? type_any()
                                              : type->args[0];
                if (type->kind == TYPE_DICT)
                    return type->args.size() < 2 ? type_any()
                                                 : type->args[1];
                if (type->kind == TYPE_STRING)
                    return type_builtin(TYPE_CHAR);
                if (type->kind == TYPE_BYTES)
                    return type_builtin(TYPE_BYTE);
                if (type->kind == TYPE_NAMED ||
                    type->kind == TYPE_VAR ||
                    type->kind == TYPE_INTERSECTION) {
                    if (const TypeNode *method =
                            method_value_type(type, "at")) {
                        if (type_is_function_signature(method) &&
                            type_function_param_count(method) >= 1)
                            return type_function_result(method);
                    }
                }
                return type_any();
            };
            const TypeNode *indexed = map_union(base, index_type);
            if (base->kind == TYPE_NAMED &&
                (!indexed || indexed->kind == TYPE_ANY)) {
                structtype_lookup_result lookup;
                if (lookup_type_node(base, lookup) && !lookup.protocol &&
                    (lookup.structure || lookup.enumeration)) {
                    std::string message =
                        std::string("type ") + type_display(base) +
                        " is not indexable; implement at / Indexable";
                    report_error(expr->line, expr->column,
                                 message.c_str());
                }
            }
            return indexed ? indexed : type_any();
        }
        case NODE_REF_TARGET: {
            const TypeNode *base = infer(expr->l, env);
            if (base && base->kind == TYPE_REF && !base->args.empty())
                return base->args[0];
            return type_any();
        }
        case NODE_OPTIONAL_CHAIN: {
            struct optional_chain_node *chain =
                (struct optional_chain_node *)expr;
            const TypeNode *base =
                unwrap_ref_type(infer(chain->l, env));
            const TypeNode *field =
                field_type(base, (const struct ast *)expr, env);
            const struct ast *right = chain->r;
            if (field->kind == TYPE_ANY && right &&
                right->nodetype == 'V') {
                const struct value_t *value =
                    ((const struct val *)right)->val;
                if (value && value->type == T_string) {
                    const TypeNode *method = method_value_type(
                        base,
                        ((const struct string_value_t *)value)->value);
                    if (method)
                        field = method;
                }
            }
            return type_nullable(field);
        }
        case 'j': {
            if (expr->l && expr->l->nodetype == 'N')
                g_type_member_base_nodes.insert((const void *)expr->l);
            const struct ast *member_right = expr->r;
            const char *field_name = nullptr;
            if (member_right && member_right->nodetype == 'V') {
                const struct value_t *value =
                    ((const struct val *)member_right)->val;
                if (value && value->type == T_string)
                    field_name =
                        ((const struct string_value_t *)value)->value;
            }
            std::string left_path;
            if (field_name &&
                ast_analysis::ast_name_path(expr->l, left_path)) {
                const bool bare =
                    left_path.find('.') == std::string::npos;
                bool import_binding = false;
                if (bare) {
                    auto imports = g_selective_imports.find(source);
                    if (imports != g_selective_imports.end())
                        import_binding =
                            imports->second.contains(left_path);
                }
                const bool value_shadows =
                    bare && !import_binding && env.lookup(left_path);
                if (!value_shadows && bare) {
                    structtype_lookup_result lookup;
                    if (lookup_named_type(
                            type_named(source.c_str(), left_path.c_str()),
                            lookup)) {
                        if (lookup.enumeration)
                            return type_named(
                                lookup.enumeration->source.c_str(),
                                lookup.enumeration->name.c_str());
                        if (lookup.structure &&
                            std::strcmp(field_name, "new") == 0) {
                            std::shared_ptr<function_def> constructor =
                                structtype_constructor(lookup.structure);
                            if (constructor && constructor->code)
                                return function_type_from_code(
                                    constructor->code.get());
                        }
                    }
                } else if (!bare) {
                    structtype_lookup_result lookup;
                    std::string lookup_error;
                    structtype_lookup_status status = structtype_lookup_type(
                        source.c_str(), diag_current_package_name().c_str(),
                        left_path.c_str(), lookup, lookup_error);
                    if (status == STRUCTTYPE_LOOKUP_FOUND &&
                        lookup.kind == STRUCTTYPE_LOOKUP_ENUM) {
                        return type_named(lookup.enumeration->source.c_str(),
                                          lookup.enumeration->name.c_str());
                    }
                    if (status == STRUCTTYPE_LOOKUP_FOUND &&
                        lookup.kind == STRUCTTYPE_LOOKUP_STRUCT &&
                        std::strcmp(field_name, "new") == 0) {
                        std::shared_ptr<function_def> constructor =
                            structtype_constructor(lookup.structure);
                        if (constructor && constructor->code)
                            return function_type_from_code(
                                constructor->code.get());
                    }
                }
            }
            const TypeNode *receiver_original = infer(expr->l, env);
            const TypeNode *base = unwrap_ref_type(receiver_original);
            std::string path;
            bool has_path = flatten_path(expr, path);
            if (has_path) {
                if (const VarInfo *fact = env.lookup_path(path))
                    return fact->type ? fact->type : type_any();
            }
            if (base->kind == TYPE_ANY && has_path) {
                const TypeNode *polymorphic =
                    builtin_polymorphic_type(
                        canonical_builtin_path(path, source));
                if (polymorphic)
                    return polymorphic;
            }
            if (base->kind == TYPE_ANY) {
                const TypeNode *exported = NULL;
                struct value_t *value = NULL;
                if (has_path &&
                    resolve_namespace_type(path, exported))
                    return exported;
                if (has_path &&
                    resolve_namespace_value(path, value)) {
                    if (value->type == T_func) {
                        struct func_value_t *fn =
                            (struct func_value_t *)value;
                        if (fn->def && fn->def->code)
                            return function_type_from_code(
                                fn->def->code.get());
                    }
                    if (value->type == T_builtin) {
                        struct builtin_value_t *builtin =
                            (struct builtin_value_t *)value;
                        if (const TypeNode *signature =
                                builtin_function_type(
                                    builtin->functype))
                            return signature;
                    }
                    return value_static_type(value);
                }
            }
            const TypeNode *field = field_type(base, expr, env);
            if (field->kind != TYPE_ANY)
                return field;
            if (base->kind == TYPE_ANY && expr->l &&
                expr->l->nodetype == 'N' && field_name) {
                const char *base_name =
                    ((const struct symref *)expr->l)->name;
                const TypeNode *named =
                    base_name ? type_named(source.c_str(), base_name)
                              : nullptr;
                structtype_lookup_result lookup;
                if (named && lookup_type_node(named, lookup) &&
                    lookup.enumeration &&
                    lookup.enumeration->variant_index.contains(
                        field_name)) {
                    return type_named(
                        lookup.enumeration->source.c_str(),
                        lookup.enumeration->name.c_str());
                }
            }
            if (member_right && member_right->nodetype == 'V') {
                const struct value_t *value =
                    ((const struct val *)member_right)->val;
                if (value && value->type == T_string) {
                    /*
                     * `Type.new` is a constructor: the receiver is a type
                     * name, not a value, so the generic member paths above
                     * cannot see it.
                     */
                    if (base->kind == TYPE_ANY && expr->l &&
                        expr->l->nodetype == 'N' &&
                        std::strcmp(field_name, "new") == 0) {
                        const char *base_name =
                            ((const struct symref *)expr->l)->name;
                        const TypeNode *named =
                            base_name &&
                                    (env.owner_of(base_name) == nullptr ||
                                     is_selective_type_name(base_name))
                                ? type_named(source.c_str(), base_name)
                                : nullptr;
                        structtype_lookup_result lookup;
                        if (named && lookup_type_node(named, lookup) &&
                            lookup.kind == STRUCTTYPE_LOOKUP_STRUCT) {
                            std::shared_ptr<function_def> constructor =
                                structtype_constructor(lookup.structure);
                            if (constructor && constructor->code)
                                return function_type_from_code(
                                    constructor->code.get());
                        }
                    }
                    const TypeNode *base_inner =
                        unwrap_ref_type(base);
                    if (!in_call_target_ &&
                        (!receiver_original ||
                         receiver_original->kind != TYPE_REF) &&
                        base_inner && base_inner->kind == TYPE_NAMED) {
                        structtype_lookup_result lookup;
                        if (lookup_type_node(base_inner, lookup)) {
                            const type_def *def =
                                lookup.structure
                                    ? static_cast<const type_def *>(
                                          lookup.structure)
                                    : static_cast<const type_def *>(
                                          lookup.enumeration);
                            if (def) {
                                std::shared_ptr<function_def> inout_method =
                                    structtype_method(def, field_name);
                                if (inout_method &&
                                    structtype_method_self_is_inout(
                                        inout_method.get())) {
                                    char message[512];
                                    std::snprintf(
                                        message, sizeof(message),
                                        "&self method %s cannot be used as "
                                        "a value; call it directly",
                                        field_name);
                                    report_error(expr->line, expr->column,
                                                 message);
                                    return type_any();
                                }
                            }
                        }
                    }
                    const TypeNode *method =
                        method_value_type(base, field_name);
                    if (method)
                        return method;
                }
            }
            if (receiver_original && receiver_original->kind == TYPE_REF &&
                field_name) {
                if (std::strcmp(field_name, "length") == 0 ||
                    std::strcmp(field_name, "size") == 0)
                    return type_container(TYPE_FUNCTION,
                                          {type_builtin(TYPE_INT)});
                if (std::strcmp(field_name, "iter") == 0) {
                    const TypeNode *element = iterable_element(base, false);
                    return type_container(
                        TYPE_FUNCTION,
                        {type_container(TYPE_GENERATOR,
                                        {element, type_any()})});
                }
                if (const BuiltinMethod *builtin =
                        find_builtin_method(base->kind, field_name)) {
                    const TypeNode *poly =
                        builtin_polymorphic_type(builtin->canonical.c_str());
                    TypeBindings bindings;
                    if (poly && type_is_function_signature(poly) &&
                        bind_type(base, type_function_param(poly, 0),
                                  bindings)) {
                        std::vector<const TypeNode *> fn_args;
                        const int count = type_function_param_count(poly);
                        for (int i = 1; i < count; ++i)
                            fn_args.push_back(instantiate_type(
                                type_function_param(poly, i), bindings));
                        fn_args.push_back(instantiate_type(
                            type_function_result(poly), bindings));
                        return type_container(TYPE_FUNCTION, fn_args);
                    }
                }
            }
            return field;
        }
        case 'C': {
            const TypeNode *result = type_any();
            check_call(expr, type_any(), env, result);
            struct ufncall *call = (struct ufncall *)expr;
            if (call->raw_async) {
                if (result && result->kind != TYPE_TASK)
                    result = type_container(TYPE_TASK, {result});
            } else if (call->launch && result) {
                if (result->kind == TYPE_TASK) {
                    char message[512];
                    std::snprintf(
                        message, sizeof(message),
                        "launch cannot start a call that already returns "
                        "%s; call it directly and use .wait()",
                        type_display(result));
                    report_error(expr->line, expr->column, message);
                    return type_any();
                }
                result = type_container(TYPE_TASK, {result});
            }
            invalidate_method_receiver(
                ((struct ufncall *)expr)->callee, env);
            return result;
        }
        case NODE_CAST: {
            struct cast_node *cast = (struct cast_node *)expr;
            const TypeNode *target = type_from_constraint(cast->type);
            check_expr(cast->value, target, env, true,
                       needs_static_check(target));
            return target;
        }
        case 'Z': {
            struct funcdef *def = (struct funcdef *)expr;
            check_funcdef(def, env);
            return function_type_from_def(def, env);
        }
        case 'k':
            return type_builtin(TYPE_BOOL);
        case 'x':
            infer(((struct spread_node *)expr)->value, env);
            return type_any();
        case 'y': {
            struct struct_lit_node *lit =
                (struct struct_lit_node *)expr;
            check_struct_literal(expr, env);
            const char *type_source = lit->source;
            const char *type_name = lit->name;
            qualified_literal_type qualified;
            if (lit->qualified) {
                if (resolve_qualified_literal_type(
                        lit->source, lit->name, qualified)) {
                    if (qualified.structure) {
                        type_source = qualified.structure->source.c_str();
                        type_name = qualified.structure->name.c_str();
                    } else if (qualified.enumeration) {
                        type_source =
                            qualified.enumeration->source.c_str();
                        type_name = qualified.enumeration->name.c_str();
                    }
                } else if (!qualified.enum_path.empty()) {
                    type_name = qualified.enum_path.c_str();
                }
            }
            const TypeNode *named = type_named(type_source, type_name);
            auto inferred = generic_literal_args.find(expr);
            if (inferred != generic_literal_args.end())
                named = type_named_generic(type_source, type_name,
                                           inferred->second);
            if (lit->is_ref)
                return type_container(TYPE_REF, {named});
            return named;
        }
        case '?': {
            struct enum_lit_node *lit =
                (struct enum_lit_node *)expr;
            check_struct_literal(expr, env);
            const TypeNode *named =
                type_named(lit->source, lit->name);
            auto inferred = generic_literal_args.find(expr);
            if (inferred != generic_literal_args.end())
                named = type_named_generic(lit->source, lit->name,
                                           inferred->second);
            return named;
        }
        case '=': {
            struct symasgn *asgn = (struct symasgn *)expr;
            check_assignment(asgn->target, asgn->v, env, false);
            return infer(asgn->v, env);
        }
        case 'a': {
            struct compound_asgn *asgn =
                (struct compound_asgn *)expr;
            check_assignment(asgn->target, asgn->v, env, true,
                             asgn->op);
            return infer(asgn->target, env);
        }
        case 'U': {
            struct incdec_node *inc = (struct incdec_node *)expr;
            invalidate_lvalue_facts(inc->target, env);
            const TypeNode *type = type_any();
            resolve_lvalue(inc->target, env, type, true);
            return type;
        }
        case 'A':
        case 'Q':
        case '!':
            infer(expr->l, env);
            infer(expr->r, env);
            return type_builtin(TYPE_BOOL);
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6': {
            const TypeNode *left = infer(expr->l, env);
            infer(expr->r, env);
            const char *method =
                comparison_method_name(expr->nodetype);
            if (method && has_user_operator_method(left, method))
                return rewrite_comparison_call(expr, env, method);
            return type_builtin(TYPE_BOOL);
        }
        case '+': {
            const TypeNode *left = infer(expr->l, env);
            const TypeNode *right = infer(expr->r, env);
            const char *method = arithmetic_method_name(expr->nodetype);
            if (const TypeNode *rewritten = rewrite_scalar_left_operator(
                    expr, env, left, right))
                return rewritten;
            if (method && expr->r &&
                has_user_operator_method(left, method))
                return rewrite_operator_call_in_place(expr, env, method);
            auto plus_type = [](const TypeNode *left,
                                const TypeNode *right)
                -> const TypeNode * {
                if (left && right && left->kind == TYPE_LIST &&
                    right->kind == TYPE_LIST) {
                    const TypeNode *a = left->args.empty()
                                            ? type_any()
                                            : left->args[0];
                    const TypeNode *b = right->args.empty()
                                            ? type_any()
                                            : right->args[0];
                    return type_container(TYPE_LIST, {join_types(a, b)});
                }
                auto numeric = [](const TypeNode *type) {
                    return type && (type->kind == TYPE_INT ||
                                    type->kind == TYPE_FLOAT ||
                                    type->kind == TYPE_NUMBER ||
                                    type->kind == TYPE_BYTE);
                };
                if (numeric(left) && numeric(right)) {
                    if (left->kind == TYPE_NUMBER ||
                        right->kind == TYPE_NUMBER)
                        return type_builtin(TYPE_NUMBER);
                    if (left->kind == TYPE_FLOAT ||
                        right->kind == TYPE_FLOAT)
                        return type_builtin(TYPE_FLOAT);
                    if (left->kind == TYPE_BYTE &&
                        right->kind == TYPE_BYTE)
                        return type_builtin(TYPE_BYTE);
                    return type_builtin(TYPE_INT);
                }
                if ((left && (left->kind == TYPE_STRING ||
                              left->kind == TYPE_CHAR)) ||
                    (right && (right->kind == TYPE_STRING ||
                               right->kind == TYPE_CHAR)))
                    return type_builtin(TYPE_STRING);
                return type_any();
            };
            return map_union_binary(left, right, plus_type);
        }
        case 'M': {
            const TypeNode *operand = infer(expr->l, env);
            if (has_user_operator_method(operand, "op_neg"))
                return rewrite_unary_operator_call_in_place(
                    expr, env, "op_neg");
            auto negate_type = [](const TypeNode *operand)
                -> const TypeNode * {
                if (!operand)
                    return type_any();
                switch (operand->kind) {
                    case TYPE_INT: return type_builtin(TYPE_INT);
                    case TYPE_BYTE: return type_builtin(TYPE_BYTE);
                    case TYPE_FLOAT: return type_builtin(TYPE_FLOAT);
                    case TYPE_NUMBER: return type_builtin(TYPE_NUMBER);
                    default: return type_any();
                }
            };
            return map_union(operand, negate_type);
        }
        case '-':
        case '*':
        case '/':
        case '%': {
            const TypeNode *left = infer(expr->l, env);
            const TypeNode *right =
                expr->r ? infer(expr->r, env) : NULL;
            const char *method = arithmetic_method_name(expr->nodetype);
            if (const TypeNode *rewritten = rewrite_scalar_left_operator(
                    expr, env, left, right))
                return rewritten;
            /* Reverse fallback for non-commutative operators: prefer the
             * left method only when it accepts the right operand. */
            if (expr->r && method &&
                (expr->nodetype == '-' || expr->nodetype == '/')) {
                const char *reverse = expr->nodetype == '-'
                                          ? "op_rsub" : "op_rdiv";
                const bool left_exists =
                    has_user_operator_method(left, method);
                const bool left_accepts =
                    left_exists && method_accepts(left, method, right);
                /* Only swap when the left operand's type is concrete: an
                 * `any` or union left could be a different type at runtime. */
                const bool left_concrete =
                    left->kind != TYPE_ANY && left->kind != TYPE_VAR &&
                    left->kind != TYPE_UNION &&
                    left->kind != TYPE_INVALID;
                if (!left_accepts && left_concrete &&
                    has_user_operator_method(right, reverse) &&
                    method_accepts(right, reverse, left)) {
                    std::swap(expr->l, expr->r);
                    return rewrite_operator_call_in_place(expr, env, reverse);
                }
                if (left_exists && !left_accepts) {
                    report_operator_mismatch(expr, left, right, method,
                                             reverse);
                    return type_any();
                }
                if (!left_exists && right->kind == TYPE_NAMED &&
                    (left->kind == TYPE_INT ||
                     left->kind == TYPE_FLOAT ||
                     left->kind == TYPE_NUMBER ||
                     left->kind == TYPE_BYTE)) {
                    report_operator_mismatch(expr, left, right, method,
                                             reverse);
                    return type_any();
                }
            }
            if (method && expr->r &&
                has_user_operator_method(left, method))
                return rewrite_operator_call_in_place(expr, env, method);
            const int operator_node = expr->nodetype;
            auto arithmetic_type =
                [operator_node](const TypeNode *left,
                                const TypeNode *right)
                -> const TypeNode * {
                if (operator_node == '*' &&
                    ((left && left->kind == TYPE_STRING &&
                      right && right->kind == TYPE_INT) ||
                     (left && left->kind == TYPE_INT &&
                      right && right->kind == TYPE_STRING)))
                    return type_builtin(TYPE_STRING);
                auto numeric = [](const TypeNode *type) {
                    return type && (type->kind == TYPE_INT ||
                                    type->kind == TYPE_FLOAT ||
                                    type->kind == TYPE_NUMBER ||
                                    type->kind == TYPE_BYTE);
                };
                if (numeric(left) && (!right || numeric(right))) {
                    if (left->kind == TYPE_NUMBER ||
                        (right && right->kind == TYPE_NUMBER))
                        return type_builtin(TYPE_NUMBER);
                    if (left->kind == TYPE_FLOAT ||
                        (right && right->kind == TYPE_FLOAT))
                        return type_builtin(TYPE_FLOAT);
                    if (left->kind == TYPE_BYTE && right &&
                        right->kind == TYPE_BYTE)
                        return type_builtin(TYPE_BYTE);
                    return type_builtin(TYPE_INT);
                }
                return type_any();
            };
            return map_union_binary(left, right, arithmetic_type);
        }
        case '&':
        case '|': {
            const TypeNode *left = infer(expr->l, env);
            const TypeNode *right = expr->r ? infer(expr->r, env) : nullptr;
            const char *method =
                expr->nodetype == '&' ? "op_bitand" : "op_bitor";
            if (const TypeNode *protocol =
                    protocol_with_method(left, method)) {
                const TypeNode *rhs = protocol->args.empty()
                                          ? nullptr
                                          : protocol->args[0];
                if (rhs && rhs->kind != TYPE_ANY &&
                    !warn_or_error(right, rhs, expr->line, expr->column,
                                   false, true))
                    return type_any();
                return protocol->args.size() > 1 ? protocol->args[1]
                                                 : type_any();
            }
            if (expr->r && has_user_operator_method(left, method))
                return rewrite_operator_call_in_place(expr, env, method);
            const int operator_node = expr->nodetype;
            auto bitwise_type = [&](const TypeNode *left,
                                    const TypeNode *right)
                -> const TypeNode * {
                auto is_set = [](const TypeNode *type) {
                    return type && type->kind == TYPE_SET;
                };
                auto set_element = [](const TypeNode *type) {
                    return type && !type->args.empty() ? type->args[0]
                                                      : type_any();
                };
                auto enum_of = [&](const TypeNode *type)
                    -> const enum_def * {
                    if (!type || type->kind != TYPE_NAMED)
                        return nullptr;
                    structtype_lookup_result lookup;
                    if (!lookup_type_node(type, lookup))
                        return nullptr;
                    return lookup.enumeration;
                };
                if (operator_node == '|') {
                    if (is_set(left) && is_set(right))
                        return type_container(
                            TYPE_SET,
                            {join_types(set_element(left),
                                        set_element(right))});
                    if (is_set(left))
                        return left;
                    if (is_set(right))
                        return right;
                    const enum_def *left_enum = enum_of(left);
                    const enum_def *right_enum = enum_of(right);
                    if (left_enum && right_enum)
                        return left_enum == right_enum
                                   ? type_container(TYPE_SET, {left})
                                   : type_any();
                } else if (is_set(left)) {
                    if (is_set(right))
                        return type_container(
                            TYPE_SET,
                            {join_types(set_element(left),
                                        set_element(right))});
                    return left;
                }
                /* An imprecise operand could be a set at runtime; stay
                 * permissive instead of claiming an int result. */
                if (type_is_any(left) || type_is_any(right))
                    return type_any();
                auto int_like = [](const TypeNode *type) {
                    return type && (type->kind == TYPE_INT ||
                                    type->kind == TYPE_BYTE);
                };
                if (int_like(left) && int_like(right))
                    return left->kind == TYPE_BYTE &&
                                   right->kind == TYPE_BYTE
                               ? type_builtin(TYPE_BYTE)
                               : type_builtin(TYPE_INT);
                return type_any();
            };
            return map_union_binary(left, right, bitwise_type);
        }
        case '^': {
            const TypeNode *left = infer(expr->l, env);
            const TypeNode *right = expr->r ? infer(expr->r, env) : nullptr;
            if (const TypeNode *protocol =
                    protocol_with_method(left, "op_bitxor")) {
                const TypeNode *rhs = protocol->args.empty()
                                          ? nullptr
                                          : protocol->args[0];
                if (rhs && rhs->kind != TYPE_ANY &&
                    !warn_or_error(right, rhs, expr->line, expr->column,
                                   false, true))
                    return type_any();
                return protocol->args.size() > 1 ? protocol->args[1]
                                                 : type_any();
            }
            if (expr->r && has_user_operator_method(left, "op_bitxor"))
                return rewrite_operator_call_in_place(expr, env, "op_bitxor");
            auto xor_type = [](const TypeNode *left,
                               const TypeNode *right)
                -> const TypeNode * {
                auto int_like = [](const TypeNode *type) {
                    return type && (type->kind == TYPE_INT ||
                                    type->kind == TYPE_BYTE);
                };
                if (int_like(left) && int_like(right))
                    return left->kind == TYPE_BYTE &&
                                   right->kind == TYPE_BYTE
                               ? type_builtin(TYPE_BYTE)
                               : type_builtin(TYPE_INT);
                return type_any();
            };
            return map_union_binary(left, right, xor_type);
        }
        case 's':
        case 'r':
        case NODE_BINARY_USHR: {
            const TypeNode *left = infer(expr->l, env);
            const TypeNode *right =
                expr->r ? infer(expr->r, env) : nullptr;
            const char *method =
                expr->nodetype == 's'
                    ? "op_shl"
                    : (expr->nodetype == 'r' ? "op_shr" : "op_ushr");
            if (const TypeNode *protocol =
                    protocol_with_method(left, method)) {
                const TypeNode *rhs = protocol->args.empty()
                                          ? nullptr
                                          : protocol->args[0];
                if (rhs && rhs->kind != TYPE_ANY &&
                    !warn_or_error(right, rhs, expr->line, expr->column,
                                   false, true))
                    return type_any();
                return protocol->args.size() > 1 ? protocol->args[1]
                                                 : type_any();
            }
            if (expr->r && has_user_operator_method(left, method))
                return rewrite_operator_call_in_place(expr, env, method);
            auto shift_type = [](const TypeNode *left,
                                 const TypeNode *right)
                -> const TypeNode * {
                auto int_like = [](const TypeNode *type) {
                    return type && (type->kind == TYPE_INT ||
                                    type->kind == TYPE_BYTE);
                };
                if (int_like(left) && int_like(right))
                    return left->kind == TYPE_BYTE &&
                                   right->kind == TYPE_BYTE
                               ? type_builtin(TYPE_BYTE)
                               : type_builtin(TYPE_INT);
                return type_any();
            };
            return map_union_binary(left, right, shift_type);
        }
        case '~': {
            const TypeNode *operand = infer(expr->l, env);
            auto bitnot_type = [](const TypeNode *operand)
                -> const TypeNode * {
                if (operand && operand->kind == TYPE_BYTE)
                    return type_builtin(TYPE_BYTE);
                if (operand && operand->kind == TYPE_INT)
                    return type_builtin(TYPE_INT);
                return type_any();
            };
            return map_union(operand, bitnot_type);
        }
        case 'T': {
            struct flow *flow = (struct flow *)expr;
            NarrowFacts positive;
            NarrowFacts negative;
            if (!check_condition(flow->cond, env, positive, negative))
                return type_any();
            EnvState base = snapshot_env_state(env);
            Env then_env;
            then_env.parent = &env;
            then_env.flow_region = true;
            apply_narrow_facts(then_env, env, positive);
            const TypeNode *then_type = infer(flow->tl, then_env);
            EnvState then_state = snapshot_env_state(env);
            install_env_state(base);
            Env else_env;
            else_env.parent = &env;
            else_env.flow_region = true;
            apply_narrow_facts(else_env, env, negative);
            const TypeNode *else_type = infer(flow->el, else_env);
            EnvState else_state = snapshot_env_state(env);
            std::vector<EnvState> states;
            states.push_back(std::move(then_state));
            states.push_back(std::move(else_state));
            merge_env_states(base, states, false);
            return join_types(then_type, else_type);
        }
        case 'w': {
            const TypeNode *value =
                expr->l ? infer(expr->l, env)
                        : type_builtin(TYPE_NULL);
            if (!yield_types.empty()) {
                if (expr->l && !generator_yield_expected.empty() &&
                    generator_yield_expected.back() &&
                    !type_is_any(generator_yield_expected.back())) {
                    check_expr(expr->l,
                               generator_yield_expected.back(), env,
                               false, true);
                }
                yield_types.back().push_back(value);
            }
            if (!generator_send_types.empty())
                return generator_send_types.back();
            return type_any();
        }
        case 'n':
            if (expr->l)
                infer(expr->l, env);
            return type_any();
        case 'X':
            check_stmt(((struct nscope *)expr)->ast, env);
            return type_any();
        /* Macro expansion can splice a nested return or statement list into
         * an expression position.  Traverse those statement nodes so their
         * calls still go through normal checking (including explicit
         * generic constraints); they keep the same `any` result as before. */
        case 'R':
        case 'L':
        case NODE_FUNCTION_BODY:
            check_stmt(expr, env);
            return type_any();
        case NODE_MATCH: {
            const struct match_node *match =
                (const struct match_node *)expr;
            const TypeNode *subject = infer(match->expr, env);
            std::vector<const TypeNode *> excluded;
            EnvState base = snapshot_env_state(env);
            bool has_catch_all = false;
            std::vector<EnvState> states;
            const TypeNode *result = nullptr;
            for (const struct match_arm *arm =
                     (const struct match_arm *)match->arms;
                 arm; arm = (const struct match_arm *)arm->next) {
                install_env_state(base);
                Env child;
                child.flow_region = true;
                const struct pattern_node *type_pattern =
                    prepare_match_arm(match->expr, subject, arm, excluded,
                                      env, child);
                if (arm->guard)
                    check_expr(arm->guard, type_any(), child, false,
                               false);
                /* An arm body is a scope: a single expression or a block
                 * whose last statement is the value. */
                struct ast *body = arm->body;
                if (body && body->nodetype == 'X')
                    body = ((struct nscope *)body)->ast;
                while (body && body->nodetype == 'L')
                    body = body->r ? body->r : body->l;
                const TypeNode *arm_type =
                    body ? infer(body, child) : type_any();
                result = join_types(result, arm_type);
                if (!arm->guard) {
                    const struct ast *pattern = arm->pattern;
                    const struct pattern_node *node =
                        pattern ? (const struct pattern_node *)pattern
                                : nullptr;
                    if (!pattern ||
                        (node->nodetype == NODE_PATTERN_BINDING &&
                         (!node->name ||
                          std::strcmp(node->name, "_") == 0)))
                        has_catch_all = true;
                }
                states.push_back(snapshot_env_state(env));
                if (type_pattern && type_pattern->type && !arm->guard) {
                    const TypeNode *pattern =
                        type_from_constraint(type_pattern->type);
                    if (pattern->kind != TYPE_INVALID)
                        excluded.push_back(pattern);
                }
            }
            merge_env_states(base, states, !has_catch_all);
            return result ? result : type_any();
        }
        case 'o': {
            struct on_error_node *handler =
                (struct on_error_node *)expr;
            warn_launch_on_error(expr);
            const TypeNode *call_type =
                handler->call ? infer(handler->call, env)
                              : type_builtin(TYPE_NULL);
            Env child;
            child.parent = &env;
            child.define(handler->name ? handler->name : "",
                         type_builtin(TYPE_ERROR));
            /* The expression yields the protected value on success and the
             * handler's trailing value on failure.  Check the preceding
             * statements normally, then infer the trailing expression once
             * so it is not checked twice. */
            const TypeNode *handler_type = type_any();
            struct ast *body = handler->body;
            if (body && body->nodetype == 'X')
                body = ((struct nscope *)body)->ast;
            if (body && body->nodetype == 'L') {
                std::vector<struct ast *> prefix;
                struct ast *node = body;
                while (node && node->nodetype == 'L' && node->r) {
                    prefix.push_back(node->l);
                    node = node->r;
                }
                struct ast *last =
                    node && node->nodetype == 'L' ? node->l : node;
                for (struct ast *item : prefix)
                    check_stmt(item, child);
                handler_type = last ? infer(last, child) : type_any();
            } else if (body) {
                handler_type = infer(body, child);
            } else {
                handler_type = type_builtin(TYPE_NULL);
            }
            if (handler_type && handler_type->kind == TYPE_VOID)
                handler_type = type_builtin(TYPE_NULL);
            return join_types(call_type, handler_type);
        }
        default:
            return type_any();
    }
}


const TypeNode *Checker::infer_iterable_element(struct ast *iterable, bool value_part, Env &env){
    return iterable_element(infer(iterable, env), value_part);
}

const TypeNode *Checker::infer_lambda_result(struct ast *function, const TypeNode *element, Env &env){
    if (!function || function->nodetype != 'Z')
        return type_any();
    struct funcdef *def = (struct funcdef *)function;
    check_funcdef(def, env);
    if (def->is_generator)
        return type_any();
    if (def->ret_type)
        return type_from_constraint(def->ret_type);
    if (!def->ast)
        return type_any();
    int return_count = 0;
    struct ast *return_expr =
        find_single_return(def->ast, return_count);
    if (!return_expr || return_count != 1)
        return type_any();

    Env local;
    local.parent = &env;
    bool first = true;
    for (struct symlist *item = def->sl; item; item = item->next) {
        const char *name =
            item->sym && item->sym->name ? item->sym->name : "";
        const TypeNode *type = type_from_constraint(item->type);
        if (type->kind == TYPE_ANY) {
            if (first && !item->variadic)
                type = element ? element : type_any();
        }
        if (item->variadic)
            type = type_container(TYPE_LIST, {type});
        local.define(name, type);
        if (!item->variadic)
            first = false;
    }
    return infer(return_expr, local);
}

const TypeNode *Checker::iterable_element(const TypeNode *iterable, bool value_part){
    if (!iterable)
        return type_any();
    switch (iterable->kind) {
        case TYPE_LIST:
        case TYPE_SET:
        case TYPE_DEQUE:
        case TYPE_HEAP:
            return iterable->args.empty() ? type_any()
                                          : iterable->args[0];
        case TYPE_DICT:
            if (iterable->args.size() < 2)
                return type_any();
            if (value_part)
                return iterable->args[1];
            return type_container(
                TYPE_PAIR, {iterable->args[0], iterable->args[1]});
        case TYPE_STRING:
            return type_builtin(TYPE_CHAR);
        case TYPE_BYTES:
            return type_builtin(TYPE_BYTE);
        case TYPE_GENERATOR:
            return iterable->args.empty() ? type_any()
                                          : iterable->args[0];
        case TYPE_REF:
            return iterable_element(
                iterable->args.empty() ? nullptr : iterable->args[0],
                value_part);
        case TYPE_UNION: {
            const TypeNode *joined = map_union(
                iterable,
                [&](const TypeNode *member) -> const TypeNode * {
                    if (!member || member->kind == TYPE_NULL)
                        return nullptr;
                    return iterable_element(member, value_part);
                });
            return joined ? joined : type_any();
        }
        case TYPE_PAIR:
        case TYPE_TUPLE: {
            if (iterable->args.empty())
                return type_any();
            const TypeNode *joined = iterable->args[0];
            for (std::size_t i = 1; i < iterable->args.size(); ++i)
                joined = join_types(joined, iterable->args[i]);
            return joined;
        }
        case TYPE_NAMED: {
            structtype_lookup_result lookup;
            if (!lookup_type_node(iterable, lookup))
                return type_any();
            if (lookup.protocol &&
                lookup.protocol->builtin_kind ==
                    PROTOCOL_BUILTIN_ITERABLE)
                return iterable->args.empty() ? type_any()
                                              : iterable->args[0];
            const type_def *def =
                lookup.kind == STRUCTTYPE_LOOKUP_STRUCT
                    ? static_cast<const type_def *>(lookup.structure)
                    : (lookup.kind == STRUCTTYPE_LOOKUP_ENUM
                           ? static_cast<const type_def *>(
                                 lookup.enumeration)
                           : nullptr);
            if (!def)
                return type_any();
            std::shared_ptr<function_def> method =
                structtype_method(def, "iter");
            if (!method || !method->code || method->code->variadic ||
                method->code->nparams != 1 || !method->code->ret_type)
                return type_any();
            const TypeNode *result =
                type_from_constraint(method->code->ret_type.get());
            if (!result)
                return type_any();
            if (!iterable->args.empty() && !def->generic_params.empty() &&
                iterable->args.size() == def->generic_params.size()) {
                TypeBindings bindings;
                for (std::size_t i = 0;
                     i < def->generic_params.size(); ++i)
                    bindings[def->generic_params[i]] = iterable->args[i];
                result = instantiate_type(result, bindings);
            }
            return result->kind == TYPE_GENERATOR
                       ? iterable_element(result, false)
                       : type_any();
        }
        default:
            return type_any();
    }
}


} // namespace detail
} // namespace typecheck
} // namespace ski
