#include "typecheck_facts.h"

#include "ast.h"
#include "ast_analysis.h"
#include "typecheck_narrow.h"

namespace ski {
namespace typecheck {

using namespace detail;

bool simple_name(const struct ast *node, std::string &name) {
    if (!node || node->nodetype != 'N')
        return false;
    const char *raw = ((const struct symref *)node)->name;
    if (!raw)
        return false;
    name = raw;
    return true;
}

struct ast *lvalue_root(struct ast *target) {
    while (target) {
        if (target->nodetype == 'G' || target->nodetype == 'j') {
            target = target->l;
            continue;
        }
        if (ast_is_slice_call(target)) {
            struct ast *container = NULL;
            ast_slice_call_parts(target, &container, NULL, NULL, NULL);
            target = container;
            continue;
        }
        break;
    }
    return target;
}

bool narrow_path(const struct ast *node, std::string &path) {
    if (!node)
        return false;
    if (node->nodetype == 'N') {
        const char *raw = ((const struct symref *)node)->name;
        if (!raw)
            return false;
        path = raw;
        return true;
    }
    if (node->nodetype == 'j')
        return flatten_path(node, path);
    return false;
}

std::string path_root(const std::string &path) {
    std::size_t dot = path.find('.');
    return dot == std::string::npos ? path : path.substr(0, dot);
}

void invalidate_path_facts(Env &env, const std::string &path) {
    for (Env *scope = &env; scope; scope = scope->parent) {
        auto &paths = scope->narrowed_paths;
        for (auto it = paths.begin(); it != paths.end();) {
            const std::string &key = it->first;
            bool same = key == path;
            bool child = key.size() > path.size() &&
                         key.starts_with(path) &&
                         key[path.size()] == '.';
            if (same || child)
                it = paths.erase(it);
            else
                ++it;
        }
    }
}

void invalidate_root_facts(Env &env, const std::string &root) {
    for (Env *scope = &env; scope; scope = scope->parent) {
        auto &paths = scope->narrowed_paths;
        for (auto it = paths.begin(); it != paths.end();) {
            if (path_root(it->first) == root)
                it = paths.erase(it);
            else
                ++it;
        }
    }
}

void invalidate_lvalue_facts(struct ast *target, Env &env) {
    if (!target)
        return;
    std::string path;
    if (narrow_path(target, path)) {
        invalidate_path_facts(env, path);
        return;
    }
    std::string root;
    if (simple_name(lvalue_root(target), root))
        invalidate_root_facts(env, root);
}

void invalidate_method_receiver(struct ast *callee, Env &env) {
    if (!callee || callee->nodetype != 'j')
        return;
    std::string path;
    if (narrow_path(callee, path))
        invalidate_root_facts(env, path_root(path));
}

void apply_narrow_facts(Env &target, const Env &source,
                        const NarrowFacts &facts) {
    auto apply = [&](const std::unordered_map<
                         std::string,
                         std::vector<const TypeNode *>> &entries,
                     bool include) {
        for (const auto &entry : entries) {
            const std::string &path = entry.first;
            bool simple = path.find('.') == std::string::npos;
            const VarInfo *original = source.lookup(path);
            const TypeNode *type = nullptr;
            auto original_it = facts.originals.find(path);
            if (original_it != facts.originals.end())
                type = original_it->second;
            else if (original)
                type = original->type;
            if (!type)
                continue;
            if (simple && !original)
                continue;
            for (const TypeNode *pattern : entry.second)
                type = include ? narrow_include(type, pattern)
                               : narrow_exclude(type, pattern);
            if (simple) {
                /* `target` may be `source` itself (post-branch narrowing),
                 * so keep the original entry by value before defining. */
                const VarInfo original_info =
                    original ? *original : VarInfo{};
                target.define(path, type, true);
                target.vars[path].declared =
                    original_info.declared ? original_info.declared
                                           : original_info.type;
            } else {
                VarInfo info;
                info.type = type;
                info.declared = original_it != facts.originals.end()
                                    ? original_it->second
                                    : (original ? original->type : type_any());
                info.fixed = true;
                target.narrowed_paths[path] = info;
            }
        }
    };
    apply(facts.positive, true);
    apply(facts.negative, false);
}

void merge_facts(NarrowFacts &target, const NarrowFacts &source) {
    auto merge_map = [](
        std::unordered_map<std::string, std::vector<const TypeNode *>> &dst,
        const std::unordered_map<std::string,
                                 std::vector<const TypeNode *>> &src) {
        for (const auto &entry : src) {
            auto &values = dst[entry.first];
            values.insert(values.end(), entry.second.begin(),
                          entry.second.end());
        }
    };
    merge_map(target.positive, source.positive);
    merge_map(target.negative, source.negative);
    for (const auto &entry : source.originals) {
        if (target.originals.find(entry.first) == target.originals.end())
            target.originals[entry.first] = entry.second;
    }
}

} // namespace typecheck
} // namespace ski
