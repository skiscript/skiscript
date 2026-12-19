#include "typecheck_checker.h"

#include "compiler_analysis.h"

#include <cstdio>
#include <cstring>

namespace ski {
namespace typecheck {
namespace detail {

namespace {

/* Scopes the generic constraints visible while checking a function body.
 * Type variables resolve member access through the innermost scope. */
struct GenericVarScopeGuard {
    std::vector<std::unordered_map<std::string, GenericConstraintMeta>>
        &scopes;
    bool pushed = false;
    GenericVarScopeGuard(
        std::vector<std::unordered_map<std::string, GenericConstraintMeta>>
            &target,
        std::unordered_map<std::string, GenericConstraintMeta> vars)
        : scopes(target) {
        if (!vars.empty()) {
            scopes.push_back(std::move(vars));
            pushed = true;
        }
    }
    ~GenericVarScopeGuard() {
        if (pushed)
            scopes.pop_back();
    }
};

} // namespace

namespace {

const char *symref_name(const struct ast *node) {
    if (!node || node->nodetype != 'N')
        return nullptr;
    const char *name = ((const struct symref *)node)->name;
    return name && *name ? name : nullptr;
}

void flatten_arg_nodes(const struct ast *node,
                       std::vector<const struct ast *> &out) {
    if (!node)
        return;
    if (node->nodetype == 'L') {
        const struct list_node *list = (const struct list_node *)node;
        flatten_arg_nodes(list->value, out);
        flatten_arg_nodes(list->next, out);
        return;
    }
    out.push_back(node);
}

const char *string_literal_value(const struct ast *node) {
    if (!node || node->nodetype != 'V')
        return nullptr;
    const struct value_t *value = ((const struct val *)node)->val;
    if (!value || value->type != T_string)
        return nullptr;
    return ((const struct string_value_t *)value)->value;
}

/* Element shape required by a destructuring loop such as
 * `for (k, v) in xs`, or null when the body is not a tuple pattern over the
 * loop variable. */
const TypeNode *pattern_loop_element(const struct forinloop *loop) {
    if (!loop || !loop->name || !loop->body ||
        loop->body->nodetype != 'X')
        return nullptr;
    const struct ast *sequence = ((const struct nscope *)loop->body)->ast;
    if (!sequence || sequence->nodetype != 'L')
        return nullptr;
    const struct ast *statement = sequence->l;
    if (!statement || statement->nodetype != NODE_DESTRUCTURE)
        return nullptr;
    const struct destructure_node *destructure =
        (const struct destructure_node *)statement;
    if (!destructure->value || destructure->value->nodetype != 'N')
        return nullptr;
    const char *value_name = ((const struct symref *)destructure->value)->name;
    if (!value_name || std::strcmp(value_name, loop->name) != 0)
        return nullptr;
    if (!destructure->pattern ||
        destructure->pattern->nodetype != NODE_PATTERN_TUPLE)
        return nullptr;
    const struct pattern_node *pattern =
        (const struct pattern_node *)destructure->pattern;
    std::size_t count = 0;
    for (const struct pattern_node *item =
             (const struct pattern_node *)pattern->items;
         item; item = (const struct pattern_node *)item->next)
        ++count;
    if (count == 0)
        return nullptr;
    std::vector<const TypeNode *> args(count, type_any());
    return type_container(TYPE_TUPLE, args);
}

/* Combine two constraints.  The result must be accepted by both use
 * sites; when neither type accepts the other we fall back to `any`
 * rather than inventing an intersection the checker cannot consume. */
const TypeNode *intersect_constraints(const TypeNode *a, const TypeNode *b) {
    if (!a)
        return b;
    if (!b)
        return a;
    if (a->kind == TYPE_ANY || b->kind == TYPE_ANY)
        return type_any();
    if (match_type(a, b) == MatchResult::Ok)
        return a;
    if (match_type(b, a) == MatchResult::Ok)
        return b;
    return type_any();
}

/*
 * First pass of parameter inference: a conservative syntactic scan of the
 * body collects closed-set constraints for unannotated parameters.  A
 * parameter shadowed anywhere in the body is skipped, so a use can never be
 * attributed to the wrong binding.
 */
void scan_param_constraints(
    struct funcdef *def,
    std::unordered_map<std::string, const TypeNode *> &out) {
    if (!def || !def->ast)
        return;
    std::unordered_set<std::string> params;
    for (struct symlist *item = def->sl; item; item = item->next) {
        const char *name =
            item->sym && item->sym->name ? item->sym->name : "";
        if (!item->type && !item->variadic && *name &&
            std::strcmp(name, "self") != 0 &&
            !symlist_pattern_ast(item))
            params.insert(name);
    }
    if (params.empty())
        return;
    std::unordered_set<std::string> declared;
    ski::compiler_analysis::collect_local_declared_names(def->ast,
                                                         declared);
    for (auto it = params.begin(); it != params.end();) {
        if (declared.count(*it))
            it = params.erase(it);
        else
            ++it;
    }
    if (params.empty())
        return;

    std::unordered_map<std::string, int> uses;
    std::unordered_map<std::string, std::vector<const TypeNode *>>
        iterable_uses;
    std::unordered_map<std::string, int> pow_base_uses;
    std::unordered_map<std::string, int> pow_exponent_uses;
    std::unordered_map<std::string, int> index_uses;
    std::unordered_map<std::string, int> mutable_index_uses;
    std::unordered_map<std::string, int> bitand_uses;
    std::unordered_map<std::string, int> bitor_uses;
    std::unordered_map<std::string, int> bitxor_uses;
    std::unordered_map<std::string, int> shl_uses;
    std::unordered_map<std::string, int> shr_uses;
    std::unordered_map<std::string, int> ushr_uses;
    std::unordered_map<std::string, std::vector<const struct protocol_def *>>
        method_uses;
    std::unordered_set<const struct ast *> write_targets;
    ski::ast_analysis::walk_ast(
        def->ast,
        [&](const struct ast *node) {
            if (node->nodetype == 'N') {
                const char *name = symref_name(node);
                if (name && params.count(name))
                    ++uses[name];
            } else if (node->nodetype == 'F') {
                const struct forinloop *loop =
                    (const struct forinloop *)node;
                const char *name = symref_name(loop->iterable);
                if (name && params.count(name)) {
                    /* The element shape comes from the binding form: plain
                     * name, `(k, v)` destructuring or an explicit pair. */
                    const TypeNode *element = type_any();
                    if (loop->value_name) {
                        element = type_container(
                            TYPE_PAIR, {type_any(), type_any()});
                    } else if (const TypeNode *pattern =
                                   pattern_loop_element(loop)) {
                        element = pattern;
                    }
                    iterable_uses[name].push_back(element);
                }
            } else if (node->nodetype == 'C') {
                const struct ufncall *call =
                    (const struct ufncall *)node;
                if (!call->callee)
                    return ski::ast_analysis::AstWalkAction::Continue;
                if (call->callee->nodetype == 'j') {
                    const char *method =
                        string_literal_value(call->callee->r);
                    const char *base = symref_name(call->callee->l);
                    if (method && base && params.count(base)) {
                        const struct protocol_def *protocol =
                            structtype_find_protocol_by_method(method);
                        /* Only std.ops protocols have builtin conformance;
                         * other protocols could reject valid builtin
                         * methods. */
                        if (protocol && protocol->package == "std.ops")
                            method_uses[base].push_back(protocol);
                    }
                    return ski::ast_analysis::AstWalkAction::Continue;
                }
                if (call->callee->nodetype != 'V')
                    return ski::ast_analysis::AstWalkAction::Continue;
                const struct value_t *callee =
                    ((const struct val *)call->callee)->val;
                if (!callee || callee->type != T_builtin ||
                    ((const struct builtin_value_t *)callee)->functype !=
                        B_pow_numeric)
                    return ski::ast_analysis::AstWalkAction::Continue;
                std::vector<const struct ast *> pow_args;
                flatten_arg_nodes(call->args, pow_args);
                if (pow_args.size() != 2)
                    return ski::ast_analysis::AstWalkAction::Continue;
                if (const char *name = symref_name(pow_args[0]);
                    name && params.count(name))
                    ++pow_base_uses[name];
                if (const char *name = symref_name(pow_args[1]);
                    name && params.count(name))
                    ++pow_exponent_uses[name];
            } else if (node->nodetype == 'G') {
                const struct index_node *index =
                    (const struct index_node *)node;
                if (index->generic_candidate ||
                    index->generic_function_value ||
                    write_targets.count(node))
                    return ski::ast_analysis::AstWalkAction::Continue;
                if (const char *name = symref_name(index->l);
                    name && params.count(name))
                    ++index_uses[name];
            } else if (node->nodetype == '=' ||
                       node->nodetype == 'a') {
                const struct ast *target =
                    node->nodetype == '='
                        ? ((const struct symasgn *)node)->target
                        : ((const struct compound_asgn *)node)->target;
                if (!target || target->nodetype != 'G')
                    return ski::ast_analysis::AstWalkAction::Continue;
                const struct index_node *index =
                    (const struct index_node *)target;
                if (index->generic_candidate ||
                    index->generic_function_value)
                    return ski::ast_analysis::AstWalkAction::Continue;
                if (const char *name = symref_name(index->l);
                    name && params.count(name)) {
                    ++mutable_index_uses[name];
                    write_targets.insert(target);
                }
            } else if (node->nodetype == '&' || node->nodetype == '|' ||
                       node->nodetype == '^' || node->nodetype == 's' ||
                       node->nodetype == 'r' ||
                       node->nodetype == NODE_BINARY_USHR) {
                const char *name = symref_name(node->l);
                if (!name || !params.count(name))
                    return ski::ast_analysis::AstWalkAction::Continue;
                switch (node->nodetype) {
                    case '&': ++bitand_uses[name]; break;
                    case '|': ++bitor_uses[name]; break;
                    case '^': ++bitxor_uses[name]; break;
                    case 's': ++shl_uses[name]; break;
                    case 'r': ++shr_uses[name]; break;
                    default: ++ushr_uses[name]; break;
                }
            }
            return ski::ast_analysis::AstWalkAction::Continue;
        });
    /* Only keep a constraint when every use of the parameter is explained
     * by one, so a mixed-use parameter stays unconstrained instead of
     * being wrongly narrowed. */
    auto record = [&](const std::string &name, const TypeNode *constraint) {
        auto it = out.find(name);
        out[name] = it == out.end()
                        ? constraint
                        : intersect_constraints(it->second, constraint);
    };
    /* Only record a protocol constraint when the protocol is registered in
     * this program; an unresolved named type would reject every value. */
    auto protocol_visible = [](const char *source, const char *name) {
        const TypeNode *type = type_named_generic(
            source, name,
            {type_any(), type_any()});
        structtype_lookup_result lookup;
        return lookup_named_type(type, lookup) && lookup.protocol;
    };
    /* A tracked use only contributes when it explains every use of the
     * parameter and the protocol exists in this program. */
    auto finish = [&](const std::unordered_map<std::string, int> &tracked,
                      const char *source, const char *protocol,
                      const std::vector<const TypeNode *> &args) {
        if (!protocol_visible(source, protocol))
            return;
        for (const auto &entry : tracked) {
            if (uses[entry.first] != entry.second)
                continue;
            record(entry.first,
                   type_named_generic(source, protocol, args));
        }
    };
    for (const auto &entry : iterable_uses) {
        if (uses[entry.first] != static_cast<int>(entry.second.size()))
            continue;
        const TypeNode *element = entry.second.front();
        bool same = true;
        for (const TypeNode *item : entry.second) {
            if (item != element) {
                same = false;
                break;
            }
        }
        if (!same)
            continue;
        record(entry.first, type_named_generic(
                                "std.traits", "Iterable", {element}));
    }
    finish(pow_base_uses, "std.ops", "Pow", {type_any(), type_any()});
    finish(pow_exponent_uses, "std.ops", "ReversePow",
           {type_any(), type_any()});
    finish(index_uses, "std.ops", "Indexable", {type_any(), type_any()});
    finish(mutable_index_uses, "std.ops", "MutableIndexable",
           {type_any(), type_any(), type_any()});
    finish(bitand_uses, "std.ops", "BitAnd", {type_any(), type_any()});
    finish(bitor_uses, "std.ops", "BitOr", {type_any(), type_any()});
    finish(bitxor_uses, "std.ops", "BitXor", {type_any(), type_any()});
    finish(shl_uses, "std.ops", "Shl", {type_any(), type_any()});
    finish(shr_uses, "std.ops", "Shr", {type_any(), type_any()});
    finish(ushr_uses, "std.ops", "Ushr", {type_any(), type_any()});
    for (const auto &entry : method_uses) {
        if (uses[entry.first] != static_cast<int>(entry.second.size()))
            continue;
        const struct protocol_def *protocol = entry.second.front();
        bool unique = true;
        for (const struct protocol_def *item : entry.second) {
            if (item != protocol) {
                unique = false;
                break;
            }
        }
        if (!unique)
            continue;
        std::vector<const TypeNode *> args(protocol->generic_params.size(),
                                           type_any());
        record(entry.first,
               type_named_generic(protocol->source.c_str(),
                                  protocol->name.c_str(), args));
    }
}

} // namespace

bool Checker::check_funcdef(struct funcdef *def, Env &env, const TypeNode *self_type, const TypeNode *expected){
    if (!def)
        return true;
    /* Strict mode nudges exported API boundaries toward annotated
     * signatures.  Local helpers, imported packages and anonymous functions
     * are exempt so strict stays usable. */
    if (mode() == Mode::Strict && def->name && def->exported &&
        def->source && source == def->source) {
        for (struct symlist *item = def->sl; item; item = item->next) {
            const char *name =
                item->sym && item->sym->name ? item->sym->name : "";
            if (std::strcmp(name, "self") == 0 || item->type)
                continue;
            char message[256];
            std::snprintf(message, sizeof(message),
                          "parameter %s of %s has no type annotation",
                          name, def->name);
            report_warning(def->line, def->column, message);
        }
        if (!def->ret_type && std::strcmp(def->name, "new") != 0) {
            char message[256];
            std::snprintf(message, sizeof(message),
                          "function %s has no return type annotation",
                          def->name);
            report_warning(def->line, def->column, message);
        }
    }
    annotate_decorated_generator(def);
    FunctionSig sig;
    if (def->sl)
        sig = signature_from_symlist(def->sl);
    sig.result = def->ret_type ? type_from_constraint(def->ret_type)
                               : type_any();
    sig.is_generator = def->is_generator;
    if (def->name) {
        functions[def->name] = sig;
        if (def->generic_params) {
            GenericFunctionMeta meta;
            meta.name = def->name;
            if (!collect_generic_param_meta(
                    def->generic_params, meta.params,
                    meta.constraints, meta.defaults, def->line,
                    def->column))
                return false;
            if (!meta.params.empty()) {
                generic_functions[def->name] = meta;
                g_generic_function_params[def->name] = meta;
            }
        }
    }

    if (def->ret_type &&
        !check_type_contracts(type_from_constraint(def->ret_type),
                              def->line, def->column))
        return false;

    for (struct symlist *item = def->sl; item; item = item->next) {
        if (item->type &&
            !check_type_contracts(type_from_constraint(item->type),
                                  def->line, def->column))
            return false;
        struct ast *default_value = symlist_default_ast(item);
        if (!default_value)
            continue;
        const TypeNode *expected =
            type_from_constraint(item->type);
        if (item->variadic)
            expected = type_container(TYPE_LIST, {expected});
        if (!check_expr(default_value, expected, env, false,
                        needs_static_check(expected)))
            return false;
    }

    const TypeNode *effective_self = self_type;
    if (!effective_self && def->method_self_type)
        effective_self =
            type_from_constraint(def->method_self_type);
    Env local;
    local.parent = &env;
    const bool expected_signature =
        expected && type_is_function_signature(expected);
    /* Context is authoritative when present; otherwise run the constraint
     * scan before the body check. */
    std::unordered_map<std::string, const TypeNode *> scanned_constraints;
    if (!expected_signature)
        scan_param_constraints(def, scanned_constraints);
    if (!scanned_constraints.empty())
        scanned_param_types[def] = scanned_constraints;
    std::size_t param_index = 0;
    for (struct symlist *item = def->sl; item; item = item->next) {
        const char *name =
            item->sym && item->sym->name ? item->sym->name : "";
        const TypeNode *type = type_from_constraint(item->type);
        if (item->variadic)
            type = type_container(TYPE_LIST, {type});
        const bool annotated = item->type != NULL;
        bool fixed = annotated;
        if (effective_self && std::string(name) == "self") {
            type = annotated && item->type->kind == TYPE_REF
                       ? type_container(TYPE_REF, {effective_self})
                       : effective_self;
            fixed = true;
        }
        struct ast *pattern = symlist_pattern_ast(item);
        if (pattern && !annotated) {
            if (const TypeNode *implied =
                    tuple_pattern_param_type(item))
                type = implied;
        } else if (!annotated && !item->variadic &&
                   expected_signature &&
                   param_index <
                       static_cast<std::size_t>(
                           type_function_param_count(expected))) {
            /* Context propagation: an unannotated parameter takes the
             * expected signature's parameter type. */
            const TypeNode *hint = type_function_param(expected,
                                                       param_index);
            if (hint && hint->kind != TYPE_ANY) {
                type = hint;
                fixed = true;
            }
        } else if (!annotated && !item->variadic) {
            auto scanned = scanned_constraints.find(name);
            if (scanned != scanned_constraints.end()) {
                type = scanned->second;
                fixed = true;
            }
        }
        if (!item->variadic)
            ++param_index;
        invalidate_root_facts(local, name);
        local.define(name, type, fixed);
        if (item == def->sl && std::string(name) == "self") {
            bool enum_self = false;
            if (self_type) {
                structtype_lookup_result lookup;
                if (lookup_named_type(self_type, lookup) &&
                    lookup.enumeration)
                    enum_self = true;
            }
            if (VarInfo *info = local.lookup("self"))
                info->readonly = !item->inout_receiver && !enum_self;
        }
        if (pattern)
            bind_pattern_types(pattern, type, local, fixed,
                               !annotated);
    }

    /*
     * A decorated generator method forwarder returns whatever the
     * decorator chain produced.  Its signature is the original
     * generator[T, S], but the forwarding call itself is dynamically
     * typed, so do not type-check the return expression against it.
     */
    const TypeNode *return_expected =
        (!def->decorated_generator_source && def->ret_type)
            ? type_from_constraint(def->ret_type)
            : NULL;
    bool is_generator = def->is_generator != 0;
    /* Context propagation for the result: an unannotated lambda returning
     * into a known function type is checked against that result type.  The
     * actual signature is still computed separately for the final compare. */
    if (!return_expected && !is_generator && expected_signature) {
        const TypeNode *hint = type_function_result(expected);
        if (hint && hint->kind != TYPE_ANY)
            return_expected = hint;
    }
    const TypeNode *declared_generator = NULL;
    if (is_generator && return_expected &&
        return_expected->kind == TYPE_GENERATOR) {
        declared_generator = return_expected;
        return_expected = NULL;
    }
    const TypeNode *declared_yield =
        declared_generator ? type_element(declared_generator, 0)
                           : NULL;
    const TypeNode *declared_send =
        declared_generator ? type_element(declared_generator, 1)
                           : NULL;
    return_types.push_back(return_expected);
    FunctionSig *sig_entry = NULL;
    if (def->name) {
        auto it = functions.find(def->name);
        if (it != functions.end())
            sig_entry = &it->second;
    }
    if (is_generator) {
        yield_types.emplace_back();
        generator_send_types.push_back(declared_send
                                           ? declared_send
                                           : type_any());
        generator_yield_expected.push_back(declared_yield
                                               ? declared_yield
                                               : NULL);
    }
    std::unordered_map<std::string, GenericConstraintMeta> generic_vars;
    if (def->generic_params && def->name) {
        auto local_meta = generic_functions.find(def->name);
        if (local_meta != generic_functions.end()) {
            for (std::size_t i = 0; i < local_meta->second.params.size();
                 ++i) {
                if (i < local_meta->second.constraints.size())
                    generic_vars[local_meta->second.params[i]] =
                        local_meta->second.constraints[i];
            }
        }
    }
    if (self_type && self_type->kind == TYPE_NAMED) {
        const std::string key = static_type_key(
            self_type->source.c_str(), self_type->name.c_str());
        auto meta = g_generic_type_meta.find(key);
        if (meta != g_generic_type_meta.end()) {
            for (std::size_t i = 0; i < meta->second.params.size(); ++i) {
                if (i < meta->second.constraints.size())
                    generic_vars[meta->second.params[i]] =
                        meta->second.constraints[i];
            }
        }
    }
    GenericVarScopeGuard generic_scope(generic_var_scopes,
                                       std::move(generic_vars));
    const bool infer_return = !def->ret_type && !is_generator;
    if (infer_return)
        inferred_return_types.emplace_back();
    bool ok = check_stmt(def->ast, local);
    if (infer_return) {
        const TypeNode *inferred = NULL;
        for (const TypeNode *type : inferred_return_types.back())
            inferred = join_types(inferred, type);
        inferred_return_types.pop_back();
        if (inferred && inferred->kind != TYPE_VOID) {
            if (sig_entry)
                sig_entry->result = inferred;
            /* Persist the inferred type on the function code for later
             * statements and function values.  The runtime keeps using the
             * explicit ret_type for return coercion. */
            if (std::shared_ptr<function_code> code =
                    get_function_code(def)) {
                struct type_constraint *constraint =
                    type_constraint_from_node(inferred);
                if (constraint) {
                    code->inferred_ret_type =
                        std::make_shared<const type_constraint>(*constraint);
                    free_type_constraint(constraint);
                }
            }
        }
    }
    if (is_generator) {
        const TypeNode *element = declared_yield;
        if (!element) {
            element = type_any();
            bool first = true;
            for (const TypeNode *type : yield_types.back()) {
                element = first ? type : join_types(element, type);
                first = false;
            }
        }
        const TypeNode *send = generator_send_types.back();
        yield_types.pop_back();
        generator_send_types.pop_back();
        generator_yield_expected.pop_back();
        generator_elements[def] = element;
        generator_sends[def] = send;
        std::string key = generator_identity(def);
        std::string location = generator_location_identity(def);
        g_generator_element_types[key] = element;
        g_generator_send_type_map[key] = send;
        g_generator_element_types[location] = element;
        g_generator_send_type_map[location] = send;
        if (ok && !error_) {
            std::shared_ptr<function_code> code =
                get_function_code(def);
            if (code) {
                std::string code_key = generator_identity(code.get());
                std::string code_location =
                    generator_location_identity(code.get());
                g_generator_element_types[code_key] = element;
                g_generator_send_type_map[code_key] = send;
                g_generator_element_types[code_location] = element;
                g_generator_send_type_map[code_location] = send;
            }
        }
        if (sig_entry) {
            sig_entry->result = element;
            sig_entry->generator_send = send;
        }
    }
    return_types.pop_back();
    return ok;
}

void Checker::adjust_generator_result(FunctionSig &sig, const struct funcdef *def, const struct function_code *code){
    if (!sig.is_generator)
        return;
    const TypeNode *element = NULL;
    const TypeNode *send = NULL;
    if (def) {
        auto it = generator_elements.find(def);
        if (it != generator_elements.end())
            element = it->second;
        auto send_it = generator_sends.find(def);
        if (send_it != generator_sends.end())
            send = send_it->second;
    }
    if (code) {
        std::string key = generator_identity(code);
        std::string location = generator_location_identity(code);
        if (!element) {
            auto it = g_generator_element_types.find(key);
            if (it == g_generator_element_types.end())
                it = g_generator_element_types.find(location);
            if (it != g_generator_element_types.end())
                element = it->second;
        }
        if (!send) {
            auto it = g_generator_send_type_map.find(key);
            if (it == g_generator_send_type_map.end())
                it = g_generator_send_type_map.find(location);
            if (it != g_generator_send_type_map.end())
                send = it->second;
        }
    }
    if (element)
        sig.result = element;
    if (send)
        sig.generator_send = send;
}

const TypeNode *Checker::inferred_generator_type(const struct funcdef *def, bool send){
    if (!def)
        return NULL;
    if (send) {
        auto it = generator_sends.find(def);
        if (it != generator_sends.end())
            return it->second;
    } else {
        auto it = generator_elements.find(def);
        if (it != generator_elements.end())
            return it->second;
    }
    std::string key = generator_identity(def);
    std::string location = generator_location_identity(def);
    if (send) {
        auto it = g_generator_send_type_map.find(key);
        if (it == g_generator_send_type_map.end())
            it = g_generator_send_type_map.find(location);
        return it == g_generator_send_type_map.end() ? NULL
                                                     : it->second;
    }
    auto it = g_generator_element_types.find(key);
    if (it == g_generator_element_types.end())
        it = g_generator_element_types.find(location);
    return it == g_generator_element_types.end() ? NULL : it->second;
}

const TypeNode *Checker::function_type_from_code(const struct function_code *code){
    if (!code)
        return type_builtin(TYPE_FUNCTION);
    FunctionSig sig = signature_from_symlist(code->sl);
    const struct type_constraint *ret =
        code->ret_type ? code->ret_type.get()
                       : code->inferred_ret_type.get();
    sig.result = ret ? type_from_constraint(ret) : type_any();
    sig.is_generator = code->is_generator;
    adjust_generator_result(sig, NULL, code);
    return function_type_from_sig(sig);
}

const TypeNode *Checker::function_type_from_def(struct funcdef *def, Env &env, const TypeNode *expected){
    if (!def)
        return type_builtin(TYPE_FUNCTION);
    FunctionSig sig = signature_from_symlist(def->sl);
    sig.is_generator = def->is_generator;
    if (def->is_generator) {
        auto it = generator_elements.find(def);
        sig.result = it == generator_elements.end()
                         ? type_any()
                         : it->second;
        auto send = generator_sends.find(def);
        sig.generator_send = send == generator_sends.end()
                                 ? type_any()
                                 : send->second;
        return function_type_from_sig(sig);
    }

    bool use_expected =
        expected && type_is_function_signature(expected) &&
        (std::size_t)type_function_param_count(expected) ==
            sig.params.size();
    std::vector<const TypeNode *> params;
    std::size_t index = 0;
    for (struct symlist *item = def->sl; item; item = item->next) {
        const TypeNode *type = type_from_constraint(item->type);
        if (item->variadic) {
            if (type->kind == TYPE_ANY && use_expected &&
                type_function_is_variadic(expected))
                type = type_function_rest(expected);
            sig.rest = type;
            continue;
        }
        if (type->kind == TYPE_ANY && use_expected) {
            type = type_function_param(expected, index);
        } else if (type->kind == TYPE_ANY) {
            auto scanned = scanned_param_types.find(def);
            if (scanned != scanned_param_types.end()) {
                const char *name =
                    item->sym && item->sym->name ? item->sym->name : "";
                auto entry = scanned->second.find(name);
                if (entry != scanned->second.end())
                    type = entry->second;
            }
        }
        params.push_back(type);
        ++index;
    }
    sig.params = params;

    if (def->ret_type) {
        sig.result = type_from_constraint(def->ret_type);
        return function_type_from_sig(sig);
    }

    int return_count = 0;
    struct ast *return_expr =
        find_single_return(def->ast, return_count);
    if (!return_expr || return_count != 1) {
        sig.result = type_any();
        return function_type_from_sig(sig);
    }

    Env local;
    local.parent = &env;
    index = 0;
    for (struct symlist *item = def->sl; item; item = item->next) {
        const char *name =
            item->sym && item->sym->name ? item->sym->name : "";
        if (item->variadic) {
            local.define(name, type_container(
                                   TYPE_LIST,
                                   {sig.rest ? sig.rest : type_any()}));
        } else {
            local.define(name, params[index++]);
        }
    }
    sig.result = infer(return_expr, local);
    return function_type_from_sig(sig);
}


} // namespace detail
} // namespace typecheck
} // namespace ski
