#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

bool Checker::warn_narrowing(const TypeNode *actual, const TypeNode *expected,
                             int line, int column) {
    if (mode() == Mode::Off || mode() == Mode::Loose)
        return true;
    const char *actual_text = type_display(actual);
    const char *expected_text = type_display(expected);
    char message[512];
    std::snprintf(message, sizeof(message),
                  "implicit %s assigned to %s; use 'as %s' to narrow "
                  "explicitly",
                  actual_text, expected_text, expected_text);
    if (mode() == Mode::Strict) {
        report_error(line, column, message);
        return false;
    }
    report_warning(line, column, message);
    return true;
}

namespace {

bool is_null_literal(const struct ast *node) {
    if (!node || node->nodetype != 'V')
        return false;
    const struct value_t *value = ((const struct val *)node)->val;
    return value && value->type == T_null;
}

/* Record include/exclude facts for one path, keeping the pre-narrowing type
 * so a later overlay can restore it. */
void add_null_fact(NarrowFacts &facts, const std::string &path,
                   const TypeNode *original, bool include) {
    if (!original)
        return;
    const TypeNode *null_type = type_builtin(TYPE_NULL);
    if (include)
        facts.positive[path].push_back(null_type);
    else
        facts.negative[path].push_back(null_type);
    facts.originals[path] = original;
}

} // namespace

bool Checker::check_condition(struct ast *cond, Env &env, NarrowFacts &positive, NarrowFacts &negative){
    if (!cond)
        return true;
    if (cond->nodetype == '3' || cond->nodetype == '4') {
        /* x != null / x == null: the true branch either excludes or keeps
         * only null, the false branch is the opposite. */
        struct ast *operand = nullptr;
        if (is_null_literal(cond->l))
            operand = cond->r;
        else if (is_null_literal(cond->r))
            operand = cond->l;
        std::string path;
        if (operand && narrow_path(operand, path)) {
            const bool simple = path.find('.') == std::string::npos;
            const TypeNode *original = nullptr;
            if (simple) {
                const VarInfo *info = env.lookup(path);
                if (info)
                    original = info->type;
            } else {
                original = infer(operand, env);
            }
            const bool equality = cond->nodetype == '4';
            add_null_fact(equality ? positive : negative, path, original,
                          true);
            add_null_fact(equality ? negative : positive, path, original,
                          false);
        }
        return check_expr(cond, type_any(), env, false, false);
    }
    if (cond->nodetype == 'k') {
        const struct is_node *node = (const struct is_node *)cond;
        std::string path;
        if (narrow_path(node->value, path) && node->type) {
            bool simple = path.find('.') == std::string::npos;
            const TypeNode *original = NULL;
            if (simple) {
                const VarInfo *info = env.lookup(path);
                if (info)
                    original = info->type;
            } else {
                original = infer(node->value, env);
            }
            const TypeNode *pattern =
                type_from_constraint(node->type);
            if (original && pattern->kind != TYPE_INVALID) {
                positive.positive[path].push_back(pattern);
                negative.negative[path].push_back(pattern);
                positive.originals[path] = original;
                negative.originals[path] = original;
            }
        }
        return check_expr(cond, type_any(), env, false, false);
    }
    if (cond->nodetype == '!') {
        return check_condition(cond->l, env, negative, positive);
    }
    if (cond->nodetype == 'A') {
        NarrowFacts left_positive;
        NarrowFacts left_negative;
        if (!check_condition(cond->l, env, left_positive,
                             left_negative))
            return false;
        Env right_env;
        right_env.parent = &env;
        apply_narrow_facts(right_env, env, left_positive);
        NarrowFacts right_positive;
        NarrowFacts right_negative;
        if (!check_condition(cond->r, right_env, right_positive,
                             right_negative))
            return false;
        merge_facts(positive, left_positive);
        merge_facts(positive, right_positive);
        /* A false && may come from either side, so narrow nothing. */
        return true;
    }
    if (cond->nodetype == 'Q') {
        NarrowFacts left_positive;
        NarrowFacts left_negative;
        if (!check_condition(cond->l, env, left_positive,
                             left_negative))
            return false;
        Env right_env;
        right_env.parent = &env;
        apply_narrow_facts(right_env, env, left_negative);
        NarrowFacts right_positive;
        NarrowFacts right_negative;
        if (!check_condition(cond->r, right_env, right_positive,
                             right_negative))
            return false;
        merge_facts(negative, left_negative);
        merge_facts(negative, right_negative);
        /* A true || may come from either side, so narrow nothing. */
        return true;
    }
    /* Truthiness: a truthy value is never null.  A falsy one may still be a
     * zero or empty value, so the negative branch stays unconstrained. */
    std::string path;
    if (narrow_path(cond, path)) {
        const bool simple = path.find('.') == std::string::npos;
        const TypeNode *original = nullptr;
        if (simple) {
            const VarInfo *info = env.lookup(path);
            if (info)
                original = info->type;
        } else {
            original = infer(cond, env);
        }
        add_null_fact(positive, path, original, false);
    }
    return check_expr(cond, type_any(), env, false, false);
}

/*
 * Vector / ComplexVector / Complex are store-conversion targets: the runtime
 * turns a 1-D Matrix view into a Vector, a ComplexMatrix view into a
 * ComplexVector, and a real number into a Complex.  An unknown (`any`) source
 * is therefore expected here rather than suspicious.
 */
static bool store_conversion_target(const TypeNode *expected) {
    if (!expected || expected->kind != TYPE_NAMED)
        return false;
    structtype_lookup_result lookup;
    if (!lookup_named_type(expected, lookup) || !lookup.structure)
        return false;
    const struct_def *def = lookup.structure;
    if (def->package == "std.linalg")
        return def->name == "Vector" || def->name == "ComplexVector";
    if (def->package == "std.complex")
        return def->name == "Complex";
    return false;
}

/* A strong ref stored into an explicit concrete named type is read as its
 * target snapshot at the store boundary.  Unions, protocols and any keep
 * their existing rules. */
bool ref_unwrap_matches(const TypeNode *actual, const TypeNode *expected);

bool Checker::warn_or_error(const TypeNode *actual, const TypeNode *expected, int line, int column, bool explicit_cast, bool force_element, bool allow_implicit_ref, bool ref_unwrap){
    if (!expected || expected->kind == TYPE_ANY)
        return true;
    if (!force_element && !needs_static_check(expected)) {
        /*
         * This boundary is validated by the runtime, but a value that can
         * never be implicitly converted is a definite error: report it
         * statically instead of waiting for the store.  Anything uncertain
         * stays deferred - the runtime remains the authority.
         */
        if (scalar_implicit_conversion(actual, expected))
            return true;
        if (ref_unwrap && ref_unwrap_matches(actual, expected))
            return true;
        if (allow_implicit_ref && !explicit_cast &&
            expected->kind == TYPE_REF && actual &&
            actual->kind != TYPE_REF && actual->kind != TYPE_WEAK) {
            const TypeNode *inner = type_element(expected, 0);
            if (inner &&
                (scalar_implicit_conversion(actual, inner) ||
                 match_type(actual, inner) == MatchResult::Ok))
                return true;
        }
        if (actual && actual->kind == TYPE_ANY &&
            store_conversion_target(expected))
            return true;
        const StoreRelation relation =
            type_store_relation(actual, expected, ref_unwrap);
        if (relation == StoreRelation::Narrow)
            return warn_narrowing(actual, expected, line, column);
        if (relation != StoreRelation::Mismatch || explicit_cast)
            return true;
        std::string message =
            std::string("expected ") + type_display(expected) + ", got " +
            type_display(actual);
        report_error(line, column, message.c_str());
        return false;
    }
    if (!expected || expected->kind == TYPE_ANY)
        return true;
    if (scalar_implicit_conversion(actual, expected))
        return true;
    if (ref_unwrap && ref_unwrap_matches(actual, expected))
        return true;
    /* A value can be stored into a ref slot implicitly; refvalue's store
     * coercion wraps it.  `as` is an identity assertion, so it never wraps. */
    if (allow_implicit_ref && !explicit_cast &&
        expected->kind == TYPE_REF && actual &&
        actual->kind != TYPE_REF && actual->kind != TYPE_WEAK) {
        const TypeNode *inner = type_element(expected, 0);
        if (inner &&
            (scalar_implicit_conversion(actual, inner) ||
             match_type(actual, inner) == MatchResult::Ok))
            return true;
    }
    if (actual && actual->kind == TYPE_ANY &&
        store_conversion_target(expected))
        return true;

    MatchResult result = match_type(actual, expected);
    if (result == MatchResult::Ok)
        return true;

    std::string actual_text = type_display(actual);
    std::string expected_text = type_display(expected);
    if (type_contains_vars(actual) && expected &&
        !type_contains_vars(expected)) {
        TypeBindings bindings;
        bind_type(expected, actual, bindings);
        const TypeNode *instantiated =
            instantiate_type(actual, bindings);
        if (instantiated != actual)
            actual_text = type_display(instantiated);
    }
    char message[512];
    if (result == MatchResult::Mismatch) {
        std::snprintf(message, sizeof(message),
                      "expected %s, got %s", expected_text.c_str(),
                      actual_text.c_str());
        report_error(line, column, message);
        return false;
    }

    if (explicit_cast || mode() == Mode::Off || mode() == Mode::Loose)
        return true;

    std::snprintf(message, sizeof(message),
                  "implicit %s assigned to %s; use 'as %s' if intentional",
                  actual_text.c_str(), expected_text.c_str(),
                  expected_text.c_str());
    if (mode() == Mode::Strict) {
        report_error(line, column, message);
        return false;
    }
    report_warning(line, column, message);
    return true;
}

bool Checker::check_return_expr(struct ast *expr, const TypeNode *expected, Env &env, int line, int column){
    if (!expected) {
        if (expr) {
            const TypeNode *actual = infer(expr, env);
            if (actual && !inferred_return_types.empty())
                inferred_return_types.back().push_back(actual);
        }
        return true;
    }
    if (expected->kind == TYPE_ANY) {
        if (expr)
            infer(expr, env);
        return true;
    }
    if (needs_static_check(expected))
        return check_coerced_expr(expr, expected, env, true);

    const TypeNode *actual =
        expr ? infer(expr, env) : type_builtin(TYPE_NULL);
    const StoreRelation relation = type_store_relation(actual, expected);
    if (relation == StoreRelation::Narrow)
        return warn_narrowing(actual, expected, line, column);
    if (relation != StoreRelation::Mismatch)
        return true;

    char message[512];
    std::snprintf(message, sizeof(message), "expected %s, got %s",
                  type_display(expected), type_display(actual));
    report_error(line, column, message);
    return false;
}

static bool byte_literal_expected(const TypeNode *expected) {
    if (!expected)
        return false;
    if (expected->kind == TYPE_BYTE)
        return true;
    if (expected->kind != TYPE_UNION)
        return false;
    bool has_byte = false;
    for (const TypeNode *member : expected->args) {
        if (!member || member->kind == TYPE_NULL)
            continue;
        if (member->kind != TYPE_BYTE)
            return false;
        has_byte = true;
    }
    return has_byte;
}

bool Checker::unwrap_literal_element(struct ast *&element,
                                     const TypeNode *expected, Env &env,
                                     const TypeNode **actual_out) {
    if (!element || !expected || element->nodetype == NODE_REF_TARGET)
        return false;
    const TypeNode *actual = infer(element, env);
    if (!ref_unwrap_matches(actual, expected))
        return false;
    struct ast *wrapped = newast(NODE_REF_TARGET, element, NULL);
    wrapped->line = element->line;
    wrapped->column = element->column;
    element = wrapped;
    if (actual_out)
        *actual_out = type_element(actual, 0);
    return true;
}

bool Checker::check_expr_known(struct ast *expr, const TypeNode *expected,
                               Env &env, bool explicit_cast,
                               bool force_element, bool no_implicit_ref,
                               const TypeNode *known_actual) {
    return check_expr_impl(expr, expected, env, explicit_cast, force_element,
                           no_implicit_ref, false, false, false,
                           known_actual);
}

bool Checker::check_expr(struct ast *expr, const TypeNode *expected, Env &env, bool explicit_cast, bool force_element, bool no_implicit_ref){
    return check_expr_impl(expr, expected, env, explicit_cast, force_element,
                           no_implicit_ref, false, false, false);
}

bool Checker::check_store_expr(struct ast *expr, const TypeNode *expected,
                               Env &env, bool force_element){
    return check_expr_impl(expr, expected, env, false,
                           force_element ||
                               needs_constructor_static_check(expected),
                           false, true, true, true);
}

bool Checker::check_unwrapped_expr(struct ast *expr, const TypeNode *expected,
                                   Env &env, bool force_element){
    return check_expr_impl(expr, expected, env, false, force_element,
                           false, false, false, true);
}

bool Checker::check_coerced_expr(struct ast *expr, const TypeNode *expected,
                                 Env &env, bool force_element){
    return check_expr_impl(expr, expected, env, false, force_element,
                           false, false, true, true);
}

void Checker::refine_generator_send(const struct ast *expr,
                                    const TypeNode *expected) {
    if (!expected || expected->kind == TYPE_ANY || !expr ||
        expr->nodetype != 'N' || generator_send_types.empty() ||
        generator_yield_vars.empty() ||
        generator_yield_vars.back().empty())
        return;
    const char *name = ((const struct symref *)expr)->name;
    if (!name || generator_yield_vars.back().count(name) == 0)
        return;
    /* Conflicting uses abandon the refinement instead of rejecting the
     * program: runtime dispatch remains the final guard. */
    const TypeNode *send = generator_send_types.back();
    if (type_is_any(send))
        generator_send_types.back() = expected;
    else if (match_type(send, expected) == MatchResult::Mismatch)
        generator_send_types.back() = type_any();
}

bool Checker::check_expr_impl(struct ast *expr, const TypeNode *expected, Env &env, bool explicit_cast, bool force_element, bool no_implicit_ref, bool allow_construct, bool allow_implicit_ref, bool ref_unwrap, const TypeNode *known_actual){
    if (!expr)
        return true;
    if (byte_literal_expected(expected)) {
        long long literal = 0;
        ByteLiteralKind kind = byte_literal_kind(expr, literal);
        if (kind == ByteLiteralKind::InRange)
            return true;
        if (kind == ByteLiteralKind::OutOfRange) {
            char message[128];
            std::snprintf(message, sizeof(message),
                          "byte literal %lld out of range (expected 0..255)",
                          literal);
            report_error(expr->line, expr->column, message);
            return false;
        }
    }
    if (!no_implicit_ref && expected && expected->kind == TYPE_REF &&
        !expected->args.empty() && expected->args[0] &&
        expected->args[0]->kind == TYPE_NAMED &&
        fresh_struct_expr(expr, env)) {
        return check_expr(expr, expected->args[0], env, explicit_cast,
                          true, no_implicit_ref);
    }
    if (expr->nodetype == 'o')
        warn_launch_on_error(expr);
    refine_generator_send(expr, expected);
    if (expr->nodetype == 'w' && expected &&
        expected->kind != TYPE_ANY &&
        !generator_send_types.empty()) {
        const TypeNode *send = generator_send_types.back();
        if (type_is_any(send)) {
            generator_send_types.back() = expected;
        } else if (match_type(send, expected) ==
                   MatchResult::Mismatch) {
            return warn_or_error(send, expected, expr->line,
                                 expr->column, false, true);
        }
    }
    if (!force_element && !needs_static_check(expected)) {
        const TypeNode *actual =
            known_actual ? known_actual : infer(expr, env);
        /* A ref stored into a concrete named slot needs an explicit read
         * (`r.*` / std.ref.get).  Protocol slots still accept refs through
         * match_protocol, and plain runtime checks cover unknown names. */
        if (actual && actual->kind == TYPE_REF && expected &&
            expected->kind == TYPE_NAMED) {
            structtype_lookup_result lookup;
            if (lookup_named_type(expected, lookup) && !lookup.protocol) {
                if (ref_unwrap && ref_unwrap_matches(actual, expected))
                    return true;
                return warn_or_error(actual, expected, expr->line,
                                     expr->column, explicit_cast, true);
            }
        }
        /* This boundary is validated by the runtime, but a value that can
         * never be implicitly converted is a definite error: report it
         * statically instead of waiting for the store.  Anything uncertain
         * stays deferred - the runtime remains the authority. */
        const StoreRelation relation =
            type_store_relation(actual, expected, ref_unwrap);
        if (relation == StoreRelation::Narrow &&
            !warn_narrowing(actual, expected, expr->line, expr->column))
            return false;
        if (relation == StoreRelation::Mismatch && !explicit_cast) {
            char message[512];
            std::snprintf(message, sizeof(message), "expected %s, got %s",
                          type_display(expected), type_display(actual));
            report_error(expr->line, expr->column, message);
            return false;
        }
        return true;
    }

    if (expr->nodetype == NODE_CAST) {
        struct cast_node *cast = (struct cast_node *)expr;
        const TypeNode *target = type_from_constraint(cast->type);
        if (!check_expr(cast->value, target, env, true,
                        needs_static_check(target), no_implicit_ref))
            return false;
        return warn_or_error(target, expected, expr->line, expr->column,
                             needs_static_check(target), force_element);
    }

    if (expected && type_is_function_signature(expected) &&
        expr->nodetype == 'Z') {
        struct funcdef *def = (struct funcdef *)expr;
        check_funcdef(def, env, nullptr, expected);
        const TypeNode *actual =
            function_type_from_def(def, env, expected);
        /* The body was checked against the context's result type, so the
         * final signature compare should not warn about a return type it
         * already validated (for example an empty list literal). */
        if (actual && !def->ret_type && !def->is_generator &&
            type_is_function_signature(actual)) {
            const TypeNode *context_result = type_function_result(expected);
            if (context_result && context_result->kind != TYPE_ANY) {
                std::vector<const TypeNode *> args = actual->args;
                if (!args.empty())
                    args.back() = context_result;
                actual = type_rebuild(actual, args, actual->rest);
            }
        }
        return warn_or_error(actual, expected, expr->line,
                             expr->column, explicit_cast,
                             force_element);
    }

    if (expected &&
        (expected->kind == TYPE_PAIR ||
         expected->kind == TYPE_TUPLE)) {
        if (expr->nodetype == 'l') {
            report_error(
                expr->line, expr->column,
                expected->kind == TYPE_PAIR
                    ? "pair expects a tuple literal; use (a, b)"
                    : "tuple expects a tuple literal; use (a, b)");
            return false;
        }
        if (expr->nodetype == NODE_TUPLE) {
            std::size_t index = 0;
            for (struct list_node *item = (struct list_node *)expr;
                 item; item = (struct list_node *)item->next) {
                if (!item->value)
                    continue;
                const TypeNode *element =
                    index < expected->args.size()
                        ? expected->args[index]
                        : type_any();
                if (!check_expr(item->value, element, env,
                                explicit_cast, true, true))
                    return false;
                ++index;
            }
            if (index != expected->args.size()) {
                char message[128];
                std::snprintf(message, sizeof(message),
                              "%s expects %zu element(s), got %zu",
                              expected->kind == TYPE_PAIR ? "pair"
                                                          : "tuple",
                              expected->args.size(), index);
                report_error(expr->line, expr->column, message);
                return false;
            }
            return true;
        }
    }

    if (expected && expected->kind == TYPE_LIST &&
        expr->nodetype == 'l') {
        const TypeNode *element =
            expected->args.empty() ? type_any() : expected->args[0];
        for (struct list_node *item = (struct list_node *)expr; item;
             item = (struct list_node *)item->next) {
            const TypeNode *known = nullptr;
            unwrap_literal_element(item->value, element, env, &known);
            if (!check_expr_known(item->value, element, env, explicit_cast,
                                  true, true, known))
                return false;
        }
        return true;
    }

    if (expected && expected->kind == TYPE_DICT &&
        expr->nodetype == 'd') {
        const TypeNode *key_type =
            expected->args.empty() ? type_any() : expected->args[0];
        const TypeNode *value_type =
            expected->args.size() < 2 ? type_any() : expected->args[1];
        for (struct dict_node *entry = (struct dict_node *)expr; entry;
             entry = (struct dict_node *)entry->next) {
            const TypeNode *known_key = nullptr;
            const TypeNode *known_value = nullptr;
            unwrap_literal_element(entry->key, key_type, env, &known_key);
            unwrap_literal_element(entry->value, value_type, env,
                                   &known_value);
            if (!check_expr_known(entry->key, key_type, env, explicit_cast,
                                  true, true, known_key) ||
                !check_expr_known(entry->value, value_type, env,
                                  explicit_cast, true, true, known_value))
                return false;
        }
        return true;
    }

    if (expected && expected->kind == TYPE_LIST &&
        expr->nodetype == '+') {
        if (!check_expr(expr->l, expected, env, explicit_cast))
            return false;
        return check_expr(expr->r, expected, env, explicit_cast);
    }

    if (expr->nodetype == 'C') {
        const TypeNode *result = type_any();
        if (!check_call(expr, expected, env, result) || error_)
            return false;
        struct ufncall *call = (struct ufncall *)expr;
        if (call->raw_async) {
            if (result && result->kind != TYPE_TASK)
                result = type_container(TYPE_TASK, {result});
        } else if (call->launch && result) {
            if (result->kind == TYPE_TASK) {
                char message[512];
                std::snprintf(
                    message, sizeof(message),
                    "launch cannot start a call that already returns %s; "
                    "call it directly and use .wait()",
                    type_display(result));
                report_error(expr->line, expr->column, message);
                return false;
            }
            result = type_container(TYPE_TASK, {result});
        }
        invalidate_method_receiver(
            ((struct ufncall *)expr)->callee, env);
        if (allow_construct && can_construct_value(expected, result))
            return true;
        return warn_or_error(result, expected, expr->line,
                             expr->column, explicit_cast,
                             force_element, allow_implicit_ref, ref_unwrap);
    }

    const TypeNode *actual = known_actual ? known_actual : infer(expr, env);
    if (allow_construct && can_construct_value(expected, actual))
        return true;
    return warn_or_error(actual, expected, expr->line, expr->column,
                         explicit_cast, force_element, allow_implicit_ref,
                         ref_unwrap);
}

static const char *compound_user_method_name(int op) {
    switch (op) {
        case '+': return "op_add";
        case '-': return "op_sub";
        case '*': return "op_mul";
        case '/': return "op_div";
        case '%': return "op_mod";
        case 'P': return "op_pow";
        case '&': return "op_bitand";
        case '|': return "op_bitor";
        case '^': return "op_bitxor";
        case 's': return "op_shl";
        case 'r': return "op_shr";
        case 'z': return "op_ushr";
        default: return nullptr;
    }
}

bool Checker::check_compound_op(struct ast *target, struct ast *value, const TypeNode *target_type, int op, bool enforce_target, Env &env, const TypeNode *&result_out){
    result_out = type_any();
    if (!value)
        return true;
    if (const char *method_name = compound_user_method_name(op)) {
        const TypeNode *left = unwrap_ref_type(target_type);
        structtype_lookup_result lookup;
        if (left && left->kind == TYPE_NAMED &&
            lookup_named_type(left, lookup)) {
            const type_def *def =
                lookup.structure
                    ? static_cast<const type_def *>(lookup.structure)
                    : (lookup.enumeration
                           ? static_cast<const type_def *>(lookup.enumeration)
                           : nullptr);
            std::shared_ptr<function_def> method =
                def ? structtype_method(def, method_name) : nullptr;
            if (method && method->code &&
                !structtype_is_constructor(method.get())) {
                FunctionSig sig =
                    method_signature_from_code(method->code.get());
                if (!sig.params.empty() || sig.variadic) {
                    std::vector<ast *> args{value};
                    if (!check_call_args(sig, args, env, true))
                        return false;
                    const TypeNode *result = signature_result_type(sig);
                    result_out = result;
                    if (!enforce_target || !target_type ||
                        target_type->kind == TYPE_ANY)
                        return true;
                    if (scalar_implicit_conversion(result, target_type) ||
                        match_type(result, target_type) !=
                            MatchResult::Mismatch)
                        return true;
                    const bool runtime_construct =
                        target && (target->nodetype == 'N' ||
                                   target->nodetype == 'j');
                    if (runtime_construct &&
                        can_construct_value(target_type, result))
                        return true;
                    char diagnostic[512];
                    std::snprintf(diagnostic, sizeof(diagnostic),
                                  "expected %s, got %s",
                                  type_display(target_type),
                                  type_display(result));
                    report_error(target->line, target->column, diagnostic);
                    return false;
                }
            }
        }
    }
    const TypeNode *rhs = infer(value, env);
    bool invalid = false;
    std::string message;
    const TypeNode *result =
        compound_result_type(op, target_type, rhs, invalid, message);
    if (invalid) {
        report_error(target->line, target->column, message.c_str());
        return false;
    }
    /* An inferred int target can become float when the exponent is
     * negative at runtime, so keep the static type loose there. */
    if (op == 'P' && !enforce_target && result &&
        result->kind == TYPE_INT)
        result = type_builtin(TYPE_NUMBER);
    result_out = result;
    if (!enforce_target || !target_type ||
        target_type->kind == TYPE_ANY)
        return true;
    if (match_type(result, target_type) == MatchResult::Mismatch) {
        char diagnostic[512];
        std::snprintf(diagnostic, sizeof(diagnostic),
                      "expected %s, got %s",
                      type_display(target_type), type_display(result));
        report_error(target->line, target->column, diagnostic);
        return false;
    }
    return true;
}

bool Checker::check_lvalue(struct ast *target, struct ast *&value, Env &env, bool compound, int op){
    if (!target)
        return true;
    const TypeNode *target_type = type_any();
    if (!resolve_lvalue(target, env, target_type, true))
        return false;
    if (!value)
        return true;
    if (compound) {
        const TypeNode *result = type_any();
        return check_compound_op(target, value, target_type, op, true,
                                 env, result);
    }
    bool force_element =
        target->nodetype == 'G' || needs_static_check(target_type);
    /* Element and field writes read a strong ref as its target snapshot;
     * rewrite the value so the runtime stores the snapshot, matching the
     * write method's parameter type. */
    const TypeNode *known = nullptr;
    if (target->nodetype == 'G' || target->nodetype == 'j')
        unwrap_literal_element(value, target_type, env, &known);
    if (target->nodetype == 'j')
        return check_store_expr(value, target_type, env, force_element);
    return check_expr_known(value, target_type, env, false, force_element,
                            false, known);
}

bool Checker::resolve_lvalue(struct ast *node, Env &env,
                             const TypeNode *&out_type, bool direct){
    if (!node) {
        out_type = type_any();
        return true;
    }
    if (node->nodetype == 'N') {
        const char *name = ((struct symref *)node)->name;
        const VarInfo *info = env.lookup(name ? name : "");
        if (info && info->readonly) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "cannot assign to read-only %s",
                          name ? name : "value");
            report_error(node->line, node->column, message);
            out_type = type_any();
            return false;
        }
        if (direct && name && std::strcmp(name, "self") == 0) {
            report_error(node->line, node->column,
                         "cannot assign to self; assign members or "
                         "return a new value");
            out_type = type_any();
            return false;
        }
        out_type = lookup_name(name, env);
        return true;
    }
    if (node->nodetype == NODE_CAST) {
        report_error(node->line, node->column,
                     "cannot assign through 'as'");
        out_type = type_any();
        return false;
    }
    if (node->nodetype == NODE_REF_TARGET) {
        const TypeNode *base = infer(node->l, env);
        out_type = base && base->kind == TYPE_REF && !base->args.empty()
                       ? base->args[0]
                       : type_any();
        return true;
    }
    if (ast_is_slice_call(node)) {
        struct ast *container = NULL;
        struct ast *bounds[3] = {NULL, NULL, NULL};
        ast_slice_call_parts(node, &container, &bounds[0], &bounds[1],
                             &bounds[2]);
        const TypeNode *base_type = infer(container, env);
        const TypeNode *bound_expected =
            type_nullable(type_builtin(TYPE_INT));
        for (struct ast *bound : bounds) {
            if (!bound)
                continue;
            if (!check_expr(bound, bound_expected, env, false, true))
                return false;
        }
        if (base_type->kind == TYPE_LIST || base_type->kind == TYPE_BYTES) {
            out_type = base_type;
            return true;
        }
        if (base_type->kind == TYPE_STRING) {
            report_error(node->line, node->column,
                         "string slice is not assignable");
            out_type = type_any();
            return false;
        }
        if (base_type->kind == TYPE_NAMED ||
            base_type->kind == TYPE_VAR) {
            const TypeNode *set_method =
                method_value_type(base_type, "set_slice_range");
            if (set_method && type_is_function_signature(set_method) &&
                type_function_param_count(set_method) >= 4) {
                out_type = type_function_param(set_method, 3);
                return true;
            }
            if (method_value_type(base_type, "slice_range")) {
                report_error(node->line, node->column,
                             "type does not support slice assignment; "
                             "implement set_slice_range / MutableSliceable");
                out_type = type_any();
                return false;
            }
        }
        infer(node, env);
        out_type = type_any();
        return true;
    }
    if (node->nodetype == 'j') {
        const TypeNode *base_type = type_any();
        if (!resolve_lvalue(node->l, env, base_type, false))
            return false;
        out_type = field_type(base_type, node, env);
        return true;
    }
    if (node->nodetype == 'G') {
        const TypeNode *base_type = type_any();
        if (!resolve_lvalue(node->l, env, base_type, false))
            return false;
        if (base_type->kind == TYPE_DICT) {
            const TypeNode *key_type =
                base_type->args.empty() ? type_any()
                                        : base_type->args[0];
            if (!check_expr(node->r, key_type, env, false, true))
                return false;
            out_type = base_type->args.size() < 2
                           ? type_any()
                           : base_type->args[1];
            return true;
        }
        if (base_type->kind == TYPE_LIST ||
            base_type->kind == TYPE_DEQUE) {
            if (!check_expr(node->r, type_builtin(TYPE_INT), env, false,
                            false))
                return false;
            out_type = base_type->args.empty() ? type_any()
                                               : base_type->args[0];
            return true;
        }
        if (base_type->kind == TYPE_NAMED ||
            base_type->kind == TYPE_VAR) {
            structtype_lookup_result lookup;
            const bool concrete_user_type =
                base_type->kind == TYPE_NAMED &&
                lookup_type_node(base_type, lookup) && !lookup.protocol &&
                (lookup.structure || lookup.enumeration);
            const TypeNode *at_method =
                method_value_type(base_type, "at");
            const TypeNode *set_at_method =
                method_value_type(base_type, "set_at");
            const TypeNode *checker =
                at_method ? at_method : set_at_method;
            if (checker && type_is_function_signature(checker) &&
                type_function_param_count(checker) >= 1) {
                if (!check_expr(node->r, type_function_param(checker, 0),
                                env, false, true))
                    return false;
            } else if (concrete_user_type) {
                char message[256];
                std::snprintf(message, sizeof(message),
                              "type %s is not indexable; implement at / "
                              "Indexable",
                              type_display(base_type));
                report_error(node->line, node->column, message);
                infer(node->r, env);
                out_type = type_any();
                return false;
            }
            if (set_at_method &&
                type_is_function_signature(set_at_method) &&
                type_function_param_count(set_at_method) >= 2)
                out_type = type_function_param(set_at_method, 1);
            else if (at_method && type_is_function_signature(at_method))
                out_type = type_function_result(at_method);
            else
                out_type = type_any();
            return true;
        }
        infer(node->l, env);
        infer(node->r, env);
        out_type = type_any();
        return true;
    }
    infer(node, env);
    out_type = type_any();
    return true;
}


} // namespace detail
} // namespace typecheck
} // namespace ski
