#include "typecheck_param_infer.h"

#include "ast.h"
#include "ast_analysis.h"
#include "builtin_ids.h"
#include "compiler_analysis.h"
#include "static_type.h"
#include "structtype.h"
#include "symbol.h"
#include "typecheck_types.h"
#include "valuetype.h"

#include <cstdint>
#include <cstring>
#include <unordered_set>
#include <utility>

namespace ski {
namespace typecheck {
namespace param_infer {

namespace {

using detail::MatchResult;
using detail::match_type;
using detail::minimize_union;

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
 * rather than inventing an intersection the checker cannot consume.
 *
 * A use site's set may be a union (`**` accepts `int | float | byte`).
 * The intersection then distributes over the members: keep every member
 * the other side accepts and minimize the result.  An undecided pair
 * (protocols are open) keeps the whole constraint at `any`. */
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
    if (a->kind != TYPE_UNION && b->kind != TYPE_UNION)
        return type_any();

    std::vector<const TypeNode *> results;
    bool unknown = false;
    auto add = [&](const TypeNode *member) {
        std::vector<const TypeNode *> pending;
        pending.push_back(member);
        while (!pending.empty()) {
            const TypeNode *item = pending.back();
            pending.pop_back();
            if (!item)
                continue;
            if (item->kind == TYPE_ANY) {
                unknown = true;
                continue;
            }
            if (item->kind == TYPE_UNION) {
                for (auto it = item->args.rbegin();
                     it != item->args.rend(); ++it)
                    pending.push_back(*it);
                continue;
            }
            bool seen = false;
            for (const TypeNode *existing : results) {
                if (existing == item) {
                    seen = true;
                    break;
                }
            }
            if (!seen)
                results.push_back(item);
        }
    };
    auto intersect_member = [&](const TypeNode *x, const TypeNode *y) {
        const MatchResult forward = match_type(x, y);
        if (forward == MatchResult::Ok) {
            add(x);
            return;
        }
        const MatchResult reverse = match_type(y, x);
        if (reverse == MatchResult::Ok) {
            add(y);
            return;
        }
        if (forward == MatchResult::Unknown ||
            reverse == MatchResult::Unknown)
            unknown = true;
    };
    auto members_of = [](const TypeNode *type,
                         std::vector<const TypeNode *> &out) {
        if (type && type->kind == TYPE_UNION)
            out.assign(type->args.begin(), type->args.end());
        else
            out.push_back(type);
    };
    std::vector<const TypeNode *> left;
    std::vector<const TypeNode *> right;
    members_of(a, left);
    members_of(b, right);
    for (const TypeNode *x : left)
        for (const TypeNode *y : right)
            intersect_member(x, y);
    if (unknown || results.empty())
        return type_any();
    return minimize_union(type_container(TYPE_UNION, results));
}

bool protocol_visible(const protocol_oracle &oracle, const char *source,
                      const char *name) {
    if (!oracle.find)
        return false;
    /* The registry epoch invalidates cached answers when packages load. */
    struct visibility_cache {
        uint64_t epoch = 0;
        std::unordered_map<std::string, bool> entries;
    };
    static thread_local visibility_cache cache;
    const uint64_t epoch = structtype_registry_epoch();
    if (cache.epoch != epoch) {
        cache.epoch = epoch;
        cache.entries.clear();
    }
    std::string key(source ? source : "");
    key.push_back('\x1f');
    key += name ? name : "";
    auto cached = cache.entries.find(key);
    if (cached != cache.entries.end())
        return cached->second;
    const bool visible = oracle.find(source, name) != nullptr;
    cache.entries.emplace(std::move(key), visible);
    return visible;
}

struct iterable_use {
    const struct ast *node = nullptr;
    const TypeNode *element = nullptr;
};

} // namespace

std::unordered_map<std::string, param_constraint> infer_parameters(
    struct funcdef *def, const protocol_oracle &oracle) {
    std::unordered_map<std::string, param_constraint> out;
    if (!def || !def->ast)
        return out;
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
        return out;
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
        return out;

    std::unordered_map<std::string, int> uses;
    std::unordered_map<std::string, std::vector<iterable_use>> iterable_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        pow_base_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        pow_exponent_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        index_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        mutable_index_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        bitand_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        bitor_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        bitxor_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        shl_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        shr_uses;
    std::unordered_map<std::string, std::vector<const struct ast *>>
        ushr_uses;
    std::unordered_map<std::string, std::vector<use_site>> method_uses;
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
                    iterable_uses[name].push_back({node, element});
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
                    if (method && base && params.count(base) &&
                        oracle.find_by_method) {
                        const struct protocol_def *protocol =
                            oracle.find_by_method(method);
                        /* Only std.ops protocols have builtin conformance;
                         * other protocols could reject valid builtin
                         * methods. */
                        if (protocol && protocol->package == "std.ops")
                            method_uses[base].push_back({node, protocol});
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
                    pow_base_uses[name].push_back(node);
                if (const char *name = symref_name(pow_args[1]);
                    name && params.count(name))
                    pow_exponent_uses[name].push_back(node);
            } else if (node->nodetype == 'G') {
                const struct index_node *index =
                    (const struct index_node *)node;
                if (index->generic_candidate ||
                    index->generic_function_value ||
                    write_targets.count(node))
                    return ski::ast_analysis::AstWalkAction::Continue;
                if (const char *name = symref_name(index->l);
                    name && params.count(name))
                    index_uses[name].push_back(node);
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
                    mutable_index_uses[name].push_back(target);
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
                    case '&': bitand_uses[name].push_back(node); break;
                    case '|': bitor_uses[name].push_back(node); break;
                    case '^': bitxor_uses[name].push_back(node); break;
                    case 's': shl_uses[name].push_back(node); break;
                    case 'r': shr_uses[name].push_back(node); break;
                    default: ushr_uses[name].push_back(node); break;
                }
            }
            return ski::ast_analysis::AstWalkAction::Continue;
        });

    auto record = [&](const std::string &name, const TypeNode *constraint,
                      const std::vector<use_site> &sites) {
        auto it = out.find(name);
        if (it == out.end()) {
            out[name] = param_constraint{constraint, sites};
            return;
        }
        it->second.type = intersect_constraints(it->second.type, constraint);
        it->second.sites.insert(it->second.sites.end(), sites.begin(),
                                sites.end());
    };
    /* A tracked use only contributes when it explains every use of the
     * parameter and the protocol exists in this program. */
    auto finish =
        [&](const std::unordered_map<std::string,
                                     std::vector<const struct ast *>> &tracked,
            const char *source, const char *protocol,
            const std::vector<const TypeNode *> &args) {
            if (tracked.empty())
                return;
            if (!protocol_visible(oracle, source, protocol))
                return;
            const struct protocol_def *declared = oracle.find(source, protocol);
            for (const auto &entry : tracked) {
                if (uses[entry.first] != static_cast<int>(entry.second.size()))
                    continue;
                std::vector<use_site> sites;
                sites.reserve(entry.second.size());
                for (const struct ast *node : entry.second)
                    sites.push_back({node, declared});
                record(entry.first,
                       type_named_generic(source, protocol, args), sites);
            }
        };
    for (const auto &entry : iterable_uses) {
        if (uses[entry.first] != static_cast<int>(entry.second.size()))
            continue;
        const TypeNode *element = entry.second.front().element;
        bool same = true;
        for (const iterable_use &item : entry.second) {
            if (item.element != element) {
                same = false;
                break;
            }
        }
        if (!same)
            continue;
        const struct protocol_def *protocol =
            oracle.find ? oracle.find("std.traits", "Iterable") : nullptr;
        if (!protocol)
            continue;
        std::vector<use_site> sites;
        sites.reserve(entry.second.size());
        for (const iterable_use &item : entry.second)
            sites.push_back({item.node, protocol});
        record(entry.first,
               type_named_generic("std.traits", "Iterable", {element}),
               sites);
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
        const struct protocol_def *protocol = entry.second.front().protocol;
        bool unique = true;
        for (const use_site &site : entry.second) {
            if (site.protocol != protocol) {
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
                                  protocol->name.c_str(), args),
               entry.second);
    }
    return out;
}

} // namespace param_infer
} // namespace typecheck
} // namespace ski
