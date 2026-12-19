%{

#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cstring>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "analysis_mode.h"
#include "ast.h"
#include "ast_analysis.h"
#include "decorators.h"
#include "dict.h"
#include "diagnostics.h"
#include "eval_context.h"
#include "repl.h"
#include "runtime_state.h"
#include "scopestack.h"
#include "gc.h"
#include "eval.h"
#include "macros.h"
#include "user_macros.h"
#include "package.h"
#include "modfile.h"
#include "vm.h"
#include "static_type.h"
#include "startup_profile.h"
#include "stdio_stream.h"
#include "typecheck.h"
#include "type_text_parser.h"

extern int yylex();
extern int yyparse();

/* Defined by the lexer; see tokens.l. */
extern void ski_lexer_finish_do_expression();
extern void ski_lexer_abort_pending_do();
extern void ski_lexer_abort_pending_construct();

/*
 * Parser errors abandon the current statement.  Drop any pending `do`
 * bookkeeping first, otherwise the lexer keeps swallowing newlines and the
 * REPL cannot recover to the next top-level statement.  Lexer-side diagnostics
 * keep using the runtime yyerror directly.  Syntax errors additionally clear
 * all pending construct state in yyreport_syntax_error().
 */
static void parser_report_error(const char *s, ...);
#define yyerror parser_report_error

static void parser_report_error(const char *s, ...) {
    ski_lexer_abort_pending_do();
    va_list ap;
    va_start(ap, s);
    yyerror_v(s, ap);
    va_end(ap);
}

thread_local bool g_include_collect = false;
thread_local bool g_macro_only_parse = false;
thread_local bool g_include_invalid = false;
thread_local std::vector<struct ast *> g_include_statements;
thread_local int g_include_function_depth = 0;

static bool include_declaration_allowed(struct ast *node) {
    if (!node)
        return true;
    switch (node->nodetype) {
        case 'Z':  /* func */
        case 'Y':  /* struct */
        case 'H':  /* impl */
        case 't':  /* protocol */
        case NODE_ENUM_DECL:
        case 'D':  /* let / const */
        case NODE_DESTRUCTURE:
        case 'J':  /* import */
        case NODE_INCLUDE:
            return true;
        case 'L':
            return include_declaration_allowed(node->l) &&
                   include_declaration_allowed(node->r);
        default:
            return false;
    }
}

static int flow_keyword_line = 0;
static int flow_keyword_column = 0;
static std::vector<int> func_yield_counts;

enum block_context_kind {
    BLOCK_FUNCTION,
    BLOCK_DO_BLOCK,
};

struct block_context {
    block_context_kind kind;
    /*
     * Returns seen directly in this block.  Do blocks defer reporting because
     * `do { ... }` is an expression while `do { ... } while (...)` is a loop;
     * only the expression form is warned about.
     */
    std::vector<std::pair<int, int>> returns;
};

static std::vector<block_context> block_contexts;

static void push_block_context(block_context_kind kind) {
    block_contexts.push_back(block_context{kind, {}});
}

static void pop_block_context(block_context_kind kind) {
    if (!block_contexts.empty() && block_contexts.back().kind == kind)
        block_contexts.pop_back();
}

static void report_do_return(int line, int column) {
    diag_report_warning(
        line, column, "warning",
        "return inside a block expression exits the enclosing function; "
        "use a block value or move the return outside");
}

static void start_function() {
    func_yield_counts.push_back(0);
    push_block_context(BLOCK_FUNCTION);
}

static void note_yield() {
    if (!func_yield_counts.empty())
        ++func_yield_counts.back();
}

static bool finish_function() {
    bool generator =
        !func_yield_counts.empty() && func_yield_counts.back() > 0;
    if (!func_yield_counts.empty())
        func_yield_counts.pop_back();
    pop_block_context(BLOCK_FUNCTION);
    if (g_include_function_depth > 0)
        --g_include_function_depth;
    return generator;
}

/* Called when a `return` token is parsed. */
static void note_return_context() {
    if (block_contexts.empty())
        return;
    block_context &ctx = block_contexts.back();
    if (ctx.kind == BLOCK_DO_BLOCK)
        ctx.returns.emplace_back(g_token_line, g_token_column);
    /*
     * BLOCK_FUNCTION is a function boundary: `return` exits that function,
     * which is normal usage.  Lambdas push BLOCK_FUNCTION via lambda_start,
     * so a `return` inside `-> { ... }` is treated the same way.
     */
}

/* Hand deferred returns from a do-while body to its surrounding context. */
static void forward_do_returns(std::vector<std::pair<int, int>> &returns) {
    for (const auto &item : returns) {
        if (block_contexts.empty())
            continue;
        block_context &parent = block_contexts.back();
        if (parent.kind == BLOCK_DO_BLOCK)
            parent.returns.push_back(item);
        /* BLOCK_FUNCTION: the return belongs to that function. */
    }
}

/* `do { ... }` used as an expression: deferred returns exit the function. */
static void finish_do_expression_block() {
    if (block_contexts.empty() ||
        block_contexts.back().kind != BLOCK_DO_BLOCK)
        return;
    std::vector<std::pair<int, int>> returns =
        std::move(block_contexts.back().returns);
    block_contexts.pop_back();
    for (const auto &item : returns)
        report_do_return(item.first, item.second);
}

/* `do { ... } while (...)` is a loop; keep the previous behavior. */
static void finish_do_while_block() {
    if (block_contexts.empty() ||
        block_contexts.back().kind != BLOCK_DO_BLOCK)
        return;
    std::vector<std::pair<int, int>> returns =
        std::move(block_contexts.back().returns);
    block_contexts.pop_back();
    forward_do_returns(returns);
}

/* Contextual keywords are ordinary NAME tokens checked by grammar position. */
static bool name_is(const char *name, const char *word) {
    return name && std::strcmp(name, word) == 0;
}

static void expect_contextual_keyword(const char *name, const char *word) {
    if (!name_is(name, word))
        yyerror("expected '%s'", word);
}

static std::vector<struct user_macro_param> g_macro_params;
static char *g_macro_name = NULL;
static int g_macro_decl_line = 0;
static int g_macro_decl_column = 0;
static bool g_macro_is_postfix = false;

/* `name: fragment[a, b]` is parsed as a small linked list so `%union` stays a
 * plain C union.  Values are moved into user_macro_param by add_macro_param. */
struct macro_constraint_list {
    struct type_constraint *type;
    struct macro_constraint_list *next;
};

static struct macro_constraint_list *
new_macro_constraint(struct type_constraint *type,
                     struct macro_constraint_list *next) {
    struct macro_constraint_list *node =
        (struct macro_constraint_list *)std::malloc(
            sizeof(struct macro_constraint_list));
    if (!node) {
        yyerror("out of space");
        std::exit(0);
    }
    node->type = type;
    node->next = next;
    return node;
}

static void macro_constraints_free(struct macro_constraint_list *list) {
    while (list) {
        struct macro_constraint_list *next = list->next;
        free_type_constraint(list->type);
        std::free(list);
        list = next;
    }
}

bool macro_param_is_block(const char *name) {
    if (!name)
        return false;
    for (const auto &param : g_macro_params)
        if (param.kind == user_macro_param_kind::block &&
            param.name == name)
            return true;
    return false;
}

static void begin_macro_decl(char *name, int line, int column,
                             bool postfix = false) {
    g_macro_params.clear();
    g_macro_name = name;
    g_macro_decl_line = line;
    g_macro_decl_column = column;
    g_macro_is_postfix = postfix;
}

static void add_macro_param(char *name, char *fragment,
                            struct macro_constraint_list *values,
                            bool variadic, int line, int column) {
    if (!name || !fragment) {
        macro_constraints_free(values);
        std::free(name);
        std::free(fragment);
        return;
    }
    bool valid = true;
    bool known_fragment = true;
    const bool constrained = values != NULL;
    const bool variadic_expr = name_is(fragment, "expr") && variadic;
    const bool ident = name_is(fragment, "ident");
    const bool type = name_is(fragment, "type");
    user_macro_param param;
    param.name = name;
    param.line = line;
    param.column = column;
    if (name_is(fragment, "expr")) {
        param.kind = variadic ? user_macro_param_kind::expr_list
                              : user_macro_param_kind::expr;
    } else if (ident) {
        if (variadic)
            valid = false;
        param.kind = user_macro_param_kind::ident;
    } else if (name_is(fragment, "block")) {
        if (variadic)
            valid = false;
        param.kind = user_macro_param_kind::block;
    } else if (type) {
        if (variadic)
            valid = false;
        param.kind = user_macro_param_kind::type;
    } else {
        known_fragment = false;
        valid = false;
        param.kind = user_macro_param_kind::expr;
    }
    if (constrained) {
        if (!ident && !name_is(fragment, "expr") && !type) {
            yyerror("only expr, ident and type parameters support constraints");
            valid = false;
        } else if (variadic_expr) {
            yyerror("expr... parameters do not support constraints");
            valid = false;
        } else {
            for (const struct macro_constraint_list *item = values; item;
                 item = item->next) {
                const ski::typecheck::TypeNode *node =
                    item->type
                        ? ski::typecheck::type_from_constraint(item->type)
                        : ski::typecheck::type_any();
                if (type) {
                    param.type_constraints.push_back(node);
                    continue;
                }
                if (node->kind == TYPE_UNION ||
                    node->kind == TYPE_INTERSECTION ||
                    node->kind == TYPE_REF ||
                    node->kind == TYPE_WEAK ||
                    !node->args.empty()) {
                    yyerror("macro %s constraints must be simple names",
                            ident ? "ident" : "expr");
                    valid = false;
                    break;
                }
                param.constraints.push_back(ski::typecheck::type_display(node));
            }
        }
    }
    if (!valid) {
        if (variadic)
            yyerror("only expr parameters support '...'");
        if (!known_fragment)
            yyerror("unknown macro fragment '%s'", fragment);
    } else {
        g_macro_params.push_back(param);
    }
    macro_constraints_free(values);
    std::free(name);
    std::free(fragment);
}

static void finish_macro_decl(struct ast *body) {
    user_macros_set_template_mode(false);
    if (g_macro_name) {
        user_macro_define(g_macro_name, g_macro_params, body,
                          g_macro_decl_line, g_macro_decl_column,
                          g_macro_is_postfix);
        std::free(g_macro_name);
        g_macro_name = NULL;
    } else {
        treefree(body);
    }
    g_macro_params.clear();
    g_macro_is_postfix = false;
}

thread_local std::vector<bool> g_call_block_defer_stack;

static void begin_macro_call_block(struct ast *callee) {
    push_func_location(g_token_line, g_token_column);
    ++g_include_function_depth;
    start_function();
    bool defer = user_macro_callee_is_defined(callee);
    g_call_block_defer_stack.push_back(defer);
    if (defer)
        user_macros_set_defer_block_calls(true);
}

static void end_macro_call_block() {
    bool defer = !g_call_block_defer_stack.empty() &&
                 g_call_block_defer_stack.back();
    if (!g_call_block_defer_stack.empty())
        g_call_block_defer_stack.pop_back();
    if (defer)
        user_macros_set_defer_block_calls(false);
}

static char *copy_text(const char *text);

/* A postfix callee token carries either a plain name or a dotted canonical
 * macro path.  Rebuild the path AST consumed by macro_path() before handing it
 * to the shared macro-call helpers. */
static struct ast *new_postfix_callee(char *name) {
    if (!name)
        return NULL;
    const std::string path(name);
    std::free(name);

    struct ast *callee = NULL;
    std::size_t begin = 0;
    for (;;) {
        const std::size_t dot = path.find('.', begin);
        const std::string part = path.substr(
            begin, dot == std::string::npos ? std::string::npos : dot - begin);
        if (!callee) {
            callee = newref(copy_text(part.c_str()));
        } else {
            callee = newast('j', callee, newstr(part.c_str()));
        }
        if (dot == std::string::npos)
            break;
        begin = dot + 1;
    }
    return callee;
}

/* A syntax error discards the whole statement, including any half-parsed
 * declaration.  Drop parser-side pending state so a corrected declaration can
 * be entered immediately afterwards. */
static void parser_abort_pending_construct() {
    user_macros_set_template_mode(false);
    user_macros_set_defer_block_calls(false);
    g_call_block_defer_stack.clear();
    if (g_macro_name) {
        std::free(g_macro_name);
        g_macro_name = NULL;
    }
    g_macro_params.clear();
    g_macro_is_postfix = false;
    func_yield_counts.clear();
    block_contexts.clear();
    g_include_function_depth = 0;
}

static std::string import_selection_key(bool is_macro, const char *name) {
    return std::string(is_macro ? "macro:" : "value:") + (name ? name : "");
}

static void validate_import_selections(const struct import_selection *list) {
    std::unordered_set<std::string> names;
    std::unordered_set<std::string> aliases;
    for (const struct import_selection *sel = list; sel; sel = sel->next) {
        const std::string name =
            import_selection_key(sel->is_macro, sel->name);
        if (!names.insert(name).second)
            yyerror("duplicate import name: %s", sel->name ? sel->name : "");
        const char *alias = sel->alias ? sel->alias : sel->name;
        const std::string binding = import_selection_key(sel->is_macro, alias);
        if (!aliases.insert(binding).second)
            yyerror("duplicate import alias: %s", alias ? alias : "");
    }
}

/* Macro calls are expanded in grammar actions, so macro bindings must be
 * installed while parsing, before later statements are reduced. */
static void bind_imported_macros(char *path,
                                 const struct import_selection *list,
                                 int line, int column) {
    if (!g_resolve_imported_macros)
        return;
    bool loaded = false;
    std::string key;
    for (const struct import_selection *sel = list; sel; sel = sel->next) {
        if (!sel->is_macro)
            continue;
        if (!loaded) {
            std::string error;
            const std::string base = package_current_import_base();
            if (!package_load_exported_macros(path, base.c_str(), &key,
                                              error)) {
                yyerror("macro import: %s", error.c_str());
                return;
            }
            loaded = true;
        }
        const char *alias = sel->alias ? sel->alias : sel->name;
        user_macro_import_exported(key.c_str(), sel->name, alias, line,
                                   column);
    }
}

/* Macro selections never become value/type bindings or bytecode. */
static struct import_selection *
filter_value_selections(struct import_selection *list) {
    struct import_selection *head = NULL;
    struct import_selection *tail = NULL;
    while (list) {
        struct import_selection *next = list->next;
        if (list->is_macro) {
            std::free(list->name);
            std::free(list->alias);
            std::free(list);
        } else {
            list->next = NULL;
            if (head)
                tail->next = list;
            else
                head = list;
            tail = list;
        }
        list = next;
    }
    return head;
}

static char *join_import_path(const char *left, const char *right) {
    size_t left_len = std::strlen(left);
    size_t right_len = std::strlen(right);
    char *path = (char *)std::malloc(left_len + right_len + 2);
    if (!path) {
        yyerror("out of space");
        std::exit(0);
    }
    std::memcpy(path, left, left_len);
    path[left_len] = '.';
    std::memcpy(path + left_len + 1, right, right_len + 1);
    return path;
}

static char *join_import_prefix(const char *prefix, char *path) {
    size_t prefix_len = std::strlen(prefix);
    size_t path_len = std::strlen(path);
    char *result = (char *)std::malloc(prefix_len + path_len + 1);
    if (!result) {
        yyerror("out of space");
        std::exit(0);
    }
    std::memcpy(result, prefix, prefix_len);
    std::memcpy(result + prefix_len, path, path_len + 1);
    std::free(path);
    return result;
}

static char *copy_text(const char *text) {
    size_t len = std::strlen(text) + 1;
    char *copy = (char *)std::malloc(len);
    if (!copy) {
        yyerror("out of space");
        std::exit(0);
    }
    std::memcpy(copy, text, len);
    return copy;
}

/*
 * `#each(x, xs) { ... }` is encoded as a deferred macro call whose callee is
 * the reserved `#each` placeholder.  The macro expander recognizes it and
 * repeats the body once per element of the `expr...` fragment `xs`, binding
 * the loop variable `x`.  It is a template-only form, not a real macro.
 */
static struct ast *new_each_macro(char *name, char *sequence,
                                  struct ast *block, int line, int column) {
    if (!user_macros_template_mode()) {
        yyerror("macro repetition is only valid inside a macro template");
        std::free(name);
        std::free(sequence);
        treefree(block);
        return newnullast();
    }
    const std::string callee_name =
        std::string(USER_MACRO_PARAM_PREFIX) + "each";
    struct ast *args = newast('L', newref(name),
                              newast('L', newref(sequence), NULL));
    return new_user_macro_call(NULL, newref(copy_text(callee_name.c_str())),
                               args, block, line, column, false);
}

static char *make_external_import_path(char *raw) {
    const std::string path = raw ? raw : "";
    if (!ski::modfile::is_valid_module_path(path)) {
        yyerror("invalid external module path '%s'", raw ? raw : "");
        std::free(raw);
        return copy_text("");
    }
    std::free(raw);
    return copy_text((std::string(SKI_EXTERNAL_IMPORT_PREFIX) + path).c_str());
}

static char *external_import_alias(const char *path) {
    const char *slash = std::strrchr(path, '/');
    const char *last = slash ? slash + 1 : path;
    if (!last || !*last)
        return NULL;
    std::string name;
    for (const char *p = last; *p; ++p) {
        unsigned char c = (unsigned char)*p;
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '_' || (!name.empty() && c >= '0' && c <= '9'))
            name.push_back((char)c);
        else
            name.push_back('_');
    }
    if (name.empty())
        name = "_";
    return copy_text(name.c_str());
}

/* Python-style slicing is lowered to a hidden builtin call so both the AST
 * interpreter and the bytecode VM share one implementation.  Omitted bounds
 * are passed as null values. */
static struct ast *newslice(struct ast *container, struct ast *start,
                            struct ast *stop, struct ast *step) {
    struct ast *args = newast('L', step ? step : newnullast(), NULL);
    args = newast('L', stop ? stop : newnullast(), args);
    args = newast('L', start ? start : newnullast(), args);
    args = newast('L', container, args);
    return newcall(newbuiltin(B_slice), args);
}

static struct ast *with_decorators(struct ast *method,
                                   struct ast *decorators) {
    if (method)
        ((struct struct_member *)method)->decorators = decorators;
    return method;
}

/* Inline struct methods are lowered to an immediately following implicit
 * `impl Type`.  This keeps struct metadata, bytecode serialization, and the
 * method runtime unchanged while letting fields and methods share one source
 * body.  A later explicit `impl Type` simply adds to the same method table. */
static struct ast *lower_struct_inline_methods(struct ast *decl) {
    struct struct_node *s = (struct struct_node *)decl;
    if (!s)
        return decl;

    struct struct_member *fields = NULL;
    struct struct_member *methods = NULL;
    for (struct struct_member *member = s->members; member;) {
        struct struct_member *next = member->next;
        member->next = NULL;
        if (member->nodetype == 'm')
            methods = (struct struct_member *)append_struct_member(
                (struct ast *)methods, (struct ast *)member);
        else
            fields = (struct struct_member *)append_struct_member(
                (struct ast *)fields, (struct ast *)member);
        member = next;
    }
    s->members = fields;
    if (!methods)
        return decl;

    struct ast *lowered = lower_impl_decorators(
        (struct impl_node *)newimpl(copy_text(s->name),
                                    copy_text(s->source), methods));
    return newast('L', decl, lowered);
}

/* -------------------------------------------------------------------------
 * extern lib bindings: build a manifest dict at parse time, then hand it to
 * the FFI builtin as a normal call expression.
 * ---------------------------------------------------------------------- */

struct val;

static struct ast *ffi_value_node(struct value_t *value) {
    struct val *a = (struct val *)ast_node_alloc(sizeof(struct val));
    if (!a) {
        yyerror("out of space");
        std::exit(0);
    }
    a->nodetype = 'V';
    a->line = 0;
    a->column = 0;
    a->val = value;
    return (struct ast *)a;
}

static struct value_t *ffi_dict_new() {
    return (struct value_t *)newdictval();
}

static struct value_t *ffi_dict_set(struct value_t *dict, const char *key,
                                    struct value_t *value) {
    dict_append_item((struct dict_value_t *)dict, newstrval(key), value);
    return dict;
}

static struct value_t *ffi_dict_value(const struct value_t *dict,
                                      const char *key) {
    if (!dict || dict->type != T_dict)
        return NULL;
    const struct dict_value_t *d = (const struct dict_value_t *)dict;
    for (const auto &entry : d->payload->items) {
        if (entry.first->type == T_string &&
            std::strcmp(((const struct string_value_t *)entry.first)->value,
                        key) == 0)
            return entry.second;
    }
    return NULL;
}

static const char *ffi_dict_string(const struct value_t *dict,
                                   const char *key) {
    struct value_t *value = ffi_dict_value(dict, key);
    if (!value || value->type != T_string)
        return NULL;
    return ((const struct string_value_t *)value)->value;
}

static struct ast *ffi_items_new() {
    return ffi_value_node((struct value_t *)newlistval());
}

static struct ast *ffi_list_append(struct ast *list_node,
                                   struct ast *item) {
    struct list_value_t *list =
        (struct list_value_t *)((struct val *)list_node)->val;
    list->payload->items.push_back(dupval(((struct val *)item)->val));
    return list_node;
}

static struct ast *ffi_params_new() {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "types", (struct value_t *)newlistval());
    ffi_dict_set(dict, "names", (struct value_t *)newlistval());
    return ffi_value_node(dict);
}

static struct value_t *ffi_params_list(struct ast *params, const char *key) {
    return ffi_dict_value(((struct val *)params)->val, key);
}

static void ffi_params_push(struct ast *params, struct value_t *type,
                            char *name) {
    struct value_t *types = ffi_params_list(params, "types");
    struct value_t *names = ffi_params_list(params, "names");
    ((struct list_value_t *)types)->payload->items.push_back(type);
    ((struct list_value_t *)names)->payload->items.push_back(
        newstrval(name ? name : ""));
    if (name)
        std::free(name);
}

static struct ast *ffi_param_one(struct ast *type, char *name) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "type", dupval(((struct val *)type)->val));
    ffi_dict_set(dict, "name", newstrval(name ? name : ""));
    if (name)
        std::free(name);
    treefree(type);
    return ffi_value_node(dict);
}

static void ffi_param_append(struct ast *params, struct ast *param) {
    struct value_t *dict = ((struct val *)param)->val;
    struct value_t *type = ffi_dict_value(dict, "type");
    struct value_t *name = ffi_dict_value(dict, "name");
    const char *text = (name && name->type == T_string)
                           ? ((struct string_value_t *)name)->value
                           : "";
    ffi_params_push(params, dupval(type), copy_text(text));
}

static struct ast *ffi_annotations_new() {
    return ffi_value_node((struct value_t *)newlistval());
}

static struct ast *ffi_annotation_node(char *kind, char *name,
                                       long long index, bool has_index) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "kind", newstrval(kind));
    if (has_index)
        ffi_dict_set(dict, "index", newintval(index));
    else
        ffi_dict_set(dict, "name", newstrval(name ? name : ""));
    std::free(kind);
    if (name)
        std::free(name);
    return ffi_value_node(dict);
}

static void ffi_annotation_append(struct ast *annotations,
                                  struct ast *annotation) {
    struct list_value_t *list =
        (struct list_value_t *)((struct val *)annotations)->val;
    list->payload->items.push_back(dupval(((struct val *)annotation)->val));
}

static struct ast *ffi_fields_new() {
    return ffi_value_node(ffi_dict_new());
}

static struct ast *ffi_type_pointer(struct ast *inner) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "kind", newstrval("pointer"));
    ffi_dict_set(dict, "to", dupval(((struct val *)inner)->val));
    treefree(inner);
    return ffi_value_node(dict);
}

static struct ast *ffi_type_array(struct ast *inner, long long count) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "kind", newstrval("array"));
    ffi_dict_set(dict, "element", dupval(((struct val *)inner)->val));
    ffi_dict_set(dict, "count", newintval(count));
    treefree(inner);
    return ffi_value_node(dict);
}

static struct value_t *ffi_struct_decl(struct ast *fields) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "kind", newstrval("struct"));
    ffi_dict_set(dict, "fields", dupval(((struct val *)fields)->val));
    treefree(fields);
    return dict;
}

static struct value_t *ffi_callback_decl(struct ast *params,
                                         struct ast *result) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "kind", newstrval("callback"));
    ffi_dict_set(dict, "result", dupval(((struct val *)result)->val));
    ffi_dict_set(dict, "args",
                 dupval(ffi_params_list(params, "types")));
    treefree(params);
    treefree(result);
    return dict;
}

static long long ffi_param_index(struct ast *params, const char *name) {
    struct value_t *names = ffi_params_list(params, "names");
    if (!names || names->type != T_list)
        return -1;
    struct list_value_t *list = (struct list_value_t *)names;
    for (size_t i = 0; i < list->payload->items.size(); ++i) {
        struct value_t *entry = list->payload->items[i];
        if (entry->type == T_string &&
            std::strcmp(((struct string_value_t *)entry)->value, name) == 0)
            return (long long)i;
    }
    return -1;
}

static struct value_t *ffi_function_decl(struct ast *params,
                                         struct ast *result,
                                         struct ast *annotations) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "result", dupval(((struct val *)result)->val));
    ffi_dict_set(dict, "args",
                 dupval(ffi_params_list(params, "types")));

    struct value_t *consumes = NULL;
    struct value_t *retains = NULL;
    if (annotations) {
        struct list_value_t *list =
            (struct list_value_t *)((struct val *)annotations)->val;
        for (struct value_t *annotation : list->payload->items) {
            const char *kind = ffi_dict_string(annotation, "kind");
            if (!kind)
                continue;
            if (std::strcmp(kind, "owns") == 0) {
                const char *free_name =
                    ffi_dict_string(annotation, "name");
                if (!free_name) {
                    yyerror("ffi binding: owns expects a free function name");
                    continue;
                }
                struct value_t *owned = ffi_dict_new();
                ffi_dict_set(owned, "free", newstrval(free_name));
                ffi_dict_set(dict, "returns_owned", owned);
                continue;
            }
            long long index = -1;
            struct value_t *index_value =
                ffi_dict_value(annotation, "index");
            if (index_value && index_value->type == T_int) {
                index = ((struct int_value_t *)index_value)->value;
            } else {
                const char *name = ffi_dict_string(annotation, "name");
                if (name)
                    index = ffi_param_index(params, name);
            }
            struct value_t *types = ffi_params_list(params, "types");
            size_t count =
                types && types->type == T_list
                    ? ((struct list_value_t *)types)->payload->items.size()
                    : 0;
            if (index < 0 || (size_t)index >= count) {
                yyerror("ffi binding: annotation refers to an unknown "
                        "parameter");
                continue;
            }
            if (std::strcmp(kind, "consumes") == 0) {
                if (!consumes)
                    consumes = (struct value_t *)newlistval();
                ((struct list_value_t *)consumes)
                    ->payload->items.push_back(newintval(index));
            } else if (std::strcmp(kind, "retains") == 0) {
                if (!retains)
                    retains = (struct value_t *)newlistval();
                ((struct list_value_t *)retains)
                    ->payload->items.push_back(newintval(index));
            } else {
                yyerror("ffi binding: unknown annotation");
            }
        }
    }
    if (consumes)
        ffi_dict_set(dict, "consumes", consumes);
    if (retains)
        ffi_dict_set(dict, "retains", retains);
    treefree(params);
    treefree(result);
    if (annotations)
        treefree(annotations);
    return dict;
}

static struct ast *ffi_item_node(const char *section, char *name,
                                 struct value_t *decl) {
    struct value_t *dict = ffi_dict_new();
    ffi_dict_set(dict, "section", newstrval(section));
    ffi_dict_set(dict, "name", newstrval(name));
    ffi_dict_set(dict, "decl", decl);
    std::free(name);
    return ffi_value_node(dict);
}

static struct value_t *ffi_build_manifest(const char *binding_name,
                                          struct ast *items_node) {
    struct list_value_t *items =
        (struct list_value_t *)((struct val *)items_node)->val;
    struct value_t *types = ffi_dict_new();
    struct value_t *functions = ffi_dict_new();
    struct value_t *constants = ffi_dict_new();
    for (struct value_t *item : items->payload->items) {
        const char *section = ffi_dict_string(item, "section");
        struct value_t *name = ffi_dict_value(item, "name");
        struct value_t *decl = ffi_dict_value(item, "decl");
        if (!section || !name || !decl)
            continue;
        if (std::strcmp(section, "type") == 0)
            dict_append_item((struct dict_value_t *)types, dupval(name),
                             dupval(decl));
        else if (std::strcmp(section, "function") == 0)
            dict_append_item((struct dict_value_t *)functions, dupval(name),
                             dupval(decl));
        else if (std::strcmp(section, "constant") == 0)
            dict_append_item((struct dict_value_t *)constants, dupval(name),
                             dupval(decl));
    }
    struct value_t *manifest = ffi_dict_new();
    ffi_dict_set(manifest, "ffi", newintval(1));
    ffi_dict_set(manifest, "library", newstrval(binding_name));
    ffi_dict_set(manifest, "types", types);
    ffi_dict_set(manifest, "functions", functions);
    ffi_dict_set(manifest, "constants", constants);
    return manifest;
}

static struct ast *ffi_binding_node(char *name, const char *path,
                                    struct value_t *manifest) {
    struct ast *args = newast(
        'L', ffi_value_node(newstrval(path)),
        newast('L', ffi_value_node(manifest), NULL));
    return newvar(name, newcall(newbuiltin(B_ffi_bind), args));
}

static struct value_t *ffi_empty_manifest(const char *binding_name) {
    struct value_t *manifest = ffi_dict_new();
    ffi_dict_set(manifest, "ffi", newintval(1));
    ffi_dict_set(manifest, "library", newstrval(binding_name));
    ffi_dict_set(manifest, "types", ffi_dict_new());
    ffi_dict_set(manifest, "functions", ffi_dict_new());
    ffi_dict_set(manifest, "constants", ffi_dict_new());
    return manifest;
}

static const char *builtin_field_name(int functype) {
    switch (functype) {
        case B_sqrt: return "sqrt";
        case B_exp: return "exp";
        case B_log: return "log";
        case B_abs: return "abs";
        case B_sin: return "sin";
        case B_cos: return "cos";
        case B_tan: return "tan";
        case B_asin: return "asin";
        case B_acos: return "acos";
        case B_atan: return "atan";
        case B_atan2: return "atan2";
        case B_pow: return "pow";
        case B_floor: return "floor";
        case B_ceil: return "ceil";
        case B_round: return "round";
        case B_trunc: return "trunc";
        case B_log2: return "log2";
        case B_log10: return "log10";
        case B_hypot: return "hypot";
        case B_min: return "min";
        case B_max: return "max";
        case B_len: return "length";
        case B_range: return "range";
        case B_print: return "print";
        case B_println: return "println";
        case B_console_write: return "write";
        case B_console_write_line: return "write_line";
        case B_console_read_line: return "read_line";
        case B_list: return "list";
        case B_dict: return "dict";
        case B_tuple: return "tuple";
        case B_pair: return "pair";
        case B_int: return "int";
        case B_float: return "float";
        case B_bool: return "bool";
        case B_str: return "str";
        case B_char: return "char";
        case B_byte: return "byte";
        case B_kind_of: return "kind_of";
        case B_type_name: return "type_name";
        case B_type_package: return "type_package";
        case B_type_module_name: return "type_module_name";
        case B_type_source: return "type_source";
        case B_format: return "format";
        case B_command: return "command";
        case B_command_status: return "command_status";
        case B_input: return "input";
        case B_split: return "split";
        case B_trim: return "trim";
        case B_find: return "find";
        case B_substr: return "substr";
        case B_bytes_from_string: return "bytes_from_string";
        case B_bytes_to_string: return "bytes_to_string";
        case B_bytes_len: return "bytes_len";
        case B_bytes_get: return "bytes_get";
        case B_bytes_slice: return "bytes_slice";
        case B_bytes_concat: return "bytes_concat";
        case B_bytes_hex: return "bytes_hex";
        case B_bytes_from_hex: return "bytes_from_hex";
        case B_bytes_to_int: return "bytes_to_int";
        case B_int_to_bytes: return "int_to_bytes";
        case B_bytes_byte_order: return "bytes_byte_order";
        case B_read_bytes: return "read_bytes";
        case B_write_bytes: return "write_bytes";
        case B_append_bytes: return "append_bytes";
        default: return NULL;
    }
}

static bool is_active_type_param(const char *name);

/* `#T` reaches the grammar as a NAME with an internal prefix so it can occupy
 * any existing type slot.  Keep the prefixed spelling on the constraint so
 * macro expansion can recognise and substitute it later. */
static bool macro_type_param_from_name(const char *name) {
    if (!name)
        return false;
    return std::strncmp(name, USER_MACRO_PARAM_PREFIX,
                        sizeof(USER_MACRO_PARAM_PREFIX) - 1) == 0;
}

static struct type_constraint *type_constraint_from_name(const char *name) {
    if (!name)
        return new_type_constraint(TYPE_INVALID);
    if (macro_type_param_from_name(name))
        return new_named_type_constraint(name, diag_current_source_name().c_str());
    if (is_active_type_param(name)) {
        struct type_constraint *type = new_named_type_constraint(
            name, diag_current_source_name().c_str());
        type->kind = TYPE_VAR;
        return type;
    }
    enum type_constraint_kind kind;
    if (type_constraint_kind_for_builtin_name(name, kind))
        return new_type_constraint(kind);
    return new_named_type_constraint(name,
                                     diag_current_source_name().c_str());
}

static struct type_constraint *type_constraint_from_builtin(int functype);

/* `func m(...) -> Type;` uses an expression-shaped type annotation. */
static struct type_constraint *type_constraint_from_return_exp(struct ast *exp) {
    if (!exp)
        return NULL;
    if (exp->nodetype == 'N')
        return type_constraint_from_name(((struct symref *)exp)->name);
    if (exp->nodetype == 'V') {
        const struct val *literal = (const struct val *)exp;
        if (literal->val && literal->val->type == T_builtin)
            return type_constraint_from_builtin(
                ((struct builtin_value_t *)literal->val)->functype);
    }
    return NULL;
}

static int destructure_param_id = 0;
static int pattern_for_id = 0;

static struct ast *build_pattern_forin(struct ast *pattern,
                                       struct ast *iterable,
                                       struct ast *body) {
    char hidden[32];
    std::snprintf(hidden, sizeof(hidden), "#forpat%d", ++pattern_for_id);
    struct ast *destructure = newdestructure(
        pattern, newref(copy_text(hidden)), false);
    struct ast *scope = newscope(newast('L', destructure, body));
    return newforin(copy_text(hidden), NULL, iterable, scope);
}

static int py_assign_id = 0;

static int tuple_arity(struct ast *tuple) {
    struct list_node *it = (struct list_node *)tuple;
    int arity = it->value ? 1 : 0;
    while (it->next) {
        arity++;
        it = (struct list_node *)it->next;
    }
    return arity;
}

/*
 * Python-style tuple assignment statement:
 *
 *     a, b = b, a + b;
 *
 * `names` is the pattern-name chain for the targets (all plain names), `rhs`
 * is either a single expression or a tuple literal built by the parser.
 * Lower to a hidden destructuring declaration followed by one assignment per
 * target, so simultaneous semantics come for free: the right side is fully
 * evaluated and destructured before any target is written.
 */
static struct ast *build_py_assign(struct ast *names, struct ast *rhs,
                                   int line, int column) {
    int count = 0;
    for (struct ast *p = names; p; p = ((struct pattern_node *)p)->next)
        count++;
    if (!rhs || count < 2) {
        diag_set_location(line, column);
        yyerror("tuple assignment needs at least two targets");
        return NULL;
    }
    /* A multi-value right side is a tuple literal, so arity mismatches are
     * visible at parse time.  A single expression is checked at runtime by
     * the destructuring declaration. */
    if (rhs->nodetype == NODE_TUPLE && tuple_arity(rhs) != count) {
        diag_set_location(line, column);
        yyerror("syntax error tuple assignment expects %d values, got %d",
                count, tuple_arity(rhs));
        return NULL;
    }
    int id = ++py_assign_id;
    char value_name[48];
    std::snprintf(value_name, sizeof(value_name), "#tup%d", id);
    struct ast *bind_value = newvar(copy_text(value_name), rhs);
    struct ast *pattern = NULL;
    std::vector<struct ast *> stores;
    int i = 0;
    for (struct ast *p = names; p; p = ((struct pattern_node *)p)->next, ++i) {
        char hidden[48];
        std::snprintf(hidden, sizeof(hidden), "#tup%d_%d", id, i);
        const char *target = ((struct pattern_node *)p)->name;
        pattern = append_patternitem(pattern,
                                     newpatternname(copy_text(hidden)));
        if (target)
            stores.push_back(newasgn(newref(copy_text(target)),
                                     newref(copy_text(hidden))));
    }
    /* The statement's value is the right side, like a plain assignment. */
    struct ast *body = newref(copy_text(value_name));
    for (size_t k = stores.size(); k-- > 0;)
        body = newast('L', stores[k], body);
    struct ast *head = newdestructure(newpatterntuple(pattern),
                                      newref(copy_text(value_name)), false);
    body = newast('L', head, body);
    body = newast('L', bind_value, body);
    return newscope(body);
}

/*
 * Statement-level comma list: either a Python-style destructuring assignment
 * (`a, b = b, a`, with plain-name targets) or a bare tuple expression
 * (`x, x + 1`, including tuple block values).  The parser cannot decide
 * between the two after the first `name ,` because assignments are ordinary
 * expressions too, so both are parsed as an expression list and a leading
 * all-name prefix followed by `=` is converted back into a py-assign here.
 */
static struct ast *bare_tuple_or_assign(struct ast *first, struct ast *tail,
                                        int line, int column) {
    if (first && first->nodetype == 'N' && tail) {
        std::vector<struct ast *> prefix;
        struct list_node *it = (struct list_node *)tail;
        struct list_node *assign_node = NULL;
        struct symasgn *assign = NULL;
        bool bad_target = false;
        while (it) {
            struct ast *item = it->value;
            if (item && item->nodetype == '=') {
                struct symasgn *asgn = (struct symasgn *)item;
                if (asgn->target && asgn->target->nodetype == 'N') {
                    assign_node = it;
                    assign = asgn;
                } else {
                    bad_target = true;
                }
                break;
            }
            if (item && item->nodetype == 'N') {
                prefix.push_back(item);
                it = (struct list_node *)it->next;
                continue;
            }
            break;
        }
        if (assign) {
            std::string first_name = ((struct symref *)first)->name
                                         ? ((struct symref *)first)->name
                                         : "";
            std::string target_name =
                ((struct symref *)assign->target)->name
                    ? ((struct symref *)assign->target)->name
                    : "";
            struct ast *pattern = append_patternitem(
                newpatternname(copy_text(first_name.c_str())), NULL);
            for (struct ast *ref : prefix) {
                const char *name = ((struct symref *)ref)->name;
                pattern = append_patternitem(
                    pattern, newpatternname(copy_text(name ? name : "")));
            }
            pattern = append_patternitem(
                pattern, newpatternname(copy_text(target_name.c_str())));

            struct ast *rhs = assign->v;
            assign->v = NULL;
            struct list_node *rest = (struct list_node *)assign_node->next;
            assign_node->next = NULL;
            if (rest)
                rhs = newtuple(rhs, (struct ast *)rest);

            treefree(first);
            for (struct ast *ref : prefix)
                treefree(ref);
            struct list_node *walk = (struct list_node *)tail;
            while (walk) {
                struct list_node *next = (struct list_node *)walk->next;
                walk->value = NULL;
                walk->next = NULL;
                bool stop = walk == assign_node;
                treefree((struct ast *)walk);
                if (stop)
                    break;
                walk = next;
            }
            treefree(assign->target);
            assign->target = NULL;
            treefree((struct ast *)assign);
            return build_py_assign(pattern, rhs, line, column);
        }
        if (bad_target) {
            diag_set_location(line, column);
            yyerror("syntax error: tuple assignment targets must be names");
            treefree(first);
            treefree(tail);
            return NULL;
        }
    }
    if (first && (first->nodetype == '=' || first->nodetype == 'a')) {
        diag_set_location(line, column);
        yyerror("syntax error ',' after assignment creates a tuple; "
                "write x = (a, b) or separate statements");
        treefree(first);
        treefree(tail);
        return NULL;
    }
    return newtuple(first, tail);
}

/*
 * `let x = 1, 2;` packs a tuple.  Reject the C-style `let x = 1, y = 2;`
 * instead of silently reading it as a tuple whose second element assigns y.
 */
static struct ast *pack_tuple_var(char *name, struct ast *first,
                                  struct ast *tail, bool is_const,
                                  struct type_constraint *type,
                                  int line, int column) {
    (void)is_const;
    (void)type;
    for (struct ast *it = tail; it; it = ((struct list_node *)it)->next) {
        struct ast *item = ((struct list_node *)it)->value;
        if (item && (item->nodetype == '=' || item->nodetype == 'a')) {
            diag_set_location(line, column);
            yyerror("syntax error ',' creates a tuple, not another "
                    "variable; write separate let statements");
            treefree(newtuple(first, tail));
            std::free(name);
            return NULL;
        }
    }
    /*
     * A bare comma list must mirror the target count, like tuple
     * assignment: a single target needs explicit parentheses to pack.
     */
    int values = 1;
    for (struct ast *it = tail; it; it = ((struct list_node *)it)->next)
        ++values;
    diag_set_location(line, column);
    yyerror("tuple declaration has 1 target and %d values; "
            "write %s = (a, b);", values, name);
    treefree(newtuple(first, tail));
    std::free(name);
    return NULL;
}

static struct symlist *new_destructure_param(struct ast *pattern) {
    char name[32];
    std::snprintf(name, sizeof(name), "#%d", ++destructure_param_id);
    struct symbol *symbol = newsym(name);
    struct symlist *params = newsymlist(symbol, NULL, NULL);
    set_symlist_pattern_ast(params, pattern);
    return params;
}

struct placeholder_info {
    bool is_placeholder = false;
    bool invalid = false;
    bool numbered = false;
    int index = 0;
    const char *text = nullptr;
};

static placeholder_info placeholder_of(const struct ast *arg) {
    placeholder_info info;
    if (!arg || arg->nodetype != 'N')
        return info;
    const char *name = ((const struct symref *)arg)->name;
    if (!name || name[0] != '$')
        return info;
    info.is_placeholder = true;
    info.text = name;
    if (name[1] == '\0')
        return info;
    if (name[1] >= '1' && name[1] <= '9' && name[2] == '\0') {
        info.numbered = true;
        info.index = name[1] - '0';
        return info;
    }
    info.invalid = true;
    return info;
}

static struct ast *replace_single_placeholder(
    struct ast *arg, const std::vector<std::string> &names,
    size_t &auto_index, bool numbered) {
    placeholder_info info = placeholder_of(arg);
    if (!info.is_placeholder)
        return arg;
    treefree(arg);
    const std::size_t target =
        numbered ? (std::size_t)(info.index - 1) : auto_index++;
    return newref(copy_text(names[target].c_str()));
}

static struct ast *replace_placeholder_args(
    struct ast *args, const std::vector<std::string> &names,
    size_t &auto_index, bool numbered) {
    if (!args)
        return NULL;
    if (args->nodetype == 'L') {
        struct list_node *node = (struct list_node *)args;
        node->value = replace_single_placeholder(
            node->value, names, auto_index, numbered);
        node->next = replace_placeholder_args(node->next, names, auto_index,
                                              numbered);
        return args;
    }
    return replace_single_placeholder(args, names, auto_index, numbered);
}

static struct ast *new_call_with_placeholders(
    struct ast *callee, struct ast *args) {
    bool saw_auto = false;
    bool saw_numbered = false;
    bool used[10] = {false};
    int auto_count = 0;
    int max_index = 0;
    const char *invalid_text = nullptr;

    for (struct ast *item = args; item;) {
        struct ast *arg = nullptr;
        if (item->nodetype == 'L') {
            struct list_node *node = (struct list_node *)item;
            arg = node->value;
            item = node->next;
        } else {
            arg = item;
            item = nullptr;
        }
        placeholder_info info = placeholder_of(arg);
        if (!info.is_placeholder)
            continue;
        if (info.invalid) {
            invalid_text = info.text;
            break;
        }
        if (info.numbered) {
            saw_numbered = true;
            used[info.index] = true;
            if (info.index > max_index)
                max_index = info.index;
        } else {
            saw_auto = true;
            ++auto_count;
        }
    }

    if (invalid_text) {
        yyerror("syntax error invalid placeholder %s; use $ or $1-$9",
                invalid_text);
        treefree(callee);
        treefree(args);
        return NULL;
    }
    if (saw_auto && saw_numbered) {
        yyerror("syntax error cannot mix bare $ and numbered $1-$9 "
                "placeholders in one call");
        treefree(callee);
        treefree(args);
        return NULL;
    }
    if (!saw_auto && !saw_numbered)
        return newcall(callee, args);

    if (saw_numbered) {
        for (int i = 1; i <= max_index; ++i) {
            if (!used[i]) {
                yyerror("syntax error placeholder indices must be contiguous "
                        "from 1; missing $%d", i);
                treefree(callee);
                treefree(args);
                return NULL;
            }
        }
    }

    const int arity = saw_auto ? auto_count : max_index;
    std::vector<std::string> names;
    names.reserve((std::size_t)arity);
    for (int i = 0; i < arity; ++i) {
        char name[32];
        std::snprintf(name, sizeof(name), "#%d", ++destructure_param_id);
        names.emplace_back(name);
    }

    std::size_t auto_index = 0;
    args = replace_placeholder_args(args, names, auto_index, saw_numbered);

    std::vector<struct symlist *> params;
    params.reserve((std::size_t)arity);
    for (const std::string &name : names)
        params.push_back(newsymlist(newsym(name.c_str()), NULL, NULL));
    for (std::size_t i = 0; i + 1 < params.size(); ++i)
        params[i]->next = params[i + 1];

    return newfunc(NULL, params.empty() ? NULL : params[0],
                   newret(newcall(callee, args)), false, false);
}

static struct type_constraint *type_constraint_from_builtin(int functype) {
    switch (functype) {
        case B_int: return new_type_constraint(TYPE_INT);
        case B_float: return new_type_constraint(TYPE_FLOAT);
        case B_bool: return new_type_constraint(TYPE_BOOL);
        case B_str: return new_type_constraint(TYPE_STRING);
        case B_char: return new_type_constraint(TYPE_CHAR);
        case B_byte: return new_type_constraint(TYPE_BYTE);
        case B_list: return new_type_constraint(TYPE_LIST);
        case B_dict: return new_type_constraint(TYPE_DICT);
        case B_tuple: return new_type_constraint(TYPE_TUPLE);
        case B_pair: return new_type_constraint(TYPE_PAIR);
        default: {
            const char *name = builtin_field_name(functype);
            yyerror("unknown type name %s", name ? name : "builtin");
            return new_type_constraint(TYPE_INVALID);
        }
    }
}

static struct type_constraint *make_generic_type(struct type_constraint *base,
                                                 struct type_constraint *arg1,
                                                 struct type_constraint *arg2) {
    if (base && base->kind == TYPE_NAMED) {
        std::vector<struct type_constraint *> args;
        if (arg1)
            args.push_back(arg1);
        if (arg2)
            args.push_back(arg2);
        return ski::typecheck::type_apply_named_generic(base, args);
    }
    return ski::typecheck::type_apply_generic(base, arg1, arg2);
}

static struct type_constraint *make_nullable_type(
    struct type_constraint *base) {
    return ski::typecheck::type_apply_nullable(base);
}

static struct type_constraint *make_ref_type(struct type_constraint *inner) {
    return ski::typecheck::type_apply_prefix(TYPE_REF, inner);
}

static struct type_constraint *make_weak_type(struct type_constraint *inner) {
    return ski::typecheck::type_apply_prefix(TYPE_WEAK, inner);
}

struct parsed_type_list {
    struct type_constraint *type;
    struct parsed_type_list *next;
};

static struct parsed_type_list *new_type_list(struct type_constraint *type,
                                               struct parsed_type_list *next) {
    struct parsed_type_list *node =
        (struct parsed_type_list *)std::malloc(
            sizeof(struct parsed_type_list));
    if (!node) {
        yyerror("out of space");
        std::exit(0);
    }
    node->type = type;
    node->next = next;
    return node;
}

static void free_type_list(struct parsed_type_list *list) {
    while (list) {
        struct parsed_type_list *next = list->next;
        free_type_constraint(list->type);
        std::free(list);
        list = next;
    }
}

/* Parentheses group a single type; `(A, B)` is only valid as a function
 * parameter list when followed by `->`. */
static struct type_constraint *make_grouped_type(
    struct parsed_type_list *list) {
    if (!list || list->next) {
        yyerror("expected a single type inside parentheses");
        free_type_list(list);
        return new_type_constraint(TYPE_INVALID);
    }
    struct type_constraint *type = list->type;
    std::free(list);
    return type;
}

static struct type_constraint *make_generic_type_list(
    struct type_constraint *base, struct parsed_type_list *list) {
    std::vector<struct type_constraint *> args;
    for (struct parsed_type_list *item = list; item; item = item->next)
        args.push_back(item->type);
    struct type_constraint *type =
        base && base->kind == TYPE_NAMED
            ? ski::typecheck::type_apply_named_generic(base, args)
            : ski::typecheck::type_apply_generic_list(base, args);
    /* type_apply_generic_list takes ownership of the constraint nodes. */
    while (list) {
        struct parsed_type_list *next = list->next;
        std::free(list);
        list = next;
    }
    return type;
}

static struct ast *append_tuple_explist(struct ast *chain,
                                        struct ast *items) {
    if (!items)
        return chain;
    if (items->nodetype == 'L') {
        chain = append_tuple_explist(chain, items->l);
        chain = append_tuple_explist(chain, items->r);
        ast_node_free(items);
        return chain;
    }
    struct ast *node = newlist(items, NULL);
    if (!chain)
        return node;
    struct list_node *tail = (struct list_node *)chain;
    while (tail->next)
        tail = (struct list_node *)tail->next;
    tail->next = node;
    return chain;
}

static struct ast *make_single_lambda(struct ast *param, struct ast *body) {
    if (!param || param->nodetype != 'N') {
        yyerror("lambda parameter must be a name");
        treefree(param);
        treefree(body);
        return newnullast();
    }
    const char *name = ((struct symref *)param)->name;
    struct symlist *params =
        newsymlist(newsym(name ? name : ""), NULL, NULL);
    treefree(param);
    return newfunc(NULL, params, newret(body), false,
                   finish_function());
}

static struct ast *make_tuple_lambda(struct ast *tuple, struct ast *body) {
    struct symlist *head = NULL;
    struct symlist *tail = NULL;
    for (struct list_node *item = (struct list_node *)tuple; item;
         item = (struct list_node *)item->next) {
        if (!item->value || item->value->nodetype != 'N') {
            yyerror("lambda parameter must be a name");
            treefree(tuple);
            treefree(body);
            return newnullast();
        }
        const char *name = ((struct symref *)item->value)->name;
        struct symlist *param =
            newsymlist(newsym(name ? name : ""), NULL, NULL);
        if (tail)
            tail->next = param;
        else
            head = param;
        tail = param;
    }
    treefree(tuple);
    return newfunc(NULL, head, newret(body), false,
                   finish_function());
}

static struct type_constraint *make_function_type(
    struct parsed_type_list *params, struct type_constraint *result) {
    std::vector<struct type_constraint *> types;
    for (struct parsed_type_list *item = params; item; item = item->next)
        types.push_back(item->type);
    struct type_constraint *type =
        ski::typecheck::type_apply_function(types, result);
    /* type_apply_function takes ownership of the constraint nodes. */
    while (params) {
        struct parsed_type_list *next = params->next;
        std::free(params);
        params = next;
    }
    return type;
}

static struct type_constraint *runtime_type_or_error(
    struct type_constraint *type, const char *where) {
    const char *message = NULL;
    char buffer[128];
    if (ski::typecheck::type_constraint_is_function_type(type)) {
        std::snprintf(buffer, sizeof(buffer),
                      "function type signatures are not allowed in %s",
                      where);
        message = buffer;
    }
    if (message) {
        diag_report(g_token_line, g_token_column, "type error", message);
        g_statement_invalid = true;
    }
    return type;
}

static std::unordered_set<std::string> g_generic_decl_names;
static std::unordered_set<std::string> g_generic_function_names;
static std::vector<std::unordered_set<std::string>> g_generic_type_scopes;

static void push_generic_scope() {
    g_generic_type_scopes.emplace_back();
}

static void note_generic_param_name(const char *name) {
    if (!name || !*name || g_generic_type_scopes.empty())
        return;
    g_generic_type_scopes.back().insert(name);
}

static void pop_generic_scope() {
    if (!g_generic_type_scopes.empty())
        g_generic_type_scopes.pop_back();
}

static bool is_active_type_param(const char *name) {
    if (!name)
        return false;
    for (auto it = g_generic_type_scopes.rbegin();
         it != g_generic_type_scopes.rend(); ++it) {
        if (it->count(name) != 0)
            return true;
    }
    return false;
}

static void note_generic_decl(struct ast *decl) {
    if (!decl)
        return;
    const char *name = NULL;
    bool generic = false;
    switch (decl->nodetype) {
        case 'Y': {
            struct struct_node *node = (struct struct_node *)decl;
            name = node->name;
            generic = node->generic_params != NULL;
            break;
        }
        case NODE_ENUM_DECL: {
            struct enum_node *node = (struct enum_node *)decl;
            name = node->name;
            generic = node->generic_params != NULL;
            break;
        }
        case 't': {
            struct protocol_node *node = (struct protocol_node *)decl;
            name = node->name;
            generic = node->generic_params != NULL;
            break;
        }
        case 'Z': {
            struct funcdef *node = (struct funcdef *)decl;
            name = node->name;
            generic = node->generic_params != NULL;
            if (generic && name && *name)
                g_generic_function_names.insert(name);
            break;
        }
        default:
            return;
    }
    if (generic && name && *name)
        g_generic_decl_names.insert(name);
}

static struct ast *bracket_args_list(struct ast *args) {
    if (!args)
        return NULL;
    if (args->nodetype == 'L')
        return newlist(args->l, bracket_args_list(args->r));
    return newlist(args, NULL);
}

static bool is_known_generic_name(struct ast *expr) {
    if (!expr || expr->nodetype != 'N')
        return false;
    const struct symref *ref = (const struct symref *)expr;
    return ref->name && g_generic_decl_names.count(ref->name) != 0;
}

static bool is_known_generic_function(struct ast *expr) {
    if (!expr || expr->nodetype != 'N')
        return false;
    const struct symref *ref = (const struct symref *)expr;
    return ref->name && g_generic_function_names.count(ref->name) != 0;
}

/* Parse explicit type arguments once, while the source span is still live,
 * and let the AST own the resulting constraints.  Typechecking must never go
 * back to the original source text: macro expansion clones AST nodes, and the
 * clone's source span need not correspond to the generated syntax. */
static struct generic_type_arg *capture_generic_type_args(
    int start_line, int start_column, int end_line, int end_column,
    char **error_out) {
    std::string text = diag_source_text(
        start_line, start_column + 1, end_line, end_column);
    std::vector<struct type_constraint *> constraints;
    std::string error;

    /* Keep any diagnostics emitted while building the constraints anchored to
     * the opening bracket, matching the old typecheck-time reports. */
    int saved_line = g_token_line;
    int saved_column = g_token_column;
    g_token_line = start_line;
    g_token_column = start_column;
    ski::typecheck::parse_type_list_text(
        text, diag_current_source_name().c_str(), constraints, error, true);
    g_token_line = saved_line;
    g_token_column = saved_column;

    struct generic_type_arg *args = NULL;
    for (struct type_constraint *constraint : constraints)
        args = append_generictypearg(args, newgenerictypearg(constraint));
    *error_out = error.empty() ? NULL : copy_text(error.c_str());
    return args;
}

static struct ast *new_index_with_generic_args(
    struct ast *container, struct ast *index, int start_line,
    int start_column, int end_line, int end_column, bool generic_candidate,
    bool generic_function_value) {
    struct ast *result =
        newindex(container, index, start_line, start_column, end_line,
                 end_column, generic_candidate, generic_function_value);
    struct index_node *node = (struct index_node *)result;
    if (generic_candidate || generic_function_value)
        node->type_args = capture_generic_type_args(
            start_line, start_column, end_line, end_column,
            &node->type_args_error);
    return result;
}

static void attach_struct_lit_generic_args(
    struct ast *lit, int start_line, int start_column, int end_line,
    int end_column) {
    struct struct_lit_node *node = (struct struct_lit_node *)lit;
    node->has_type_args = true;
    node->type_args_span = {start_line, start_column, end_line, end_column};
    node->type_args = capture_generic_type_args(
        start_line, start_column, end_line, end_column,
        &node->type_args_error);
}

/*
 * `Option[int].None` is parsed as member access, but when the receiver is a
 * generic type application it is really an enum variant with no fields.
 * The decision is made here so ordinary `xs[0].field` stays member access.
 */
/* Shared by `launch e` and `await e`.  `on error` binds tighter than these
 * prefixes, so the inner call is marked while the handler stays outside. */
static struct ast *new_launch_expr(struct ast *value) {
    struct ast *target = value;
    if (target && target->nodetype == 'o' &&
        ((struct on_error_node *)target)->call)
        target = ((struct on_error_node *)target)->call;
    if (!target || target->nodetype != 'C') {
        yyerror("launch expects a call expression");
        treefree(value);
        return NULL;
    }
    if (((struct ufncall *)target)->wait_sugar) {
        diag_set_location(target->line, target->column);
        yyerror("launch cannot be applied to a wait expression; "
                "use wait (launch f()) or (launch f()).wait()");
        treefree(value);
        return NULL;
    }
    ((struct ufncall *)target)->launch = 1;
    return value;
}

/* A postfix chain such as `f().field` is still launched from its call, but the
 * whole chain must finish inside the fiber before `await` waits for it. */
static bool postfix_chain_has_call(struct ast *node) {
    while (node && (node->nodetype == 'j' || node->nodetype == 'G'))
        node = node->l;
    return node && node->nodetype == 'C';
}

static struct ast *new_await_expr(struct ast *value) {
    struct ast *target = value;
    if (target && target->nodetype == 'o' &&
        ((struct on_error_node *)target)->call)
        target = ((struct on_error_node *)target)->call;

    if (!postfix_chain_has_call(target)) {
        struct ast *invalid = new_launch_expr(value);
        return invalid ? new_wait_call(invalid) : NULL;
    }

    if (target && target->nodetype != 'C') {
        push_func_location(target->line, target->column);
        start_function();
        struct ast *body = newfunc(NULL, NULL, newret(target), false,
                                   finish_function());
        struct ast *call = newcall(body, NULL);
        if (target == value)
            value = call;
        else
            ((struct on_error_node *)value)->call = call;
    }

    struct ast *launched = new_launch_expr(value);
    return launched ? new_wait_call(launched) : NULL;
}

static struct ast *new_member_or_enum_literal(struct ast *base, char *field) {
    if (base && base->nodetype == 'G') {
        struct index_node *index = (struct index_node *)base;
        if (index->generic_candidate && index->l &&
            index->l->nodetype == 'N') {
            const char *name = ((struct symref *)index->l)->name;
            struct ast *lit = newenumlit(
                copy_text(name ? name : ""),
                copy_text(diag_current_source_name().c_str()), field, NULL,
                NULL);
            struct enum_lit_node *node = (struct enum_lit_node *)lit;
            node->has_type_args = true;
            node->type_args_span = index->span;
            node->type_args = index->type_args;
            node->type_args_error = index->type_args_error;
            index->type_args = NULL;
            index->type_args_error = NULL;
            treefree(base);
            return lit;
        }
    }
    struct ast *member = newast('j', base, newstr(field));
    free(field);
    return member;
}

/* Flatten a pure name/member chain such as aa.bb.T into "aa.bb.T".  This is
 * only true for literal field names; dynamic access and calls stop the chain. */
static bool flatten_name_path(const struct ast *node, std::string &path) {
    if (!node)
        return false;
    if (node->nodetype == 'N') {
        const char *name = ((const struct symref *)node)->name;
        if (!name || !*name)
            return false;
        path = name;
        return true;
    }
    if (node->nodetype != 'j')
        return false;
    const struct ast *right = node->r;
    if (!right || right->nodetype != 'V')
        return false;
    const struct value_t *value = ((const struct val *)right)->val;
    if (!value || value->type != T_string)
        return false;
    std::string left;
    if (!flatten_name_path(node->l, left))
        return false;
    path = left + "." + ((const struct string_value_t *)value)->value;
    return true;
}

static struct ast *new_qualified_structlit(const std::string &path,
                                           struct struct_init *fields,
                                           bool is_ref = false) {
    struct ast *lit = newstructlit(
        copy_text(path.c_str()),
        copy_text(diag_current_source_name().c_str()), NULL, fields, is_ref);
    ((struct struct_lit_node *)lit)->qualified = true;
    return lit;
}
%}

%locations
%define parse.error custom
%define parse.lac full

%union {
    struct ast *a;
    struct symlist *sl;
    struct type_constraint *type;
    struct parsed_type_list *tl;
    struct pattern_field *pf;
    double d;
    long long i;
    int fn;
    char *str;
    struct import_selection *sel;
    struct macro_constraint_list *constraints;
}

%define api.token.prefix {SKI_TOK_}

%token <d> FLOAT "float"
%token <i> INT "integer"
%token <str> NAME "identifier"
%token <fn> BUILTIN "built-in function"
%token <str> XSTRING "string"
%token <i> CHAR "character"
%token EOL "end of line"
%token IF "if" ELSE "else" WHILE "while" DO "do" FOR "for" FUNC "func" LET "let" CONST "const"
%token POW "**"
%token POW_ASSIGN "**="
%token YIELD "yield" DEFER "defer"
%token LAUNCH "launch"
%token AWAIT "await"
%token STRUCT "struct" IMPL "impl" PROTOCOL "proto" ENUM "enum"
%token MACRO "macro"
%token POSTFIX_KW "postfix"
%token TYPE_ARG_MARK "macro type argument"
%token TYPE_ARG_LPAREN "macro type argument ("
%token REF "ref" WEAK "weak" QUESTION_DOT "?."
%token EXTERN "extern"
%token SWITCH "switch" CASE "case" DEFAULT "default" ARROW "=>"
%token MATCH "match"
%token RETURN "return" BREAK "break" CONTINUE "continue"
%token ON "on" ERROR "error"
%token IS "is" GOTO "goto"
%token <str> LABEL "label"
%token COLONCOLON "::"
%token MACRO_BANG "macro invocation bang"
%token MACRO_EACH "macro repetition"
%token <str> POSTFIX_MACRO_NAME "postfix macro callee"
%token <str> MACRO_ARG_EXPAND "macro argument expansion"
%token <str> MACRO_BLOCK_STMT "macro block fragment statement"
%token PLUS_ASSIGN "+=" MINUS_ASSIGN "-=" MUL_ASSIGN "*=" DIV_ASSIGN "/="
%token MOD_ASSIGN "%=" AND_ASSIGN "&=" OR_ASSIGN "|=" XOR_ASSIGN "^="
%token SHL_ASSIGN "<<=" SHR_ASSIGN ">>=" USHR_ASSIGN ">>>="
%token NULLVAL "null" TRUE "true" FALSE "false"
%token IMPORT "import" PACKAGE "package" AS "as"
%token INCLUDE "include"%token LOGAND "&&" LOGOR "||" SHL "<<" SHR ">>" USHR ">>>"
%token INC "++" DEC "--"
%token ELLIPSIS "..."
%token DOTDOT ".."
%token PIPE "|>"
%token <str> PLACEHOLDER "$"
%token RARROW "->"
%token EMPTY_DICT_CLOSE "empty dictionary"
%token EMPTY_BLOCK_CLOSE "empty block"
%token BODY_LBRACE "body"
%token HEADER_LPAREN "header ("
%token DO_WHILE_LPAREN "do while ("

%right ARROW RARROW
%right '=' PLUS_ASSIGN MINUS_ASSIGN MUL_ASSIGN DIV_ASSIGN MOD_ASSIGN
%right AND_ASSIGN OR_ASSIGN XOR_ASSIGN SHL_ASSIGN SHR_ASSIGN USHR_ASSIGN POW_ASSIGN
%right '?'
%right IF
%left LOGOR
%left LOGAND
%left '|'
%precedence AS
%left '^'
%left '&'
%nonassoc <fn> CMP
%precedence IS
%left SHL SHR USHR
%left '+' '-'
%left '*' '/' '%'
%left PIPE
%precedence UMINUS NOT BITNOT
%right POW
%right INC DEC
%precedence PRIMARY
%precedence POSTFIX_MACRO_NAME
%precedence '['
%precedence '.' QUESTION_DOT
%precedence '('
%precedence ON
%precedence NOELSE
%precedence ELSE
%precedence MACRO_BANG

%type <a> exp value stmt list scope non_empty_scope do_block lambda_block explist arg macro_explist macro_arg postfix_callee top_expression top_statement line valuelist pairlist
%type <a> slice_bound
%type <str> on_error_name
%type <a> forinit forcond forend for_pattern_names for_pattern_names_3
%type <a> switch_body switch_cases switch_case case_values
%type <a> match_arms match_arm pattern pattern_list pattern_items tuple_pattern_items value_pattern match_values
%type <a> tuple_body
%type <a> py_assign_rhs py_assign_tail
%type <pf> pattern_fields pattern_field_items pattern_field
%type <a> let_pattern
%type <str> pattern_path
%type <a> struct_decl impl_decl protocol_decl struct_members struct_member
%type <a> enum_decl enum_variants enum_variant variant_fields variant_field
%type <a> generic_params generic_param_list generic_param
%type <str> generic_param_name
%type <a> generic_constraint generic_constraint_and generic_constraint_or
%type <a> func_decl macro_decl
%type <a> impl_methods protocol_methods protocol_method method_decl method_member
%type <a> decorators decorator decorator_expr
%type <a> struct_fields struct_field
%type <sl> param symlist method_param method_symlist
%type <type> type type_and type_no_union type_atom type_name func_ret_opt
%type <tl> type_list
%type <str> importref importpath fieldname
%type <sel> import_names import_name
%type <constraints> macro_constraints
%type <type> macro_constraint_value
%type <a> ffi_items ffi_item ffi_fields ffi_params ffi_param_list ffi_param ffi_type ffi_const_value ffi_annotations ffi_annotation_list ffi_annotation

%destructor { treefree($$); } <a>
%destructor { free($$); } <str>
%destructor { symlistfree_full($$); } <sl>
%destructor { free_type_constraint($$); } <type>
%destructor { free_type_list($$); } <tl>
%destructor { free_import_selections($$); } <sel>
%destructor { macro_constraints_free($$); } <constraints>

/* Postfix `.` binds tighter than a bare identifier, so field/enum access and
 * qualified structure literals are shifted instead of reducing `NAME` to
 * `exp` first.  The remaining conflict is the qualified type name in
 * `exp is identifier . identifier`, where the type path must win over
 * `(exp is type) . field`.  Keep that one visible so future grammar changes
 * cannot silently add a new ambiguity. */
%expect 0

%start program
/* One shift/reduce conflict, resolved by shifting:
 * - after `yield exp ,` it prefers the tuple yield over `(yield exp), ...`.
 */
%expect 1
%%

macro_param: NAME ':' NAME {
        add_macro_param($1, $3, NULL, false, @1.first_line, @1.first_column);
      }
    | NAME ':' NAME '[' macro_constraints ']' {
        add_macro_param($1, $3, $5, false, @1.first_line, @1.first_column);
      }
    | NAME ':' NAME ELLIPSIS {
        add_macro_param($1, $3, NULL, true, @1.first_line, @1.first_column);
      }
    ;

macro_constraints: macro_constraint_value {
        $$ = new_macro_constraint($1, NULL);
      }
    | macro_constraint_value ',' macro_constraints {
        $$ = new_macro_constraint($1, $3);
      }
    ;

macro_constraint_value: type {
        $$ = $1;
      }
    | CONST {
        $$ = new_named_type_constraint(
            "const", diag_current_source_name().c_str());
      }
    ;

macro_params: %empty
    | macro_param
    | macro_param ',' macro_params
    ;

macro_template_start: %empty {
        user_macros_set_template_mode(true);
        push_func_location(@$.first_line, @$.first_column);
        ++g_include_function_depth;
        start_function();
      }
    ;

macro_template_end: %empty {
        (void)finish_function();
      }
    ;

macro_decl_start: MACRO NAME {
        begin_macro_decl($2, @2.first_line, @2.first_column);
      }
    ;

macro_decl_head: macro_decl_start
    | export_kw MACRO NAME {
        begin_macro_decl($3, @3.first_line, @3.first_column);
      }
    | POSTFIX_KW MACRO NAME {
        begin_macro_decl($3, @3.first_line, @3.first_column, true);
      }
    | export_kw POSTFIX_KW MACRO NAME {
        begin_macro_decl($4, @4.first_line, @4.first_column, true);
      }
    ;

macro_decl: macro_decl_head '(' macro_params ')' '{' macro_template_start macro_template_end EMPTY_BLOCK_CLOSE {
        $$ = NULL;
        finish_macro_decl(NULL);
      }
    | macro_decl_head '(' macro_params ')' '{' macro_template_start list macro_template_end '}' {
        $$ = NULL;
        finish_macro_decl($7);
      }
    ;

postfix_callee: POSTFIX_MACRO_NAME {
        $$ = new_postfix_callee($1);
      }
    ;

func_decl: funcstart NAME generic_params '(' symlist ')' func_ret_opt '{' EMPTY_BLOCK_CLOSE
                                           {
        $$ = newfunc($2, $5, NULL, false, finish_function(), $7);
        ((struct funcdef *)$$)->generic_params =
            (struct generic_param *)$3;
        pop_generic_scope();
      }
    | funcstart NAME generic_params '(' symlist ')' func_ret_opt '{' list '}'
                                           {
        $$ = newfunc($2, $5, $9, false, finish_function(), $7);
        ((struct funcdef *)$$)->generic_params =
            (struct generic_param *)$3;
        pop_generic_scope();
      }
    | funcstart NAME generic_params '(' symlist ')' func_ret_opt RARROW exp ';'
                                           {
        $$ = newfunc($2, $5, newret($9), false, finish_function(), $7);
        ((struct funcdef *)$$)->generic_params =
            (struct generic_param *)$3;
        pop_generic_scope();
      }
    | export_kw funcstart NAME generic_params '(' symlist ')' func_ret_opt '{' EMPTY_BLOCK_CLOSE
                                           {
        $$ = newfunc($3, $6, NULL, true, finish_function(), $8);
        ((struct funcdef *)$$)->generic_params =
            (struct generic_param *)$4;
        pop_generic_scope();
      }
    | export_kw funcstart NAME generic_params '(' symlist ')' func_ret_opt '{' list '}'
                                           {
        $$ = newfunc($3, $6, $10, true, finish_function(), $8);
        ((struct funcdef *)$$)->generic_params =
            (struct generic_param *)$4;
        pop_generic_scope();
      }
    | export_kw funcstart NAME generic_params '(' symlist ')' func_ret_opt RARROW exp ';'
                                           {
        $$ = newfunc($3, $6, newret($10), true, finish_function(), $8);
        ((struct funcdef *)$$)->generic_params =
            (struct generic_param *)$4;
        pop_generic_scope();
      }
    ;

stmt: IF HEADER_LPAREN exp ')' scope %prec NOELSE   { $$ = newflow('I', $3, $5, NULL); }
    | IF HEADER_LPAREN exp ')' scope ELSE scope     { $$ = newflow('I', $3, $5, $7); }
    | IF exp BODY_LBRACE EMPTY_BLOCK_CLOSE %prec NOELSE
                                           { $$ = newflow('I', $2, newscope(NULL), NULL); }
    | IF exp BODY_LBRACE list '}' %prec NOELSE
                                           { $$ = newflow('I', $2, newscope($4), NULL); }
    | IF exp BODY_LBRACE EMPTY_BLOCK_CLOSE ELSE scope
                                           { $$ = newflow('I', $2, newscope(NULL), $6); }
    | IF exp BODY_LBRACE list '}' ELSE scope
                                           { $$ = newflow('I', $2, newscope($4), $7); }
    | WHILE HEADER_LPAREN exp ')' scope             { $$ = newflow('W', $3, $5, NULL); }
    | WHILE exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = newflow('W', $2, newscope(NULL), NULL); }
    | WHILE exp BODY_LBRACE list '}'
                                           { $$ = newflow('W', $2, newscope($4), NULL); }
    | do_start scope WHILE DO_WHILE_LPAREN exp ')' {
        finish_do_while_block();
        $$ = newflow('E', $5, $2, NULL);
      }
    | do_start scope WHILE exp ';' {
        finish_do_while_block();
        $$ = newflow('E', $4, $2, NULL);
      }
    | SWITCH HEADER_LPAREN exp ')' '{' EMPTY_BLOCK_CLOSE
                                           { $$ = newswitch($3, NULL); }
    | SWITCH HEADER_LPAREN exp ')' '{' switch_body '}'
                                           { $$ = newswitch($3, $6); }
    | SWITCH exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = newswitch($2, NULL); }
    | SWITCH exp BODY_LBRACE switch_body '}'
                                           { $$ = newswitch($2, $4); }
    | FOR HEADER_LPAREN forinit ';' forcond ';' forend ')' scope
                                           { $$ = newfor($3, $5, $7, $9); }
    | FOR forinit ';' forcond ';' forend BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = newfor($2, $4, $6, newscope(NULL)); }
    | FOR forinit ';' forcond ';' forend BODY_LBRACE list '}'
                                           { $$ = newfor($2, $4, $6, newscope($8)); }
    | FOR HEADER_LPAREN LET NAME for_in exp ')' scope
                                           { $$ = newforin($4, NULL, $6, $8); }
    | FOR HEADER_LPAREN LET NAME ',' NAME for_in exp ')' scope
                                           { $$ = newforin($4, $6, $8, $10); }
    | FOR NAME for_in exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = newforin($2, NULL, $4, newscope(NULL)); }
    | FOR HEADER_LPAREN for_pattern_names ')' for_in exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = build_pattern_forin(
                                                 newpatterntuple($3), $6,
                                                 NULL); }
    | FOR HEADER_LPAREN for_pattern_names ')' for_in exp BODY_LBRACE list '}'
                                           { $$ = build_pattern_forin(
                                                 newpatterntuple($3), $6,
                                                 $8); }
    | FOR NAME for_in exp BODY_LBRACE list '}'
                                           { $$ = newforin($2, NULL, $4, newscope($6)); }
    | FOR NAME ',' NAME for_in exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = newforin($2, $4, $6, newscope(NULL)); }
    | FOR NAME ',' NAME for_in exp BODY_LBRACE list '}'
                                           { $$ = newforin($2, $4, $6, newscope($8)); }
    | FOR for_pattern_names_3 for_in exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           { $$ = build_pattern_forin(
                                                 newpatterntuple($2), $4,
                                                 NULL); }
    | FOR for_pattern_names_3 for_in exp BODY_LBRACE list '}'
                                           { $$ = build_pattern_forin(
                                                 newpatterntuple($2), $4,
                                                 $6); }
    | DEFER exp ';'                       { $$ = newdefer($2); }
    | func_decl
    | macro_decl
    | decorators func_decl                { $$ = lower_function_decorators($1, (struct funcdef *)$2); }
    | export_kw LET NAME '=' exp ';'         { $$ = newvar($3, $5, true); }
    | export_kw LET NAME ':' type '=' exp ';' {
        $$ = newvar($3, $7, true, false, $5);
      }
    | export_kw LET NAME ':' type ';'        { $$ = newvar($3, NULL, true, false, $5); }
    | export_kw CONST NAME '=' exp ';'       { $$ = newvar($3, $5, true, true); }
    | export_kw CONST NAME ':' type '=' exp ';' {
        $$ = newvar($3, $7, true, true, $5);
      }
    | export_kw NAME '=' exp ';'             { $$ = newvar($2, $4, true); }
    | export_kw STRUCT NAME generic_params '{' empty_body  {
        $$ = lower_struct_inline_methods(newstructdecl(
            $3, copy_text(diag_current_source_name().c_str()),
            (struct generic_param *)$4, NULL, true));
        pop_generic_scope();
      }
    | export_kw STRUCT NAME generic_params '{' struct_members '}' {
        $$ = lower_struct_inline_methods(newstructdecl(
            $3, copy_text(diag_current_source_name().c_str()),
            (struct generic_param *)$4,
            (struct struct_member *)$6, true));
        pop_generic_scope();
      }
    | export_kw ENUM NAME generic_params '{' empty_body    {
        $$ = newenumdecl($3,
                         copy_text(diag_current_source_name().c_str()),
                         (struct generic_param *)$4, NULL, true);
        pop_generic_scope();
      }
    | export_kw ENUM NAME generic_params '{' enum_variants '}' {
        $$ = newenumdecl($3,
                         copy_text(diag_current_source_name().c_str()),
                         (struct generic_param *)$4,
                         (struct enum_variant *)$6, true);
        pop_generic_scope();
      }
    | LABEL non_empty_scope            { $$ = newlabel($1, $2); }
    | struct_decl
    | impl_decl
    | protocol_decl
    | enum_decl
    | PACKAGE NAME '{' EMPTY_BLOCK_CLOSE  { $$ = newpackage($2, NULL); }
    | PACKAGE NAME '{' list '}'           { $$ = newpackage($2, $4); }
    | IMPORT importref ';'                { $$ = newimport($2, NULL); }
    | IMPORT importref AS NAME ';'        { $$ = newimport($2, $4); }
    | IMPORT XSTRING ';'                  {
        char *alias = external_import_alias($2);
        char *path = make_external_import_path($2);
        $$ = newimport(path, alias);
      }
    | IMPORT XSTRING AS NAME ';'          {
        char *path = make_external_import_path($2);
        $$ = newimport(path, $4);
      }
    | IMPORT '{' import_names '}' from_kw importref ';' {
        validate_import_selections($3);
        bind_imported_macros($6, $3, @1.first_line, @1.first_column);
        struct import_selection *values = filter_value_selections($3);
        if (values) {
            $$ = newimport_select($6, NULL, values);
        } else {
            std::free($6);
            $$ = NULL;
        }
      }
    | IMPORT '{' import_names '}' from_kw XSTRING ';' {
        validate_import_selections($3);
        char *path = make_external_import_path($6);
        bind_imported_macros(path, $3, @1.first_line, @1.first_column);
        struct import_selection *values = filter_value_selections($3);
        if (values) {
            $$ = newimport_select(path, NULL, values);
        } else {
            std::free(path);
            $$ = NULL;
        }
      }
    | IMPORT '{' EMPTY_DICT_CLOSE from_kw importref ';' {
        std::free($5);
        yyerror("selective import requires at least one name");
        $$ = NULL;
      }
    | IMPORT '{' EMPTY_DICT_CLOSE from_kw XSTRING ';' {
        std::free($5);
        yyerror("selective import requires at least one name");
        $$ = NULL;
      }
    | INCLUDE XSTRING ';' {
        if (g_include_function_depth > 0) {
            yyerror("include is only allowed at declaration level");
            $$ = NULL;
        } else {
            $$ = newinclude($2);
        }
      }
    | LET NAME '=' exp ';'                { $$ = newvar($2, $4); }
    | LET NAME ':' type '=' exp ';'       { $$ = newvar($2, $6, false, false, $4); }
    | LET NAME ':' type ';'               { $$ = newvar($2, NULL, false, false, $4); }
    | LET NAME '=' exp ',' py_assign_tail ';' {
        $$ = pack_tuple_var($2, $4, $6, false, NULL,
                            @1.first_line, @1.first_column);
      }
    | LET NAME ':' type '=' exp ',' py_assign_tail ';' {
        $$ = pack_tuple_var($2, $6, $8, false, $4,
                            @1.first_line, @1.first_column);
      }
    | LET let_pattern '=' exp ';'          { $$ = newdestructure($2, $4); }
    | LET NAME ',' for_pattern_names '=' py_assign_rhs ';' {
        $$ = newdestructure(
            newpatterntuple(append_patternitem(newpatternname($2), $4)), $6);
      }
    | CONST NAME ',' for_pattern_names '=' py_assign_rhs ';' {
        $$ = newdestructure(
            newpatterntuple(append_patternitem(newpatternname($2), $4)), $6,
            true);
      }
    | exp ',' py_assign_tail ';' {
        $$ = bare_tuple_or_assign($1, $3, @1.first_line, @1.first_column);
      }
    | CONST NAME '=' exp ';'              { $$ = newvar($2, $4, false, true); }
    | CONST NAME ':' type '=' exp ';'     { $$ = newvar($2, $6, false, true, $4); }
    | CONST NAME '=' exp ',' py_assign_tail ';' {
        $$ = pack_tuple_var($2, $4, $6, true, NULL,
                            @1.first_line, @1.first_column);
      }
    | CONST NAME ':' type '=' exp ',' py_assign_tail ';' {
        $$ = pack_tuple_var($2, $6, $8, true, $4,
                            @1.first_line, @1.first_column);
      }
    | CONST let_pattern '=' exp ';'        { $$ = newdestructure($2, $4, true); }
    | EXTERN XSTRING NAME NAME NAME XSTRING '{' ffi_items '}' {
        if (std::strcmp($2, "c") != 0 || std::strcmp($3, "lib") != 0 ||
            std::strcmp($5, "from") != 0) {
            yyerror("expected: extern \"c\" lib NAME from \"path\" { ... }");
            free($2);
            free($3);
            free($5);
            free($6);
            free($4);
            treefree($8);
            $$ = NULL;
        } else {
            struct value_t *manifest = ffi_build_manifest($4, $8);
            treefree($8);
            struct ast *args = newast(
                'L', ffi_value_node(newstrval($6)),
                newast('L', ffi_value_node(manifest), NULL));
            $$ = newvar($4, newcall(newbuiltin(B_ffi_bind), args));
            free($2);
            free($3);
            free($5);
            free($6);
        }
    }
    | EXTERN XSTRING NAME NAME NAME XSTRING '{' EMPTY_DICT_CLOSE {
        if (std::strcmp($2, "c") != 0 || std::strcmp($3, "lib") != 0 ||
            std::strcmp($5, "from") != 0) {
            yyerror("expected: extern \"c\" lib NAME from \"path\" { ... }");
            free($2);
            free($3);
            free($5);
            free($6);
            free($4);
            $$ = NULL;
        } else {
            $$ = ffi_binding_node($4, $6, ffi_empty_manifest($4));
            free($2);
            free($3);
            free($5);
            free($6);
        }
    }
    | EXTERN XSTRING NAME NAME NAME XSTRING '{' EMPTY_BLOCK_CLOSE {
        if (std::strcmp($2, "c") != 0 || std::strcmp($3, "lib") != 0 ||
            std::strcmp($5, "from") != 0) {
            yyerror("expected: extern \"c\" lib NAME from \"path\" { ... }");
            free($2);
            free($3);
            free($5);
            free($6);
            free($4);
            $$ = NULL;
        } else {
            $$ = ffi_binding_node($4, $6, ffi_empty_manifest($4));
            free($2);
            free($3);
            free($5);
            free($6);
        }
    }
    ;

empty_body: EMPTY_DICT_CLOSE
    | EMPTY_BLOCK_CLOSE
    ;

ffi_items: %empty                         { $$ = ffi_items_new(); }
    | ffi_items ffi_item {
        $$ = ffi_list_append($1, $2);
        treefree($2);
      }
    ;

ffi_item: NAME NAME '{' ffi_fields '}' {
        if (std::strcmp($1, "type") != 0) {
            yyerror("expected type NAME { ... }");
            free($1);
            free($2);
            treefree($4);
            $$ = ffi_value_node(newnull());
        } else {
            $$ = ffi_item_node("type", $2, ffi_struct_decl($4));
            free($1);
        }
      }
    | NAME NAME '{' EMPTY_DICT_CLOSE {
        if (std::strcmp($1, "type") != 0) {
            yyerror("expected type NAME { ... }");
            free($1);
            free($2);
            $$ = ffi_value_node(newnull());
        } else {
            $$ = ffi_item_node("type", $2,
                               ffi_struct_decl(ffi_fields_new()));
            free($1);
        }
      }
    | NAME NAME '=' ffi_type ';' {
        if (std::strcmp($1, "type") != 0) {
            yyerror("expected type NAME = TYPE;");
            free($1);
            free($2);
            treefree($4);
            $$ = ffi_value_node(newnull());
        } else {
            $$ = ffi_item_node("type", $2,
                               dupval(((struct val *)$4)->val));
            free($1);
            treefree($4);
        }
      }
    | NAME NAME '(' ffi_params ')' ARROW ffi_type ';' {
        if (std::strcmp($1, "callback") != 0) {
            yyerror("expected callback NAME(...) -> TYPE;");
            free($1);
            free($2);
            treefree($4);
            treefree($7);
            $$ = ffi_value_node(newnull());
        } else {
            $$ = ffi_item_node("type", $2,
                               ffi_callback_decl($4, $7));
            free($1);
        }
      }
    | FUNC NAME '(' ffi_params ')' ARROW ffi_type ffi_annotations ';' {
        $$ = ffi_item_node("function", $2,
                           ffi_function_decl($4, $7, $8));
      }
    | FUNC NAME '(' ffi_params ')' ffi_annotations ';' {
        $$ = ffi_item_node("function", $2,
                           ffi_function_decl($4, newstr("void"), $6));
      }
    | CONST NAME ':' ffi_type '=' ffi_const_value ';' {
        treefree($4);
        $$ = ffi_item_node("constant", $2,
                           dupval(((struct val *)$6)->val));
        treefree($6);
      }
    ;

ffi_fields: %empty                        { $$ = ffi_fields_new(); }
    | ffi_fields NAME ':' ffi_type ';' {
        struct dict_value_t *dict =
            (struct dict_value_t *)((struct val *)$1)->val;
        dict_append_item(dict, newstrval($2),
                         dupval(((struct val *)$4)->val));
        treefree($4);
        free($2);
        $$ = $1;
      }
    ;

ffi_params: %empty                        { $$ = ffi_params_new(); }
    | ffi_param_list                      { $$ = $1; }
    ;

ffi_param_list: ffi_param {
        $$ = ffi_params_new();
        ffi_param_append($$, $1);
        treefree($1);
      }
    | ffi_param_list ',' ffi_param {
        ffi_param_append($1, $3);
        treefree($3);
        $$ = $1;
      }
    ;

ffi_param: ffi_type                       { $$ = ffi_param_one($1, NULL); }
    | NAME ':' ffi_type                   { $$ = ffi_param_one($3, $1); }
    ;

ffi_annotations: %empty                   { $$ = ffi_annotations_new(); }
    | ffi_annotation_list                 { $$ = $1; }
    ;

ffi_annotation_list: ffi_annotation {
        $$ = ffi_annotations_new();
        ffi_annotation_append($$, $1);
        treefree($1);
      }
    | ffi_annotation_list ',' ffi_annotation {
        ffi_annotation_append($1, $3);
        treefree($3);
        $$ = $1;
      }
    ;

ffi_annotation: NAME XSTRING              { $$ = ffi_annotation_node($1, $2, 0, false); }
    | NAME NAME                           { $$ = ffi_annotation_node($1, $2, 0, false); }
    | NAME INT                            { $$ = ffi_annotation_node($1, NULL, $2, true); }
    ;

ffi_type: NAME                            { $$ = ffi_value_node(newstrval($1)); free($1); }
    | '*' ffi_type                        { $$ = ffi_type_pointer($2); }
    | '[' ffi_type ';' INT ']'            { $$ = ffi_type_array($2, $4); }
    ;

ffi_const_value: INT                      { $$ = newint($1); }
    | '-' INT                             { $$ = newint(-$2); }
    | FLOAT                               { $$ = newfloat($1); }
    | XSTRING                             { $$ = newstr($1); free($1); }
    | TRUE                                { $$ = newbool(true); }
    | FALSE                               { $$ = newbool(false); }
    ;


pattern_path: NAME '.' NAME {
        std::string path = std::string($1) + "." + $3;
        free($1);
        free($3);
        $$ = copy_text(path.c_str());
      }
    | pattern_path '.' NAME {
        std::string path = std::string($1) + "." + $3;
        free($1);
        free($3);
        $$ = copy_text(path.c_str());
      }
    ;

let_pattern: NAME '{' pattern_fields '}'  {
        $$ = newpatternstruct($1,
                              copy_text(diag_current_source_name().c_str()),
                              $3);
      }
    | NAME '{' EMPTY_DICT_CLOSE           {
        $$ = newpatternstruct($1,
                              copy_text(diag_current_source_name().c_str()),
                              NULL);
      }
    | pattern_path {
        $$ = newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), NULL);
      }
    | pattern_path '{' pattern_fields '}' {
        $$ = newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), $3);
      }
    | pattern_path '{' EMPTY_DICT_CLOSE {
        $$ = newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), NULL);
      }
    | '{' pattern_fields '}'              { $$ = newpatterndict($2); }
    | '{' EMPTY_DICT_CLOSE                { $$ = newpatterndict(NULL); }
    | '[' pattern_list ']'                { $$ = newpatternlist($2); }
    | '(' tuple_pattern_items ')'          { $$ = $2; }
    | '(' ')'                              { $$ = newpatterntuple(NULL); }
    ;

generic_params: %empty                   {
        $$ = NULL;
        push_generic_scope();
      }
    | '[' { push_generic_scope(); } generic_param_list ']' {
        $$ = $3;
      }
    ;

generic_param_list: generic_param        { $$ = $1; }
    | generic_param_list ',' generic_param {
        $$ = (struct ast *)append_genericparam(
            (struct generic_param *)$1, (struct generic_param *)$3);
      }
    ;

generic_constraint: generic_constraint_or      { $$ = $1; }
    ;

generic_constraint_or: generic_constraint_and  { $$ = $1; }
    | generic_constraint_or '|' generic_constraint_and {
        $$ = (struct ast *)combine_genericconstraint(
            (struct generic_constraint *)$1, '|',
            (struct generic_constraint *)$3);
      }
    ;

generic_constraint_and: type_no_union          {
        $$ = (struct ast *)newgenericconstraint(
            GENERIC_CONSTRAINT_SINGLE, $1);
      }
    | generic_constraint_and '&' type_no_union {
        struct generic_constraint *right =
            newgenericconstraint(GENERIC_CONSTRAINT_SINGLE, $3);
        $$ = (struct ast *)combine_genericconstraint(
            (struct generic_constraint *)$1, '&', right);
      }
    ;

generic_param_name: NAME                 {
        note_generic_param_name($1);
        $$ = $1;
      }
    ;

generic_param: generic_param_name generic_constraint {
        $$ = (struct ast *)newgenericparam(
            $1, (struct generic_constraint *)$2);
      }
    | generic_param_name '=' type                      {
        $$ = (struct ast *)newgenericparam($1, NULL);
        ((struct generic_param *)$$)->default_type = $3;
      }
    | generic_param_name generic_constraint '=' type   {
        $$ = (struct ast *)newgenericparam(
            $1, (struct generic_constraint *)$2);
        ((struct generic_param *)$$)->default_type = $4;
      }
    ;

struct_decl: STRUCT NAME generic_params '{' empty_body  {
        $$ = lower_struct_inline_methods(newstructdecl(
            $2, copy_text(diag_current_source_name().c_str()),
            (struct generic_param *)$3, NULL));
        pop_generic_scope();
      }
    | STRUCT NAME generic_params '{' struct_members '}' {
        $$ = lower_struct_inline_methods(newstructdecl(
            $2, copy_text(diag_current_source_name().c_str()),
            (struct generic_param *)$3,
            (struct struct_member *)$5));
        pop_generic_scope();
      }
    ;

enum_decl: ENUM NAME generic_params '{' empty_body      {
        $$ = newenumdecl($2,
                         copy_text(diag_current_source_name().c_str()),
                         (struct generic_param *)$3, NULL);
        pop_generic_scope();
      }
    | ENUM NAME generic_params '{' enum_variants '}'    {
        $$ = newenumdecl($2,
                         copy_text(diag_current_source_name().c_str()),
                         (struct generic_param *)$3,
                         (struct enum_variant *)$5);
        pop_generic_scope();
      }
    ;

enum_variants: enum_variant              { $$ = $1; }
    | enum_variants enum_variant         {
        $$ = (struct ast *)append_enumvariant(
            (struct enum_variant *)$1, (struct enum_variant *)$2);
      }
    ;

enum_variant: NAME ';'                   { $$ = newenumvariant($1, NULL, NULL); }
    | NAME '{' variant_fields '}'        {
        $$ = newenumvariant($1, (struct struct_member *)$3, NULL);
      }
    | NAME '{' variant_fields '}' ';'    {
        $$ = newenumvariant($1, (struct struct_member *)$3, NULL);
      }
    | NAME '{' EMPTY_DICT_CLOSE          {
        yyerror("enum variant %s has an empty payload; write %s;",
                $1, $1);
        $$ = newenumvariant($1, NULL, NULL);
      }
    | NAME '{' EMPTY_DICT_CLOSE ';'      {
        yyerror("enum variant %s has an empty payload; write %s;",
                $1, $1);
        $$ = newenumvariant($1, NULL, NULL);
      }
    ;

variant_fields: variant_field            { $$ = $1; }
    | variant_fields variant_field       {
        $$ = append_struct_member($1, $2);
      }
    ;

variant_field: NAME ':' type ';'         { $$ = newstructfield($1, $3); }
    | NAME ':' type '=' exp ';'           {
        $$ = newstructfield($1, $3);
        ((struct struct_member *)$$)->default_value = $5;
      }
    ;

struct_members: struct_member            { $$ = $1; }
    | struct_members struct_member       { $$ = append_struct_member($1, $2); }
    ;

struct_member: NAME ':' type ';'         { $$ = newstructfield($1, $3); }
    | NAME ':' type '=' exp ';'           {
        $$ = newstructfield($1, $3);
        ((struct struct_member *)$$)->default_value = $5;
      }
    | method_member                       { $$ = $1; }
    ;

decorators: decorator                    { $$ = $1; }
    | decorators decorator               { $$ = newast('L', $1, $2); }
    ;

decorator: '@' decorator_expr eols       { $$ = $2; }
    ;

/*
 * Decorator expressions deliberately support the common callable forms
 * (name, member access, call, index) instead of the full expression grammar.
 * This avoids a shift/reduce conflict with prefix operators such as `yield`.
 * Arbitrary expressions can be parenthesized: @(make_decorator(x)).
 */
decorator_expr: NAME                     { $$ = newref($1); }
    | BUILTIN                            { $$ = newbuiltin($1); }
    | decorator_expr '(' explist ')'     { $$ = newcall($1, $3); }
    | decorator_expr '[' exp ']'         { $$ = newast('G', $1, $3); }
    | decorator_expr '.' fieldname       { $$ = newast('j', $1, newstr($3)); free($3); }
    | decorator_expr '.' NAME            { $$ = newast('j', $1, newstr($3)); free($3); }
    | '(' exp ')'                        { $$ = $2; }
    ;

method_decl: funcstart NAME '(' method_symlist ')' func_ret_opt '{' EMPTY_BLOCK_CLOSE
                                           { $$ = newstructmethod($2, newfunc(NULL, $4, NULL, false, finish_function(), $6)); }
    | funcstart NAME '(' method_symlist ')' func_ret_opt '{' list '}'
                                           { $$ = newstructmethod($2, newfunc(NULL, $4, $8, false, finish_function(), $6)); }
    | funcstart NAME '(' method_symlist ')' func_ret_opt RARROW exp ';'
                                           { $$ = newstructmethod($2, newfunc(NULL, $4, newret($8), false, finish_function(), $6)); }
    ;

method_symlist: %empty                    { $$ = NULL; }
    | method_param                        { $$ = $1; }
    | method_param ',' method_symlist      {
        $1->next = $3;
        $$ = $1;
      }
    ;

method_param: param                       { $$ = $1; }
    | '&' NAME {
        struct symbol *s = newsym($2);
        const bool is_self = std::strcmp($2, "self") == 0;
        free($2);
        if (!is_self) {
            yyerror("inout receiver syntax is only allowed as '&self'");
            YYERROR;
        }
        $$ = newsymlist(s, NULL, NULL);
        $$->inout_receiver = true;
      }
    ;

method_member: method_decl               { $$ = $1; }
    | decorators method_decl             { $$ = with_decorators($2, $1); }
    ;

impl_decl: IMPL NAME '{' empty_body      {
        $$ = lower_impl_decorators((struct impl_node *)newimpl(
            $2, copy_text(diag_current_source_name().c_str()), NULL));
      }
    | IMPL NAME '{' impl_methods '}'     {
        $$ = lower_impl_decorators((struct impl_node *)newimpl(
            $2, copy_text(diag_current_source_name().c_str()),
            (struct struct_member *)$4));
      }
    ;

impl_methods: method_member              { $$ = $1; }
    | impl_methods method_member         { $$ = append_struct_member($1, $2); }
    ;

protocol_decl: PROTOCOL NAME generic_params '{' empty_body    {
        $$ = newprotocoldecl($2,
                          copy_text(diag_current_source_name().c_str()),
                          (struct generic_param *)$3, NULL);
        pop_generic_scope();
      }
    | PROTOCOL NAME generic_params '{' protocol_methods '}'   {
        $$ = newprotocoldecl($2,
                          copy_text(diag_current_source_name().c_str()),
                          (struct generic_param *)$3,
                          (struct protocol_method *)$5);
        pop_generic_scope();
      }
    ;

protocol_methods: protocol_method              { $$ = $1; }
    | protocol_methods protocol_method         { $$ = append_protocol_method($1, $2); }
    ;

/*
 * Protocol methods may be signatures (`;`) or provide a default body.  The
 * default body is kept as a function AST and compiled with the protocol; an
 * impl that omits the method falls back to this definition.
 */
protocol_method: funcstart NAME '(' method_symlist ')' func_ret_opt ';' {
        $$ = newprotocolmethod($2, $4, $6, NULL, false);
        (void)finish_function();
      }
    | funcstart NAME '(' method_symlist ')' func_ret_opt '{' EMPTY_BLOCK_CLOSE {
        $$ = newprotocolmethod(
            $2, NULL, NULL,
            newfunc(NULL, $4, NULL, false, finish_function(), $6), true);
      }
    | funcstart NAME '(' method_symlist ')' func_ret_opt '{' list '}' {
        $$ = newprotocolmethod(
            $2, NULL, NULL,
            newfunc(NULL, $4, $8, false, finish_function(), $6), true);
      }
    | funcstart NAME '(' method_symlist ')' func_ret_opt RARROW exp ';' {
        struct type_constraint *annotation =
            type_constraint_from_return_exp($8);
        $$ = newprotocolmethod(
            $2, NULL, annotation,
            newfunc(NULL, $4, newret($8), false, finish_function(), $6),
            annotation == NULL);
      }
    ;

struct_fields: struct_field              { $$ = $1; }
    | struct_field ',' struct_fields     { $$ = append_struct_init($1, $3); }
    ;

struct_field: NAME ':' exp               { $$ = newstructinit($1, $3); }
    | ELLIPSIS exp                       { $$ = newstructinit(NULL, $2); }
    ;

/* `in` is contextual: it is only a separator in a for-loop variable list. */
for_in: NAME {
        expect_contextual_keyword($1, "in");
        free($1);
      }
    ;

/* `export` is contextual: only a declaration-leading NAME is the modifier. */
export_kw: NAME {
        expect_contextual_keyword($1, "export");
        free($1);
      }
    ;

/* `from` is contextual: only the separator after an import selection list. */
from_kw: NAME {
        expect_contextual_keyword($1, "from");
        free($1);
      }
    ;

import_name: NAME {
        $$ = newimport_selection($1, NULL);
      }
    | NAME AS NAME {
        $$ = newimport_selection($1, $3);
      }
    | NAME MACRO_BANG {
        $$ = newmacroimport_selection($1, NULL);
      }
    | NAME MACRO_BANG AS NAME {
        $$ = newmacroimport_selection($1, $4);
      }
    ;

import_names: import_name {
        $$ = $1;
      }
    | import_name ',' import_names {
        $1->next = $3;
        $$ = $1;
      }
    ;

importref: importpath                     { $$ = $1; }
    | '.' importpath                      { $$ = join_import_prefix(".", $2); }
    | '.' '.' importpath                  { $$ = join_import_prefix("..", $3); }
    | DOTDOT importpath                    { $$ = join_import_prefix("..", $2); }
    | '@' importpath                      { $$ = join_import_prefix("@", $2); }
    ;

importpath: NAME                          { $$ = $1; }
    | importpath '.' NAME                 {
        $$ = join_import_path($1, $3);
        free($1);
        free($3);
      }
    | importpath '.' BUILTIN               {
        const char *name = builtin_field_name($3);
        if (!name) {
            yyerror("invalid import path");
            $$ = copy_text("");
            free($1);
        } else {
            $$ = join_import_path($1, name);
            free($1);
        }
      }
    ;

fieldname: YIELD                              { $$ = copy_text("yield"); }
    | MATCH                                { $$ = copy_text("match"); }
    | ENUM                                 { $$ = copy_text("enum"); }
    | STRUCT                               { $$ = copy_text("struct"); }
    | BUILTIN {
        const char *name = builtin_field_name($1);
        if (name) {
            $$ = copy_text(name);
        } else {
            yyerror("invalid field name");
            $$ = copy_text("");
        }
      }
    ;

line: returnstart exp                     { $$ = newret($2); }
    | YIELD exp ',' py_assign_tail        { note_yield(); $$ = newyield(newtuple($2, $4)); }
    | returnstart exp ',' py_assign_tail  { $$ = newret(newtuple($2, $4)); }
    | returnstart                         { $$ = newret(NULL); }
    | breakstart                          {
        $$ = newbrk(NULL, flow_keyword_line, flow_keyword_column);
      }
    | breakstart NAME                     {
        $$ = newbrk($2, flow_keyword_line, flow_keyword_column);
      }
    | continuestart                       {
        $$ = newctn(NULL, flow_keyword_line, flow_keyword_column);
      }
    | continuestart NAME                  {
        $$ = newctn($2, flow_keyword_line, flow_keyword_column);
      }
    | gotostart NAME                      {
        $$ = newgoto($2, flow_keyword_line, flow_keyword_column);
      }
    | exp                                 { $$ = $1; }
    ;

returnstart: RETURN {
        note_return_context();
      }
    ;

breakstart: BREAK {
        flow_keyword_line = g_token_line;
        flow_keyword_column = g_token_column;
      }
    ;

continuestart: CONTINUE {
        flow_keyword_line = g_token_line;
        flow_keyword_column = g_token_column;
      }
    ;

gotostart: GOTO {
        flow_keyword_line = g_token_line;
        flow_keyword_column = g_token_column;
      }
    ;

scope: stmt                               { $$ = $1; }
     | MACRO_BLOCK_STMT                   { $$ = newref($1); }
     | line ';'                           { $$ = $1; }
     | ';'                                { $$ = newscope(NULL); }
     | '{' EMPTY_BLOCK_CLOSE              { $$ = newscope(NULL); }
     | '{' list '}'                       { $$ = newscope($2); }
     ;

/* A label must decorate a real statement; `name: ;` is rejected. */
non_empty_scope: stmt                     { $$ = $1; }
     | line ';'                           { $$ = $1; }
     | '{' EMPTY_BLOCK_CLOSE              { $$ = newscope(NULL); }
     | '{' list '}'                       { $$ = newscope($2); }
     ;

/*
 * Push the do-block return context at `do` rather than at its opening brace:
 * `do { ... }` and `do { ... } while (...)` share that brace, so a mid-rule
 * action there would make the parser decide the block kind too early.
 */
do_start: DO { push_block_context(BLOCK_DO_BLOCK); }
    ;

/* The protected block of `do { ... } on error ...`. */
do_block: '{' EMPTY_BLOCK_CLOSE           { $$ = newscope(NULL); }
        | '{' list '}'                    { $$ = newscope($2); }
        ;

/* A `-> { ... }` lambda body.  The lexer emits BODY_LBRACE only for the
 * brace directly following `->`, so this cannot be confused with a dict
 * literal; `({...})` remains the escape for a dict-valued lambda body. */
lambda_block: BODY_LBRACE EMPTY_BLOCK_CLOSE { $$ = newscope(NULL); }
            | BODY_LBRACE list '}'          { $$ = newscope($2); }
            ;

list: %empty                              { $$ = NULL; }
    | scope list {
        if ($2 == NULL)
            $$ = $1;
        else
            $$ = newast('L', $1, $2);
      }
    ;

exp: exp '+' exp                          { $$ = newarith('+', $1, $3); }
    | exp '-' exp                         { $$ = newarith('-', $1, $3); }
    | exp '*' exp                         { $$ = newarith('*', $1, $3); }
    | exp '/' exp                         { $$ = newarith('/', $1, $3); }
    | exp '%' exp                         { $$ = newarith('%', $1, $3); }
    | exp POW exp                         {
        $$ = newcall(
            newbuiltin(B_pow_numeric),
            newast('L', $1, newast('L', $3, NULL)));
      }
    | exp LOGAND exp                      { $$ = newast('A', $1, $3); }
    | exp LOGOR exp                       { $$ = newast('Q', $1, $3); }
    | exp '&' exp                         { $$ = newarith('&', $1, $3); }
    | exp '|' exp                         { $$ = newarith('|', $1, $3); }
    | exp '^' exp                         { $$ = newarith('^', $1, $3); }
    | exp SHL exp                         { $$ = newarith('s', $1, $3); }
    | exp SHR exp                         { $$ = newarith('r', $1, $3); }
    | exp USHR exp                        { $$ = newarith(NODE_BINARY_USHR, $1, $3); }
    | exp PIPE exp                        {
        if (!$1 || !$3) {
            treefree($1);
            treefree($3);
            g_statement_invalid = true;
            $$ = NULL;
        } else if ($3->nodetype == 'C') {
            struct ufncall *call = (struct ufncall *)$3;
            call->args = newast('L', $1, call->args);
            $$ = $3;
        } else {
            $$ = newcall($3, newast('L', $1, NULL));
        }
      }
    | NAME RARROW lambda_start exp         {
        $$ = newfunc(NULL, newsymlist(newsym($1), NULL, NULL),
                     newret($4), false, finish_function());
        free($1);
      }
    | '(' ')' RARROW lambda_start exp      {
        $$ = newfunc(NULL, NULL, newret($5), false,
                     finish_function());
      }
    | '(' exp ')' RARROW lambda_start exp {
        $$ = make_single_lambda($2, $6);
      }
    | '(' tuple_body ')'                 { $$ = $2; }
    | '(' ')'                            { $$ = newtuple(NULL, NULL); }
    | '(' tuple_body ')' RARROW lambda_start exp {
        $$ = make_tuple_lambda($2, $6);
      }
    | NAME RARROW lambda_start lambda_block {
        $$ = newfunc(NULL, newsymlist(newsym($1), NULL, NULL),
                     newret($4), false, finish_function());
        free($1);
      }
    | '(' ')' RARROW lambda_start lambda_block {
        $$ = newfunc(NULL, NULL, newret($5), false,
                     finish_function());
      }
    | '(' exp ')' RARROW lambda_start lambda_block {
        $$ = make_single_lambda($2, $6);
      }
    | '(' tuple_body ')' RARROW lambda_start lambda_block {
        $$ = make_tuple_lambda($2, $6);
      }
    | '(' exp ')'                         { $$ = $2; }
    | REF '(' exp ')'                     {
        struct ast *args = newast('L', $3, NULL);
        $$ = newcall(newbuiltin(B_ref_wrap), args);
      }
    | WEAK '(' exp ')'                    {
        struct ast *args = newast('L', $3, NULL);
        $$ = newcall(newbuiltin(B_weak_wrap), args);
      }
    | MATCH HEADER_LPAREN exp ')' BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           {
        yyerror("match requires at least one arm");
        $$ = newmatch($3, NULL);
      }
    | MATCH HEADER_LPAREN exp ')' BODY_LBRACE match_arms '}'
                                           { $$ = newmatch($3, $6); }
    | MATCH HEADER_LPAREN exp ',' match_values ')' BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           {
        yyerror("match requires at least one arm");
        $$ = newmatch(newtuple($3, $5), NULL);
      }
    | MATCH HEADER_LPAREN exp ',' match_values ')' BODY_LBRACE match_arms '}'
                                           { $$ = newmatch(newtuple($3, $5), $8); }
    | MATCH exp BODY_LBRACE EMPTY_BLOCK_CLOSE
                                           {
        yyerror("match requires at least one arm");
        $$ = newmatch($2, NULL);
      }
    | MATCH exp BODY_LBRACE match_arms '}'
                                           { $$ = newmatch($2, $4); }
    | LAUNCH exp %prec UMINUS {
        $$ = new_launch_expr($2);
      }
    | AWAIT exp %prec UMINUS {
        $$ = new_await_expr($2);
      }
    | YIELD exp %prec '?'                  { note_yield(); $$ = newyield($2); }
    | YIELD %prec '?'                      { note_yield(); $$ = newyield(newnullast()); }
    /*
     * A `do` block expression.  `do { ... } while (...)` stays a statement:
     * the lexer keeps a following `while` on the same logical line, so this
     * expression is only reduced when no do-while tail follows.
     */
    | do_start do_block {
        finish_do_expression_block();
        ski_lexer_finish_do_expression();
        $$ = $2;
      }
    | '-' exp %prec UMINUS                { $$ = newunary('M', $2); }
    | '!' exp %prec NOT                   { $$ = newast('!', $2, NULL); }
    | '~' exp %prec BITNOT                { $$ = newast('~', $2, NULL); }
    | INC exp                             { $$ = newincdec($2, 1, true); }
    | DEC exp                             { $$ = newincdec($2, -1, true); }
    | exp INC                             { $$ = newincdec($1, 1, false); }
    | exp DEC                             { $$ = newincdec($1, -1, false); }
    | exp CMP exp                         { $$ = newcmp($2, $1, $3); }
    | exp IS type %prec RARROW            {
        $$ = newis($1, runtime_type_or_error($3, "'is'"));
      }
    | exp AS type %prec AS                {
        /*
         * Casts are static type assertions.  `expr as ref T` asserts the
         * expression already is a ref T; it does not wrap a struct value
         * (use ref(expr) for that).
         */
        $$ = newcast($1, $3);
      }
    | exp '?' exp ':' exp %prec '?'       { $$ = newflow('T', $1, $3, $5); }
    /* Python-style conditional expression: `then if condition else other`.
     * The same 'T' node as `?:`, so evaluation and codegen are shared. */
    | exp IF exp ELSE exp %prec '?'      { $$ = newflow('T', $3, $1, $5); }
    | exp ON ERROR '(' on_error_name ')' '{' empty_body %prec ON {
        $$ = newonerror($1, $5, NULL);
      }
    | exp ON ERROR '(' on_error_name ')' '{' list '}' %prec ON {
        $$ = newonerror($1, $5, $8);
      }
    | NAME %prec PRIMARY {
        std::string digits;
        if (user_macro_arg_placeholder($1, &digits) &&
            !user_macros_in_placeholder_context()) {
            yyerror("macro argument placeholder #%s is only valid in a macro "
                    "block", digits.c_str());
            YYERROR;
        }
        $$ = newref($1);
      }
    | exp '=' exp                         { $$ = newasgn($1, $3); }
    | exp PLUS_ASSIGN exp                 { $$ = newcompound($1, '+', $3); }
    | exp MINUS_ASSIGN exp                { $$ = newcompound($1, '-', $3); }
    | exp MUL_ASSIGN exp                  { $$ = newcompound($1, '*', $3); }
    | exp DIV_ASSIGN exp                  { $$ = newcompound($1, '/', $3); }
    | exp MOD_ASSIGN exp                  { $$ = newcompound($1, '%', $3); }
    | exp AND_ASSIGN exp                  { $$ = newcompound($1, '&', $3); }
    | exp OR_ASSIGN exp                   { $$ = newcompound($1, '|', $3); }
    | exp XOR_ASSIGN exp                  { $$ = newcompound($1, '^', $3); }
    | exp SHL_ASSIGN exp                  { $$ = newcompound($1, 's', $3); }
    | exp SHR_ASSIGN exp                  { $$ = newcompound($1, 'r', $3); }
    | exp USHR_ASSIGN exp                 { $$ = newcompound($1, 'z', $3); }
    | exp POW_ASSIGN exp                  { $$ = newcompound($1, 'P', $3); }
    | exp '(' explist ')'      { $$ = new_call_with_placeholders($1, $3); }
    | exp MACRO_BANG '(' macro_explist ')' %prec PRIMARY {
        $$ = expand_macro($1, $4, NULL,
                                  @2.first_line, @2.first_column, false);
      }
    | exp MACRO_BANG '(' macro_explist ')' '{' { begin_macro_call_block($1); } EMPTY_BLOCK_CLOSE %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_macro($1, $4, newscope(NULL),
                                  @2.first_line, @2.first_column, generator);
      }
    | exp MACRO_BANG '(' macro_explist ')' '{' { begin_macro_call_block($1); } list '}' %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_macro($1, $4, newscope($8),
                                  @2.first_line, @2.first_column, generator);
      }
    | exp MACRO_BANG '{' { begin_macro_call_block($1); } EMPTY_BLOCK_CLOSE %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_macro($1, NULL, newscope(NULL),
                                  @2.first_line, @2.first_column, generator);
      }
    | exp MACRO_BANG '{' { begin_macro_call_block($1); } list '}' %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_macro($1, NULL, newscope($5),
                                  @2.first_line, @2.first_column, generator);
      }
    | exp MACRO_BANG %prec PRIMARY {
        $$ = expand_macro($1, NULL, NULL,
                                  @2.first_line, @2.first_column, false);
      }
    | exp MACRO_BANG NAME %prec PRIMARY {
        $$ = expand_macro($1, newref($3), NULL,
                                  @2.first_line, @2.first_column, false);
      }
    /* Template repetition: `#each(x, xs) { ... }`.  The lexer emits
     * MACRO_EACH only for `#each` followed by `(`. */
    | MACRO_EACH '(' NAME ',' NAME ')' '{' list '}' %prec PRIMARY {
        $$ = new_each_macro($3, $5, newscope($8),
                            @1.first_line, @1.first_column);
      }
    | MACRO_EACH '(' NAME ',' NAME ')' '{' EMPTY_BLOCK_CLOSE %prec PRIMARY {
        $$ = new_each_macro($3, $5, newscope(NULL),
                            @1.first_line, @1.first_column);
      }
    /* Postfix user macros: `expr name!(...) { ... }`.  The NAME is the macro
     * callee and `$1` is its implicit `#recv` expression. */
    | exp postfix_callee MACRO_BANG '(' macro_explist ')' %prec PRIMARY {
        $$ = expand_postfix_macro($1, $2, $5, NULL,
                                  @3.first_line, @3.first_column, false);
      }
    | exp postfix_callee MACRO_BANG '(' macro_explist ')' '{' { begin_macro_call_block($2); } EMPTY_BLOCK_CLOSE %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_postfix_macro($1, $2, $5, newscope(NULL),
                                  @3.first_line, @3.first_column, generator);
      }
    | exp postfix_callee MACRO_BANG '(' macro_explist ')' '{' { begin_macro_call_block($2); } list '}' %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_postfix_macro($1, $2, $5, newscope($9),
                                  @3.first_line, @3.first_column, generator);
      }
    | exp postfix_callee MACRO_BANG '{' { begin_macro_call_block($2); } EMPTY_BLOCK_CLOSE %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_postfix_macro($1, $2, NULL, newscope(NULL),
                                  @3.first_line, @3.first_column, generator);
      }
    | exp postfix_callee MACRO_BANG '{' { begin_macro_call_block($2); } list '}' %prec PRIMARY {
        bool generator = finish_function();
        end_macro_call_block();
        $$ = expand_postfix_macro($1, $2, NULL, newscope($6),
                                  @3.first_line, @3.first_column, generator);
      }
    | exp postfix_callee MACRO_BANG %prec PRIMARY {
        $$ = expand_postfix_macro($1, $2, NULL, NULL,
                                  @3.first_line, @3.first_column, false);
      }
    | exp postfix_callee MACRO_BANG NAME %prec PRIMARY {
        struct ast *arg = newref($4);
        $$ = expand_postfix_macro($1, $2, arg, NULL,
                                  @3.first_line, @3.first_column, false);
      }
    | exp '[' exp ',' explist ']'         {
        $$ = new_index_with_generic_args(
                      $1, bracket_args_list(newast('L', $3, $5)),
                      @2.first_line, @2.first_column,
                      @6.first_line, @6.first_column,
                      is_known_generic_name($1),
                      is_known_generic_function($1));
      }
    | exp '[' exp ']'                     {
        $$ = new_index_with_generic_args($1, $3,
                      @2.first_line, @2.first_column,
                      @4.first_line, @4.first_column,
                      is_known_generic_name($1),
                      is_known_generic_function($1));
      }
    | exp '[' slice_bound ':' slice_bound ']' {
        $$ = newslice($1, $3, $5, NULL);
      }
    | exp '[' slice_bound ':' slice_bound ':' slice_bound ']' {
        $$ = newslice($1, $3, $5, $7);
      }
    | exp '[' exp COLONCOLON exp ']' {
        $$ = newslice($1, $3, NULL, $5);
      }
    | exp '[' exp COLONCOLON ']' {
        $$ = newslice($1, $3, NULL, NULL);
      }
    | exp '[' COLONCOLON slice_bound ']' {
        $$ = newslice($1, NULL, NULL, $4);
      }
    | exp '.' fieldname                   { $$ = newast('j', $1, newstr($3)); free($3); }
    | exp '.' NAME                        { $$ = new_member_or_enum_literal($1, $3); }
    | exp '.' '*'                         { $$ = newast(NODE_REF_TARGET, $1, NULL); }
    | exp QUESTION_DOT fieldname          { $$ = newoptionalchain($1, $3); free($3); }
    | exp QUESTION_DOT NAME               { $$ = newoptionalchain($1, $3); free($3); }
    | '[' valuelist ']'                   { $$ = $2; }
    | '{' EMPTY_DICT_CLOSE                { $$ = newdict(NULL, NULL, NULL); }
    | '{' pairlist '}'                    { $$ = $2; }
    | NAME '{' empty_body                 {
        $$ = newstructlit($1,
                          copy_text(diag_current_source_name().c_str()),
                          NULL, NULL);
      }
    | exp '[' exp ']' '{' empty_body {
        treefree($3);
        $$ = newstructlit($1->nodetype == 'N'
                              ? copy_text(((struct symref *)$1)->name)
                              : copy_text(""),
                          copy_text(diag_current_source_name().c_str()),
                          NULL, NULL);
        attach_struct_lit_generic_args(
            $$, @2.first_line, @2.first_column, @4.first_line,
            @4.first_column);
      }
    | exp '[' exp ']' '{' struct_fields '}' {
        treefree($3);
        $$ = newstructlit($1->nodetype == 'N'
                              ? copy_text(((struct symref *)$1)->name)
                              : copy_text(""),
                          copy_text(diag_current_source_name().c_str()),
                          NULL, (struct struct_init *)$6);
        attach_struct_lit_generic_args(
            $$, @2.first_line, @2.first_column, @4.first_line,
            @4.first_column);
      }
    | exp '[' exp ',' explist ']' '{' empty_body {
        treefree($3);
        treefree($5);
        $$ = newstructlit($1->nodetype == 'N'
                              ? copy_text(((struct symref *)$1)->name)
                              : copy_text(""),
                          copy_text(diag_current_source_name().c_str()),
                          NULL, NULL);
        attach_struct_lit_generic_args(
            $$, @2.first_line, @2.first_column, @6.first_line,
            @6.first_column);
      }
    | exp '[' exp ',' explist ']' '{' struct_fields '}' {
        treefree($3);
        treefree($5);
        $$ = newstructlit($1->nodetype == 'N'
                              ? copy_text(((struct symref *)$1)->name)
                              : copy_text(""),
                          copy_text(diag_current_source_name().c_str()),
                          NULL, (struct struct_init *)$8);
        attach_struct_lit_generic_args(
            $$, @2.first_line, @2.first_column, @6.first_line,
            @6.first_column);
      }
    | NAME '{' struct_fields '}'          {
        $$ = newstructlit($1,
                          copy_text(diag_current_source_name().c_str()),
                          NULL, (struct struct_init *)$3);
      }
    | REF NAME '{' empty_body             {
        $$ = newstructlit($2,
                          copy_text(diag_current_source_name().c_str()),
                          NULL, NULL, true);
      }
    | REF NAME '{' struct_fields '}'      {
        $$ = newstructlit($2,
                          copy_text(diag_current_source_name().c_str()),
                          NULL, (struct struct_init *)$4, true);
      }
    | NAME '.' fieldname {
        $$ = newast('j', newref($1), newstr($3));
        free($3);
      }
    | NAME '.' NAME {
        $$ = new_member_or_enum_literal(newref($1), $3);
      }
    | NAME '.' NAME '{' struct_fields '}' {
        $$ = new_qualified_structlit(
            std::string($1) + "." + $3, (struct struct_init *)$5);
        free($1);
        free($3);
      }
    | NAME '.' NAME '{' EMPTY_DICT_CLOSE {
        $$ = new_qualified_structlit(std::string($1) + "." + $3, NULL);
        free($1);
        free($3);
      }
    | NAME '.' '*' {
        $$ = newast(NODE_REF_TARGET, newref($1), NULL);
      }
    | exp '.' NAME '{' struct_fields '}' {
        std::string path;
        if (flatten_name_path($1, path)) {
            $$ = new_qualified_structlit(path + "." + $3,
                                         (struct struct_init *)$5);
            free($3);
            treefree($1);
        } else {
        const char *type_name = "";
        struct source_span type_span = {};
        struct generic_type_arg *generic_args = NULL;
        char *generic_error = NULL;
        if ($1 && $1->nodetype == 'G') {
            struct index_node *index = (struct index_node *)$1;
            if (index->l && index->l->nodetype == 'N' &&
                ((struct symref *)index->l)->name) {
                type_name = ((struct symref *)index->l)->name;
                type_span = index->span;
            }
            generic_args = index->type_args;
            generic_error = index->type_args_error;
            index->type_args = NULL;
            index->type_args_error = NULL;
        } else if ($1 && $1->nodetype == 'N' &&
                   ((struct symref *)$1)->name) {
            type_name = ((struct symref *)$1)->name;
        }
        $$ = newenumlit(copy_text(type_name),
                        copy_text(diag_current_source_name().c_str()),
                        $3, NULL, (struct struct_init *)$5);
        struct enum_lit_node *node = (struct enum_lit_node *)$$;
        node->has_type_args = $1 && $1->nodetype == 'G';
        node->type_args_span = type_span;
        node->type_args = generic_args;
        node->type_args_error = generic_error;
        treefree($1);
        }
      }
    | exp '.' NAME '{' EMPTY_DICT_CLOSE {
        std::string path;
        if (flatten_name_path($1, path)) {
            $$ = new_qualified_structlit(path + "." + $3, NULL);
            free($3);
            treefree($1);
        } else {
        const char *type_name = "";
        struct source_span type_span = {};
        struct generic_type_arg *generic_args = NULL;
        char *generic_error = NULL;
        if ($1 && $1->nodetype == 'G') {
            struct index_node *index = (struct index_node *)$1;
            if (index->l && index->l->nodetype == 'N' &&
                ((struct symref *)index->l)->name) {
                type_name = ((struct symref *)index->l)->name;
                type_span = index->span;
            }
            generic_args = index->type_args;
            generic_error = index->type_args_error;
            index->type_args = NULL;
            index->type_args_error = NULL;
        } else if ($1 && $1->nodetype == 'N' &&
                   ((struct symref *)$1)->name) {
            type_name = ((struct symref *)$1)->name;
        }
        $$ = newenumlit(copy_text(type_name),
                        copy_text(diag_current_source_name().c_str()),
                        $3, NULL, NULL);
        struct enum_lit_node *node = (struct enum_lit_node *)$$;
        node->has_type_args = $1 && $1->nodetype == 'G';
        node->type_args_span = type_span;
        node->type_args = generic_args;
        node->type_args_error = generic_error;
        treefree($1);
        }
      }
    | funcstart '(' symlist ')' func_ret_opt '{' EMPTY_BLOCK_CLOSE
                                           { $$ = newfunc(NULL, $3, NULL, false, finish_function(), $5); }
    | funcstart '(' symlist ')' func_ret_opt '{' list '}'
                                           { $$ = newfunc(NULL, $3, $7, false, finish_function(), $5); }
    | funcstart '(' symlist ')' func_ret_opt RARROW exp
                                           { $$ = newfunc(NULL, $3, newret($7), false, finish_function(), $5); }
    | value
    ;

on_error_name: %empty                     { $$ = NULL; }
    | NAME                                { $$ = $1; }
    ;

slice_bound: %empty                       { $$ = NULL; }
    | exp                                 { $$ = $1; }
    ;

funcstart: FUNC {
        push_func_location(g_token_line, g_token_column);
        ++g_include_function_depth;
        start_function();
    }
    ;

func_ret_opt: %empty                          { $$ = NULL; }
    | ':' type                                { $$ = $2; }
    ;

lambda_start: %empty {
        push_func_location(g_token_line, g_token_column);
        start_function();
    }
    ;

value: INT                                { $$ = newint($1); }
    | FLOAT                               { $$ = newfloat($1); }
    | TRUE                                { $$ = newbool(true); }
    | FALSE                               { $$ = newbool(false); }
    | XSTRING                             { $$ = newstr($1); free($1); }
    | CHAR                                { $$ = newchar($1); }
    | BUILTIN                             { $$ = newbuiltin($1); }
    | NULLVAL                             { $$ = newnullast(); }
    ;

valuelist: %empty                         { $$ = newlist(NULL, NULL); }
    | exp                                 { $$ = newlist($1, NULL); }
    | exp ',' valuelist                   { $$ = newlist($1, $3); }
    ;

pairlist: exp ':' exp                     { $$ = newdict($1, $3, NULL); }
    | exp ':' exp ',' pairlist            { $$ = newdict($1, $3, $5); }
    ;

for_pattern_names: NAME                  { $$ = newpatternname($1); }
    | for_pattern_names ',' NAME         {
        $$ = append_patternitem($1, newpatternname($3));
      }
    ;

for_pattern_names_3: NAME ',' NAME ',' NAME {
        struct ast *items = append_patternitem(
            newpatternname($1), newpatternname($3));
        $$ = append_patternitem(items, newpatternname($5));
      }
    | for_pattern_names_3 ',' NAME       {
        $$ = append_patternitem($1, newpatternname($3));
      }
    ;

forinit: %empty                           { $$ = NULL; }
    | exp                                 { $$ = $1; }
    | LET NAME '=' exp                    { $$ = newvar($2, $4); }
    | LET NAME ':' type '=' exp           { $$ = newvar($2, $6, false, false, $4); }
    ;

forcond: %empty                           { $$ = NULL; }
    | exp                                 { $$ = $1; }
    ;

forend: %empty                            { $$ = NULL; }
    | exp                                 { $$ = $1; }
    ;

eols: %empty
    | EOL eols
    ;

switch_body: switch_cases                 { $$ = $1; }
    | DEFAULT ARROW scope                 { $$ = newcase(NULL, $3, NULL); }
    | switch_cases DEFAULT ARROW scope    {
        $$ = append_case($1, newcase(NULL, $4, NULL));
      }
    ;

switch_cases: switch_case                 { $$ = $1; }
    | switch_cases switch_case            { $$ = append_case($1, $2); }
    ;

switch_case: CASE case_values ARROW scope { $$ = newcase($2, $4, NULL); }
    ;

case_values: exp                          { $$ = newlist($1, NULL); }
    | exp ',' case_values                 { $$ = newlist($1, $3); }
    ;

match_arms: match_arm                     { $$ = $1; }
    | match_arms match_arm                { $$ = append_matcharm($1, $2); }
    ;

match_arm: CASE pattern ARROW scope       { $$ = newmatcharm($2, NULL, $4, NULL); }
    | CASE pattern IF exp ARROW scope     { $$ = newmatcharm($2, $4, $6, NULL); }
    | DEFAULT ARROW scope                 { $$ = newmatcharm(NULL, NULL, $3, NULL); }
    ;

pattern: INT                              { $$ = newpatternlit(newint($1)); }
    | XSTRING                             { $$ = newpatternlit(newstr($1)); free($1); }
    | CHAR                                { $$ = newpatternlit(newchar($1)); }
    | TRUE                                { $$ = newpatternlit(newbool(true)); }
    | FALSE                               { $$ = newpatternlit(newbool(false)); }
    | NULLVAL                             { $$ = newpatternlit(newnullast()); }
    | NAME                                { $$ = newpatternname($1); }
    | IS type                             {
        $$ = newpatterntype(runtime_type_or_error($2, "patterns"));
      }
    | NAME '{' pattern_fields '}'         {
        $$ = newpatternstruct($1,
                              copy_text(diag_current_source_name().c_str()),
                              $3);
      }
    | NAME '{' EMPTY_DICT_CLOSE           {
        $$ = newpatternstruct($1,
                              copy_text(diag_current_source_name().c_str()),
                              NULL);
      }
    | pattern_path {
        $$ = newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), NULL);
      }
    | pattern_path '{' pattern_fields '}' {
        $$ = newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), $3);
      }
    | pattern_path '{' EMPTY_DICT_CLOSE {
        $$ = newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), NULL);
      }
    | '{' pattern_fields '}'              { $$ = newpatterndict($2); }
    | '{' EMPTY_DICT_CLOSE                { $$ = newpatterndict(NULL); }
    | '[' pattern_list ']'                { $$ = newpatternlist($2); }
    | '(' tuple_pattern_items ')'          { $$ = $2; }
    | '(' ')'                              { $$ = newpatterntuple(NULL); }
    | pattern '|' pattern                  { $$ = newpatternor($1, $3); }
    | INT DOTDOT INT                       { $$ = newpatternrange($1, $3); }
    | '-' INT DOTDOT INT                   { $$ = newpatternrange(-$2, $4); }
    | INT DOTDOT '-' INT                   { $$ = newpatternrange($1, -$4); }
    | '-' INT DOTDOT '-' INT               { $$ = newpatternrange(-$2, -$5); }
    | pattern AS NAME                     { $$ = newpatternas($1, $3); }
    | CMP value_pattern                   {
        if ($1 != 4) {
            yyerror("only == is allowed in a value pattern");
            treefree($2);
            $$ = newpatternnever();
        } else {
            $$ = newpatternlit($2);
        }
      }
    ;

value_pattern: value                      { $$ = $1; }
    | NAME                                { $$ = newref($1); }
    | NAME '.' NAME                       {
        $$ = newenumlit($1,
                        copy_text(diag_current_source_name().c_str()),
                        $3, NULL, NULL);
      }
    ;

match_values: exp                         { $$ = newlist($1, NULL); }
    | exp ',' match_values                { $$ = newlist($1, $3); }
    ;

pattern_fields: %empty                    { $$ = NULL; }
    | pattern_field_items
    | pattern_field_items ',' ELLIPSIS    {
        $$ = append_patternfield($1, newpatternrestfield(NULL, NULL));
      }
    | pattern_field_items ',' ELLIPSIS NAME {
        $$ = append_patternfield($1, newpatternrestfield($4, NULL));
      }
    | ELLIPSIS                            { $$ = newpatternrestfield(NULL, NULL); }
    | ELLIPSIS NAME                       { $$ = newpatternrestfield($2, NULL); }
    ;

pattern_field_items: pattern_field        { $$ = $1; }
    | pattern_field_items ',' pattern_field {
        $$ = append_patternfield($1, $3);
      }
    ;

pattern_field: NAME                       {
        $$ = newpatternfield($1, newpatternname(copy_text($1)), NULL);
      }
    | NAME ':' pattern                    { $$ = newpatternfield($1, $3, NULL); }
    | XSTRING ':' pattern                 { $$ = newpatternfield($1, $3, NULL); }
    ;

pattern_list: %empty                      { $$ = NULL; }
    | pattern_items
    | pattern_items ',' ELLIPSIS          {
        $$ = append_patternitem($1, newpatternrest(NULL));
      }
    | pattern_items ',' ELLIPSIS NAME     {
        $$ = append_patternitem($1, newpatternrest($4));
      }
    | ELLIPSIS                            { $$ = newpatternrest(NULL); }
    | ELLIPSIS NAME                       { $$ = newpatternrest($2); }
    ;

pattern_items: pattern                    { $$ = $1; }
    | pattern_items ',' pattern           { $$ = append_patternitem($1, $3); }
    ;

tuple_pattern_items: pattern ',' pattern_items {
        $$ = newpatterntuple(append_patternitem($1, $3));
      }
    | pattern ','                      {
        $$ = newpatterntuple(append_patternitem($1, NULL));
      }
    ;
tuple_body: exp ',' exp                   {
        $$ = newtuple($1, newlist($3, NULL));
      }
    | exp ','                            {
        $$ = newtuple($1, NULL);
      }
    | exp ',' exp ',' explist              {
        struct ast *tail = append_tuple_explist(
            newlist($3, NULL), $5);
        $$ = newtuple($1, tail);
      }
    ;

/* Right side of a bare tuple assignment: either one expression (runtime
 * arity check) or a multi-value tuple literal without parentheses. */
py_assign_rhs: exp                        { $$ = $1; }
    | exp ',' py_assign_tail              { $$ = newtuple($1, $3); }
    ;

py_assign_tail: exp                       { $$ = newlist($1, NULL); }
    | exp ',' py_assign_tail              { $$ = newlist($1, $3); }
    ;

explist: %empty                            { $$ = NULL; }
    | arg
    | arg ',' explist                     { $$ = newast('L', $1, $3); }
    ;

/* Only macro invocations accept an explicit `type(...)` fragment.  Other
 * calls keep the ordinary expression grammar, so `type(x)` remains a normal
 * function call outside a macro argument list. */
macro_explist: %empty                       { $$ = NULL; }
    | macro_arg
    | macro_arg ',' macro_explist          { $$ = newast('L', $1, $3); }
    ;

macro_arg: arg                              { $$ = $1; }
    | TYPE_ARG_MARK TYPE_ARG_LPAREN type ')' {
        $$ = new_macro_type_arg($3, @1.first_line, @1.first_column);
      }
    ;

arg: exp                                   { $$ = $1; }
    | ELLIPSIS exp                         { $$ = newspread($2); }
    | PLACEHOLDER                          { $$ = newref(copy_text($1)); free($1); }
    | MACRO_ARG_EXPAND                     { $$ = newref($1); }
    ;

param: NAME {
        struct symbol *s = newsym($1);
        free($1);
        $$ = newsymlist(s, NULL, NULL);
      }
    | NAME ':' type {
        struct symbol *s = newsym($1);
        free($1);
        $$ = newsymlist(s, $3, NULL);
      }
    | NAME '=' exp {
        struct symbol *s = newsym($1);
        free($1);
        $$ = newsymlist(s, NULL, NULL);
        set_symlist_default_ast($$, $3);
      }
    | NAME ':' type '=' exp {
        struct symbol *s = newsym($1);
        free($1);
        $$ = newsymlist(s, $3, NULL);
        set_symlist_default_ast($$, $5);
      }
    | ELLIPSIS NAME {
        struct symbol *s = newsym($2);
        free($2);
        $$ = newsymlist(s, NULL, NULL, true);
      }
    | ELLIPSIS NAME ':' type {
        struct symbol *s = newsym($2);
        free($2);
        $$ = newsymlist(s, $4, NULL, true);
      }
    | '[' pattern_list ']' {
        $$ = new_destructure_param(newpatternlist($2));
      }
    | '(' tuple_pattern_items ')' {
        $$ = new_destructure_param($2);
      }
    | '{' pattern_fields '}' {
        $$ = new_destructure_param(newpatterndict($2));
      }
    | NAME '{' pattern_fields '}' {
        $$ = new_destructure_param(newpatternstruct(
            $1, copy_text(diag_current_source_name().c_str()), $3));
      }
    | NAME '{' EMPTY_DICT_CLOSE {
        $$ = new_destructure_param(newpatternstruct(
            $1, copy_text(diag_current_source_name().c_str()), NULL));
      }
    | pattern_path '{' pattern_fields '}' {
        $$ = new_destructure_param(newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), $3));
      }
    | pattern_path '{' EMPTY_DICT_CLOSE {
        $$ = new_destructure_param(newpatternqualified(
            $1, copy_text(diag_current_source_name().c_str()), NULL));
      }
    ;

symlist: %empty                           { $$ = NULL; }
    | param                               { $$ = $1; }
    | param ',' symlist                   {
        $1->next = $3;
        $$ = $1;
      }
    ;

/*
 * The `%prec AS` on the bare type_name rule makes a following '[' prefer the
 * generic-argument path.  Without it, `x as Foo[0]` is ambiguous between a
 * generic argument list and indexing the cast result.  The chosen convention
 * is `(x as Foo)[0]` for postfix access on a cast, so generic arguments win.
 */
/* `|` is available in type positions but not inside generic constraint
 * lists, where it already separates allowed concrete types.  Splitting the
 * grammar keeps `[K type int | string]` as a constraint OR while allowing
 * `let x: int | string` as a union type.  `%prec '?'` on the unit rule keeps
 * `exp is T ? a : b` as a ternary; the low `%prec RARROW` on `|` gives `?`
 * higher precedence in type positions and leaves expression bitwise-or after
 * `as` / `is` untouched. */
type: type_and %prec '?'                 { $$ = $1; }
    | type '|' type_and %prec RARROW     {
        $$ = ski::typecheck::type_make_union($1, $3);
      }
    ;

type_and: type_no_union %prec '?'         { $$ = $1; }
    | type_and '&' type_no_union        {
        $$ = ski::typecheck::type_make_intersection($1, $3);
      }
    ;

type_no_union: type_atom                   { $$ = $1; }
    | type_no_union '?'                   { $$ = make_nullable_type($1); }
    ;

type_atom: type_name %prec AS              { $$ = $1; }
    | REF type_name %prec AS               { $$ = make_ref_type($2); }
    | REF type_name '[' type ']' {
        $$ = make_ref_type(make_generic_type($2, $4, NULL));
      }
    | REF type_name '[' type ',' type ']' {
        $$ = make_ref_type(make_generic_type($2, $4, $6));
      }
    | REF type_name '[' type ',' type ',' type_list ']' {
        $$ = make_ref_type(make_generic_type_list(
            $2, new_type_list($4, new_type_list($6, $8))));
      }
    | WEAK type_name %prec AS              { $$ = make_weak_type($2); }
    | WEAK type_name '[' type ']' {
        $$ = make_weak_type(make_generic_type($2, $4, NULL));
      }
    | WEAK type_name '[' type ',' type ']' {
        $$ = make_weak_type(make_generic_type($2, $4, $6));
      }
    | WEAK type_name '[' type ',' type ',' type_list ']' {
        $$ = make_weak_type(make_generic_type_list(
            $2, new_type_list($4, new_type_list($6, $8))));
      }
    | type_name '[' type ']'              {
        $$ = make_generic_type($1, $3, NULL);
      }
    | type_name '[' ']'                  {
        $$ = make_generic_type_list($1, NULL);
      }
    | type_name '[' type ',' type ']'     {
        $$ = make_generic_type($1, $3, $5);
      }
    | type_name '[' type ',' type ',' type_list ']' {
        $$ = make_generic_type_list(
            $1, new_type_list($3, new_type_list($5, $7)));
      }
    | '(' type_list ')' %prec RARROW      { $$ = make_grouped_type($2); }
    | '(' type_list ')' RARROW type       {
        $$ = make_function_type($2, $5);
      }
    ;

type_list: %empty                         { $$ = NULL; }
    | type                                { $$ = new_type_list($1, NULL); }
    | type ',' type_list                  { $$ = new_type_list($1, $3); }
    ;

type_name: NAME %prec AS                  {
        $$ = type_constraint_from_name($1);
        free($1);
      }
    | type_name '.' NAME           {
        if (!$1 || $1->kind != TYPE_NAMED) {
            yyerror("qualified type name requires a named type prefix");
            free_type_constraint($1);
            free($3);
            $$ = new_type_constraint(TYPE_INVALID);
        } else {
            std::string qualified =
                std::string($1->name ? $1->name : "") + "." + $3;
            free_type_constraint($1);
            $$ = new_named_type_constraint(
                qualified.c_str(), diag_current_source_name().c_str());
            free($3);
        }
      }
    | BUILTIN                             { $$ = type_constraint_from_builtin($1); }
    | FUNC                                { $$ = new_type_constraint(TYPE_FUNCTION); }
    | NULLVAL                             { $$ = new_type_constraint(TYPE_NULL); }
    ;

top_expression: exp {
        /* Scripts require an explicit `;` for ordinary expression statements.
         * Interactive top-level input keeps the bare-expression form.  Keep the
         * reduction so `top_statement` still frees the AST and skips eval. */
        if (!g_interactive) {
            yyerror("syntax error missing ';' after expression");
            g_statement_invalid = true;
        }
        $$ = $1;
    }
    | list { $$ = $1; }
    | exp ',' py_assign_tail {
        /* Same rule as the `;`-terminated statement, but the interactive
         * top level may omit the semicolon like other assignments. */
        if (!g_interactive) {
            yyerror("syntax error missing ';' after expression");
            g_statement_invalid = true;
        }
        $$ = bare_tuple_or_assign($1, $3, @1.first_line, @1.first_column);
      }
    ;

top_statement: top_expression EOL {
        func_yield_counts.clear();
        block_contexts.clear();
        active_eval_context().runtime_error_count = 0;
        diag_set_location(0, 0);
        bool deferred_check = false;

        if (g_include_collect) {
            if ($1 && !include_declaration_allowed($1)) {
                diag_set_location($1->line, $1->column);
                yyerror("include file may only contain declarations");
                g_include_invalid = true;
            }
            if ($1 && !g_include_invalid)
                g_include_statements.push_back($1);
            else if ($1)
                treefree($1);
            $1 = NULL;
            $$ = NULL;
            if (g_include_invalid)
                YYABORT;
        } else {

        if (!g_macro_only_parse) {
            note_generic_decl($1);
            /* Analysis modes may defer checking to the end of the file so
             * forward references see every declaration. */
            {
                ski::startup_profile::accum_scope typecheck_span(
                    "typecheck");
                if (!g_statement_invalid && $1)
                    deferred_check =
                        ski::typecheck::check_statement_deferred($1);
                if (!deferred_check && !g_statement_invalid && $1 &&
                    !ski::typecheck::check_statement($1))
                    g_statement_invalid = true;
            }

            if (g_check_only && $1 &&
                ski::ast_analysis::ast_is_external_import($1)) {
                const struct import_node *import =
                    (const struct import_node *)$1;
                std::string import_error;
                if (!package_validate_external_import(import->path,
                                                      import_error)) {
                    diag_set_location($1->line, $1->column);
                    yyerror("%s", import_error.c_str());
                }
            }
        }

        bool invalid = g_statement_invalid;
        g_statement_invalid = false;
        bool skip_eval = g_macro_only_parse || invalid || sys_exit_requested() ||
                         (!g_interactive && g_script_stop) ||
                         (g_check_only &&
                          (!ski::ast_analysis::ast_is_declaration($1) ||
                           ski::ast_analysis::ast_is_external_import($1)));
        struct value_t *rslt = NULL;

        if (!skip_eval) {
            if (!g_package_loading)
                maybe_collect_cycles();

            rslt = ski_vm_eval_statement($1);
            if (eval_control_pending())
                eval_finish_statement_control();
            if (g_interactive && rslt && rslt->type != T_null &&
                rslt->type != T_return && rslt->type != T_break &&
                rslt->type != T_continue) {
                repl_set_last_result(rslt);
            }
            if (rslt && !g_interrupted && rslt->type != T_null) {
                switch (rslt->type) {
                    case T_return:
                        yyerror("return outside function");
                        break;
                    case T_break:
                        diag_set_location(g_flow_line, g_flow_column);
                        yyerror("break outside loop");
                        break;
                    case T_continue:
                        diag_set_location(g_flow_line, g_flow_column);
                        yyerror("continue outside loop");
                        break;
                    case T_goto: {
                        const char *label =
                            ((struct control_value_t *)rslt)->label;
                        if ($1)
                            diag_set_location($1->line, $1->column);
                        yyerror("goto target %s not found in this block",
                                label ? label : "");
                        break;
                    }
                    default:
                        if (g_interactive) {
                            std::lock_guard<std::mutex> lock(
                                stdio_output_mutex());
                            std::fputs("= ", stdout);
                            note_stdout_bytes_locked("= ", 2);
                            printvalue(rslt);
                            std::fputc('\n', stdout);
                            note_stdout_bytes_locked("\n", 1);
                            std::fflush(stdout);
                        }
                        break;
                }
            }
            if (active_eval_context().collect_eval_statement_result &&
                rslt && rslt->type != T_null && rslt->type != T_return &&
                rslt->type != T_break && rslt->type != T_continue &&
                rslt->type != T_goto) {
                freeval(active_eval_context().eval_statement_result);
                active_eval_context().eval_statement_result = dupval(rslt);
            }
            freeval(rslt);
        }

        /* A deferred statement is owned by the check queue. */
        if ($1 && !deferred_check) treefree($1);
        $1 = NULL;
        $$ = NULL;
        if (g_interrupted || sys_exit_requested() ||
            (!g_interactive && g_script_stop))
            YYABORT;
        }
    }
    | error EOL {
        yyerrok;
        g_statement_invalid = false;
        func_yield_counts.clear();
        block_contexts.clear();
        if (!g_interactive && g_script_stop)
            YYABORT;
        $$ = NULL;
    }
    ;

program: %empty
    | program top_statement { (void)$2; }
    ;
%%

void parser_begin_nested_parse() {
    yychar = SKI_TOK_YYEMPTY;
    yynerrs = 0;
    block_contexts.clear();
    user_macros_push();
    user_macros_reset();
    user_macros_set_template_mode(false);
}

void parser_end_nested_parse() {
    user_macros_pop();
}

int yyreport_syntax_error(const yypcontext_t *ctx) {
    /* Bison reports syntax errors through this hook rather than yyerror. */
    ski_lexer_abort_pending_construct();
    parser_abort_pending_construct();
    if (diag_lexical_error_on_line(g_token_line)) {
        clear_func_locations();
        return 0;
    }

    enum { MAX_EXPECTED = 64, MAX_SHOWN = 6 };
    yysymbol_kind_t expected[MAX_EXPECTED];

    yysymbol_kind_t unexpected = yypcontext_token(ctx);
    std::string message;
    if (unexpected == YYSYMBOL_YYEMPTY) {
        message = "invalid syntax";
    } else {
        message = "unexpected ";
        message += yysymbol_name(unexpected);
    }

    int n = yypcontext_expected_tokens(ctx, expected, MAX_EXPECTED);
    if (n > 0) {
        int shown = n < MAX_SHOWN ? n : MAX_SHOWN;
        message += ", expecting ";
        for (int i = 0; i < shown; ++i) {
            if (i > 0)
                message += (i + 1 == shown && shown == n) ? " or " : ", ";
            message += yysymbol_name(expected[i]);
        }
        if (shown < n)
            message += ", ...";
    }

    diag_report(g_token_line, g_token_column, "syntax error",
                message.c_str());
    clear_func_locations();
    return 0;
}
