#ifndef SKI_EVAL_CONTEXT_H
#define SKI_EVAL_CONTEXT_H

#include "scopestack.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct ast;
struct function_def;
struct type_constraint;
struct type_env_capture;

/*
 * Runtime type-parameter environment of one call frame.  Bindings map a
 * generic parameter name (for example T) to the constraint it stands for in
 * this frame; they are plain C++ data and never participate in GC.  A frame
 * is pushed for every call so an inner function cannot see an outer
 * function's parameters; an empty frame means "unknown, keep erased".
 *
 * Frames only carry a mark: bindings live in one flat stack inside the eval
 * context, so pushing a frame never allocates.
 */
struct type_env_binding {
    /* Interned parameter name; owned by the type definition or function
     * code that outlives the frame. */
    const char *name = nullptr;
    std::shared_ptr<const struct type_constraint> type;
};

struct type_env_frame {
    /* Start of this frame's bindings in eval_context::type_env_bindings. */
    std::size_t mark = 0;
    /* Monotonic identity; lets per-frame caches detect reuse of a depth. */
    std::uint64_t id = 0;
};

/* Returns true when a frame was actually pushed.  With an empty stack and
 * nothing to bind nothing is pushed, so ordinary calls stay allocation-free. */
bool type_env_push(const struct value_t *receiver = nullptr,
                   const struct function_code *code = nullptr,
                   const std::vector<std::shared_ptr<
                       const struct type_constraint>> *explicit_args =
                       nullptr,
                   const std::vector<struct type_env_capture> *captured =
                       nullptr);
/* Push a frame binding params[i] to args[i], resolving names that refer to
 * an outer frame's variable before this frame shadows them.  Struct/enum
 * literal construction uses it so field types of T resolve against the
 * literal's own instantiation, not the caller's same-named parameters. */
bool type_env_push_type_args(
    const std::vector<std::string> &params,
    const std::vector<std::shared_ptr<const struct type_constraint>> &args);
void type_env_pop();
/* Snapshot the bindings of the current frame onto a closure. */
void type_env_capture(struct function_def *def);
std::size_t type_env_depth();
/* Identity of the innermost frame, or 0 when the environment is empty. */
std::uint64_t type_env_frame_id();
void type_env_truncate(std::size_t depth);
/* Same, for an explicit context (VM frame restore). */
void type_env_restore(struct eval_context &context, std::size_t depth);
/* Innermost frame only; null when unbound. */
std::shared_ptr<const struct type_constraint> type_env_lookup(
    const char *name);

struct type_env_guard {
    explicit type_env_guard(
        const struct value_t *receiver = nullptr,
        const struct function_code *code = nullptr,
        const std::vector<std::shared_ptr<const struct type_constraint>>
            *explicit_args = nullptr,
        const std::vector<struct type_env_capture> *captured = nullptr)
        : pushed_(type_env_push(receiver, code, explicit_args,
                                captured)) {}
    ~type_env_guard() {
        if (pushed_)
            type_env_pop();
    }
    type_env_guard(const type_env_guard &) = delete;
    type_env_guard &operator=(const type_env_guard &) = delete;

  private:
    bool pushed_ = false;
};

enum eval_control_kind {
    EVAL_CONTROL_NONE,
    EVAL_CONTROL_FAIL,
    EVAL_CONTROL_RECOVER,
    /* Internal, non-catchable unwind used by generator.close. */
    EVAL_CONTROL_CLOSE
};

struct eval_context {
    scope_context scopes;
    eval_control_kind control = EVAL_CONTROL_NONE;
    value_t *control_value = NULL;
    int handler_depth = 0;
    const char *pending_label = NULL;
    int runtime_error_count = 0;
    /* VM frame depth; kept separate from the AST call-depth counter. */
    int vm_call_depth = 0;
    /* Pending VM defer records across the current fiber's VM frames. */
    int vm_defer_count = 0;
    bool capture_errors = false;
    bool has_captured_error = false;
    std::string captured_error;
    std::string captured_source;
    int captured_line = 0;
    int captured_column = 0;
    std::vector<error_frame> captured_trace;
    std::vector<std::vector<struct ast *>> defer_stack;
    /* Per-call type-parameter environments, innermost last.  Frames mark
     * ranges of the flat binding stack below. */
    std::vector<type_env_frame> type_envs;
    std::vector<type_env_binding> type_env_bindings;
    size_t gc_root_mark = 0;
    /* Optional capture of the last top-level expression result (script eval). */
    bool collect_eval_statement_result = false;
    struct value_t *eval_statement_result = nullptr;

    eval_context();
    eval_context(const eval_context &) = delete;
    eval_context &operator=(const eval_context &) = delete;
    ~eval_context();
};

eval_context &active_eval_context();
void set_active_eval_context(eval_context *context);

#endif
