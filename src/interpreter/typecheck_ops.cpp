#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

namespace {

bool numeric_scalar_type(const TypeNode *type) {
    return type && (type->kind == TYPE_INT || type->kind == TYPE_FLOAT ||
                    type->kind == TYPE_NUMBER || type->kind == TYPE_BYTE);
}

bool complex_scalar_type(const TypeNode *type) {
    if (!type || type->kind != TYPE_NAMED)
        return false;
    structtype_lookup_result lookup;
    if (!lookup_named_type(type, lookup) || !lookup.structure)
        return false;
    const struct_def *def = lookup.structure;
    return def->package == "std.complex" && def->name == "Complex";
}

bool complex_container_type(const TypeNode *type) {
    if (!type || type->kind != TYPE_NAMED)
        return false;
    structtype_lookup_result lookup;
    if (!lookup_named_type(type, lookup) || !lookup.structure)
        return false;
    const struct_def *def = lookup.structure;
    return def->package == "std.linalg" &&
           (def->name == "ComplexVector" ||
            def->name == "ComplexMatrix");
}

bool complex_family_type(const TypeNode *type) {
    return complex_scalar_type(type) || complex_container_type(type);
}

} // namespace

const TypeNode *Checker::rewrite_scalar_left_operator(
    struct ast *expr, Env &env, const TypeNode *left,
    const TypeNode *right) {
    if (!expr || !expr->r || !left || !right)
        return nullptr;
    /* Only a scalar on the left can need the right-hand receiver to act
     * first; a Complex scalar against another Complex scalar keeps the
     * ordinary left-hand method. */
    const bool scalar_left =
        numeric_scalar_type(left) || complex_scalar_type(left);
    if (!scalar_left || !complex_family_type(right))
        return nullptr;
    if (!numeric_scalar_type(left) && !complex_container_type(right))
        return nullptr;
    const char *method = nullptr;
    switch (expr->nodetype) {
        case '+': method = "op_add"; break;
        case '*': method = "op_mul"; break;
        case '-': method = "op_rsub"; break;
        case '/': method = "op_rdiv"; break;
        default: return nullptr;
    }
    if (!method || !has_user_operator_method(right, method))
        return nullptr;
    std::swap(expr->l, expr->r);
    return rewrite_operator_call_in_place(expr, env, method);
}

const TypeNode *Checker::protocol_with_method(const TypeNode *type,
                                              const char *method) {
    if (!type || type->kind != TYPE_NAMED || !method)
        return nullptr;
    structtype_lookup_result lookup;
    if (!lookup_named_type(type, lookup) || !lookup.protocol)
        return nullptr;
    for (const method_sig &sig : lookup.protocol->methods) {
        if (sig.name == method)
            return type;
    }
    return nullptr;
}

bool Checker::argument_accepts(const TypeNode *actual,
                               const TypeNode *expected) {
    if (!expected || expected->kind == TYPE_ANY)
        return true;
    if (!actual || actual->kind == TYPE_ANY || actual->kind == TYPE_VAR ||
        actual->kind == TYPE_INVALID)
        return true;
    if (scalar_implicit_conversion(actual, expected))
        return true;
    if (ref_unwrap_matches(actual, expected))
        return true;
    return match_type(actual, expected) != MatchResult::Mismatch;
}

bool Checker::method_accepts(const TypeNode *receiver,
                             const char *method_name,
                             const TypeNode *argument) {
    if (!receiver || !method_name)
        return false;
    const TypeNode *signature =
        method_value_type(unwrap_ref_type(receiver), method_name);
    if (!signature || !type_is_function_signature(signature))
        return false;
    if (type_function_param_count(signature) < 1)
        return false;
    return argument_accepts(argument, type_function_param(signature, 0));
}

void Checker::report_operator_mismatch(struct ast *expr,
                                       const TypeNode *left,
                                       const TypeNode *right,
                                       const char *forward,
                                       const char *reverse,
                                       const char *token) {
    if (!token)
        token = expr && expr->nodetype == '-' ? "-" : "/";
    std::string message = std::string("operator ") + token +
                          " is not defined for " + type_display(left) +
                          " and " + type_display(right);
    auto append_attempt = [&](const TypeNode *receiver,
                              const char *method,
                              const TypeNode *argument) {
        if (!receiver || !method)
            return;
        const TypeNode *signature =
            method_value_type(unwrap_ref_type(receiver), method);
        if (!signature || !type_is_function_signature(signature) ||
            type_function_param_count(signature) < 1)
            return;
        message += "; ";
        message += type_display(receiver);
        message += ".";
        message += method;
        message += " expects ";
        message += type_display(type_function_param(signature, 0));
        message += ", got ";
        message += type_display(argument);
    };
    append_attempt(left, forward, right);
    append_attempt(right, reverse, left);
    if (reverse && !has_user_operator_method(right, reverse)) {
        message += "; ";
        message += type_display(right);
        message += " does not implement ";
        message += reverse;
    }
    report_error(expr->line, expr->column, message.c_str());
}

const char *Checker::arithmetic_method_name(int nodetype){
    switch (nodetype) {
        case '+': return "op_add";
        case '-': return "op_sub";
        case '*': return "op_mul";
        case '/': return "op_div";
        case '%': return "op_mod";
        default: return NULL;
    }
}

const char *Checker::comparison_method_name(int nodetype){
    switch (nodetype) {
        case '1':
        case '2':
        case '5':
        case '6': return "op_cmp";
        case '3':
        case '4': return "op_eq";
        default: return NULL;
    }
}

namespace {

const char *conversion_name_for_functype(int functype) {
    switch (functype) {
        case B_int: return "int";
        case B_float: return "float";
        case B_bool: return "bool";
        case B_str: return "str";
        case B_char: return "char";
        case B_byte: return "byte";
        case B_list: return "list";
        case B_dict: return "dict";
        case B_tuple: return "tuple";
        case B_pair: return "pair";
        default: return nullptr;
    }
}

} // namespace

const char *Checker::type_conversion_name(const struct value_t *value) {
    if (!value || value->type != T_builtin)
        return nullptr;
    return conversion_name_for_functype(
        ((const struct builtin_value_t *)value)->functype);
}

const char *Checker::type_conversion_name(const char *name) {
    if (!name)
        return nullptr;
    struct symbol *sym = lookupsym(name);
    if (!sym || !sym->val || sym->val->type != T_builtin)
        return nullptr;
    return conversion_name_for_functype(
        ((struct builtin_value_t *)sym->val)->functype);
}

bool Checker::has_user_operator_method(const TypeNode *type, const char *method_name){
    type = unwrap_ref_type(type);
    if (type && type->kind == TYPE_VAR) {
        const GenericConstraintMeta *constraint =
            generic_var_constraint(type->name);
        return constraint &&
               method_from_generic_constraint(*constraint, method_name) !=
                   NULL;
    }
    if (type && type->kind == TYPE_INTERSECTION) {
        for (const TypeNode *member : type->args) {
            if (has_user_operator_method(member, method_name))
                return true;
        }
        return false;
    }
    structtype_lookup_result lookup;
    if (!lookup_type_node(type, lookup))
        return false;
    if (lookup.protocol) {
        for (const method_sig &sig : lookup.protocol->methods) {
            if (sig.name == method_name)
                return true;
        }
        return false;
    }
    const type_def *def =
        lookup.structure
            ? static_cast<const type_def *>(lookup.structure)
            : (lookup.enumeration
                   ? static_cast<const type_def *>(lookup.enumeration)
                   : nullptr);
    if (!def)
        return false;
    std::shared_ptr<function_def> method =
        structtype_method(def, method_name);
    return method && method->code != NULL;
}

bool Checker::operator_result_matches(const TypeNode *result, enum type_constraint_kind expected){
    return result &&
           (result->kind == expected || result->kind == TYPE_ANY);
}

struct ast *Checker::make_operator_method_call(struct ast *lhs, struct ast *rhs, const char *method_name, int line, int column){
    struct ast *member = newast('j', lhs, newstr(method_name));
    member->line = line;
    member->column = column;
    struct ast *args = newast('L', rhs, NULL);
    args->line = line;
    args->column = column;
    struct ast *call = newcall(member, args);
    call->line = line;
    call->column = column;
    return call;
}

const TypeNode *Checker::rewrite_operator_call_in_place(struct ast *expr, Env &env, const char *method_name){
    struct ast *member =
        newast('j', expr->l, newstr(method_name));
    member->line = expr->line;
    member->column = expr->column;
    struct ast *args = newast('L', expr->r, NULL);
    args->line = expr->line;
    args->column = expr->column;
    struct ufncall *call = (struct ufncall *)expr;
    call->callee = member;
    call->args = args;
    call->launch = 0;
    call->awaited = 0;
    call->wait_sugar = 0;
    call->raw_async = 0;
    call->nodetype = 'C';
    const TypeNode *result = type_any();
    if (!check_call(expr, type_any(), env, result))
        return type_any();
    return result;
}

const TypeNode *Checker::rewrite_unary_operator_call_in_place(struct ast *expr, Env &env, const char *method_name){
    struct ast *member =
        newast('j', expr->l, newstr(method_name));
    member->line = expr->line;
    member->column = expr->column;
    struct ufncall *call = (struct ufncall *)expr;
    call->callee = member;
    call->args = NULL;
    call->launch = 0;
    call->awaited = 0;
    call->wait_sugar = 0;
    call->raw_async = 0;
    call->nodetype = 'C';
    const TypeNode *result = type_any();
    if (!check_call(expr, type_any(), env, result))
        return type_any();
    return result;
}

const TypeNode *Checker::rewrite_comparison_call(struct ast *expr, Env &env, const char *method_name){
    const int op = expr->nodetype;
    if (op == '4') {
        const TypeNode *result =
            rewrite_operator_call_in_place(expr, env, method_name);
        if (!operator_result_matches(result, TYPE_BOOL)) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "%s must return bool, got %s", method_name,
                          type_display(result));
            report_error(expr->line, expr->column, message);
            return type_any();
        }
        return type_builtin(TYPE_BOOL);
    }

    const bool equality = op == '3';
    const enum type_constraint_kind expected =
        equality ? TYPE_BOOL : TYPE_INT;
    struct ast *call = make_operator_method_call(
        expr->l, expr->r, method_name, expr->line, expr->column);
    if (equality) {
        /* a != b becomes !(a.op_eq(b)). */
        expr->l = call;
        expr->r = NULL;
        expr->nodetype = '!';
    } else {
        /* a < b becomes a.op_cmp(b) < 0 (and likewise for <=, >, >=). */
        struct ast *zero = newint(0);
        zero->line = expr->line;
        zero->column = expr->column;
        expr->l = call;
        expr->r = zero;
    }
    const TypeNode *result = infer(call, env);
    if (!operator_result_matches(result, expected)) {
        char message[256];
        std::snprintf(message, sizeof(message),
                      "%s must return %s, got %s", method_name,
                      type_display(type_builtin(expected)),
                      type_display(result));
        report_error(expr->line, expr->column, message);
        return type_any();
    }
    return type_builtin(TYPE_BOOL);
}

void Checker::rewrite_iterable_call(struct forinloop *f){
    /* The body can be checked twice (check pass plus return inference);
     * keep the rewrite idempotent. */
    if (f->iterable && f->iterable->nodetype == 'C') {
        struct ufncall *existing = (struct ufncall *)f->iterable;
        if (existing->callee && existing->callee->nodetype == 'j' &&
            existing->callee->r && existing->callee->r->nodetype == 'V') {
            const struct value_t *name = ((const struct val *)
                existing->callee->r)->val;
            if (name && name->type == T_string &&
                std::strcmp(((const struct string_value_t *)name)->value,
                            "iter") == 0)
                return;
        }
    }
    struct ast *member = newast('j', f->iterable, newstr("iter"));
    member->line = f->line;
    member->column = f->column;
    struct ast *call = newcall(member, NULL);
    call->line = f->line;
    call->column = f->column;
    f->iterable = call;
}

bool Checker::user_iterable_element(const TypeNode *iterable, const type_def *def, const TypeNode **element, bool *has_method){
    *has_method = false;
    if (!def)
        return false;
    std::shared_ptr<function_def> method =
        structtype_method(def, "iter");
    if (!method || !method->code)
        return false;
    *has_method = true;
    const function_code *code = method->code.get();
    if (code->variadic || code->nparams != 1 || !code->ret_type)
        return false;
    const TypeNode *result =
        type_from_constraint(code->ret_type.get());
    if (!result)
        return false;
    if (iterable && iterable->kind == TYPE_NAMED &&
        !iterable->args.empty() && !def->generic_params.empty() &&
        iterable->args.size() == def->generic_params.size()) {
        TypeBindings bindings;
        for (std::size_t i = 0; i < def->generic_params.size(); ++i)
            bindings[def->generic_params[i]] = iterable->args[i];
        result = instantiate_type(result, bindings);
    }
    if (result->kind != TYPE_GENERATOR)
        return false;
    *element = iterable_element(result, false);
    return true;
}

char *Checker::duplicate_text(const char *text){
    const char *source = text ? text : "";
    std::size_t size = std::strlen(source) + 1;
    char *copy = (char *)std::malloc(size);
    if (!copy)
        return NULL;
    std::memcpy(copy, source, size);
    return copy;
}

void Checker::rewrite_pair_forin(struct forinloop *f){
    static thread_local int pair_id = 0;
    char hidden[32];
    std::snprintf(hidden, sizeof(hidden), "#forpair%d", ++pair_id);

    struct ast *pattern = newpatterntuple(append_patternitem(
        newpatternname(duplicate_text(f->name)),
        newpatternname(duplicate_text(f->value_name))));
    struct ast *destructure = newdestructure(
        pattern, newref(duplicate_text(hidden)), false);
    destructure->line = f->line;
    destructure->column = f->column;
    f->body = newscope(newast('L', destructure, f->body));
    std::free(f->name);
    std::free(f->value_name);
    f->name = duplicate_text(hidden);
    f->value_name = NULL;
}


} // namespace detail
} // namespace typecheck
} // namespace ski
