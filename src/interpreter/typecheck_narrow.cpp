#include "typecheck_narrow.h"

#include <vector>

namespace ski {
namespace typecheck {

using namespace detail;

namespace {

const TypeNode *non_null_type(const TypeNode *type) {
    if (!type || !type->nullable)
        return type;
    if (type_container_arity(type->kind) > 0)
        return type_container(type->kind, type->args, false);
    if (type->kind == TYPE_NAMED)
        return type_named(type->source.c_str(), type->name.c_str(), false);
    return type_builtin(type->kind, false);
}

} // namespace

const TypeNode *narrow_include(const TypeNode *type,
                               const TypeNode *pattern) {
    if (!type || type->kind == TYPE_ANY)
        return pattern;
    if (type->nullable) {
        if (pattern && pattern->kind == TYPE_NULL)
            return type_builtin(TYPE_NULL);
        return narrow_include(non_null_type(type), pattern);
    }
    if (type->kind == TYPE_UNION) {
        std::vector<const TypeNode *> kept;
        for (const TypeNode *member : type->args) {
            if (!member || member->kind == TYPE_ANY)
                return pattern;
            MatchResult forward = match_type(member, pattern);
            MatchResult reverse = match_type(pattern, member);
            if (forward != MatchResult::Mismatch ||
                reverse != MatchResult::Mismatch)
                kept.push_back(narrow_include(member, pattern));
        }
        if (kept.empty())
            return type;
        if (kept.size() == 1)
            return kept[0];
        return type_container(TYPE_UNION, kept);
    }
    if (match_type(type, pattern) == MatchResult::Ok)
        return type;
    if (match_type(pattern, type) == MatchResult::Ok)
        return pattern;
    if (match_type(type, pattern) == MatchResult::Unknown)
        return pattern;
    return type;
}

const TypeNode *narrow_exclude(const TypeNode *type,
                               const TypeNode *pattern) {
    if (!type || type->kind == TYPE_ANY)
        return type;
    if (type->nullable) {
        /* Excluding null from `T?` leaves `T`; excluding anything else
         * keeps null possible. */
        if (pattern && pattern->kind == TYPE_NULL)
            return non_null_type(type);
        return type;
    }
    if (type->kind == TYPE_UNION) {
        std::vector<const TypeNode *> kept;
        for (const TypeNode *member : type->args) {
            if (!member || member->kind == TYPE_ANY) {
                kept.push_back(member);
                continue;
            }
            if (match_type(member, pattern) != MatchResult::Ok)
                kept.push_back(member);
        }
        if (kept.empty() || kept.size() == type->args.size())
            return type;
        if (kept.size() == 1)
            return kept[0];
        return type_container(TYPE_UNION, kept);
    }
    return type;
}

} // namespace typecheck
} // namespace ski
