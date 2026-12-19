#ifndef SKI_TYPECHECK_CHECKER_H
#define SKI_TYPECHECK_CHECKER_H

#include "typecheck.h"

#include "typecheck_builtins.h"
#include "typecheck_state.h"
#include "typecheck_generic.h"
#include "typecheck_mode.h"
#include "typecheck_narrow.h"
#include "typecheck_facts.h"
#include "typecheck_compound.h"
#include "typecheck_fields.h"
#include "typecheck_types.h"

#include "ast.h"
#include "ast_analysis.h"
#include "builtin_ids.h"
#include "builtin_registry.h"
#include "diagnostics.h"
#include "scopestack.h"
#include "static_type.h"
#include "structeval.h"
#include "structtype.h"
#include "valuetype.h"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ski {
namespace typecheck {
namespace detail {

struct Checker : public BuiltinContext {
    std::string source;
    std::string package;
    std::unordered_map<std::string, FunctionSig> functions;
    std::unordered_map<std::string, GenericFunctionMeta> generic_functions;
    /* Generic parameter constraints visible while checking a body, innermost
     * scope last.  Type variables resolve member access through these. */
    std::vector<std::unordered_map<std::string, GenericConstraintMeta>>
        generic_var_scopes;
    std::unordered_map<std::string, StaticTypeInfo> static_types;
    std::unordered_map<const struct ast *, std::vector<const TypeNode *>>
        generic_literal_args;
    /* Parameter constraints solved from a lambda body scan. */
    std::unordered_map<const struct funcdef *,
                       std::unordered_map<std::string, const TypeNode *>>
        scanned_param_types;
    std::vector<const TypeNode *> return_types;
    /* Return expression types collected for functions without an explicit
     * return annotation, one stack entry per function being checked. */
    std::vector<std::vector<const TypeNode *>> inferred_return_types;
    std::vector<std::vector<const TypeNode *>> yield_types;
    std::vector<const TypeNode *> generator_send_types;
    std::vector<const TypeNode *> generator_yield_expected;
    /* Names bound from a yield result, per generator being checked.  Only
     * names that are declared once and never reassigned are tracked, so a
     * use site can safely refine the generator's send type. */
    std::vector<std::unordered_set<std::string>> generator_yield_vars;
    std::unordered_map<const struct funcdef *, const TypeNode *>
        generator_elements;
    std::unordered_map<const struct funcdef *, const TypeNode *>
        generator_sends;
    std::unordered_set<std::string> warnings;
    bool error_ = false;

    void report_error(int line, int column, const char *message) override;

    void report_warning(int line, int column, const char *message);

    void warn_launch_on_error(const struct ast *node);

    explicit Checker(const std::string &source_name,
                     const std::string &module_name)
        : source(source_name), package(module_name) {}

    VarInfo lookup_var(const std::string &name, Env &env);

    const TypeNode *lookup_name(const std::string &name, Env &env);

    bool callee_is_builtin(const std::string &name, int functype,
                           Env &env);

    bool check_condition(struct ast *cond, Env &env,
                         NarrowFacts &positive, NarrowFacts &negative);

    /* Refine the send type of the generator being checked when a stable
     * variable bound from a yield result is used at a typed position. */
    void refine_generator_send(const struct ast *expr,
                               const TypeNode *expected);

    bool warn_or_error(const TypeNode *actual, const TypeNode *expected,
                       int line, int column, bool explicit_cast,
                       bool force_element, bool allow_implicit_ref = false,
                       bool ref_unwrap = false);

    /* Reports a store that only a runtime narrowing could make fit: a
     * warning in warn mode, an error in strict mode.  Returns false when an
     * error was reported. */
    bool warn_narrowing(const TypeNode *actual, const TypeNode *expected,
                        int line, int column);

    bool check_return_expr(struct ast *expr, const TypeNode *expected,
                           Env &env, int line, int column);

    bool is_selective_type_name(const char *name);

    /*
     * Ref targets are the implicit direction at store boundaries; reading a
     * ref back into a value needs ref.* / std.ref.get.  Fresh values are
     * checked directly against the inner type so their literal fields use
     * the target's expected types.
     */
    bool fresh_struct_expr(const struct ast *expr, Env &env);

    bool check_expr(struct ast *expr, const TypeNode *expected, Env &env,
                    bool explicit_cast = false, bool force_element = false,
                    bool no_implicit_ref = false) override;

    /* Protocol type that declares `method`, or null.  Used by operator
     * checks to avoid rewriting protocol-typed operands into calls. */
    const TypeNode *protocol_with_method(const TypeNode *type,
                                         const char *method);

    /* Rewrites a container-literal element to `element.*` when the expected
     * element type is a concrete value and the element is a strong ref.
     * Returns true when the element was rewritten.  When `actual_out` is
     * given it receives the element's type (the target's inner type after a
     * rewrite) so the following check can reuse the inference. */
    bool unwrap_literal_element(struct ast *&element,
                                const TypeNode *expected, Env &env,
                                const TypeNode **actual_out = nullptr);

    /* check_expr with an already inferred actual type for `expr`. */
    bool check_expr_known(struct ast *expr, const TypeNode *expected,
                          Env &env, bool explicit_cast,
                          bool force_element, bool no_implicit_ref,
                          const TypeNode *known_actual);

    /* Same rule for one flattened argument of a call; rewrites the argument
     * in place and returns the new node (null when unchanged). */
    struct ast *unwrap_call_argument(struct ast *&args_root,
                                     std::size_t index,
                                     const TypeNode *expected, Env &env);

    bool check_store_expr(struct ast *expr, const TypeNode *expected,
                          Env &env, bool force_element = false);

    /* Check an expression stored into a slot where a strong ref may be read
     * as its target value (explicit T annotation at declarations, assignment,
     * arguments, returns and struct fields). */
    bool check_unwrapped_expr(struct ast *expr, const TypeNode *expected,
                              Env &env, bool force_element = false);

    bool check_expr_impl(struct ast *expr, const TypeNode *expected, Env &env,
                         bool explicit_cast, bool force_element,
                         bool no_implicit_ref, bool allow_construct,
                         bool allow_implicit_ref, bool ref_unwrap,
                         const TypeNode *known_actual = nullptr);

    /* Check an expression that is about to be stored into a slot of the
     * expected type.  Unlike a plain expression check, this allows the
     * runtime store coercion to wrap a value into a ref. */
    bool check_coerced_expr(struct ast *expr, const TypeNode *expected,
                            Env &env, bool force_element = false);

    bool can_construct_value(const TypeNode *expected,
                             const TypeNode *actual);

    bool needs_constructor_static_check(const TypeNode *expected);

    bool check_compound_op(struct ast *target, struct ast *value,
                           const TypeNode *target_type, int op,
                           bool enforce_target, Env &env,
                           const TypeNode *&result_out);

    bool check_lvalue(struct ast *target, struct ast *&value, Env &env,
                      bool compound, int op = 0);

    bool resolve_lvalue(struct ast *node, Env &env,
                        const TypeNode *&out_type, bool direct = false);

    bool lookup_type_node(const TypeNode *type,
                          structtype_lookup_result &out);

    std::string static_type_key(const char *source,
                                       const char *name);

    StaticTypeInfo *find_static_info(const TypeNode *type);

    const TypeNode *static_field_type(const TypeNode *type,
                                      const char *field);

    GenericConstraintMeta generic_constraint_meta(
        const struct generic_constraint *constraint);

    bool type_is_protocol_name(const TypeNode *type);

    bool check_type_argument_is_type(const TypeNode *arg, int line,
                                     int column);

    bool type_satisfies_generic_constraint(
        const TypeNode *arg, const GenericConstraintMeta &constraint,
        const TypeBindings *type_bindings = nullptr);

    bool validate_generic_constraint(const GenericConstraintMeta &meta,
                                     const char *param, int line,
                                     int column);

    bool collect_generic_param_meta(
        struct generic_param *params, std::vector<std::string> &names,
        std::vector<GenericConstraintMeta> &constraints,
        std::vector<const TypeNode *> &defaults, int line, int column);

    void register_generic_defaults(
        const char *source, const char *name,
        const std::vector<std::string> &params,
        const std::vector<const TypeNode *> &defaults);

    const std::vector<GenericConstraintMeta> *generic_constraints_for(
        const char *source, const char *name);

    /* Constraint visible for a generic type variable in the current body,
     * or null when the variable is unconstrained. */
    const GenericConstraintMeta *generic_var_constraint(
        const std::string &name);

    /* Resolves a member name through a generic constraint tree.  Protocol
     * methods return their (instantiated) function type. */
    const TypeNode *method_from_generic_constraint(
        const GenericConstraintMeta &constraint, const char *name);

    bool check_generic_type_arguments(
        const TypeNode *type, const std::vector<const TypeNode *> &args,
        int line, int column);

    bool generic_bindings_for(const TypeNode *type,
                              TypeBindings &bindings);

    struct funcdef *static_method(const TypeNode *type, const char *name);

    const TypeNode *method_value_type(const TypeNode *base_type,
                                      const char *name);

    const TypeNode *field_type(const TypeNode *base_type,
                               const struct ast *field_node, Env &env);

    bool check_direct_argument(struct ast *expr, const TypeNode *expected,
                               Env &env, int line, int column);

    bool check_call_args(const FunctionSig &sig,
                         const std::vector<struct ast *> &args,
                         Env &env, bool check_concrete = false);



    bool check_readonly_self_call(struct ast *callee, Env &env);
    /* True while inferring a callee that is immediately called. */
    bool in_call_target_ = false;
    bool check_method_call(struct ast *callee,
                           const std::vector<struct ast *> &args,
                           Env &env, const TypeNode *&result,
                           bool wait_sugar);

    bool check_namespace_call(const std::string &path,
                              const std::vector<struct ast *> &args,
                              Env &env, const TypeNode *&result);

    bool check_polymorphic_call(const TypeNode *callee_type,
                                const std::vector<struct ast *> &args,
                                Env &env, const TypeNode *&result,
                                const GenericFunctionMeta *generic_meta = nullptr);

    bool direct_builtin_functype(const struct ast *callee, int &functype);

    using BuiltinMethod = ski::builtins::builtin_method_spec;

    const BuiltinMethod *find_builtin_method(
        enum type_constraint_kind receiver, const std::string &name);

    bool builtin_method_name(const struct ast *callee,
                                    std::string &name);

    bool check_explicit_generic_call(
        struct ufncall *call, struct index_node *bracket,
        const std::vector<struct ast *> &args, Env &env,
        const TypeNode *&result);

    bool check_call(struct ast *expr, const TypeNode *expected, Env &env,
                    const TypeNode *&result);

    struct value_t *namespace_field(struct value_t *value,
                                           const std::string &name);

    bool resolve_namespace_value(const std::string &path,
                                 struct value_t *&out);

    bool ll_in_range(__int128 value);

    bool const_int_arg(struct ast *node, long long &out);

    bool range_callee_is_builtin(struct ast *callee, Env &env);

    void try_mark_range_fast(struct forinloop *f, Env &env);

    bool resolve_namespace_type(const std::string &path,
                                const TypeNode *&type,
                                bool *fixed = NULL);

    bool expr_fixed(struct ast *expr, Env &env);

    bool expr_has_declared_container(struct ast *expr, Env &env);

    void degrade_inferred_lvalue(struct ast *target, Env &env);

    bool check_assignment(struct ast *target, struct ast *&value, Env &env,
                          bool compound, int op = 0);

    const TypeNode *function_type_from_sig(const FunctionSig &sig);

    const TypeNode *inferred_generator_type(const struct funcdef *def,
                                            bool send);

    /*
     * The forwarder for a decorated generator method is an ordinary function
     * returning a generator.  Recover the yield/send types from the hidden
     * method body and store them as the forwarder's static return annotation
     * so later statements in the same source see generator[T, S].
     */
    void annotate_decorated_generator(struct funcdef *def);

    void adjust_generator_result(FunctionSig &sig,
                                 const struct funcdef *def,
                                 const struct function_code *code);

    const TypeNode *function_type_from_code(
        const struct function_code *code);

    const TypeNode *function_type_from_def(
        struct funcdef *def, Env &env,
        const TypeNode *expected = nullptr);

    const TypeNode *infer_iterable_element(struct ast *iterable,
                                           bool value_part,
                                           Env &env) override;

    const TypeNode *named_function_result(const char *name) override;

    const TypeNode *infer_lambda_result(struct ast *function,
                                        const TypeNode *element,
                                        Env &env) override;

    void bind_pattern_types(const struct ast *node,
                            const TypeNode *value, Env &env,
                            bool fixed = false,
                            bool allow_unproven_tuple = false);

    /*
     * Prepare the environment of one match arm: narrow the subject by the
     * type patterns of earlier unguarded arms and by this arm's type
     * pattern, then bind the arm pattern.  `excluded` accumulates the type
     * patterns across arms; the returned pattern (if any) should be appended
     * after an unguarded arm.
     */
    const struct pattern_node *prepare_match_arm(
        const struct ast *subject_expr, const TypeNode *subject,
        const struct match_arm *arm, std::vector<const TypeNode *> &excluded,
        Env &env, Env &child);

    bool check_struct_literal(struct ast *expr, Env &env);

    bool check_type_contracts(const TypeNode *type, int line, int column);

    bool check_funcdef(struct funcdef *def, Env &env,
                       const TypeNode *self_type = nullptr,
                       const TypeNode *expected = nullptr);

    bool check_struct_decl(struct struct_node *decl, Env &env);

    bool check_enum_decl(struct enum_node *decl, Env &env);

    bool check_impl_decl(struct impl_node *impl, Env &env);

    const TypeNode *iterable_element(const TypeNode *iterable,
                                     bool value_part);

    const char *arithmetic_method_name(int nodetype);

    const char *comparison_method_name(int nodetype);

    bool has_user_operator_method(const TypeNode *type,
                                  const char *method_name);

    /* Type-conversion builtin (int / str / list / ...) as a value or name. */
    const char *type_conversion_name(const struct value_t *value);
    const char *type_conversion_name(const char *name);

    /* Would passing `actual` to a parameter of `expected` type check?
     * Mirrors check_direct_argument without reporting anything. */
    bool argument_accepts(const TypeNode *actual, const TypeNode *expected);

    /* True when `receiver.method_name(argument)` resolves and the method's
     * first non-receiver parameter accepts `argument`. */
    bool method_accepts(const TypeNode *receiver, const char *method_name,
                        const TypeNode *argument);

    /* One operator-level diagnostic listing the attempted methods. */
    void report_operator_mismatch(struct ast *expr, const TypeNode *left,
                                  const TypeNode *right, const char *forward,
                                  const char *reverse,
                                  const char *token = nullptr);

    bool operator_result_matches(const TypeNode *result,
                                        enum type_constraint_kind expected);

    struct ast *make_operator_method_call(struct ast *lhs, struct ast *rhs,
                                          const char *method_name,
                                          int line, int column);

    /* Rewrite a binary operator expression into a method call in place.
     * Operator nodes are allocated with call-node storage, so the original
     * node identity (and every parent pointer) stays valid. */
    const TypeNode *rewrite_operator_call_in_place(struct ast *expr,
                                                   Env &env,
                                                   const char *method_name);

    const TypeNode *rewrite_unary_operator_call_in_place(
        struct ast *expr, Env &env, const char *method_name);

    const TypeNode *rewrite_comparison_call(struct ast *expr, Env &env,
                                             const char *method_name);

    /* For scalar-left/complex-right operators, rewrite to the right-hand
     * receiver's method (`op_add` / `op_mul` / `op_rsub` / `op_rdiv`). */
    const TypeNode *rewrite_scalar_left_operator(
        struct ast *expr, Env &env, const TypeNode *left,
        const TypeNode *right);

    void rewrite_iterable_call(struct forinloop *f);

    bool user_iterable_element(const TypeNode *iterable,
                               const type_def *def,
                               const TypeNode **element,
                               bool *has_method);

    char *duplicate_text(const char *text);

    void rewrite_pair_forin(struct forinloop *f);

    bool check_stmt(struct ast *stmt, Env &env);

    /* Snapshot/restore the mutable variable environment chain and merge
     * branch final states back into the outer scopes. */
    EnvState snapshot_env_state(Env &env);
    void install_env_state(const EnvState &state);
    void merge_env_states(const EnvState &base,
                          const std::vector<EnvState> &branches,
                          bool include_base);

    const TypeNode *infer(struct ast *expr, Env &env) override;
};

} // namespace detail
} // namespace typecheck
} // namespace ski

#endif
