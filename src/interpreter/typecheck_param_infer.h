#ifndef SKI_TYPECHECK_PARAM_INFER_H
#define SKI_TYPECHECK_PARAM_INFER_H

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

struct ast;
struct funcdef;
struct protocol_def;

namespace ski {
namespace typecheck {

struct TypeNode;

namespace param_infer {

/* One use site that contributed to a parameter's constraint. */
struct use_site {
    const struct ast *node = nullptr;
    const struct protocol_def *protocol = nullptr;
};

struct param_constraint {
    const TypeNode *type = nullptr;
    std::vector<use_site> sites;
};

/*
 * Read-only protocol view supplied by the caller (the type checker, an LSP
 * document, or a lint pass).
 */
struct protocol_oracle {
    std::function<const struct protocol_def *(const char *source,
                                              const char *name)>
        find;
    std::function<const struct protocol_def *(const char *method)>
        find_by_method;
};

/*
 * Conservative first pass over a function body: collects protocol
 * constraints for unannotated parameters from closed-set use sites.  A
 * parameter that is shadowed in the body, or whose uses are not all
 * explained by one constraint, is left unconstrained.
 */
std::unordered_map<std::string, param_constraint> infer_parameters(
    struct funcdef *def, const protocol_oracle &oracle);

} // namespace param_infer
} // namespace typecheck
} // namespace ski

#endif
