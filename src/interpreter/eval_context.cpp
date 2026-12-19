#include "eval_context.h"

#include "diagnostics.h"
#include "gc_roots.h"
#include "refvalue.h"
#include "structtype.h"
#include "typecheck_types.h"
#include "valuetype.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <unordered_set>

namespace {

eval_context &default_context() {
    static thread_local eval_context context;
    return context;
}

thread_local eval_context *current_context = NULL;

void visit_eval_context_roots(void *ctx, gc_mark_fn mark,
                              void *mark_ctx) {
    eval_context *context = static_cast<eval_context *>(ctx);
    if (context && context->control_value)
        mark(mark_ctx, context->control_value);
    if (context && context->eval_statement_result)
        mark(mark_ctx, context->eval_statement_result);
}

} // namespace

eval_context::eval_context() {
    gc_root_mark = gc_roots_push_visitor(
        scopes, this, &visit_eval_context_roots);
}

eval_context::~eval_context() {
    gc_roots_pop(scopes, gc_root_mark);
    if (control_value) {
        freeval(control_value);
        control_value = NULL;
    }
    if (eval_statement_result) {
        freeval(eval_statement_result);
        eval_statement_result = NULL;
    }
    donescope(scopes);
}

eval_context &active_eval_context() {
    if (!current_context)
        set_active_eval_context(&default_context());
    return *current_context;
}

void set_active_eval_context(eval_context *context) {
    current_context = context ? context : &default_context();
    set_active_scope_context(&current_context->scopes);
}

namespace {

/* Frame identities only need to be unique on one thread: per-frame caches
 * keyed by them are thread-local too. */
thread_local std::uint64_t g_type_env_next_id = 1;

void bind_instance_args(std::vector<type_env_binding> &bindings,
                        const struct type_instance *instance,
                        const struct type_def *def) {
    if (!instance || !def)
        return;
    const std::size_t count =
        std::min(def->generic_params.size(), instance->args.size());
    bindings.reserve(bindings.size() + count);
    for (std::size_t i = 0; i < count; ++i) {
        if (!instance->args[i])
            continue;
        bindings.push_back(
            {def->generic_params[i].c_str(), instance->args[i]});
    }
}

/* Definition behind a receiver value, following refs and weak handles.
 * Used to shadow captured bindings with the callee's own parameters even
 * when the receiver's instance no longer carries their arguments. */
const struct type_def *receiver_type_def(const struct value_t *receiver) {
    if (!receiver)
        return nullptr;
    std::unique_ptr<struct value_t, decltype(&freeval)> target(nullptr,
                                                              freeval);
    if (is_ref_value(receiver)) {
        target.reset(ref_iteration_target(
            const_cast<struct value_t *>(receiver)));
        if (target)
            receiver = target.get();
    } else if (is_weak_value(receiver)) {
        std::unique_ptr<struct value_t, decltype(&freeval)> strong(
            ref_upgrade(const_cast<struct value_t *>(receiver)), freeval);
        if (strong && is_ref_value(strong.get())) {
            target.reset(ref_iteration_target(strong.get()));
            if (target)
                receiver = target.get();
        }
    }
    if (receiver->type == T_struct)
        return (const struct type_def *)(
            (const struct struct_value_t *)receiver)->def;
    if (receiver->type == T_enum)
        return (const struct type_def *)(
            (const struct enum_value_t *)receiver)->def;
    const struct type_instance *instance = ref_value_instance(receiver);
    return instance ? instance->def : nullptr;
}

/* Generic arguments of a receiver's interned instance, in declaration
 * order.  A ref receiver contributes its target's instance, or the instance
 * kept on the handle once the target is gone. */
void fill_receiver_bindings(std::vector<type_env_binding> &bindings,
                            const struct value_t *receiver) {
    if (!receiver)
        return;
    std::unique_ptr<struct value_t, decltype(&freeval)> target(nullptr,
                                                              freeval);
    if (is_ref_value(receiver)) {
        target.reset(ref_iteration_target(
            const_cast<struct value_t *>(receiver)));
        if (target)
            receiver = target.get();
    } else if (is_weak_value(receiver)) {
        std::unique_ptr<struct value_t, decltype(&freeval)> strong(
            ref_upgrade(const_cast<struct value_t *>(receiver)), freeval);
        if (strong && is_ref_value(strong.get())) {
            target.reset(ref_iteration_target(strong.get()));
            if (target)
                receiver = target.get();
        }
    }
    if (receiver->type == T_struct) {
        const struct struct_value_t *sv =
            (const struct struct_value_t *)receiver;
        bind_instance_args(bindings, sv->instance, sv->def);
        return;
    }
    if (receiver->type == T_enum) {
        const struct enum_value_t *ev =
            (const struct enum_value_t *)receiver;
        bind_instance_args(bindings, ev->instance, ev->def);
        return;
    }
    /* The target is gone (or not a struct): the handle still knows the
     * instantiation it was created with. */
    const struct type_instance *instance = ref_value_instance(receiver);
    if (instance)
        bind_instance_args(bindings, instance, instance->def);
}

} // namespace

namespace {

const std::string &declared_constraint(
    const std::vector<std::string> &params,
    const std::vector<std::string> &constraints, const char *name) {
    static const std::string empty;
    if (!name)
        return empty;
    for (std::size_t i = 0; i < params.size() && i < constraints.size(); ++i) {
        if (params[i] == name)
            return constraints[i];
    }
    return empty;
}

/* Re-check the bindings of the frame starting at `mark` against the declared
 * constraints of the callee and its receiver type.  Captured closure bindings
 * are not re-validated: their names are shadowed by the callee's own
 * parameters and they were checked when they were bound. */
bool validate_type_env_bindings(eval_context &context, std::size_t mark,
                                const struct function_code *code,
                                const struct value_t *receiver) {
    const struct type_def *receiver_def = receiver_type_def(receiver);
    if ((!code || code->generic_params.empty()) &&
        (!receiver_def || receiver_def->generic_params.empty()))
        return true;
    std::vector<std::string> type_vars;
    if (code)
        type_vars.insert(type_vars.end(), code->generic_params.begin(),
                         code->generic_params.end());
    if (receiver_def)
        type_vars.insert(type_vars.end(),
                         receiver_def->generic_params.begin(),
                         receiver_def->generic_params.end());
    /* Constraint names resolve in the source that declared them. */
    const std::string source =
        code && !code->source.empty()
            ? code->source
            : std::string(diag_current_source_name());
    for (std::size_t i = mark; i < context.type_env_bindings.size(); ++i) {
        const type_env_binding &binding = context.type_env_bindings[i];
        if (!binding.name || !binding.type)
            continue;
        /* Erased arguments can never be rejected; skip before building the
         * constraint cache key. */
        if (binding.type->kind == TYPE_ANY)
            continue;
        std::string constraint;
        if (code)
            constraint = declared_constraint(code->generic_params,
                                             code->generic_constraints,
                                             binding.name);
        if (constraint.empty() && receiver_def)
            constraint = declared_constraint(
                receiver_def->generic_params,
                receiver_def->generic_constraints, binding.name);
        if (constraint.empty())
            continue;
        type_arg_constraint_fn check = type_arg_constraint_checker();
        if (!check)
            continue;
        std::string error;
        if (!check(binding.type.get(), constraint.c_str(), type_vars,
                   source.c_str(), error)) {
            yyerror("%s for type parameter %s", error.c_str(),
                    binding.name);
            return false;
        }
    }
    return true;
}

} // namespace

bool type_env_push(
    const struct value_t *receiver, const struct function_code *code,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        *explicit_args,
    const std::vector<struct type_env_capture> *captured) {
    eval_context &context = active_eval_context();
    const std::size_t mark = context.type_env_bindings.size();
    /* A type argument that is itself a type variable of the caller
     * (need_hash[U]) is resolved in the caller's environment first: the new
     * frame must not see the caller's parameters, so the name would be
     * unbound there.  Deeper occurrences stay erased. */
    auto resolve_outer_var =
        [](const std::shared_ptr<const struct type_constraint> &arg)
        -> std::shared_ptr<const struct type_constraint> {
        if (!arg || !arg->name)
            return arg;
        if (arg->kind != TYPE_VAR && arg->kind != TYPE_NAMED)
            return arg;
        std::shared_ptr<const struct type_constraint> bound =
            type_env_lookup(arg->name);
        return bound ? bound : arg;
    };
    /* An outer frame must stay isolated even when this call binds nothing. */
    const bool need_barrier = !context.type_envs.empty();
    /* Captured bindings come first so the callee's own parameters (and the
     * receiver instance) shadow them.  A parameter declared by the callee
     * shadows the snapshot even when it ends up unbound. */
    if (captured && !captured->empty()) {
        std::unordered_set<std::string> shadowed;
        if (code)
            shadowed.insert(code->generic_params.begin(),
                            code->generic_params.end());
        if (const struct type_def *def = receiver_type_def(receiver))
            shadowed.insert(def->generic_params.begin(),
                            def->generic_params.end());
        for (const struct type_env_capture &binding : *captured) {
            if (binding.name.empty() || !binding.type ||
                shadowed.count(binding.name))
                continue;
            context.type_env_bindings.push_back(
                {binding.name.c_str(), binding.type});
        }
    }
    fill_receiver_bindings(context.type_env_bindings, receiver);
    if (code && explicit_args) {
        const std::size_t count =
            std::min(code->generic_params.size(), explicit_args->size());
        for (std::size_t i = 0; i < count; ++i) {
            std::shared_ptr<const struct type_constraint> arg =
                resolve_outer_var((*explicit_args)[i]);
            if (!arg)
                continue;
            /* Explicit arguments are appended after the receiver's, so a
             * same-named method parameter shadows the struct parameter. */
            context.type_env_bindings.push_back(
                {code->generic_params[i].c_str(), arg});
        }
    }
    if (context.type_env_bindings.size() == mark && !need_barrier)
        return false;
    context.type_envs.push_back({mark, g_type_env_next_id++});
    /* Validate the arguments bound to this frame against the declared
     * constraints.  Runs after the push so self-referential constraints
     * (T: Add[int, T]) resolve through the environment. */
    if (!validate_type_env_bindings(context, mark, code, receiver)) {
        type_env_pop();
        return false;
    }
    return true;
}

bool type_env_push_type_args(
    const std::vector<std::string> &params,
    const std::vector<std::shared_ptr<const struct type_constraint>> &args) {
    if (params.empty() || args.empty())
        return false;
    eval_context &context = active_eval_context();
    const std::size_t mark = context.type_env_bindings.size();
    const bool need_barrier = !context.type_envs.empty();
    const std::size_t count = std::min(params.size(), args.size());
    for (std::size_t i = 0; i < count; ++i) {
        std::shared_ptr<const struct type_constraint> arg = args[i];
        if (!arg)
            continue;
        /* Resolve a caller type variable before this frame shadows it. */
        if (arg->name &&
            (arg->kind == TYPE_VAR || arg->kind == TYPE_NAMED)) {
            std::shared_ptr<const struct type_constraint> bound =
                type_env_lookup(arg->name);
            if (bound)
                arg = bound;
        }
        context.type_env_bindings.push_back({params[i].c_str(), arg});
    }
    if (context.type_env_bindings.size() == mark && !need_barrier)
        return false;
    context.type_envs.push_back({mark, g_type_env_next_id++});
    return true;
}

void type_env_capture(struct function_def *def) {
    if (!def)
        return;
    const eval_context &context = active_eval_context();
    if (context.type_envs.empty())
        return;
    /* Only the current frame is captured: an inner function must not
     * inherit an outer call's parameters just because a closure was made
     * there.  Later bindings of the same name replace earlier ones. */
    const std::size_t mark = context.type_envs.back().mark;
    for (std::size_t i = mark; i < context.type_env_bindings.size(); ++i) {
        const type_env_binding &binding = context.type_env_bindings[i];
        if (!binding.name || !binding.type)
            continue;
        struct type_env_capture *existing = nullptr;
        for (struct type_env_capture &captured : def->type_env) {
            if (captured.name == binding.name) {
                existing = &captured;
                break;
            }
        }
        if (existing)
            existing->type = binding.type;
        else
            def->type_env.push_back({binding.name, binding.type});
    }
}

void type_env_pop() {
    eval_context &context = active_eval_context();
    if (context.type_envs.empty())
        return;
    const std::size_t mark = context.type_envs.back().mark;
    context.type_envs.pop_back();
    if (context.type_env_bindings.size() > mark)
        context.type_env_bindings.resize(mark);
}

std::size_t type_env_depth() {
    return active_eval_context().type_envs.size();
}

std::uint64_t type_env_frame_id() {
    const eval_context &context = active_eval_context();
    return context.type_envs.empty() ? 0 : context.type_envs.back().id;
}

void type_env_restore(eval_context &context, std::size_t depth) {
    if (context.type_envs.size() <= depth)
        return;
    const std::size_t mark = context.type_envs[depth].mark;
    context.type_envs.resize(depth);
    if (context.type_env_bindings.size() > mark)
        context.type_env_bindings.resize(mark);
}

void type_env_truncate(std::size_t depth) {
    type_env_restore(active_eval_context(), depth);
}

std::shared_ptr<const struct type_constraint> type_env_lookup(
    const char *name) {
    if (!name)
        return nullptr;
    const eval_context &context = active_eval_context();
    if (context.type_envs.empty())
        return nullptr;
    const std::size_t mark = context.type_envs.back().mark;
    for (std::size_t i = context.type_env_bindings.size(); i > mark; --i) {
        const type_env_binding &binding = context.type_env_bindings[i - 1];
        if (binding.name && std::strcmp(binding.name, name) == 0)
            return binding.type;
    }
    return nullptr;
}
