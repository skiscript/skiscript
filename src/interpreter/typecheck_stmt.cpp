#include "typecheck_checker.h"

namespace ski {
namespace typecheck {
namespace detail {

namespace {

/* Keep the members of a union that match any of the patterns.  Unknown or
 * non-matching inputs stay conservative and return the original type. */
const TypeNode *narrow_any_of(const TypeNode *type,
                              const std::vector<const TypeNode *> &patterns) {
    if (!type || patterns.empty())
        return type;
    if (type->nullable) {
        const TypeNode *inner =
            type_container(type->kind, type->args, false);
        const TypeNode *narrowed = narrow_any_of(inner, patterns);
        for (const TypeNode *pattern : patterns) {
            if (pattern && pattern->kind == TYPE_NULL)
                return type_container(
                    TYPE_UNION, {narrowed, type_builtin(TYPE_NULL)});
        }
        return narrowed;
    }
    if (type->kind != TYPE_UNION)
        return type;
    std::vector<const TypeNode *> kept;
    for (const TypeNode *member : type->args) {
        bool matched = false;
        for (const TypeNode *pattern : patterns) {
            if (match_type(member, pattern) != MatchResult::Mismatch ||
                match_type(pattern, member) != MatchResult::Mismatch) {
                matched = true;
                break;
            }
        }
        if (matched)
            kept.push_back(member);
    }
    if (kept.empty() || kept.size() == type->args.size())
        return type;
    if (kept.size() == 1)
        return kept[0];
    return type_container(TYPE_UNION, kept);
}

/* True when the lambda body mentions `name`.  Shadowing scopes define the
 * name in a child environment, so a pre-bound outer meaning stays harmless. */
bool lambda_refers_to(const struct ast *node, const char *name) {
    bool found = false;
    ski::ast_analysis::walk_ast(
        node, [&](const struct ast *item) {
            if (found)
                return ski::ast_analysis::AstWalkAction::Stop;
            if (item && item->nodetype == 'N') {
                const char *ref = ((const struct symref *)item)->name;
                if (ref && std::strcmp(ref, name) == 0)
                    found = true;
            }
            return ski::ast_analysis::AstWalkAction::Continue;
        });
    return found;
}

/* Conservative "this statement never falls through" test, used to narrow
 * the statements after an if whose branch always returns / unwinds. */
bool stmt_terminates(const struct ast *stmt) {
    if (!stmt)
        return false;
    switch (stmt->nodetype) {
        case 'R':
        case 'u':
        case 'v':
        case NODE_GOTO:
            return true;
        case 'L':
            return stmt_terminates(stmt->l) || stmt_terminates(stmt->r);
        case 'X':
            return stmt_terminates(((const struct nscope *)stmt)->ast);
        case NODE_FUNCTION_BODY:
            return stmt_terminates(stmt->l);
        case 'g':
            return stmt_terminates(
                ((const struct label_node *)stmt)->stmt);
        case 'I':
        case 'T': {
            const struct flow *flow = (const struct flow *)stmt;
            return stmt_terminates(flow->tl) &&
                   stmt_terminates(flow->el);
        }
        default:
            return false;
    }
}

} // namespace

namespace {

bool var_info_equal(const VarInfo &a, const VarInfo &b) {
    return a.type == b.type && a.declared == b.declared &&
           a.fixed == b.fixed && a.exported == b.exported &&
           a.readonly == b.readonly && a.implicit_any == b.implicit_any;
}

} // namespace

EnvState Checker::snapshot_env_state(Env &env){
    EnvState state;
    for (Env *scope = &env; scope; scope = scope->parent) {
        EnvStateLayer layer;
        layer.scope = scope;
        layer.vars = scope->vars;
        layer.narrowed_paths = scope->narrowed_paths;
        state.push_back(std::move(layer));
    }
    return state;
}

void Checker::install_env_state(const EnvState &state){
    for (const EnvStateLayer &layer : state) {
        layer.scope->vars = layer.vars;
        layer.scope->narrowed_paths = layer.narrowed_paths;
    }
}

void Checker::merge_env_states(const EnvState &base,
                               const std::vector<EnvState> &branches,
                               bool include_base){
    if (branches.empty()) {
        install_env_state(base);
        return;
    }
    for (std::size_t i = 0; i < base.size(); ++i) {
        Env *scope = base[i].scope;
        std::vector<const EnvStateLayer *> layers;
        bool aligned = true;
        for (const EnvState &state : branches) {
            if (i >= state.size() || state[i].scope != scope) {
                aligned = false;
                break;
            }
            layers.push_back(&state[i]);
        }
        if (!aligned)
            continue;
        std::unordered_set<std::string> keys;
        for (const auto &entry : base[i].vars)
            keys.insert(entry.first);
        for (const EnvStateLayer *layer : layers)
            for (const auto &entry : layer->vars)
                keys.insert(entry.first);
        std::unordered_map<std::string, VarInfo> merged_vars;
        for (const std::string &key : keys) {
            auto base_it = base[i].vars.find(key);
            VarInfo info;
            bool have_info = false;
            if (base_it != base[i].vars.end()) {
                info = base_it->second;
                have_info = true;
            }
            const TypeNode *joined = nullptr;
            bool any_implicit = false;
            if (include_base && base_it != base[i].vars.end()) {
                joined = base_it->second.type;
                any_implicit = base_it->second.implicit_any;
            }
            for (const EnvStateLayer *layer : layers) {
                auto it = layer->vars.find(key);
                const VarInfo *value =
                    it != layer->vars.end()
                        ? &it->second
                        : (base_it != base[i].vars.end() ? &base_it->second
                                                         : nullptr);
                if (!value)
                    continue;
                joined = joined ? join_types(joined, value->type)
                                : value->type;
                any_implicit = any_implicit || value->implicit_any;
                if (!have_info) {
                    info = *value;
                    have_info = true;
                }
            }
            if (!have_info)
                continue;
            if (!joined)
                joined = info.type;
            info.type = joined;
            info.implicit_any =
                joined && joined->kind == TYPE_ANY ? any_implicit : false;
            merged_vars[key] = info;
        }
        scope->vars = std::move(merged_vars);

        /* Keep a narrowed-path fact only when every contributing branch
         * preserves it unchanged; any invalidation or narrowing difference
         * falls back to the underlying variable type. */
        std::unordered_map<std::string, VarInfo> merged_paths;
        for (const auto &entry : base[i].narrowed_paths) {
            bool keep = true;
            for (const EnvStateLayer *layer : layers) {
                auto it = layer->narrowed_paths.find(entry.first);
                if (it == layer->narrowed_paths.end() ||
                    !var_info_equal(it->second, entry.second)) {
                    keep = false;
                    break;
                }
            }
            if (keep)
                merged_paths[entry.first] = entry.second;
        }
        scope->narrowed_paths = std::move(merged_paths);
    }
}

bool Checker::check_stmt(struct ast *stmt, Env &env){
    if (!stmt)
        return true;
    switch (stmt->nodetype) {
        case 'D': {
            struct symdef *def = (struct symdef *)stmt;
            const char *name = def->name ? def->name : "";
            /* A recursive lambda is not in scope in its own initializer, but
             * nothing else can give the name a meaning here: pre-bind the
             * annotated parameter signature so each branch is still checked
             * (the result stays `any` unless it was annotated).  An existing
             * outer binding keeps its shadowing semantics. */
            if (def->v && def->v->nodetype == 'Z' && *name &&
                !env.lookup(name) && lambda_refers_to(def->v, name)) {
                struct funcdef *lambda = (struct funcdef *)def->v;
                if (!lambda->is_generator) {
                    FunctionSig sig = signature_from_symlist(lambda->sl);
                    sig.result =
                        lambda->ret_type
                            ? type_from_constraint(lambda->ret_type)
                            : type_any();
                    env.define(name, function_type_from_sig(sig), false);
                }
            }
            const TypeNode *declared = type_any();
            bool fixed = false;
            if (def->type) {
                declared = type_from_constraint(def->type);
                fixed = true;
                if (!check_type_contracts(declared, def->line,
                                          def->column))
                    return false;
                if (def->v &&
                    !check_store_expr(def->v, declared, env,
                                      needs_static_check(declared)))
                    return false;
            } else {
                declared = def->v ? infer(def->v, env) : type_any();
            }
            invalidate_root_facts(env, name);
            env.define(name, declared, fixed);
            if (def->type)
                env.vars[name].implicit_any = false;
            if (mode() == Mode::Strict) {
                auto binding = env.vars.find(name);
                if (binding != env.vars.end() &&
                    binding->second.implicit_any) {
                    std::string message =
                        "cannot infer a type for " + std::string(name) +
                        "; annotate it";
                    report_warning(def->line, def->column,
                                   message.c_str());
                }
            }
            if (def->exported) {
                env.vars[name].exported = true;
                if (!package.empty()) {
                    VarInfo info;
                    info.type = declared;
                    info.fixed = fixed;
                    info.exported = true;
                    g_exported_types[package][name] = info;
                }
            }
            return true;
        }
        case NODE_DESTRUCTURE: {
            struct destructure_node *d =
                (struct destructure_node *)stmt;
            bool fixed = expr_fixed(d->value, env);
            const TypeNode *value_type = infer(d->value, env);
            /* A loop pattern destructures an element whose type may be
             * unknown on the inference re-check; let the runtime verify it
             * instead of rejecting the pattern. */
            bool loop_pattern = false;
            if (d->value && d->value->nodetype == 'N') {
                const char *name = ((struct symref *)d->value)->name;
                loop_pattern =
                    name &&
                    (std::strncmp(name, "#forpat", 7) == 0 ||
                     std::strncmp(name, "#forpair", 8) == 0);
            }
            bind_pattern_types(d->pattern, value_type, env, fixed,
                               loop_pattern);
            return true;
        }
        case '=': {
            struct symasgn *asgn = (struct symasgn *)stmt;
            return check_assignment(asgn->target, asgn->v, env, false);
        }
        case 'a': {
            struct compound_asgn *asgn =
                (struct compound_asgn *)stmt;
            return check_assignment(asgn->target, asgn->v, env, true,
                                    asgn->op);
        }
        case 'U': {
            struct incdec_node *inc = (struct incdec_node *)stmt;
            invalidate_lvalue_facts(inc->target, env);
            const TypeNode *type = type_any();
            if (!resolve_lvalue(inc->target, env, type, true))
                return false;
            return true;
        }
        case 'X': {
            Env child;
            child.parent = &env;
            return check_stmt(((struct nscope *)stmt)->ast, child);
        }
        case 'L':
            return check_stmt(stmt->l, env) &&
                   check_stmt(stmt->r, env);
        case 'I':
        case 'T': {
            struct flow *f = (struct flow *)stmt;
            NarrowFacts positive;
            NarrowFacts negative;
            if (!check_condition(f->cond, env, positive, negative))
                return false;
            const bool then_terminates = stmt_terminates(f->tl);
            const bool else_terminates = stmt_terminates(f->el);
            EnvState base = snapshot_env_state(env);
            Env then_env;
            then_env.parent = &env;
            then_env.flow_region = true;
            apply_narrow_facts(then_env, env, positive);
            if (!check_stmt(f->tl, then_env)) {
                install_env_state(base);
                return false;
            }
            EnvState then_state = snapshot_env_state(env);
            install_env_state(base);
            EnvState else_state;
            if (f->el) {
                Env else_env;
                else_env.parent = &env;
                else_env.flow_region = true;
                apply_narrow_facts(else_env, env, negative);
                if (!check_stmt(f->el, else_env)) {
                    install_env_state(base);
                    return false;
                }
                else_state = snapshot_env_state(env);
            }
            std::vector<EnvState> states;
            if (!then_terminates)
                states.push_back(std::move(then_state));
            if (f->el) {
                if (!else_terminates)
                    states.push_back(std::move(else_state));
                merge_env_states(base, states, false);
            } else {
                /* No else branch: the fall-through path keeps the pre-if
                 * variable types joined with the then-branch state. */
                merge_env_states(base, states, true);
            }
            /* The continuation is only reached through the branch that did
             * not terminate, so its facts hold afterwards. */
            if (then_terminates && !else_terminates)
                apply_narrow_facts(env, env, negative);
            else if (else_terminates && !then_terminates)
                apply_narrow_facts(env, env, positive);
            return true;
        }
        case 'W': {
            struct flow *f = (struct flow *)stmt;
            NarrowFacts positive;
            NarrowFacts negative;
            if (!check_condition(f->cond, env, positive, negative))
                return false;
            EnvState base = snapshot_env_state(env);
            Env child;
            child.parent = &env;
            child.flow_region = true;
            apply_narrow_facts(child, env, positive);
            if (!check_stmt(f->tl, child)) {
                install_env_state(base);
                return false;
            }
            EnvState body_state = snapshot_env_state(env);
            std::vector<EnvState> states;
            states.push_back(std::move(body_state));
            /* The loop body may run zero times. */
            merge_env_states(base, states, true);
            return true;
        }
        case 'E': {
            struct flow *f = (struct flow *)stmt;
            Env child;
            child.parent = &env;
            if (!check_stmt(f->tl, child))
                return false;
            return check_expr(f->cond, type_any(), env, false, false);
        }
        case 'P': {
            struct forloop *f = (struct forloop *)stmt;
            Env child;
            child.parent = &env;
            if (!check_stmt(f->init, child))
                return false;
            if (!check_expr(f->cond, type_any(), child, false, false))
                return false;
            EnvState base = snapshot_env_state(env);
            child.flow_region = true;
            if (!check_stmt(f->step, child) ||
                !check_stmt(f->body, child)) {
                install_env_state(base);
                return false;
            }
            EnvState body_state = snapshot_env_state(env);
            std::vector<EnvState> states;
            states.push_back(std::move(body_state));
            /* Step/body may not run at all. */
            merge_env_states(base, states, true);
            return true;
        }
        case 'F': {
            struct forinloop *f = (struct forinloop *)stmt;
            try_mark_range_fast(f, env);
            bool fixed = expr_fixed(f->iterable, env);
            const TypeNode *iterable = infer(f->iterable, env);
            const bool via_ref = iterable && iterable->kind == TYPE_REF;
            const TypeNode *iterable_source =
                via_ref ? type_element(iterable, 0) : iterable;
            const TypeNode *element = NULL;
            bool user_iterable = false;

            if (iterable_source && iterable_source->kind == TYPE_NAMED) {
                structtype_lookup_result lookup;
                if (lookup_named_type(iterable_source, lookup)) {
                    if (lookup.protocol &&
                        lookup.protocol->builtin_kind ==
                            PROTOCOL_BUILTIN_ITERABLE) {
                        element = iterable_source->args.empty()
                                      ? type_any()
                                      : iterable_source->args[0];
                        if (!via_ref) {
                            rewrite_iterable_call(f);
                            infer(f->iterable, env);
                        }
                        user_iterable = true;
                    } else if (lookup.protocol) {
                        std::string message =
                            std::string("proto ") +
                            type_display(iterable) +
                            " is not iterable; use an Iterable value";
                        report_error(f->line, f->column, message.c_str());
                        return false;
                    } else {
                        const type_def *def =
                            lookup.structure
                                ? static_cast<const type_def *>(
                                      lookup.structure)
                                : static_cast<const type_def *>(
                                      lookup.enumeration);
                        if (def) {
                            const TypeNode *user_element = NULL;
                            bool has_method = false;
                            if (user_iterable_element(
                                    iterable_source, def, &user_element,
                                    &has_method)) {
                                element = user_element;
                                if (!via_ref) {
                                    rewrite_iterable_call(f);
                                    infer(f->iterable, env);
                                }
                                user_iterable = true;
                            } else if (has_method) {
                                std::string message =
                                    std::string("type ") +
                                    type_display(iterable) +
                                    " does not implement Iterable; "
                                    "iter must return generator[T]";
                                report_error(f->line, f->column,
                                             message.c_str());
                                return false;
                            } else {
                                std::string message =
                                    std::string("type ") +
                                    type_display(iterable) +
                                    " is not iterable";
                                report_error(f->line, f->column,
                                             message.c_str());
                                return false;
                            }
                        }
                    }
                }
            }
            if (!user_iterable)
                element = iterable_element(iterable_source, false);
            if (!element)
                element = type_any();

            EnvState base = snapshot_env_state(env);
            auto run_body = [&](Env &body_env) -> bool {
                body_env.flow_region = true;
                if (!check_stmt(f->body, body_env)) {
                    install_env_state(base);
                    return false;
                }
                EnvState body_state = snapshot_env_state(env);
                std::vector<EnvState> states;
                states.push_back(std::move(body_state));
                /* A for-in body may run zero times. */
                merge_env_states(base, states, true);
                return true;
            };
            Env child;
            child.parent = &env;
            if (f->value_name) {
                if (!user_iterable && iterable->kind == TYPE_DICT) {
                    const TypeNode *key =
                        iterable->args.empty() ? type_any()
                                               : iterable->args[0];
                    const TypeNode *value =
                        iterable->args.size() > 1 ? iterable->args[1]
                                                  : type_any();
                    child.define(f->name ? f->name : "", key, fixed);
                    child.define(f->value_name, value, fixed);
                    return run_body(child);
                }
                if (!user_iterable &&
                    (iterable_source->kind == TYPE_ANY ||
                     iterable_source->kind == TYPE_VAR ||
                     element->kind == TYPE_ANY ||
                     element->kind == TYPE_VAR)) {
                    child.define(f->name ? f->name : "",
                                 type_any(), fixed);
                    child.define(f->value_name, type_any(), fixed);
                    bool ok = run_body(child);
                    if (ok)
                        rewrite_pair_forin(f);
                    return ok;
                }
                if (element->kind != TYPE_PAIR &&
                    element->kind != TYPE_TUPLE) {
                    std::string message =
                        std::string("two-variable for-in over ") +
                        type_display(iterable) +
                        " requires pair/tuple elements";
                    report_error(f->line, f->column, message.c_str());
                    return false;
                }
                if (element->args.size() != 2) {
                    std::string message =
                        std::string("two-variable for-in requires a "
                                    "pair or 2-tuple, got ") +
                        type_display(element);
                    report_error(f->line, f->column, message.c_str());
                    return false;
                }
                child.define(f->name ? f->name : "",
                             element->args[0], fixed);
                child.define(f->value_name, element->args[1], fixed);
                bool ok = run_body(child);
                if (ok)
                    rewrite_pair_forin(f);
                return ok;
            }
            child.define(f->name ? f->name : "", element, fixed);
            return run_body(child);
        }
        case 'S': {
            struct switch_node *s = (struct switch_node *)stmt;
            if (!check_expr(s->expr, type_any(), env, false, false))
                return false;
            std::string subject_path;
            const bool has_subject_path =
                narrow_path(s->expr, subject_path);
            const bool simple_subject =
                has_subject_path &&
                subject_path.find('.') == std::string::npos;
            const VarInfo *subject_info =
                simple_subject ? env.lookup(subject_path) : nullptr;
            const TypeNode *subject =
                subject_info ? subject_info->type : nullptr;
            const TypeNode *subject_declared =
                subject_info
                    ? (subject_info->declared ? subject_info->declared
                                              : subject_info->type)
                    : nullptr;

            /* Types of all case values; `default` excludes all of them. */
            std::unordered_map<const struct case_node *,
                               std::vector<const TypeNode *>>
                case_types;
            std::vector<const TypeNode *> all_case_types;
            for (struct case_node *c = (struct case_node *)s->cases; c;
                 c = (struct case_node *)c->next) {
                std::vector<const TypeNode *> types;
                for (struct ast *item = c->values; item;) {
                    struct ast *value = item;
                    if (item->nodetype == 'l') {
                        value = ((struct list_node *)item)->value;
                        item = ((struct list_node *)item)->next;
                    } else {
                        item = nullptr;
                    }
                    /* Only literal case values narrow; other
                     * expressions keep their existing validation. */
                    const TypeNode *type = nullptr;
                    if (value && value->nodetype == 'V') {
                        type = value_static_type(
                            ((const struct val *)value)->val);
                    } else if (value && value->nodetype == 'M' &&
                               value->l && value->l->nodetype == 'V') {
                        const struct value_t *inner =
                            ((const struct val *)value->l)->val;
                        if (inner && inner->type == T_int)
                            type = type_builtin(TYPE_INT);
                        else if (inner && inner->type == T_float)
                            type = type_builtin(TYPE_FLOAT);
                    }
                    if (type) {
                        types.push_back(type);
                        all_case_types.push_back(type);
                    }
                }
                case_types[c] = std::move(types);
            }
            EnvState base = snapshot_env_state(env);
            bool has_default = false;
            std::vector<EnvState> states;
            for (struct case_node *c = (struct case_node *)s->cases; c;
                 c = (struct case_node *)c->next) {
                if (!c->values)
                    has_default = true;
                install_env_state(base);
                Env child;
                child.parent = &env;
                child.flow_region = true;
                if (subject && has_subject_path) {
                    const TypeNode *narrowed = subject;
                    if (c->values) {
                        narrowed =
                            narrow_any_of(subject, case_types[c]);
                    } else {
                        for (const TypeNode *type : all_case_types)
                            narrowed = narrow_exclude(narrowed, type);
                    }
                    if (narrowed != subject) {
                        if (simple_subject) {
                            child.define(subject_path, narrowed, true);
                            child.vars[subject_path].declared =
                                subject_declared;
                        } else {
                            VarInfo info;
                            info.type = narrowed;
                            info.declared = subject;
                            info.fixed = true;
                            child.narrowed_paths[subject_path] = info;
                        }
                    }
                }
                if (!check_stmt(c->body, child)) {
                    install_env_state(base);
                    return false;
                }
                if (!stmt_terminates(c->body))
                    states.push_back(snapshot_env_state(env));
            }
            merge_env_states(base, states, !has_default);
            return true;
        }
        case NODE_MATCH: {
            struct match_node *match = (struct match_node *)stmt;
            const TypeNode *subject = infer(match->expr, env);
            std::vector<const TypeNode *> excluded;
            EnvState base = snapshot_env_state(env);
            bool has_catch_all = false;
            std::vector<EnvState> states;
            for (struct match_arm *arm =
                     (struct match_arm *)match->arms;
                 arm; arm = (struct match_arm *)arm->next) {
                install_env_state(base);
                Env child;
                child.flow_region = true;
                const struct pattern_node *type_pattern =
                    prepare_match_arm(match->expr, subject, arm,
                                      excluded, env, child);
                if (!check_expr(arm->guard, type_any(), child, false,
                                false) ||
                    !check_stmt(arm->body, child)) {
                    install_env_state(base);
                    return false;
                }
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
                if (!stmt_terminates(arm->body))
                    states.push_back(snapshot_env_state(env));
                if (type_pattern && type_pattern->type && !arm->guard) {
                    const TypeNode *pattern =
                        type_from_constraint(type_pattern->type);
                    if (pattern->kind != TYPE_INVALID)
                        excluded.push_back(pattern);
                }
            }
            merge_env_states(base, states, !has_catch_all);
            return true;
        }
        case 'R': {
            struct fnret *ret = (struct fnret *)stmt;
            const TypeNode *expected =
                return_types.empty() ? NULL : return_types.back();
            if (!expected) {
                if (ret->v) {
                    const TypeNode *actual = infer(ret->v, env);
                    if (actual && !inferred_return_types.empty())
                        inferred_return_types.back().push_back(actual);
                }
                return true;
            }
            return check_return_expr(ret->v, expected, env, stmt->line,
                                     stmt->column);
        }
        case 'Z':
            return check_funcdef((struct funcdef *)stmt, env);
        case 'Y':
            return check_struct_decl((struct struct_node *)stmt, env);
        case '<':
            return check_enum_decl((struct enum_node *)stmt, env);
        case 'H':
            return check_impl_decl((struct impl_node *)stmt, env);
        case 't': {
            /*
             * Protocol type parameters are stored with the runtime
             * protocol definition and used for structural method
             * matching.  Method-level type parameters are not allowed.
             */
            return true;
        }
        case 'J': {
            struct import_node *imp = (struct import_node *)stmt;
            std::string path = imp->path ? imp->path : "";
            if (!path.empty() && path[0] == '\x02')
                path.erase(0, 1);
            if (imp->selections) {
                for (const struct import_selection *sel = imp->selections;
                     sel; sel = sel->next) {
                    const char *binding =
                        sel->alias ? sel->alias : sel->name;
                    if (!binding || !*binding)
                        continue;
                    const TypeNode *type = type_any();
                    bool fixed = false;
                    const std::string &selected =
                        sel->name ? sel->name : "";
                    auto pkg_it = g_exported_types.find(path);
                    if (pkg_it != g_exported_types.end()) {
                        auto type_it = pkg_it->second.find(selected);
                        if (type_it != pkg_it->second.end()) {
                            type = type_it->second.type;
                            fixed = type_it->second.fixed;
                        }
                    }
                    env.define(binding, type, fixed);
                    g_selective_imports[source][binding] = path;
                    g_selective_import_names[source][binding] = selected;
                }
                return true;
            }
            std::string alias =
                imp->alias ? imp->alias : last_path_component(path);
            if (!alias.empty())
                g_import_aliases[source][alias] = path;
            return true;
        }
        case 'o': {
            struct on_error_node *handler =
                (struct on_error_node *)stmt;
            warn_launch_on_error(stmt);
            if (!check_expr(handler->call, type_any(), env, false,
                            false))
                return false;
            Env child;
            child.parent = &env;
            child.define(handler->name ? handler->name : "",
                         type_builtin(TYPE_ERROR));
            return check_stmt(handler->body, child);
        }
        case 'n':
            return check_expr(stmt->l, type_any(), env, false, false);
        case 'u':
        case 'v':
        case 'p':
            return check_expr(((struct control_stmt *)stmt)->value,
                              type_any(), env, false, false);
        case 'g':
            return check_stmt(((struct label_node *)stmt)->stmt, env);
        case NODE_FUNCTION_BODY:
            return check_stmt(stmt->l, env);
        case NODE_GOTO:
            return true;
        case 'K':
            return check_stmt(((struct package_node *)stmt)->body, env);
        default:
            return check_expr(stmt, type_any(), env, false, false);
    }
}

const struct pattern_node *Checker::prepare_match_arm(
    const struct ast *subject_expr, const TypeNode *subject,
    const struct match_arm *arm, std::vector<const TypeNode *> &excluded,
    Env &env, Env &child) {
    child.parent = &env;
    const struct pattern_node *type_pattern = NULL;
    if (arm->pattern) {
        const struct ast *inner = arm->pattern;
        while (inner &&
               ((const struct pattern_node *)inner)->nodetype ==
                   NODE_PATTERN_AS)
            inner = ((const struct pattern_node *)inner)->items;
        if (inner &&
            ((const struct pattern_node *)inner)->nodetype ==
                NODE_PATTERN_TYPE)
            type_pattern = (const struct pattern_node *)inner;
    }
    const bool fixed =
        expr_fixed(const_cast<struct ast *>(subject_expr), env);
    std::string subject_path;
    bool has_subject_path = narrow_path(subject_expr, subject_path);
    bool simple_subject =
        has_subject_path && subject_path.find('.') == std::string::npos;
    const VarInfo *subject_info =
        simple_subject ? env.lookup(subject_path) : NULL;
    if (simple_subject && (!subject_info || !subject_info->fixed)) {
        has_subject_path = false;
        subject_info = NULL;
    }
    const TypeNode *subject_original =
        subject_info ? subject_info->type : subject;
    if (has_subject_path) {
        const TypeNode *narrowed = subject_original;
        for (const TypeNode *pattern : excluded)
            narrowed = narrow_exclude(narrowed, pattern);
        if (type_pattern && type_pattern->type) {
            const TypeNode *pattern =
                type_from_constraint(type_pattern->type);
            if (pattern->kind != TYPE_INVALID)
                narrowed = narrow_include(narrowed, pattern);
        }
        if (narrowed != subject_original) {
            if (simple_subject) {
                child.define(subject_path, narrowed, true);
                child.vars[subject_path].declared =
                    subject_info->declared ? subject_info->declared
                                           : subject_info->type;
            } else {
                VarInfo info;
                info.type = narrowed;
                info.declared = subject_original;
                info.fixed = true;
                child.narrowed_paths[subject_path] = info;
            }
        }
    }
    if (arm->pattern)
        bind_pattern_types(arm->pattern, subject, child, fixed);
    return type_pattern;
}


} // namespace detail
} // namespace typecheck
} // namespace ski
