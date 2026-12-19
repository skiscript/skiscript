#ifndef SKI_TYPECHECK_STATE_H
#define SKI_TYPECHECK_STATE_H

#include "static_type.h"

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct funcdef;
struct function_code;

namespace ski {
namespace typecheck {
namespace detail {

struct VarInfo {
    const TypeNode *type = nullptr;
    /* Original declared type when this binding is a narrowing overlay. */
    const TypeNode *declared = nullptr;
    bool fixed = false;
    bool exported = false;
    bool readonly = false;
    /* True when the type is `any` only because inference could not do
     * better; an explicit `any` annotation clears it. */
    bool implicit_any = false;
};

using ConstTypeMap = std::unordered_map<std::string, const TypeNode *>;

inline std::string generic_defaults_key(const char *source,
                                        const char *name) {
    std::string key = source ? source : "";
    key += '\x1f';
    key += name ? name : "";
    return key;
}

/* Default type arguments for generic structs/enums, keyed by source + name.
 * Populated by the type checker and consulted when a bare generic type name
 * is converted to a static TypeNode. */
extern std::unordered_map<std::string, std::vector<const TypeNode *>>
    g_generic_default_types;


struct StaticTypeInfo {
    bool is_enum = false;
    std::vector<std::string> generic_params;
    std::vector<const TypeNode *> generic_defaults;
    ConstTypeMap fields;
    std::unordered_map<
        std::string,
        std::unordered_map<std::string, const TypeNode *>>
        variants;
    std::unordered_map<std::string, struct funcdef *> methods;
};

struct Env {
    Env *parent = nullptr;
    std::unordered_map<std::string, VarInfo> vars;
    /* Type facts for stable field paths such as "p.x". */
    std::unordered_map<std::string, VarInfo> narrowed_paths;
    /* Branch/loop body state: assignments inside may replace outer inferred
     * variable types instead of joining immediately with the pre-branch type;
     * the construct merges its branch states explicitly when it finishes.
     * Function-like boundaries stop that change from leaking into closures. */
    bool flow_region = false;
    bool flow_boundary = false;

    VarInfo *lookup(const std::string &name) {
        for (Env *env = this; env; env = env->parent) {
            auto it = env->vars.find(name);
            if (it != env->vars.end())
                return &it->second;
        }
        return nullptr;
    }

    const VarInfo *lookup(const std::string &name) const {
        for (const Env *env = this; env; env = env->parent) {
            auto it = env->vars.find(name);
            if (it != env->vars.end())
                return &it->second;
        }
        return nullptr;
    }

    const VarInfo *lookup_path(const std::string &path) const {
        for (const Env *env = this; env; env = env->parent) {
            auto it = env->narrowed_paths.find(path);
            if (it != env->narrowed_paths.end())
                return &it->second;
        }
        return nullptr;
    }

    Env *owner_of(const std::string &name) {
        for (Env *env = this; env; env = env->parent) {
            if (env->vars.contains(name))
                return env;
        }
        return nullptr;
    }

    void define(const std::string &name, const TypeNode *type,
                bool fixed = false) {
        VarInfo info;
        info.type = type ? type : type_any();
        info.fixed = fixed;
        info.implicit_any = info.type->kind == TYPE_ANY;
        vars[name] = info;
    }
};

inline bool flow_replaces_writes(const Env &env) {
    for (const Env *scope = &env; scope; scope = scope->parent) {
        if (scope->flow_region)
            return true;
        if (scope->flow_boundary)
            return false;
    }
    return false;
}

struct EnvStateLayer {
    Env *scope = nullptr;
    std::unordered_map<std::string, VarInfo> vars;
    std::unordered_map<std::string, VarInfo> narrowed_paths;
};

using EnvState = std::vector<EnvStateLayer>;

/* Imported namespace aliases, keyed by source name. */
extern std::unordered_map<
    std::string, std::unordered_map<std::string, std::string>>
    g_import_aliases;

/* Type-conversion builtins used in callee position, so a bare use can be
 * rejected without breaking `int(x)` / `list(x)` calls. */
extern std::unordered_set<const void *> g_type_callee_nodes;
/* Name nodes used as the base of a member access (Point.new). */
extern std::unordered_set<const void *> g_type_member_base_nodes;

/* Selective import bindings, keyed by source name and local alias. */
extern std::unordered_map<
    std::string, std::unordered_map<std::string, std::string>>
    g_selective_imports;

/* Exported name behind each selective import alias. */
extern std::unordered_map<
    std::string, std::unordered_map<std::string, std::string>>
    g_selective_import_names;

/* Top-level inferred bindings, keyed by source name. */
extern std::unordered_map<
    std::string, std::unordered_map<std::string, VarInfo>>
    g_persistent_bindings;

/* Exported variable types, keyed by logical package name. */
extern std::unordered_map<
    std::string, std::unordered_map<std::string, VarInfo>>
    g_exported_types;

/* Inferred generator element and send types, keyed by function identity. */
extern std::unordered_map<std::string, const TypeNode *>
    g_generator_element_types;
extern std::unordered_map<std::string, const TypeNode *>
    g_generator_send_type_map;

} // namespace detail
} // namespace typecheck
} // namespace ski

#endif
