#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

bool Checker::check_assignment(struct ast *target, struct ast *&value, Env &env, bool compound, int op){
    if (!target)
        return true;
    invalidate_lvalue_facts(target, env);
    if (target->nodetype == 'N') {
        const char *name = ((struct symref *)target)->name;
        if (name && std::strcmp(name, "self") == 0) {
            report_error(target->line, target->column,
                         "cannot assign to self; assign members or "
                         "return a new value");
            if (value)
                check_expr(value, type_any(), env, false, false);
            return false;
        }
        Env *owner = env.owner_of(name ? name : "");
        VarInfo info = owner
                           ? owner->vars[name ? name : ""]
                           : lookup_var(name ? name : "", env);
        if (info.fixed) {
            const TypeNode *declared_target =
                info.declared ? info.declared : info.type;
            bool ok;
            if (compound) {
                const TypeNode *result = type_any();
                ok = check_compound_op(target, value, declared_target,
                                       op, true, env, result);
            } else {
                ok = check_store_expr(value, declared_target, env,
                                      needs_static_check(declared_target));
            }
            if (info.declared && owner)
                owner->vars[name ? name : ""].type =
                    info.declared;
            return ok;
        }
        if (compound) {
            const TypeNode *result = type_any();
            if (!check_compound_op(target, value, info.type, op, false,
                                   env, result))
                return false;
            if (owner) {
                VarInfo &assigned = owner->vars[name ? name : ""];
                /* A nested assignment may not run (closure / legacy nested
                 * scope), so the owner keeps both possibilities; managed flow
                 * regions merge their branch states explicitly. */
                assigned.type = owner == &env || flow_replaces_writes(env)
                                    ? result
                                    : join_types(assigned.type, result);
                assigned.declared = nullptr;
                assigned.fixed = false;
                if (assigned.exported && !package.empty())
                    g_exported_types[package][name ? name : ""] =
                        assigned;
            }
            return true;
        }
        const TypeNode *rhs =
            value ? infer(value, env) : type_any();
        if (owner) {
            VarInfo &assigned = owner->vars[name ? name : ""];
            assigned.type = owner == &env || flow_replaces_writes(env)
                                ? rhs
                                : join_types(assigned.type, rhs);
            assigned.declared = nullptr;
            assigned.fixed = false;
            if (assigned.exported && !package.empty())
                g_exported_types[package][name ? name : ""] = assigned;
        }
        return true;
    }

    bool fixed = expr_fixed(lvalue_root(target), env);
    if (fixed)
        return check_lvalue(target, value, env, compound, op);

    if (value)
        infer(value, env);
    degrade_inferred_lvalue(target, env);
    return true;
}

bool Checker::needs_constructor_static_check(const TypeNode *expected) {
    if (!expected || expected->kind != TYPE_NAMED)
        return false;
    structtype_lookup_result lookup;
    if (!lookup_named_type(expected, lookup) ||
        lookup.kind != STRUCTTYPE_LOOKUP_STRUCT || !lookup.structure)
        return false;
    std::shared_ptr<function_def> ctor =
        structtype_constructor(lookup.structure);
    if (!ctor || !ctor->code || ctor->code->variadic)
        return false;
    FunctionSig sig = signature_from_symlist(ctor->code->sl, false);
    if (sig.params.empty())
        return false;
    const TypeNode *param = sig.params[0];
    return param && param->kind == TYPE_UNION;
}

bool Checker::can_construct_value(const TypeNode *expected,
                                  const TypeNode *actual) {
    if (!expected || expected->kind != TYPE_NAMED || !actual)
        return false;
    if (actual->kind == TYPE_ANY || actual->kind == TYPE_VAR ||
        actual->kind == TYPE_INVALID)
        return false;
    structtype_lookup_result lookup;
    if (!lookup_named_type(expected, lookup) ||
        lookup.kind != STRUCTTYPE_LOOKUP_STRUCT || !lookup.structure)
        return false;
    std::shared_ptr<function_def> ctor =
        structtype_constructor(lookup.structure);
    if (!ctor || !ctor->code || ctor->code->variadic)
        return false;
    FunctionSig sig = signature_from_symlist(ctor->code->sl, false);
    if (sig.params.empty())
        return false;
    const int required =
        static_cast<int>(sig.params.size()) - sig.optional_params;
    if (required > 1)
        return false;
    const TypeNode *param = sig.params[0];
    if (!param || param->kind == TYPE_ANY)
        return true;
    if (scalar_implicit_conversion(actual, param))
        return true;
    return match_type(actual, param) != MatchResult::Mismatch;
}

} // namespace detail
} // namespace typecheck
} // namespace ski
