#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

namespace {

/* True for a literal non-negative integer expression.  Used to keep the
 * result of `int ** int` narrow only when the exponent cannot turn it into
 * a fraction. */
bool non_negative_int_literal(const struct ast *expr) {
    if (!expr || expr->nodetype != 'V')
        return false;
    const struct value_t *value = ((const struct val *)expr)->val;
    return value && value->type == T_int &&
           ((const struct int_value_t *)value)->value >= 0;
}

} // namespace

namespace {

/* Locate the storage slot of the n-th flattened call argument.  The walk
 * mirrors collect_call_args (left-to-right over the cons list). */
struct ast **find_arg_slot(struct ast **slot, std::size_t &remaining) {
    if (!slot || !*slot)
        return nullptr;
    struct ast *node = *slot;
    if (node->nodetype == 'L') {
        struct list_node *list = (struct list_node *)node;
        if (struct ast **found = find_arg_slot(&list->value, remaining))
            return found;
        return find_arg_slot(&list->next, remaining);
    }
    if (remaining == 0)
        return slot;
    --remaining;
    return nullptr;
}

} // namespace

/* If the flattened call argument at `index` is a strong ref whose target
 * matches `expected`, rewrite it to `arg.*` so the callee stores the target
 * snapshot (the same rule index writes use).  Returns the rewritten node or
 * null when nothing changed. */
struct ast *Checker::unwrap_call_argument(struct ast *&args_root,
                                          std::size_t index,
                                          const TypeNode *expected,
                                          Env &env) {
    if (!args_root || !expected)
        return nullptr;
    std::size_t remaining = index;
    struct ast **slot = find_arg_slot(&args_root, remaining);
    if (!slot || !*slot)
        return nullptr;
    struct ast *before = *slot;
    if (!unwrap_literal_element(*slot, expected, env))
        return nullptr;
    return *slot != before ? *slot : nullptr;
}

bool Checker::callee_is_builtin(const std::string &name, int functype,
                           Env &env){
    if (env.lookup(name) || functions.contains(name))
        return false;
    struct symbol *sym = lookupsym(name.c_str());
    if (!sym || !sym->val || sym->val->type != T_builtin)
        return false;
    struct builtin_value_t *builtin =
        (struct builtin_value_t *)sym->val;
    return builtin->functype == functype;
}

bool Checker::check_direct_argument(struct ast *expr, const TypeNode *expected,
                               Env &env, int line, int column){
    if (!expected || expected->kind == TYPE_ANY) {
        infer(expr, env);
        return true;
    }
    refine_generator_send(expr, expected);
    if (needs_static_check(expected))
        return check_coerced_expr(expr, expected, env, true);

    const TypeNode *actual = infer(expr, env);
    if (scalar_implicit_conversion(actual, expected) ||
        ref_unwrap_matches(actual, expected) ||
        match_type(actual, expected) != MatchResult::Mismatch)
        return true;
    char message[512];
    std::snprintf(message, sizeof(message), "expected %s, got %s",
                  type_display(expected), type_display(actual));
    report_error(line, column, message);
    return false;
}

bool Checker::check_call_args(const FunctionSig &sig,
                         const std::vector<struct ast *> &args,
                         Env &env, bool check_concrete){
    bool has_spread = false;
    for (struct ast *arg : args) {
        if (arg && arg->nodetype == 'x') {
            has_spread = true;
            break;
        }
    }
    if (has_spread) {
        for (struct ast *arg : args)
            infer(arg, env);
        return true;
    }
    if (!sig.variadic && args.size() > sig.params.size()) {
        std::size_t extra = sig.params.size();
        char message[256];
        if (sig.optional_params > 0) {
            std::snprintf(
                message, sizeof(message),
                "function expects at most %zu argument(s), got %zu",
                sig.params.size(), args.size());
        } else {
            std::snprintf(message, sizeof(message),
                          "function expects %zu argument(s), got %zu",
                          sig.params.size(), args.size());
        }
        report_error(args[extra] ? args[extra]->line : 0,
                     args[extra] ? args[extra]->column : 0, message);
        return false;
    }
    for (std::size_t i = 0; i < args.size(); ++i) {
        const TypeNode *param =
            i < sig.params.size()
                ? sig.params[i]
                : (sig.variadic ? sig.rest : type_any());
        if (check_concrete) {
            if (!check_direct_argument(args[i], param, env,
                                       args[i] ? args[i]->line : 0,
                                       args[i] ? args[i]->column : 0))
                return false;
        } else if (!check_expr(args[i], param, env, false, false)) {
            return false;
        }
    }
    return true;
}


bool Checker::check_readonly_self_call(struct ast *callee, Env &env){
    if (!callee || callee->nodetype != 'j')
        return true;
    const struct ast *base = callee->l;
    if (!base || base->nodetype != 'N')
        return true;
    const char *base_name = ((struct symref *)base)->name;
    if (!base_name || std::strcmp(base_name, "self") != 0)
        return true;
    const VarInfo *info = env.lookup("self");
    if (std::getenv("SKI_RO_TRACE"))
        std::fprintf(stderr, "[ro] info=%p readonly=%d type=%s\n", (void *)info,
                     info ? (int)info->readonly : -1,
                     info && info->type ? type_display(info->type) : "-");
    if (!info || !info->readonly)
        return true;
    const struct ast *right = callee->r;
    if (!right || right->nodetype != 'V')
        return true;
    const struct value_t *field_value = ((const struct val *)right)->val;
    if (!field_value || field_value->type != T_string)
        return true;
    const char *method_name =
        ((const struct string_value_t *)field_value)->value;
    const TypeNode *self_type = unwrap_ref_type(info->type);
    if (!self_type || self_type->kind != TYPE_NAMED)
        return true;
    bool is_inout = false;
    if (StaticTypeInfo *sinfo = find_static_info(self_type)) {
        auto it = sinfo->methods.find(method_name);
        if (it != sinfo->methods.end() && it->second && it->second->sl)
            is_inout = it->second->sl->inout_receiver;
    }
    if (!is_inout) {
        structtype_lookup_result lookup;
        if (lookup_named_type(self_type, lookup)) {
            const type_def *def =
                lookup.structure
                    ? static_cast<const type_def *>(lookup.structure)
                    : static_cast<const type_def *>(lookup.enumeration);
            if (def) {
                std::shared_ptr<function_def> method =
                    structtype_method(def, method_name);
                is_inout = method &&
                           structtype_method_self_is_inout(method.get());
            }
        }
    }
    if (!is_inout)
        return true;
    char message[512];
    std::snprintf(message, sizeof(message),
                  "cannot call &self method %s from read-only self",
                  method_name);
    report_error(callee->line, callee->column, message);
    return false;
}

bool Checker::check_method_call(struct ast *callee,
                           const std::vector<struct ast *> &args,
                           Env &env, const TypeNode *&result,
                           bool wait_sugar){
    if (!callee || callee->nodetype != 'j')
        return false;
    const struct ast *right = callee->r;
    if (!right || right->nodetype != 'V')
        return false;
    const struct value_t *field_value = ((const struct val *)right)->val;
    if (!field_value || field_value->type != T_string)
        return false;
    const char *method_name =
        ((const struct string_value_t *)field_value)->value;

    const TypeNode *receiver = infer(callee->l, env);
    std::string receiver_path;
    if (narrow_path(callee->l, receiver_path))
        invalidate_root_facts(env, path_root(receiver_path));

    if (wait_sugar && receiver && receiver->kind != TYPE_TASK &&
        receiver->kind != TYPE_ANY && receiver->kind != TYPE_VAR &&
        receiver->kind != TYPE_UNION &&
        receiver->kind != TYPE_INVALID) {
        char message[512];
        std::snprintf(message, sizeof(message),
                      "wait expects a task, got %s",
                      type_display(receiver));
        report_error(callee->line, callee->column, message);
        return false;
    }

    if (receiver && receiver->kind == TYPE_TASK) {
        const TypeNode *element = type_element(receiver, 0);
        const TypeNode *result_type = type_container(
            TYPE_RESULT, {element, type_builtin(TYPE_ERROR)});
        std::size_t max_args = 0;
        if (std::strcmp(method_name, "wait") == 0) {
            result = element;
            max_args = 1;
        } else if (std::strcmp(method_name, "try_wait") == 0) {
            result = result_type;
            max_args = 1;
        } else if (std::strcmp(method_name, "detach") == 0) {
            result = receiver;
        } else if (std::strcmp(method_name, "detached") == 0 ||
                   std::strcmp(method_name, "done") == 0 ||
                   std::strcmp(method_name, "cancel") == 0) {
            result = type_builtin(TYPE_BOOL);
        } else if (std::strcmp(method_name, "catch") == 0) {
            result = type_container(TYPE_TASK, {result_type});
        } else {
            return false;
        }
        if (args.size() > max_args) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "task.%s expects at most %zu argument(s)",
                          method_name, max_args);
            report_error(callee->line, callee->column, message);
            return false;
        }
        return true;
    }

    FunctionSig sig;
    bool found = false;
    const struct funcdef *method_def = NULL;
    const struct function_code *method_code = NULL;
    structtype_lookup_result lookup;
    if (lookup_type_node(receiver, lookup)) {
        const type_def *def =
            lookup.structure
                ? static_cast<const type_def *>(lookup.structure)
                : static_cast<const type_def *>(lookup.enumeration);
        if (def) {
            std::shared_ptr<function_def> method =
                structtype_method(def, method_name);
            if (method && method->code &&
                !structtype_is_constructor(method.get())) {
                sig = method_signature_from_code(method->code.get());
                method_code = method->code.get();
                found = true;
            }
        }
        if (!found && lookup.protocol) {
            for (const method_sig &protocol_sig :
                 lookup.protocol->methods) {
                if (protocol_sig.name != method_name)
                    continue;
                for (size_t i = 1; i < protocol_sig.params.size(); ++i)
                    sig.params.push_back(
                        type_from_constraint(&protocol_sig.params[i]));
                sig.result =
                    protocol_sig.return_type
                        ? type_from_constraint(
                              protocol_sig.return_type.get())
                        : type_any();
                found = true;
                break;
            }
        }
    }
    if (!found) {
        struct funcdef *method = static_method(receiver, method_name);
        if (method) {
            sig = method_signature_from_def(method);
            method_def = method;
            found = true;
        }
    }
    if (!found)
        return false;

    adjust_generator_result(sig, method_def, method_code);
    if (!check_call_args(sig, args, env, true))
        return false;
    result = signature_result_type(sig);
    return true;
}

bool Checker::check_namespace_call(const std::string &path,
                              const std::vector<struct ast *> &args,
                              Env &env, const TypeNode *&result){
    struct value_t *value = NULL;
    if (!resolve_namespace_value(path, value) || !value)
        return false;
    if (value->type != T_func)
        return false;
    struct func_value_t *function = (struct func_value_t *)value;
    if (!function->def || !function->def->code)
        return false;
    FunctionSig sig = signature_from_symlist(function->def->code->sl);
    sig.result = function->def->code->ret_type
                     ? type_from_constraint(
                           function->def->code->ret_type.get())
                     : type_any();
    sig.is_generator = function->def->code->is_generator;
    adjust_generator_result(sig, NULL, function->def->code.get());
    if (!check_call_args(sig, args, env, true))
        return false;
    result = signature_result_type(sig);
    return true;
}

bool Checker::check_polymorphic_call(const TypeNode *callee_type,
                                const std::vector<struct ast *> &args,
                                Env &env, const TypeNode *&result,
                                const GenericFunctionMeta *generic_meta){
    TypeBindings bindings;
    int count = type_function_param_count(callee_type);
    bool has_spread = false;
    for (struct ast *arg : args) {
        if (arg && arg->nodetype == 'x') {
            has_spread = true;
            break;
        }
    }
    if (has_spread) {
        for (struct ast *arg : args)
            infer(arg, env);
        result = instantiate_type(type_function_result(callee_type),
                                  bindings);
        return true;
    }
    const TypeNode *compose_type =
        builtin_polymorphic_type("std.fn.compose");
    const TypeNode *pipe_type =
        builtin_polymorphic_type("std.fn.pipe");
    const char *binary_name = callee_type == compose_type
                                  ? "std.fn.compose"
                                  : (callee_type == pipe_type
                                         ? "std.fn.pipe"
                                         : nullptr);
    if (binary_name && args.size() != 2) {
        char message[256];
        std::snprintf(message, sizeof(message),
                      "%s expects exactly 2 argument(s), got %zu",
                      binary_name, args.size());
        int line = args.size() > 2
                       ? args[2]->line
                       : (args.empty() ? 0 : args[0]->line);
        int column = args.size() > 2
                         ? args[2]->column
                         : (args.empty() ? 0 : args[0]->column);
        report_error(line, column, message);
        return false;
    }
    if (!type_function_is_variadic(callee_type) &&
        args.size() > static_cast<std::size_t>(count)) {
        std::size_t extra = static_cast<std::size_t>(count);
        char message[256];
        if (type_function_optional_params(callee_type) > 0) {
            std::snprintf(
                message, sizeof(message),
                "function expects at most %d argument(s), got %zu",
                count, args.size());
        } else {
            std::snprintf(message, sizeof(message),
                          "function expects %d argument(s), got %zu",
                          count, args.size());
        }
        report_error(args[extra] ? args[extra]->line : 0,
                     args[extra] ? args[extra]->column : 0, message);
        return false;
    }

    std::vector<const TypeNode *> actual_types(args.size(), NULL);
    for (std::size_t i = 0; i < args.size(); ++i) {
        struct ast *arg = args[i];
        const TypeNode *pattern =
            i < static_cast<std::size_t>(count)
                ? type_function_param(callee_type, i)
                : NULL;
        if (arg->nodetype == 'Z' && pattern &&
            type_is_function_signature(pattern)) {
            const TypeNode *expected_pattern =
                instantiate_type(pattern, bindings);
            struct funcdef *def = (struct funcdef *)arg;
            check_funcdef(def, env, nullptr, expected_pattern);
            actual_types[i] = function_type_from_def(
                def, env, expected_pattern);
        } else {
            actual_types[i] = infer(arg, env);
        }
        if (pattern &&
            !bind_type(actual_types[i], pattern, bindings)) {
            const TypeNode *expected_pattern =
                instantiate_type(pattern, bindings);
            char message[512];
            std::snprintf(message, sizeof(message),
                          "expected %s, got %s",
                          type_display(expected_pattern),
                          type_display(actual_types[i]));
            report_error(arg->line, arg->column, message);
            return false;
        }
    }

    if (generic_meta) {
        for (std::size_t i = 0; i < generic_meta->params.size(); ++i) {
            const std::string &param = generic_meta->params[i];
            if (bindings.contains(param))
                continue;
            if (i < generic_meta->defaults.size() &&
                generic_meta->defaults[i])
                bindings[param] = generic_meta->defaults[i];
        }
        for (std::size_t i = 0; i < generic_meta->params.size(); ++i) {
            auto binding = bindings.find(generic_meta->params[i]);
            if (binding == bindings.end() ||
                i >= generic_meta->constraints.size())
                continue;
            if (type_satisfies_generic_constraint(
                    binding->second, generic_meta->constraints[i],
                    &bindings))
                continue;
            int line = args.empty() ? 0 : args[0]->line;
            int column = args.empty() ? 0 : args[0]->column;
            std::string message =
                std::string("type argument ") +
                type_display(binding->second) +
                " does not satisfy generic constraint for " +
                generic_meta->name;
            report_error(line, column, message.c_str());
            return false;
        }
    }

    for (std::size_t i = 0; i < args.size(); ++i) {
        const TypeNode *pattern =
            i < static_cast<std::size_t>(count)
                ? type_function_param(callee_type, i)
                : NULL;
        const TypeNode *expected_pattern =
            pattern ? instantiate_type(pattern, bindings) : type_any();
        if (!check_unwrapped_expr(args[i], expected_pattern, env,
                                  needs_static_check(expected_pattern)))
            return false;
    }
    result = instantiate_type(type_function_result(callee_type),
                              bindings);
    return true;
}

bool Checker::direct_builtin_functype(const struct ast *callee, int &functype){
    if (!callee || callee->nodetype != 'V')
        return false;
    const struct value_t *value = ((const struct val *)callee)->val;
    if (!value || value->type != T_builtin)
        return false;
    functype = ((const struct builtin_value_t *)value)->functype;
    return true;
}

static builtin_receiver builtin_receiver_for(
        enum type_constraint_kind kind) {
    switch (kind) {
        case TYPE_LIST: return builtin_receiver::list;
        case TYPE_DICT: return builtin_receiver::dict;
        case TYPE_SET: return builtin_receiver::set;
        case TYPE_DEQUE: return builtin_receiver::deque;
        case TYPE_HEAP: return builtin_receiver::heap;
        case TYPE_STRING: return builtin_receiver::string;
        case TYPE_BYTES: return builtin_receiver::bytes;
        case TYPE_TUPLE: return builtin_receiver::tuple;
        case TYPE_PAIR: return builtin_receiver::pair;
        case TYPE_GENERATOR: return builtin_receiver::generator;
        case TYPE_TENSOR: return builtin_receiver::tensor;
        default: return builtin_receiver::none;
    }
}

const Checker::BuiltinMethod *Checker::find_builtin_method(
        enum type_constraint_kind receiver, const std::string &name){
    const builtin_receiver kind =
        builtin_receiver_for(receiver);
    if (kind == builtin_receiver::none)
        return NULL;
    return ski::builtins::find_builtin_method(kind, name.c_str());
}

bool Checker::builtin_method_name(const struct ast *callee,
                                    std::string &name){
    if (!callee || callee->nodetype != 'j' || !callee->r ||
        callee->r->nodetype != 'V')
        return false;
    const struct value_t *value = ((const struct val *)callee->r)->val;
    if (!value || value->type != T_string)
        return false;
    name = ((const struct string_value_t *)value)->value;
    return true;
}

bool Checker::check_explicit_generic_call(
        struct ufncall *call, struct index_node *bracket,
        const std::vector<struct ast *> &args, Env &env,
        const TypeNode *&result){
    std::string name;
    if (!flatten_path(bracket->l, name) ||
        name.find('.') != std::string::npos) {
        report_error(bracket->line, bracket->column,
                     "explicit generic instantiation requires a "
                     "function name");
        return false;
    }
    auto generic = g_generic_function_params.find(name);
    if (generic == g_generic_function_params.end()) {
        auto local = generic_functions.find(name);
        if (local != generic_functions.end())
            generic = g_generic_function_params.emplace(
                name, local->second).first;
    }
    FunctionSig sig;
    bool have_signature = false;
    auto function = functions.find(name);
    if (function != functions.end()) {
        sig = function->second;
        have_signature = true;
    } else {
        struct symbol *sym = lookupsym(name.c_str());
        if (sym && sym->val && sym->val->type == T_func) {
            struct func_value_t *fn = (struct func_value_t *)sym->val;
            if (fn->def && fn->def->code) {
                sig = signature_from_symlist(fn->def->code->sl);
                const struct type_constraint *ret =
                    fn->def->code->ret_type
                        ? fn->def->code->ret_type.get()
                        : fn->def->code->inferred_ret_type.get();
                sig.result = ret ? type_from_constraint(ret) : type_any();
                sig.is_generator = fn->def->code->is_generator;
                have_signature = true;
            }
        }
    }
    if (generic == g_generic_function_params.end() || !have_signature) {
        report_error(bracket->line, bracket->column,
                     "explicit type arguments require a generic function");
        return false;
    }

    if (bracket->type_args_error) {
        report_error(bracket->line, bracket->column,
                     bracket->type_args_error);
        return false;
    }
    std::vector<struct type_constraint *> constraints =
        generic_type_arg_constraints(bracket->type_args);
    if (constraints.size() != generic->second.params.size()) {
        std::string message =
            "function " + name + " expects " +
            std::to_string(generic->second.params.size()) +
            " type argument(s), got " +
            std::to_string(constraints.size());
        report_error(bracket->line, bracket->column, message.c_str());
        return false;
    }

    TypeBindings bindings;
    for (std::size_t i = 0; i < constraints.size(); ++i) {
        const TypeNode *arg = type_from_constraint(constraints[i]);
        bindings[generic->second.params[i]] = arg;
        if (!check_type_argument_is_type(arg, bracket->line,
                                         bracket->column))
            return false;
        if (i < generic->second.constraints.size() &&
            !type_satisfies_generic_constraint(
                arg, generic->second.constraints[i])) {
            std::string message =
                std::string("type argument ") + type_display(arg) +
                " does not satisfy generic constraint for " + name;
            report_error(bracket->line, bracket->column,
                         message.c_str());
            return false;
        }
    }

    for (const TypeNode *&param : sig.params)
        param = instantiate_type(param, bindings);
    if (sig.result)
        sig.result = instantiate_type(sig.result, bindings);
    if (sig.rest)
        sig.rest = instantiate_type(sig.rest, bindings);
    if (!check_call_args(sig, args, env, true))
        return false;
    result = signature_result_type(sig);

    /* Type arguments are erased from the callee expression, but the runtime
     * still needs them to bind the callee frame's type parameters. */
    freegenerictypeargs(call->type_args);
    call->type_args = bracket->type_args;
    bracket->type_args = NULL;
    call->callee = bracket->l;
    bracket->l = NULL;
    return true;
}

bool Checker::check_call(struct ast *expr, const TypeNode *expected, Env &env,
                    const TypeNode *&result){
    struct ufncall *call = (struct ufncall *)expr;
    result = type_any();
    if (call->callee) {
        for (struct ast *node = call->callee;
             node && node->nodetype == 'j'; node = node->l) {
            if (node->l && node->l->nodetype == 'N')
                g_type_member_base_nodes.insert((const void *)node->l);
        }
        const char *conversion = nullptr;
        if (call->callee->nodetype == 'N')
            conversion = type_conversion_name(
                ((struct symref *)call->callee)->name);
        else if (call->callee->nodetype == 'V')
            conversion = type_conversion_name(
                ((struct val *)call->callee)->val);
        if (conversion)
            g_type_callee_nodes.insert((const void *)call->callee);
        else if (call->callee->nodetype == 'N' &&
                 std::strcmp(((struct symref *)call->callee)->name,
                             "ref") == 0)
            g_type_callee_nodes.insert((const void *)call->callee);
    }
    if (!check_readonly_self_call(call->callee, env))
        return false;
    std::vector<struct ast *> args;
    collect_call_args(call->args, args);
    std::string path;
    bool has_path = flatten_path(call->callee, path);
    std::string canonical =
        has_path ? canonical_builtin_path(path, source)
                 : std::string();
    if (has_path && path.find('.') == std::string::npos) {
        if (path == "list" && callee_is_builtin(path, B_list, env))
            canonical = "std.list.new";
        else if (path == "dict" && callee_is_builtin(path, B_dict, env))
            canonical = "std.dict.new";
    }
    /*
     * Type-name constructor sugar: `Complex(1, 2)` lowers to
     * `Complex.new(1, 2)` when no value of that name is visible.  Value
     * bindings keep priority, and only structs with a constructor qualify.
     */
    bool import_binding = false;
    {
        auto imports = g_selective_imports.find(source);
        if (imports != g_selective_imports.end())
            import_binding = imports->second.contains(path);
    }
    const bool env_blocks = env.lookup(path) != nullptr && !import_binding;
    if (has_path && path.find('.') == std::string::npos &&
        call->callee->nodetype == 'N' &&
        !env_blocks &&
        !functions.contains(path) &&
        lookupsym(path.c_str()) == nullptr) {
        structtype_lookup_result lookup;
        if (lookup_named_type(type_named(source.c_str(), path.c_str()),
                              lookup)) {
            if (lookup.structure &&
                structtype_constructor(lookup.structure)) {
                struct ast *member =
                    newast('j', call->callee, newstr("new"));
                member->line = call->line;
                member->column = call->column;
                call->callee = member;
                return check_call(expr, expected, env, result);
            }
            if (lookup.structure) {
                char message[256];
                std::snprintf(message, sizeof(message),
                              "type %s has no constructor; use %s { ... }",
                              path.c_str(), path.c_str());
                report_error(call->line, call->column, message);
                return false;
            }
        }
    }

    /* The same constructor sugar for qualified type names:
     * `std.complex.Complex(1)` -> `std.complex.Complex.new(1)`. */
    if (has_path && path.find('.') != std::string::npos &&
        call->callee->nodetype == 'j') {
        struct value_t *existing = NULL;
        if (!resolve_namespace_value(path, existing)) {
            qualified_literal_type qualified;
            const std::string last =
                path.substr(path.rfind('.') + 1);
            if (resolve_qualified_literal_type(source.c_str(),
                                               path.c_str(), qualified) &&
                qualified.structure &&
                qualified.structure->name == last &&
                structtype_constructor(qualified.structure)) {
                struct ast *member =
                    newast('j', call->callee, newstr("new"));
                member->line = call->line;
                member->column = call->column;
                call->callee = member;
                return check_call(expr, expected, env, result);
            }
        }
    }

    bool spread = false;
    for (struct ast *arg : args) {
        if (arg && arg->nodetype == 'x') {
            spread = true;
            break;
        }
    }

    /* Append-style container functions unpack a strong ref argument using
     * the receiver's element type, like an index write. */
    if (!spread && args.size() >= 2 &&
        (canonical == "std.list.append" ||
         canonical == "std.deque.push_back" ||
         canonical == "std.deque.push")) {
        const TypeNode *container = infer(args[0], env);
        if (container &&
            (container->kind == TYPE_LIST ||
             container->kind == TYPE_DEQUE) &&
            !container->args.empty()) {
            if (struct ast *wrapped = unwrap_call_argument(
                    call->args, 1, container->args[0], env))
                args[1] = wrapped;
        }
    }

    /*
     * Direct `await std.*_async(...)` / `launch std.*_async(...)` can use
     * the builtin's internal task-returning entry instead of creating an
     * outer fiber.  Keep this restricted to statically resolved builtins:
     * wrappers, first-class function values and postfix chains still need
     * a real fiber.  FFI is excluded because its implementation returns a
     * plain value rather than a task.
     */
    call->raw_async = 0;
    if (!spread && call->launch && !path.empty() &&
        path.size() >= 6 &&
        path.compare(path.size() - 6, 6, "_async") == 0 &&
        path != "std.ffi.call_async" &&
        canonical != "std.ffi.call_async") {
        std::string root = path_root(path);
        struct value_t *callee_value = NULL;
        if (!env.lookup(root) && !functions.contains(root) &&
            resolve_namespace_value(path, callee_value) && callee_value &&
            callee_value->type == T_builtin)
            call->raw_async = 1;
    }

    /*
     * Built-in container values expose their module functions as methods:
     * `xs.length()`, `d.iter_keys()`, `q.push_back(x)`, ...  Resolve from
     * the receiver's static container type and rewrite the call to the
     * corresponding builtin with the receiver as the first argument.
     */
    if (!spread && call->callee && call->callee->nodetype == 'j' &&
        call->callee->l) {
        std::string method;
        if (builtin_method_name(call->callee, method)) {
            const TypeNode *receiver =
                infer(call->callee->l, env);
            if (receiver &&
                (receiver->kind == TYPE_LIST ||
                 receiver->kind == TYPE_DICT ||
                 receiver->kind == TYPE_SET ||
                 receiver->kind == TYPE_DEQUE ||
                 receiver->kind == TYPE_HEAP ||
                 receiver->kind == TYPE_STRING ||
                 receiver->kind == TYPE_BYTES ||
                 receiver->kind == TYPE_GENERATOR ||
                 receiver->kind == TYPE_PAIR ||
                 receiver->kind == TYPE_TUPLE ||
                 receiver->kind == TYPE_TENSOR)) {
                const BuiltinMethod *builtin =
                    find_builtin_method(receiver->kind, method);
                if (builtin) {
                    /* Append takes the element type from the receiver:
                     * unpack a strong ref argument so it stores the target
                     * snapshot, matching the index-write rule. */
                    if ((method == "append" || method == "push_back" ||
                         method == "push") &&
                        !args.empty() && !receiver->args.empty()) {
                        struct ast *wrapped = unwrap_call_argument(
                            call->args, 0, receiver->args[0], env);
                        if (wrapped)
                            args[0] = wrapped;
                    }
                    std::vector<struct ast *> call_args;
                    call_args.push_back(call->callee->l);
                    call_args.insert(call_args.end(), args.begin(),
                                     args.end());
                    const TypeNode *builtin_result = type_any();
                    const bool builtin_ok =
                        check_builtin(*this, builtin->canonical.c_str(),
                                      call_args, expected, env,
                                      builtin_result);
                    if (!builtin_ok)
                        return false;
                    const std::string &name = method;
                    static const std::string kInPlace = "_in_place";
                    const bool in_place_name =
                        name.size() > kInPlace.size() &&
                        name.compare(name.size() - kInPlace.size(),
                                     kInPlace.size(), kInPlace) == 0;
                    if (in_place_name) {
                        struct ast *receiver = call->callee->l;
                        bool place = false;
                        for (struct ast *node = receiver; node;) {
                            if (node->nodetype == 'N') {
                                place = true;
                                break;
                            }
                            if (node->nodetype != 'j' &&
                                node->nodetype != 'G')
                                break;
                            node = node->l;
                        }
                        if (!place) {
                            report_error(
                                receiver ? receiver->line : 0,
                                receiver ? receiver->column : 0,
                                "in-place method requires a writable "
                                "variable, field or index");
                            return false;
                        }
                        call->inplace_method = 1;
                    }
                    struct ast *receiver_expr = call->callee->l;
                    struct ast *field = call->callee->r;
                    call->callee->l = NULL;
                    call->callee->r = NULL;
                    treefree(field);
                    treefree(call->callee);
                    call->callee = newbuiltin(builtin->id);
                    call->args =
                        newast('L', receiver_expr, call->args);
                    result = builtin_result;
                    return true;
                }
            }
        }
    }

    if (!spread && call->callee &&
        call->callee->nodetype == 'G') {
        struct index_node *bracket =
            (struct index_node *)call->callee;
        if (bracket->generic_candidate)
            return check_explicit_generic_call(
                call, bracket, args, env, result);
    }

    int direct_slice_builtin = -1;
    if (!spread && args.size() == 4 &&
        direct_builtin_functype(call->callee, direct_slice_builtin) &&
        direct_slice_builtin == B_slice) {
        const TypeNode *container = infer(args[0], env);
        static const char *const bound_names[3] = {"start", "stop", "step"};
        const TypeNode *bound_expected =
            type_nullable(type_builtin(TYPE_INT));
        for (std::size_t i = 1; i < 4; ++i) {
            const TypeNode *bound = infer(args[i], env);
            if (match_type(bound, bound_expected) != MatchResult::Mismatch)
                continue;
            char message[256];
            std::snprintf(message, sizeof(message),
                          "slice %s must be an integer or null, got %s",
                          bound_names[i - 1], type_display(bound));
            report_error(args[i]->line, args[i]->column, message);
            return false;
        }
        if (container->kind == TYPE_LIST || container->kind == TYPE_STRING ||
            container->kind == TYPE_BYTES) {
            result = container;
            return true;
        }
        if (container->kind == TYPE_NAMED ||
            container->kind == TYPE_VAR) {
            const TypeNode *method =
                method_value_type(container, "slice_range");
            if (method && type_is_function_signature(method)) {
                result = type_function_result(method);
                return true;
            }
        }
        result = type_any();
        return true;
    }

    int direct_builtin = -1;
    if (!has_path &&
        direct_builtin_functype(call->callee, direct_builtin) &&
        (direct_builtin == B_ref_wrap || direct_builtin == B_weak_wrap)) {
        const bool weak = direct_builtin == B_weak_wrap;
        const char *name = weak ? "weak" : "ref";
        if (args.size() != 1) {
            char message[128];
            std::snprintf(message, sizeof(message),
                          "%s expects 1 argument, got %zu",
                          name, args.size());
            report_error(expr->line, expr->column, message);
            return false;
        }
        const TypeNode *argument = infer(args[0], env);
        if (argument->kind == TYPE_ANY) {
            result = type_any();
            return true;
        }
        if (weak) {
            if (argument->kind == TYPE_WEAK) {
                result = argument;
                return true;
            }
            if (argument->kind == TYPE_REF) {
                result = type_container(TYPE_WEAK, argument->args);
                return true;
            }
            char message[256];
            std::snprintf(message, sizeof(message),
                          "weak expects a ref value, got %s",
                          type_display(argument));
            report_error(args[0]->line, args[0]->column, message);
            return false;
        }
        if (argument->kind != TYPE_REF && argument->kind != TYPE_WEAK &&
            argument->kind != TYPE_NULL &&
            argument->kind != TYPE_INVALID) {
            result = type_container(TYPE_REF, {argument});
            return true;
        }
        char message[256];
        std::snprintf(message, sizeof(message),
                      "ref expects a non-ref, non-null value, got %s",
                      type_display(argument));
        report_error(args[0]->line, args[0]->column, message);
        return false;
    }

    int direct_pow_builtin = -1;
    if (!spread && args.size() == 2 &&
        direct_builtin_functype(call->callee, direct_pow_builtin) &&
        direct_pow_builtin == B_pow_numeric) {
        const TypeNode *base = infer(args[0], env);
        const TypeNode *exponent = infer(args[1], env);
        /* A type variable stands for its declared constraint while the body
         * is checked; the concrete type argument is validated at the call
         * site (instantiation). */
        auto resolve_generic = [&](const TypeNode *type) -> const TypeNode * {
            if (!type || type->kind != TYPE_VAR)
                return type;
            const GenericConstraintMeta *constraint =
                generic_var_constraint(type->name);
            return constraint && constraint->type ? constraint->type : type;
        };
        /* A protocol-typed operand may be a builtin value (fast path) or a
         * user type (method dispatch at runtime), so never rewrite it into a
         * method call.  Validate the other operand against the protocol's
         * parameter and take the protocol's result parameter instead. */
        const TypeNode *base_protocol =
            protocol_with_method(resolve_generic(base), "op_pow");
        const TypeNode *exponent_protocol =
            protocol_with_method(resolve_generic(exponent), "op_rpow");
        if (base_protocol || exponent_protocol) {
            if (base_protocol) {
                const TypeNode *rhs = base_protocol->args.empty()
                                          ? nullptr
                                          : base_protocol->args[0];
                if (rhs && rhs->kind != TYPE_ANY &&
                    !warn_or_error(exponent, rhs, args[1]->line,
                                   args[1]->column, false, true))
                    return false;
                result = base_protocol->args.size() > 1
                             ? base_protocol->args[1]
                             : type_any();
            } else {
                const TypeNode *rhs = exponent_protocol->args.empty()
                                          ? nullptr
                                          : exponent_protocol->args[0];
                if (rhs && rhs->kind != TYPE_ANY &&
                    !warn_or_error(base, rhs, args[0]->line,
                                   args[0]->column, false, true))
                    return false;
                result = exponent_protocol->args.size() > 1
                             ? exponent_protocol->args[1]
                             : type_any();
            }
            return true;
        }
        /* A user type with op_pow takes over `**`; a scalar base may also
         * fall back to the right operand's op_rpow.  The builtin lowering is
         * only a fallback for numbers. */
        const bool base_concrete =
            base->kind != TYPE_ANY && base->kind != TYPE_VAR &&
            base->kind != TYPE_UNION && base->kind != TYPE_INVALID;
        auto rewrite_pow = [&](const char *method, bool reverse) -> bool {
            struct list_node *first = (struct list_node *)call->args;
            struct list_node *second =
                first ? (struct list_node *)first->next : nullptr;
            struct ast *base_ast = first ? first->value : nullptr;
            struct ast *exponent_ast = second ? second->value : nullptr;
            if (first)
                first->value = nullptr;
            if (second)
                second->value = nullptr;
            treefree(call->args);
            treefree(call->callee);
            call->callee = newast(
                'j', reverse ? exponent_ast : base_ast, newstr(method));
            call->args = newast(
                'L', reverse ? base_ast : exponent_ast, nullptr);
            return check_call(expr, expected, env, result);
        };
        if (has_user_operator_method(base, "op_pow") &&
            method_accepts(base, "op_pow", exponent)) {
            if (!rewrite_pow("op_pow", false))
                return false;
            return true;
        }
        if (base_concrete &&
            has_user_operator_method(exponent, "op_rpow") &&
            method_accepts(exponent, "op_rpow", base)) {
            if (!rewrite_pow("op_rpow", true))
                return false;
            return true;
        }
        if (has_user_operator_method(base, "op_pow") ||
            (base_concrete &&
             has_user_operator_method(exponent, "op_rpow"))) {
            report_operator_mismatch(expr, base, exponent, "op_pow",
                                     "op_rpow", "**");
            return false;
        }
        auto number_like = [](const TypeNode *type) {
            return type && (type->kind == TYPE_INT ||
                            type->kind == TYPE_FLOAT ||
                            type->kind == TYPE_NUMBER ||
                            type->kind == TYPE_BYTE);
        };
        const TypeNode *base_value = resolve_generic(base);
        const TypeNode *exponent_value = resolve_generic(exponent);
        /* `any` is the explicit escape hatch: do not reject it.  A type
         * variable constrained to `any` still has to prove `number`. */
        if (base->kind == TYPE_ANY || exponent->kind == TYPE_ANY) {
            result = type_any();
            return true;
        }
        /* Narrow to wide: integer operands with a non-negative literal
         * exponent stay int; a float operand forces float; anything
         * else (including a possibly negative exponent) is number. */
        auto pow_result = [&](const TypeNode *value,
                              const TypeNode *power) -> const TypeNode * {
            if (value->kind == TYPE_BYTE || power->kind == TYPE_BYTE) {
                const bool integer_like =
                    (value->kind == TYPE_BYTE ||
                     value->kind == TYPE_INT) &&
                    (power->kind == TYPE_BYTE ||
                     power->kind == TYPE_INT);
                if (value->kind == TYPE_BYTE &&
                    power->kind == TYPE_BYTE)
                    return type_builtin(TYPE_BYTE);
                if (integer_like)
                    return type_builtin(TYPE_INT);
                if (value->kind == TYPE_FLOAT ||
                    power->kind == TYPE_FLOAT)
                    return type_builtin(TYPE_FLOAT);
                return type_builtin(TYPE_NUMBER);
            }
            const bool integer_operands =
                value->kind == TYPE_INT && power->kind == TYPE_INT;
            if (integer_operands)
                return non_negative_int_literal(
                           args.size() > 1 ? args[1] : nullptr)
                           ? type_builtin(TYPE_INT)
                           : type_builtin(TYPE_NUMBER);
            if (value->kind == TYPE_FLOAT ||
                power->kind == TYPE_FLOAT)
                return type_builtin(TYPE_FLOAT);
            return type_builtin(TYPE_NUMBER);
        };
        if (base_value->kind == TYPE_UNION ||
            exponent_value->kind == TYPE_UNION) {
            /* Distribute over the union members and keep the minimal joined
             * result.  Members that stay open (any, type variables,
             * protocols, user overloads) make the whole result `any`; a
             * member that cannot be a number is a real error. */
            auto members = [](const TypeNode *type,
                              std::vector<const TypeNode *> &out) {
                if (type && type->kind == TYPE_UNION)
                    out.assign(type->args.begin(), type->args.end());
                else
                    out.push_back(type);
            };
            std::vector<const TypeNode *> bases;
            std::vector<const TypeNode *> exponents;
            members(base_value, bases);
            members(exponent_value, exponents);
            std::vector<const TypeNode *> results;
            bool open = false;
            bool reported = false;
            for (const TypeNode *b : bases) {
                for (const TypeNode *e : exponents) {
                    if (!b || !e || b->kind == TYPE_ANY ||
                        e->kind == TYPE_ANY || b->kind == TYPE_VAR ||
                        e->kind == TYPE_VAR ||
                        protocol_with_method(b, "op_pow") ||
                        protocol_with_method(e, "op_rpow") ||
                        has_user_operator_method(b, "op_pow") ||
                        has_user_operator_method(e, "op_rpow")) {
                        open = true;
                        continue;
                    }
                    if (!number_like(b) || !number_like(e)) {
                        if (!reported) {
                            const bool bad_base = !number_like(b);
                            char message[256];
                            std::snprintf(
                                message, sizeof(message),
                                "expected number, got %s",
                                type_display(bad_base ? b : e));
                            report_error((bad_base ? args[0] : args[1])->line,
                                         (bad_base ? args[0] : args[1])
                                             ->column,
                                         message);
                            reported = true;
                        }
                        continue;
                    }
                    results.push_back(pow_result(b, e));
                }
            }
            if (reported)
                return false;
            result = open || results.empty()
                         ? type_any()
                         : minimize_union(
                               type_container(TYPE_UNION, results));
            return true;
        }
        for (std::size_t i = 0; i < 2; ++i) {
            const TypeNode *arg = i == 0 ? base_value : exponent_value;
            if (!number_like(arg)) {
                char message[256];
                std::snprintf(message, sizeof(message),
                              "expected number, got %s",
                              type_display(i == 0 ? base : exponent));
                report_error(args[i]->line, args[i]->column, message);
                return false;
            }
        }
        result = pow_result(base_value, exponent_value);
        return true;
    }

    if (!spread &&
        (canonical == "std.fn.compose" ||
         canonical == "std.fn.pipe") &&
        args.size() != 2) {
        char message[256];
        std::snprintf(message, sizeof(message),
                      "%s expects exactly 2 argument(s), got %zu",
                      canonical.c_str(), args.size());
        int line = args.size() > 2 ? args[2]->line
                                   : (call->callee ? call->callee->line
                                                   : 0);
        int column = args.size() > 2
                         ? args[2]->column
                         : (call->callee ? call->callee->column : 0);
        report_error(line, column, message);
        return false;
    }

    /*
     * Enforce the maximum arity of known builtin templates even when the
     * call is otherwise deferred to the runtime builtin.  Optional
     * trailing parameters are included in the template, so this only
     * rejects genuinely extra arguments.
     */
    if (!canonical.empty()) {
        const TypeNode *polymorphic =
            builtin_polymorphic_type(canonical);
        int maximum = type_function_param_count(polymorphic);
        if (!spread && maximum >= 0 && !type_function_is_variadic(
                                          polymorphic) &&
            args.size() > static_cast<std::size_t>(maximum)) {
            std::size_t extra = static_cast<std::size_t>(maximum);
            char message[256];
            if (type_function_optional_params(polymorphic) > 0) {
                std::snprintf(
                    message, sizeof(message),
                    "function expects at most %d argument(s), got %zu",
                    maximum, args.size());
            } else {
                std::snprintf(
                    message, sizeof(message),
                    "function expects %d argument(s), got %zu",
                    maximum, args.size());
            }
            report_error(args[extra] ? args[extra]->line : 0,
                         args[extra] ? args[extra]->column : 0,
                         message);
            return false;
        }
    }

    /*
     * Container builtin wrappers in std.list/std.dict/... carry better
     * hand-written signatures than their generic adapter function
     * values, so try the builtin table before using a function value's
     * own signature.
     */
    bool allow_builtin_check =
        has_path &&
        (canonical.starts_with("std.iter.") ||
         canonical.starts_with("std.generator.") ||
         canonical == "std.set.from_list" ||
         canonical == "std.deque.from_list" ||
         canonical == "std.deque.new" ||
         canonical == "std.heap.new" ||
         canonical == "std.heap.from_list" ||
         canonical == "std.dict.index_by" ||
         canonical == "std.list.new" || canonical == "std.dict.new" ||
         canonical == "std.io.write_all" ||
         canonical.starts_with("std.thread.") ||
         canonical.starts_with("std.worker.") ||
         canonical.starts_with("std.process.") ||
         canonical.starts_with("std.sys.") ||
         canonical == "std.entry.encode" ||
         needs_static_check(expected) ||
         (!args.empty() &&
          expr_has_declared_container(args[0], env)));
    if (allow_builtin_check) {
        const TypeNode *builtin_result = type_any();
        if (check_builtin(*this, canonical, args, expected, env,
                          builtin_result)) {
            result = builtin_result;
            return true;
        }
    }

    if (canonical == "std.fn.compose" || canonical == "std.fn.pipe") {
        for (struct ast *arg : args) {
            const TypeNode *actual = infer(arg, env);
            if (actual->kind == TYPE_FUNCTION ||
                actual->kind == TYPE_BUILTIN ||
                actual->kind == TYPE_CALLABLE ||
                actual->kind == TYPE_ANY)
                continue;
            char message[512];
            std::snprintf(message, sizeof(message),
                          "%s expects callables, got %s",
                          canonical.c_str(), type_display(actual));
            report_error(arg->line, arg->column, message);
            return false;
        }
    }

    if (call->callee && call->callee->nodetype == 'j') {
    }
    if (call->callee) {
        const bool saved_call_target = in_call_target_;
        in_call_target_ = true;
        const TypeNode *callee_type = infer(call->callee, env);
        in_call_target_ = saved_call_target;
        if (type_is_function_signature(callee_type)) {
            if (type_contains_vars(callee_type)) {
                /*
                 * For a direct std.list/std.dict/... call without enough
                 * annotation context, keep the historical behaviour:
                 * defer invalid base types to the runtime builtin.
                 */
                bool container_builtin_path =
                    canonical.starts_with("std.list.") ||
                    canonical.starts_with("std.dict.") ||
                    canonical.starts_with("std.set.") ||
                    canonical.starts_with("std.deque.") ||
                    canonical.starts_with("std.heap.");
                if (!container_builtin_path || allow_builtin_check) {
                    const GenericFunctionMeta *generic_meta = nullptr;
                    if (has_path &&
                        path.find('.') == std::string::npos) {
                        auto it = g_generic_function_params.find(path);
                        if (it == g_generic_function_params.end()) {
                            auto local = generic_functions.find(path);
                            if (local != generic_functions.end())
                                it = g_generic_function_params
                                         .emplace(path, local->second)
                                         .first;
                        }
                        if (it != g_generic_function_params.end())
                            generic_meta = &it->second;
                    }
                    if (!check_polymorphic_call(callee_type, args, env,
                                                result, generic_meta))
                        return false;
                    return true;
                }
            } else {
                FunctionSig sig;
                int count = type_function_param_count(callee_type);
                for (int i = 0; i < count; ++i)
                    sig.params.push_back(
                        type_function_param(callee_type,
                                            (std::size_t)i));
                sig.result = type_function_result(callee_type);
                sig.variadic = type_function_is_variadic(callee_type);
                sig.optional_params =
                    type_function_optional_params(callee_type);
                if (sig.variadic)
                    sig.rest = type_function_rest(callee_type);
                if (!check_call_args(sig, args, env, true))
                    return false;
                result = sig.result ? sig.result : type_any();
                return true;
            }
        }
    }

    if (has_path && path.find('.') == std::string::npos) {
        FunctionSig sig;
        bool found = false;
        auto it = functions.find(path);
        if (it != functions.end()) {
            sig = it->second;
            found = true;
        } else {
            struct symbol *sym = lookupsym(path.c_str());
            if (sym && sym->val && sym->val->type == T_func) {
                struct func_value_t *fn =
                    (struct func_value_t *)sym->val;
                if (fn->def && fn->def->code) {
                    sig = signature_from_symlist(fn->def->code->sl);
                    const struct type_constraint *ret =
                        fn->def->code->ret_type
                            ? fn->def->code->ret_type.get()
                            : fn->def->code->inferred_ret_type.get();
                    std::fprintf(stderr, "[debug] call %s: ret=%s inf=%s\n",
                                 path.c_str(),
                                 fn->def->code->ret_type ? "yes" : "no",
                                 fn->def->code->inferred_ret_type ? "yes"
                                                                 : "no");
                    sig.result =
                        ret ? type_from_constraint(ret) : type_any();
                    sig.is_generator =
                        fn->def->code->is_generator;
                    found = true;
                }
            }
        }
        if (found) {
            if (!check_call_args(sig, args, env, true))
                return false;
            result = signature_result_type(sig);
            return true;
        }
    }

    if (has_path && path.find('.') != std::string::npos) {
        if (check_namespace_call(path, args, env, result))
            return true;
    }

    if (call->callee && call->callee->nodetype == 'j') {
        if (check_method_call(call->callee, args, env, result,
                              call->wait_sugar != 0))
            return true;
    }

    if (call->callee) {
        const bool saved_call_target = in_call_target_;
        in_call_target_ = true;
        infer(call->callee, env);
        in_call_target_ = saved_call_target;
    }
    for (struct ast *arg : args)
        infer(arg, env);
    result = type_any();
    return true;
}


} // namespace detail
} // namespace typecheck
} // namespace ski
