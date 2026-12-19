#include "structeval.h"

#include "ast.h"
#include "compiler.h"
#include "diagnostics.h"
#include "eval.h"
#include "refvalue.h"
#include "scopestack.h"
#include "structtype.h"
#include "typecheck_types.h"
#include "valuetype.h"

#include <cstring>
#include <memory>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

/*
 * Include fragments are spliced into their including package, but their
 * declarations carry the fragment's source name.  Resolve a type declared in
 * a fragment by falling back to the logical package when the exact source
 * lookup misses, so `impl Foo` next to `include "inc.ski"` finds `Foo`.
 */
static type_def *find_declared_type(const char *source, const char *package,
                                    const char *name) {
    if (!name)
        return NULL;
    if (type_def *exact = structtype_find_type(source, name))
        return exact;
    if (!package || !*package)
        return NULL;
    bool ambiguous = false;
    if (struct_def *structure =
            structtype_find_struct_by_name(package, name, &ambiguous))
        return structure;
    if (ambiguous)
        return NULL;
    if (enum_def *enumeration =
            structtype_find_enum_by_name(package, name, &ambiguous))
        return enumeration;
    return NULL;
}

static struct_def *resolve_struct_for_value(const char *source,
                                            const char *name) {
    if (!name)
        return NULL;
    structtype_lookup_result result;
    std::string error;
    const char *importers[] = {source, diag_current_source_name().c_str(),
                               diag_current_package_name().c_str()};
    const char *package = diag_current_package_name().c_str();
    for (const char *importer : importers) {
        if (!importer || !*importer)
            continue;
        if (structtype_lookup_type(importer, package, name, result, error) ==
                STRUCTTYPE_LOOKUP_FOUND &&
            result.kind == STRUCTTYPE_LOOKUP_STRUCT)
            return result.structure;
    }
    return NULL;
}

static enum_def *resolve_enum_for_value(const char *source, const char *name) {
    if (!name)
        return NULL;
    structtype_lookup_result result;
    std::string error;
    const char *importers[] = {source, diag_current_source_name().c_str(),
                               diag_current_package_name().c_str()};
    const char *package = diag_current_package_name().c_str();
    for (const char *importer : importers) {
        if (!importer || !*importer)
            continue;
        if (structtype_lookup_type(importer, package, name, result, error) ==
                STRUCTTYPE_LOOKUP_FOUND &&
            result.kind == STRUCTTYPE_LOOKUP_ENUM)
            return result.enumeration;
    }
    return NULL;
}

bool resolve_qualified_literal_type(const char *source, const char *path,
                                    qualified_literal_type &out) {
    out = qualified_literal_type();
    if (!path || !*path)
        return false;

    out.structure = resolve_struct_for_value(source, path);
    if (out.structure)
        return true;

    std::string text(path);
    const std::size_t dot = text.rfind('.');
    if (dot == std::string::npos || dot == 0 || dot + 1 >= text.size())
        return false;
    out.enum_path = text.substr(0, dot);
    out.variant_name = text.substr(dot + 1);
    out.enumeration =
        resolve_enum_for_value(source, out.enum_path.c_str());
    if (!out.enumeration)
        return false;
    out.variant_index =
        structtype_variant_index(out.enumeration, out.variant_name);
    return out.variant_index >= 0;
}

struct type_constraint any_type_constraint() {
    struct type_constraint type;
    type.kind = TYPE_ANY;
    type.name = NULL;
    type.source = NULL;
    type.nullable = false;
    type.arity = 0;
    type.display = NULL;
    type.detail = NULL;
    return type;
}

struct type_constraint copy_type_constraint(
    const struct type_constraint *type) {
    if (!type) return any_type_constraint();
    return *type;
}

static void collect_ast_generic_meta(
    struct generic_param *params, std::vector<std::string> &names,
    std::vector<std::string> &defaults,
    std::vector<std::string> &constraints) {
    for (struct generic_param *param = params; param;
         param = param->next) {
        if (!param->name || !*param->name)
            continue;
        names.push_back(param->name);
        defaults.push_back(
            param->default_type
                ? type_constraint_name(param->default_type)
                : std::string());
        constraints.push_back(
            generic_constraint_text(param->constraint));
    }
}

static std::shared_ptr<function_def> field_default_from_code(
    const std::shared_ptr<function_code> &code,
    const std::shared_ptr<scope_t> &closure) {
    if (!code)
        return NULL;
    std::shared_ptr<function_def> definition =
        std::make_shared<function_def>();
    definition->code = code;
    definition->closure = closure;
    if (definition->closure && definition->closure->is_global)
        definition->closure.reset();
    return definition;
}

static std::shared_ptr<function_def> make_field_default(
    struct ast *expr, const char *owner, const char *field,
    const std::shared_ptr<scope_t> &closure) {
    if (!expr)
        return NULL;

    std::shared_ptr<function_code> code(
        new function_code(), free_function_code);
    code->sl = NULL;
    code->nparams = 0;
    code->required_params = 0;
    code->name = std::string("<default ") +
                 (owner ? owner : "?") + "." +
                 (field ? field : "?") + ">";
    code->is_method = false;
    code->variadic = false;
    code->is_generator = false;
    code->def_line = expr->line;
    code->def_column = expr->column;
    code->package = diag_current_package_name();
    code->source = diag_current_source_name();
    set_function_body_ast(code.get(), newret(expr));
    return field_default_from_code(code, closure);
}

static bool check_field_default_names(
    struct ast *expr, const char *owner, const char *field,
    const std::vector<std::string> &forbidden) {
    if (!expr || forbidden.empty())
        return true;

    struct function_code code;
    code.sl = NULL;
    code.nparams = 0;
    code.required_params = 0;
    code.name = std::string("<default ") +
                (owner ? owner : "?") + "." +
                (field ? field : "?") + ">";
    code.package = diag_current_package_name();

    std::string error;
    if (!ski_check_default_references(&code, expr, forbidden,
                                        code.package, error)) {
        yyerror("field %s default: %s",
                field ? field : "?", error.c_str());
        return false;
    }
    return true;
}

static struct value_t *eval_field_default(
    const field_def &field, const char *owner, const char *field_name) {    if (!field.default_value || !field.default_value->code) {
        yyerror("field %s of %s has no default value",
                field_name ? field_name : "?",
                owner ? owner : "?");
        return NULL;
    }

    struct func_value_t callee;
    callee.type = T_func;
    callee.def = field.default_value;
    struct value_t *value =
        call_value_args((struct value_t *)&callee, {});
    if (!value)
        return NULL;
    if (value->type == T_return || value->type == T_break ||
        value->type == T_continue) {
        yyerror("default value for field %s of %s cannot return control flow",
                field_name ? field_name : "?",
                owner ? owner : "?");
        freeval(value);
        return NULL;
    }
    return value;
}

static bool method_has_self(const struct symlist *sl) {
    return sl && sl->sym && sl->sym->name &&
           std::strcmp(sl->sym->name, "self") == 0;
}

static bool method_self_ok(struct symlist *sl, const char *owner,
                           const char *owner_source,
                           const char *method_name, std::string &error) {
    if (!method_has_self(sl)) {
        /* `impl Type { func new(...) }` is the type-level constructor. */
        if (method_name && std::strcmp(method_name, "new") == 0)
            return true;
        if (sl && sl->sym)
            error = "method first parameter must be self";
        else
            error = "method requires self";
        return false;
    }
    if (std::strcmp(sl->sym->name, "self") != 0 || sl->variadic) {
        error = "method first parameter must be self";
        return false;
    }
    if (sl->has_default) {
        error = "method self cannot have a default value";
        return false;
    }
    if (sl->inout_receiver && sl->type) {
        error = "&self cannot declare a type";
        return false;
    }
    if (sl->inout_receiver && owner) {
        struct type_constraint *named =
            new_named_type_constraint(owner, owner_source);
        sl->receiver_type_name = named->name;
        sl->receiver_type_source = named->source;
        free_type_constraint(named);
    }
    if (sl->type && sl->type->kind != TYPE_ANY) {
        if (sl->type->kind != TYPE_NAMED || !owner ||
            !sl->type->name || std::strcmp(sl->type->name, owner) != 0) {
            error = "method self has an invalid type";
            return false;
        }
    }
    return true;
}

static bool evaluate_method(struct struct_member *member, type_def *owner,
                            std::shared_ptr<function_def> &out,
                            std::string &error) {
    out.reset();
    struct value_t *value = eval(member->func);
    if (!value)
        return false;
    if (value->type != T_func) {
        error = "invalid method function";
        freeval(value);
        return false;
    }
    struct func_value_t *fv = (struct func_value_t *)value;
    out = fv->def;
    freeval(value);
    if (!out || !out->code) {
        error = "invalid method function";
        out.reset();
        return false;
    }
    const bool is_constructor = !method_has_self(out->code->sl);
    if (!method_self_ok(out->code->sl, owner ? owner->name.c_str() : NULL,
                        owner ? owner->source.c_str() : NULL,
                        member->name, error)) {
        out.reset();
        return false;
    }
    if (is_constructor && owner && owner->kind != TYPE_OWNER_STRUCT) {
        error = "constructor requires a struct type";
        out.reset();
        return false;
    }
    if (out->code->sl && out->code->sl->inout_receiver &&
        out->code->is_generator) {
        error = "&self methods cannot be generators";
        out.reset();
        return false;
    }
    if (out->code->sl && out->code->sl->inout_receiver && owner &&
        owner->kind != TYPE_OWNER_STRUCT) {
        error = "&self requires a struct type";
        out.reset();
        return false;
    }
    if (is_constructor && out->code->ret_type) {
        error = "constructor return type is implicit";
        out.reset();
        return false;
    }
    if (is_constructor && owner) {
        auto result = std::make_shared<type_constraint>();
        result->kind = TYPE_NAMED;
        result->name = owner->name.c_str();
        result->source = owner->source.c_str();
        out->code->ret_type = result;
    }
    out->code->is_method = !is_constructor;
    out->code->name = member->name;
    return true;
}

void eval_struct_decl(struct struct_node *s) {
    for (struct struct_member *m = s->members; m; m = m->next) {
        if (m->nodetype == 'm') {
            yyerror("methods must be declared in impl");
            return;
        }
    }

    std::string error;
    struct_def *def = NULL;
    if (!structtype_prepare_struct(
            s->source, diag_current_package_name().c_str(), s->module,
            s->name,
            s->exported != 0, def, error)) {
        yyerror("%s", error.c_str());
        return;
    }
    {
        std::vector<std::string> generic_params;
        std::vector<std::string> generic_defaults;
        std::vector<std::string> generic_constraints;
        collect_ast_generic_meta(s->generic_params, generic_params,
                                 generic_defaults, generic_constraints);
        structtype_set_generic_params(def, generic_params,
                                      generic_defaults,
                                      generic_constraints);
    }

    std::vector<std::string> forbidden;
    forbidden.push_back("self");
    for (struct struct_member *m = s->members; m; m = m->next) {
        if (m->nodetype == 'f' && m->name)
            forbidden.push_back(m->name);
    }

    std::vector<field_def> fields;
    for (struct struct_member *m = s->members; m; m = m->next) {
        if (m->nodetype != 'f')
            continue;
        if (!validate_field_type_constraint(m->type)) {
            structtype_rollback_struct(def);
            return;
        }
        field_def field;
        field.name = m->name;
        field.type = copy_type_constraint(m->type);
        if (m->default_value) {
            if (!check_field_default_names(m->default_value, s->name,
                                           m->name, forbidden)) {
                structtype_rollback_struct(def);
                return;
            }
            field.has_default = true;
            field.default_value = make_field_default(
                m->default_value, s->name, m->name, current_scope());
            m->default_value = NULL;
        }
        fields.push_back(field);
    }

    if (!structtype_finalize_struct(def, std::move(fields), error)) {
        yyerror("%s", error.c_str());
        structtype_rollback_struct(def);
        return;
    }
    if (!structtype_refresh_protocol_defaults(def, error)) {
        yyerror("%s", error.c_str());
    }
}

bool eval_impl_decl(struct impl_node *impl) {
    type_def *owner = find_declared_type(
        impl->source, diag_current_package_name().c_str(), impl->type_name);
    if (!owner) {
        yyerror("unknown type %s", impl->type_name);
        return false;
    }

    bool ok = true;
    for (struct struct_member *m = impl->methods; m; m = m->next) {
        if (m->nodetype != 'm')
            continue;
        std::shared_ptr<function_def> code;
        std::string error;
        if (!evaluate_method(m, owner, code, error)) {
            if (!error.empty())
                yyerror("%s", error.c_str());
            ok = false;
            continue;
        }
        if (!structtype_add_method(owner, m->name, code, error)) {
            yyerror("%s", error.c_str());
            ok = false;
        }
    }

    if (!ok)
        return false;

    std::string error;
    if (!structtype_refresh_protocol_defaults(owner, error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    return true;
}

void eval_protocol_decl(struct protocol_node *t) {
    std::vector<method_sig> methods;
    std::vector<std::pair<std::string, std::shared_ptr<function_def>>>
        defaults;
    for (struct protocol_method *m = t->methods; m; m = m->next) {
        struct symlist *params =
            m->func ? ((struct funcdef *)m->func)->sl : m->params;
        if (!params || std::strcmp(params->sym->name, "self") != 0) {
            yyerror("proto method %s must start with self", m->name);
            return;
        }
        if (params->type && params->type->kind != TYPE_ANY) {
            yyerror("proto method %s self must be untyped", m->name);
            return;
        }
        method_sig sig;
        sig.name = m->name;
        sig.inout_receiver = params->inout_receiver;
        for (struct symlist *p = params; p; p = p->next) {
            if (p->variadic) {
                yyerror("proto methods cannot be variadic");
                return;
            }
            if (p->has_default) {
                yyerror("proto method %s cannot have default parameter values",
                        m->name);
                return;
            }
            if (!validate_type_constraint(p->type))
                return;
            sig.params.push_back(copy_type_constraint(p->type));
        }
        sig.required_params = (int)sig.params.size();
        struct funcdef *default_func =
            m->func ? (struct funcdef *)m->func : NULL;
        struct type_constraint *declared_return =
            default_func && default_func->ret_type
                ? default_func->ret_type
                : m->ret_type;
        if (declared_return) {
            if (!validate_type_constraint(declared_return))
                return;
            sig.return_type =
                std::make_shared<struct type_constraint>(*declared_return);
        }
        if (m->has_default) {
            struct value_t *value = eval(m->func);
            if (!value || value->type != T_func) {
                freeval(value);
                yyerror("invalid proto default method %s", m->name);
                return;
            }
            std::shared_ptr<function_def> definition =
                ((struct func_value_t *)value)->def;
            freeval(value);
            if (!definition || !definition->code) {
                yyerror("invalid proto default method %s", m->name);
                return;
            }
            defaults.emplace_back(m->name, std::move(definition));
        }
        methods.push_back(std::move(sig));
    }

    std::string error;
    protocol_def *def = NULL;
    std::vector<std::string> generic_params;
    std::vector<std::string> generic_constraints;
    for (struct generic_param *param = t->generic_params; param;
         param = param->next) {
        if (param->name && *param->name)
            generic_params.push_back(param->name);
        generic_constraints.push_back(
            generic_constraint_text(param->constraint));
    }
    if (!structtype_create_protocol(
            t->source, diag_current_package_name().c_str(), t->module,
            t->name,
            t->exported != 0, std::move(methods), def, error,
            std::move(generic_params), std::move(generic_constraints))) {
        yyerror("%s", error.c_str());
        return;
    }
    for (auto &entry : defaults) {
        if (!structtype_add_protocol_default(def, entry.first,
                                          std::move(entry.second), error)) {
            yyerror("%s", error.c_str());
            return;
        }
    }

    if (!structtype_refresh_all_protocol_defaults(error)) {
        yyerror("%s", error.c_str());
    }
}

bool declare_struct_meta(
    const char *source, const char *package, const char *module,
    const char *name, bool exported,
    const std::vector<std::string> &generic_params,
    const std::vector<std::string> &generic_defaults,
    const std::vector<std::string> &generic_constraints,
    const std::vector<field_meta> &fields,
    const std::shared_ptr<scope_t> &closure, std::string &error) {
    struct_def *def = NULL;
    if (!structtype_prepare_struct(source, package, module, name, exported, def,
                                   error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    structtype_set_generic_params(def, generic_params, generic_defaults,
                                  generic_constraints);

    std::vector<field_def> declared_fields;
    for (const auto &field : fields) {
        if (!validate_field_type_constraint(&field.type)) {
            structtype_rollback_struct(def);
            return false;
        }
        field_def declared;
        declared.name = field.name;
        declared.type = copy_type_constraint(&field.type);
        if (field.default_code) {
            declared.has_default = true;
            declared.default_value =
                field_default_from_code(field.default_code, closure);
        }
        declared_fields.push_back(std::move(declared));
    }

    if (!structtype_finalize_struct(def, std::move(declared_fields),
                                    error)) {
        yyerror("%s", error.c_str());
        structtype_rollback_struct(def);
        return false;
    }
    if (!structtype_refresh_protocol_defaults(def, error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    return true;
}

bool declare_enum_meta(
    const char *source, const char *package, const char *module,
    const char *name, bool exported,
    const std::vector<std::string> &generic_params,
    const std::vector<std::string> &generic_defaults,
    const std::vector<std::string> &generic_constraints,
    const std::vector<variant_meta> &variants,
    const std::shared_ptr<scope_t> &closure, std::string &error) {
    enum_def *def = NULL;
    if (!structtype_prepare_enum(source, package, module, name, exported, def,
                                 error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    structtype_set_generic_params(def, generic_params, generic_defaults,
                                  generic_constraints);

    std::vector<variant_def> declared_variants;
    for (const auto &variant : variants) {
        variant_def declared;
        declared.name = variant.name;
        for (const auto &field : variant.fields) {
            if (!validate_field_type_constraint(&field.type)) {
                structtype_rollback_enum(def);
                return false;
            }
            field_def declared_field;
            declared_field.name = field.name;
            declared_field.type = copy_type_constraint(&field.type);
            if (field.default_code) {
                declared_field.has_default = true;
                declared_field.default_value =
                    field_default_from_code(field.default_code, closure);
            }
            declared.fields.push_back(std::move(declared_field));
        }
        declared_variants.push_back(std::move(declared));
    }

    if (!structtype_finalize_enum(def, std::move(declared_variants),
                                  error)) {
        yyerror("%s", error.c_str());
        structtype_rollback_enum(def);
        return false;
    }
    if (!structtype_refresh_protocol_defaults(def, error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    return true;
}

bool declare_protocol_meta(
    const char *source, const char *package, const char *module,
    const char *name, bool exported, const std::vector<protocol_method_meta> &methods,
    const std::vector<std::string> &generic_params,
    const std::vector<std::string> &generic_constraints,
    const std::shared_ptr<scope_t> &closure, std::string &error,
    const std::function<std::shared_ptr<struct upvalue_cell>(
        const std::string &)> &capture_upvalue) {
    std::vector<method_sig> signatures;
    std::vector<std::pair<std::string, std::shared_ptr<function_def>>>
        defaults;
    for (const protocol_method_meta &method : methods) {
        if (method.params.empty() ||
            method.params.front().name != "self") {
            yyerror("proto method %s must start with self",
                    method.name.c_str());
            return false;
        }
        if (method.params.front().type.kind != TYPE_ANY) {
            yyerror("proto method %s self must be untyped",
                    method.name.c_str());
            return false;
        }
        method_sig signature;
        signature.name = method.name;
        signature.inout_receiver =
            method.params.front().inout_receiver;
        for (const protocol_param_meta &param : method.params) {
            if (param.variadic) {
                yyerror("proto methods cannot be variadic");
                return false;
            }
            if (param.has_default) {
                yyerror("proto method %s cannot have default parameter "
                        "values", method.name.c_str());
                return false;
            }
            if (!validate_type_constraint(&param.type))
                return false;
            signature.params.push_back(
                copy_type_constraint(&param.type));
        }
        signature.required_params = (int)signature.params.size();
        if (method.return_type) {
            if (!validate_type_constraint(method.return_type.get()))
                return false;
            signature.return_type = method.return_type;
        }
        if (method.code) {
            std::string signature_error;
            if (!structtype_method_signature_matches(
                    signature, method.code.get(), generic_params,
                    signature_error)) {
                yyerror("%s", signature_error.c_str());
                return false;
            }
            std::shared_ptr<function_def> definition =
                std::make_shared<function_def>();
            definition->code = method.code;
            definition->closure = closure;
            if (capture_upvalue) {
                definition->upvalues.reserve(
                    method.code->upvalues.size());
                for (const std::string &captured : method.code->upvalues)
                    definition->upvalues.push_back(
                        capture_upvalue(captured));
            }
            defaults.emplace_back(method.name, std::move(definition));
        }
        signatures.push_back(std::move(signature));
    }

    protocol_def *def = NULL;
    if (!structtype_create_protocol(source, package, module, name, exported,
                                 std::move(signatures), def, error,
                                 generic_params, generic_constraints)) {
        yyerror("%s", error.c_str());
        return false;
    }
    for (auto &entry : defaults) {
        if (!structtype_add_protocol_default(def, entry.first,
                                          std::move(entry.second), error)) {
            yyerror("%s", error.c_str());
            return false;
        }
    }
    if (!structtype_refresh_all_protocol_defaults(error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    return true;
}

bool declare_impl_meta(
    const char *source, const char *package, const char *type_name,
    const std::vector<
        std::pair<std::string, std::shared_ptr<function_code>>> &methods,
    const std::shared_ptr<scope_t> &closure, std::string &error,
    const std::function<std::shared_ptr<struct upvalue_cell>(
        const std::string &)> &capture_upvalue) {
    type_def *owner = find_declared_type(source, package, type_name);
    if (!owner) {
        yyerror("unknown type %s", type_name ? type_name : "");
        return false;
    }

    bool ok = true;
    for (const auto &method : methods) {
        std::shared_ptr<function_def> definition =
            std::make_shared<function_def>();
        definition->code = method.second;
        definition->closure = closure;
        if (capture_upvalue && method.second) {
            definition->upvalues.reserve(method.second->upvalues.size());
            for (const std::string &name : method.second->upvalues)
                definition->upvalues.push_back(capture_upvalue(name));
        }
        std::string method_error;
        const bool is_constructor =
            !method.second || !method_has_self(method.second->sl);
        if (!method.second ||
            !method_self_ok(method.second->sl, owner->name.c_str(),
                            owner->source.c_str(),
                            method.first.c_str(), method_error)) {
            yyerror("%s", method_error.c_str());
            ok = false;
            continue;
        }
        if (is_constructor && owner->kind != TYPE_OWNER_STRUCT) {
            yyerror("constructor requires a struct type");
            ok = false;
            continue;
        }
        if (method.second->sl && method.second->sl->inout_receiver &&
            method.second->is_generator) {
            yyerror("&self methods cannot be generators");
            ok = false;
            continue;
        }
        if (method.second->sl && method.second->sl->inout_receiver &&
            owner->kind != TYPE_OWNER_STRUCT) {
            yyerror("&self requires a struct type");
            ok = false;
            continue;
        }
        if (is_constructor && method.second->ret_type) {
            yyerror("constructor return type is implicit");
            ok = false;
            continue;
        }
        if (is_constructor) {
            auto result = std::make_shared<type_constraint>();
            result->kind = TYPE_NAMED;
            result->name = owner->name.c_str();
            result->source = owner->source.c_str();
            method.second->ret_type = result;
        }
        method.second->is_method = !is_constructor;
        method.second->name = method.first;
        if (!structtype_add_method(owner, method.first, definition,
                                   method_error)) {
            yyerror("%s", method_error.c_str());
            ok = false;
        }
    }

    if (!ok)
        return false;

    if (!structtype_refresh_protocol_defaults(owner, error)) {
        yyerror("%s", error.c_str());
        return false;
    }
    return true;
}

struct struct_init_entry {
    std::string name;
    value_t *value;
    bool spread;
};

static void free_struct_init_entries(
    std::vector<struct_init_entry> &entries) {
    for (auto &entry : entries)
        freeval(entry.value);
    entries.clear();
}

namespace {

/* Scopes the generic parameters of a struct/enum literal to its own type
 * arguments, so field types named T resolve against the literal's
 * instantiation instead of a caller's same-named parameter. */
struct type_args_frame {
    bool pushed = false;
    type_args_frame(
        const std::vector<std::string> &params,
        const std::vector<std::shared_ptr<const struct type_constraint>>
            &args) {
        if (!args.empty())
            pushed = type_env_push_type_args(params, args);
    }
    ~type_args_frame() {
        if (pushed)
            type_env_pop();
    }
    type_args_frame(const type_args_frame &) = delete;
    type_args_frame &operator=(const type_args_frame &) = delete;
};

} // namespace

static value_t *build_struct_from_entries(
    struct_def *def, std::vector<struct_init_entry> &entries,
    bool is_ref = false,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        &type_args = {}) {
    if (!def) {
        free_struct_init_entries(entries);
        return NULL;
    }
    type_args_frame type_frame(def->generic_params, type_args);

    std::shared_ptr<struct_payload> payload =
        std::make_shared<struct_payload>();
    payload->fields.resize(def->fields.size(), NULL);
    std::vector<bool> filled(def->fields.size(), false);
    std::vector<bool> explicit_seen(def->fields.size(), false);
    struct value_t *spread_value = NULL;
    bool ok = true;

    for (size_t i = 0; i < entries.size(); ++i) {
        struct_init_entry &entry = entries[i];
        if (entry.spread) {
            if (i != 0) {
                yyerror("struct spread must come first");
                ok = false;
                continue;
            }
            if (spread_value) {
                yyerror("struct literal has multiple spread values");
                ok = false;
                continue;
            }
            struct value_t *value = entry.value;
            entry.value = NULL;
            if (!value) {
                ok = false;
                continue;
            }
            if (value->type != T_struct) {
                yyerror("struct spread expects a struct, got %s",
                        typename_of(value));
                freeval(value);
                ok = false;
                continue;
            }
            struct struct_value_t *source = (struct struct_value_t *)value;
            if (source->def != def) {
                yyerror("struct spread expects %s, got %s",
                        def->name.c_str(),
                        source->def ? source->def->name.c_str()
                                    : typename_of(value));
                freeval(value);
                ok = false;
                continue;
            }
            if (!source->payload ||
                source->payload->fields.size() != def->fields.size()) {
                yyerror("invalid struct spread value");
                freeval(value);
                ok = false;
                continue;
            }
            spread_value = value;
            for (size_t k = 0; k < def->fields.size(); ++k) {
                if (payload->fields[k])
                    freeval(payload->fields[k]);
                payload->fields[k] = dupval(source->payload->fields[k]);
                filled[k] = true;
            }
            continue;
        }

        int index = structtype_field_index(def, entry.name.c_str());
        if (index < 0) {
            yyerror("unknown field %s in %s", entry.name.c_str(),
                    def->name.c_str());
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        if (explicit_seen[(size_t)index]) {
            yyerror("field %s repeated in %s", entry.name.c_str(),
                    def->name.c_str());
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        explicit_seen[(size_t)index] = true;
        if (entry.value)
            entry.value = coerce_store_value(
                &def->fields[(size_t)index].type, NULL, entry.value);
        if (!entry.value ||
            !type_constraint_matches(&def->fields[(size_t)index].type,
                                     entry.value)) {
            if (entry.value) {
                yyerror("field %s of %s expects %s, got %s",
                        entry.name.c_str(), def->name.c_str(),
                        type_constraint_name(
                            &def->fields[(size_t)index].type),
                        typename_of(entry.value));
            }
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        if (payload->fields[(size_t)index])
            freeval(payload->fields[(size_t)index]);
        payload->fields[(size_t)index] = entry.value;
        entry.value = NULL;
        filled[(size_t)index] = true;
    }

    if (spread_value)
        freeval(spread_value);

    if (ok) {
        for (size_t i = 0; i < filled.size(); ++i) {
            if (filled[i] || explicit_seen[i])
                continue;
            const field_def &field = def->fields[i];
            if (!field.has_default) {
                yyerror("field %s of %s is required",
                        field.name.c_str(), def->name.c_str());
                ok = false;
                continue;
            }
            struct value_t *value = eval_field_default(
                field, def->name.c_str(), field.name.c_str());
            if (!value) {
                ok = false;
                break;
            }
            value = coerce_store_value(&field.type, NULL, value);
            if (!value) {
                ok = false;
                break;
            }
            if (!type_constraint_matches(&field.type, value)) {
                yyerror("field %s of %s expects %s, got %s",
                        field.name.c_str(), def->name.c_str(),
                        type_constraint_name(&field.type),
                        typename_of(value));
                freeval(value);
                ok = false;
                break;
            }
            payload->fields[i] = value;
            filled[i] = true;
        }
    }

    if (!ok) {
        free_struct_init_entries(entries);
        return NULL;
    }
    entries.clear();
    if (is_ref)
        return new_ref_value(def, payload);
    return newstructval(def, payload);
}

static std::vector<std::shared_ptr<const struct type_constraint>>
instance_args_from(struct generic_type_arg *args) {
    std::vector<std::shared_ptr<const struct type_constraint>> out;
    for (struct generic_type_arg *arg = args; arg; arg = arg->next) {
        if (arg->type)
            out.push_back(
                std::make_shared<const struct type_constraint>(*arg->type));
        else
            out.push_back(std::make_shared<const struct type_constraint>(
                any_type_constraint()));
    }
    return out;
}

struct value_t *eval_struct_lit(struct struct_lit_node *lit) {
    struct_def *def = nullptr;
    qualified_literal_type qualified;
    if (lit->qualified) {
        if (!resolve_qualified_literal_type(lit->source, lit->name,
                                            qualified)) {
            yyerror("unknown type or variant %s", lit->name);
            return NULL;
        }
        def = qualified.structure;
    } else {
        def = resolve_struct_for_value(lit->source, lit->name);
    }
    if (!def && !qualified.enumeration) {
        yyerror("unknown struct type %s", lit->name);
        return NULL;
    }

    std::vector<struct_init_entry> entries;
    for (struct struct_init *init = lit->fields; init; init = init->next) {
        struct value_t *value = eval(init->value);
        if (!value) {
            free_struct_init_entries(entries);
            return NULL;
        }
        struct_init_entry entry;
        entry.name = init->name ? init->name : "";
        entry.value = value;
        entry.spread = init->name == NULL;
        entries.push_back(std::move(entry));
    }
    if (qualified.enumeration) {
        std::vector<std::pair<std::string, value_t *>> fields;
        std::vector<bool> spread;
        fields.reserve(entries.size());
        spread.reserve(entries.size());
        for (struct_init_entry &entry : entries) {
            fields.emplace_back(entry.name, entry.value);
            spread.push_back(entry.spread);
            entry.value = NULL;
        }
        std::vector<std::shared_ptr<const struct type_constraint>>
            generic_args;
        struct generic_type_arg *instance_args =
            lit->type_args ? lit->type_args : lit->inferred_type_args;
        if (instance_args)
            generic_args = instance_args_from(instance_args);
        generic_args =
            ski::typecheck::resolve_runtime_type_args(generic_args);
        value_t *built = build_enum_value(
            qualified.enumeration->source.c_str(),
            qualified.enumeration->name.c_str(),
            qualified.variant_name.c_str(), fields, spread, generic_args);
        if (built && !generic_args.empty() && built->type == T_enum)
            ((struct enum_value_t *)built)->instance =
                structtype_intern_instance(qualified.enumeration,
                                           std::move(generic_args));
        return built;
    }
    std::vector<std::shared_ptr<const struct type_constraint>> generic_args;
    struct generic_type_arg *instance_args =
        lit->type_args ? lit->type_args : lit->inferred_type_args;
    if (instance_args)
        generic_args = instance_args_from(instance_args);
    generic_args = ski::typecheck::resolve_runtime_type_args(generic_args);
    value_t *built =
        build_struct_from_entries(def, entries, lit->is_ref, generic_args);
    if (built && !generic_args.empty()) {
        const struct type_instance *instance =
            structtype_intern_instance(def, std::move(generic_args));
        if (built->type == T_struct)
            ((struct struct_value_t *)built)->instance = instance;
        else if (is_ref_like_value(built))
            ref_set_instance(built, instance);
    }
    return built;
}

static void free_constructed_fields(
    std::vector<std::pair<std::string, value_t *>> &fields) {
    for (auto &field : fields)
        freeval(field.second);
    fields.clear();
}

value_t *build_struct_value(
    const char *source, const char *name,
    std::vector<std::pair<std::string, value_t *>> &fields,
    const std::vector<bool> &spread, bool is_ref,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        &type_args) {
    struct_def *def = resolve_struct_for_value(source, name);
    if (!def) {
        qualified_literal_type qualified;
        if (resolve_qualified_literal_type(source, name, qualified) &&
            qualified.enumeration) {
            return build_enum_value(
                qualified.enumeration->source.c_str(),
                qualified.enumeration->name.c_str(),
                qualified.variant_name.c_str(), fields, spread, type_args);
        }
        yyerror("unknown struct type %s", name ? name : "");
        free_constructed_fields(fields);
        return NULL;
    }

    std::vector<struct_init_entry> entries;
    entries.reserve(fields.size());
    for (size_t i = 0; i < fields.size(); ++i) {
        struct_init_entry entry;
        entry.name = fields[i].first;
        entry.value = fields[i].second;
        entry.spread = i < spread.size() && spread[i];
        fields[i].second = NULL;
        entries.push_back(std::move(entry));
    }
    fields.clear();
    return build_struct_from_entries(def, entries, is_ref, type_args);
}

static value_t *build_enum_from_entries(
    enum_def *def, int variant_index,
    std::vector<struct_init_entry> &entries,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        &type_args = {}) {
    if (!def || variant_index < 0 ||
        (size_t)variant_index >= def->variants.size()) {
        free_struct_init_entries(entries);
        return NULL;
    }
    type_args_frame type_frame(def->generic_params, type_args);
    const variant_def &variant = def->variants[(size_t)variant_index];
    std::string owner = def->name + "::" + variant.name;

    std::shared_ptr<struct_payload> payload =
        std::make_shared<struct_payload>();
    payload->fields.resize(variant.fields.size(), NULL);
    std::vector<bool> filled(variant.fields.size(), false);
    std::vector<bool> explicit_seen(variant.fields.size(), false);
    bool ok = true;

    for (auto &entry : entries) {
        if (entry.spread) {
            yyerror("copy-with is only supported for structs");
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        int index =
            structtype_variant_field_index(&variant, entry.name.c_str());
        if (index < 0) {
            yyerror("unknown field %s in %s.%s", entry.name.c_str(),
                    def->name.c_str(), variant.name.c_str());
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        if (explicit_seen[(size_t)index]) {
            yyerror("field %s repeated in %s.%s", entry.name.c_str(),
                    def->name.c_str(), variant.name.c_str());
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        explicit_seen[(size_t)index] = true;
        if (!entry.value ||
            !type_constraint_matches(&variant.fields[(size_t)index].type,
                                     entry.value)) {
            if (entry.value) {
                yyerror("field %s of %s.%s expects %s, got %s",
                        entry.name.c_str(), def->name.c_str(),
                        variant.name.c_str(),
                        type_constraint_name(
                            &variant.fields[(size_t)index].type),
                        typename_of(entry.value));
            }
            freeval(entry.value);
            entry.value = NULL;
            ok = false;
            continue;
        }
        payload->fields[(size_t)index] = entry.value;
        entry.value = NULL;
        filled[(size_t)index] = true;
    }

    if (ok) {
        for (size_t i = 0; i < filled.size(); ++i) {
            if (filled[i] || explicit_seen[i])
                continue;
            const field_def &field = variant.fields[i];
            if (!field.has_default) {
                yyerror("field %s of %s.%s is required",
                        field.name.c_str(), def->name.c_str(),
                        variant.name.c_str());
                ok = false;
                continue;
            }
            struct value_t *value = eval_field_default(
                field, owner.c_str(), field.name.c_str());
            if (!value) {
                ok = false;
                break;
            }
            if (!type_constraint_matches(&field.type, value)) {
                yyerror("field %s of %s.%s expects %s, got %s",
                        field.name.c_str(), def->name.c_str(),
                        variant.name.c_str(),
                        type_constraint_name(&field.type),
                        typename_of(value));
                freeval(value);
                ok = false;
                break;
            }
            payload->fields[i] = value;
            filled[i] = true;
        }
    }

    if (!ok) {
        free_struct_init_entries(entries);
        return NULL;
    }
    entries.clear();
    return newenumval(def, variant_index, payload);
}

value_t *build_enum_value(
    const char *source, const char *name, const char *variant_name,
    std::vector<std::pair<std::string, value_t *>> &fields,
    const std::vector<bool> &spread,
    const std::vector<std::shared_ptr<const struct type_constraint>>
        &type_args) {
    enum_def *def = resolve_enum_for_value(source, name);
    if (!def) {
        yyerror("unknown enum type %s", name ? name : "");
        free_constructed_fields(fields);
        return NULL;
    }

    int variant_index =
        structtype_variant_index(def, variant_name ? variant_name : "");
    if (variant_index < 0) {
        yyerror("unknown enum variant %s.%s", def->name.c_str(),
                variant_name ? variant_name : "");
        free_constructed_fields(fields);
        return NULL;
    }

    std::vector<struct_init_entry> entries;
    entries.reserve(fields.size());
    for (size_t i = 0; i < fields.size(); ++i) {
        struct_init_entry entry;
        entry.name = fields[i].first;
        entry.value = fields[i].second;
        entry.spread = i < spread.size() && spread[i];
        fields[i].second = NULL;
        entries.push_back(std::move(entry));
    }
    fields.clear();
    return build_enum_from_entries(def, variant_index, entries, type_args);
}

void eval_enum_decl(struct enum_node *e) {
    std::string error;
    enum_def *def = NULL;
    if (!structtype_prepare_enum(
            e->source, diag_current_package_name().c_str(), e->module,
            e->name,
            e->exported != 0, def, error)) {
        yyerror("%s", error.c_str());
        return;
    }
    {
        std::vector<std::string> generic_params;
        std::vector<std::string> generic_defaults;
        std::vector<std::string> generic_constraints;
        collect_ast_generic_meta(e->generic_params, generic_params,
                                 generic_defaults, generic_constraints);
        structtype_set_generic_params(def, generic_params,
                                      generic_defaults,
                                      generic_constraints);
    }

    std::vector<std::string> forbidden;
    forbidden.push_back("self");
    for (struct enum_variant *v = e->variants; v; v = v->next) {
        for (struct struct_member *m = v->fields; m; m = m->next) {
            if (m->nodetype == 'f' && m->name)
                forbidden.push_back(m->name);
        }
    }

    std::vector<variant_def> variants;
    for (struct enum_variant *v = e->variants; v; v = v->next) {
        variant_def variant;
        variant.name = v->name;
        for (struct struct_member *m = v->fields; m; m = m->next) {
            if (m->nodetype != 'f')
                continue;
            if (!validate_field_type_constraint(m->type)) {
                structtype_rollback_enum(def);
                return;
            }
            field_def field;
            field.name = m->name;
            field.type = copy_type_constraint(m->type);
            if (m->default_value) {
                if (!check_field_default_names(m->default_value, e->name,
                                               m->name, forbidden)) {
                    structtype_rollback_enum(def);
                    return;
                }
                field.has_default = true;
                field.default_value = make_field_default(
                    m->default_value, e->name, m->name, current_scope());
                m->default_value = NULL;
            }
            variant.fields.push_back(std::move(field));
        }
        variants.push_back(std::move(variant));
    }

    if (!structtype_finalize_enum(def, std::move(variants), error)) {
        yyerror("%s", error.c_str());
        structtype_rollback_enum(def);
        return;
    }
    if (!structtype_refresh_protocol_defaults(def, error)) {
        yyerror("%s", error.c_str());
    }
}

struct value_t *eval_enum_lit(struct enum_lit_node *lit) {
    for (struct struct_init *init = lit->fields; init; init = init->next) {
        if (init->name == NULL) {
            yyerror("copy-with is only supported for structs");
            return NULL;
        }
    }
    enum_def *def = resolve_enum_for_value(lit->source, lit->name);
    if (!def) {
        yyerror("unknown enum type %s", lit->name);
        return NULL;
    }

    int variant_index = structtype_variant_index(def, lit->variant);
    if (variant_index < 0) {
        yyerror("unknown enum variant %s.%s", def->name.c_str(),
                lit->variant);
        return NULL;
    }

    std::vector<struct_init_entry> entries;
    for (struct struct_init *init = lit->fields; init; init = init->next) {
        struct value_t *value = eval(init->value);
        if (!value) {
            free_struct_init_entries(entries);
            return NULL;
        }
        struct_init_entry entry;
        entry.name = init->name;
        entry.value = value;
        entry.spread = false;
        entries.push_back(std::move(entry));
    }
    std::vector<std::shared_ptr<const struct type_constraint>> generic_args;
    struct generic_type_arg *instance_args =
        lit->type_args ? lit->type_args : lit->inferred_type_args;
    if (instance_args)
        generic_args = instance_args_from(instance_args);
    generic_args = ski::typecheck::resolve_runtime_type_args(generic_args);
    value_t *built = build_enum_from_entries(def, variant_index, entries,
                                             generic_args);
    if (built && !generic_args.empty() && built->type == T_enum) {
        ((struct enum_value_t *)built)->instance =
            structtype_intern_instance(def, std::move(generic_args));
    }
    return built;
}
