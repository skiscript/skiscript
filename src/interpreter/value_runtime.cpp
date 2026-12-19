#include "dict.h"
#include "eval_helpers.h"
#include "cycle.h"
#include "refvalue.h"
#include "runtime_context.h"
#include "scopestack.h"
#include "structtype.h"
#include "symbol.h"
#include "unicode.h"
#include "valuetype.h"
#include "value_ops.h"
#include "value_runtime.h"
#include "string_grow.h"

#include "builtin_ids.h"
#include "builtin_methods.h"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

/* Registered members for callable builtin values (for example
 * `std.thread.Channel.unbounded`).  Keep field resolution table-driven so new
 * members do not need another special case in the runtime. */
const std::unordered_map<int, std::unordered_map<std::string, int>>
    kBuiltinMembers = {
        {B_thread_channel, {{"unbounded", B_thread_unbounded_channel}}},
};

}  // namespace

static bool int_or_byte_value(const struct value_t *v, long long &out) {
    if (!v)
        return false;
    if (v->type == T_int) {
        out = ((const struct int_value_t *)v)->value;
        return true;
    }
    if (v->type == T_byte) {
        out = (long long)((const struct byte_value_t *)v)->value;
        return true;
    }
    return false;
}

static bool both_byte_values(const struct value_t *l,
                             const struct value_t *r) {
    return l && r && l->type == T_byte && r->type == T_byte;
}

static bool is_byte_int_pair(const struct value_t *l,
                             const struct value_t *r) {
    if (!l || !r)
        return false;
    if (l->type != T_byte && r->type != T_byte)
        return false;
    long long ignored = 0;
    return int_or_byte_value(l, ignored) &&
           int_or_byte_value(r, ignored);
}

static struct value_t *new_byte_trunc(__int128 n) {
    return newbyteval((unsigned int)((unsigned __int128)n & 0xFFu));
}

static struct value_t *new_byte_power(long long base, long long exponent) {
    unsigned int result = 1;
    unsigned int factor = (unsigned int)((unsigned long long)base & 0xFFu);
    unsigned long long exp = (unsigned long long)exponent;
    while (exp > 0) {
        if (exp & 1ull)
            result = (result * factor) & 0xFFu;
        factor = (factor * factor) & 0xFFu;
        exp >>= 1;
    }
    return newbyteval(result);
}

struct value_t *new_int_checked(__int128 n) {
    if (n < LLONG_MIN || n > LLONG_MAX) {
        yyerror("integer overflow");
        return NULL;
    }
    return newintval((long long)n);
}

struct value_t *apply_integer_power(long long base, long long exponent) {
    __int128 result = 1;
    __int128 factor = base;
    long long remaining = exponent;
    while (remaining > 0) {
        if (remaining & 1) {
            result *= factor;
            if (result < LLONG_MIN || result > LLONG_MAX) {
                yyerror("integer overflow");
                return NULL;
            }
        }
        remaining >>= 1;
        if (remaining > 0) {
            factor *= factor;
            if (factor < LLONG_MIN || factor > LLONG_MAX) {
                yyerror("integer overflow");
                return NULL;
            }
        }
    }
    return new_int_checked(result);
}

bool power_rejects_negative_target(const struct type_constraint *type,
                                   const char *name,
                                   const struct value_t *value) {
    if (!type || (type->kind != TYPE_INT && type->kind != TYPE_BYTE) ||
        !value)
        return false;
    long long exponent = 0;
    if (!int_or_byte_value(value, exponent))
        return false;
    if (exponent >= 0)
        return false;
    yyerror("**= exponent must be non-negative for %s target%s%s",
            type->kind == TYPE_BYTE ? "byte" : "int",
            name && *name ? " " : "", name && *name ? name : "");
    return true;
}


struct value_t *do_compare(int op, struct value_t *l, struct value_t *r) {
    if (!l || !r) return NULL;

    if (!(is_numeric(l) && is_numeric(r)) &&
        !(l->type == T_string && r->type == T_string) &&
        !(l->type == T_char && r->type == T_char) &&
        !(l->type == T_byte && r->type == T_byte)) {
        if (op == 3 || op == 4) {
            bool eq = value_equals(l, r);
            return newboolval((op == 4) ? eq : !eq);
        }
        yyerror("cannot compare %s and %s", typename_of(l), typename_of(r));
        return NULL;
    }

    if (is_numeric(l) && is_numeric(r)) {
        bool unordered = false;
        int cmp = compare_numeric(l, r, unordered);
        if (unordered) {
            /* IEEE 754: NaN is unequal to everything and unordered. */
            if (op == 3) return newboolval(true);
            return newboolval(false);
        }
        switch (op) {
            case 1: return newboolval(cmp > 0);
            case 2: return newboolval(cmp < 0);
            case 3: return newboolval(cmp != 0);
            case 4: return newboolval(cmp == 0);
            case 5: return newboolval(cmp >= 0);
            case 6: return newboolval(cmp <= 0);
            default: return NULL;
        }
    }

    int cmp = 0;
    if (l->type == T_char) {
        unsigned int lc = ((struct char_value_t *)l)->value;
        unsigned int rc = ((struct char_value_t *)r)->value;
        cmp = (lc < rc) ? -1 : (lc > rc ? 1 : 0);
    } else if (l->type == T_byte) {
        unsigned int lc = ((struct byte_value_t *)l)->value;
        unsigned int rc = ((struct byte_value_t *)r)->value;
        cmp = (lc < rc) ? -1 : (lc > rc ? 1 : 0);
    } else {
        cmp = std::strcmp(((struct string_value_t *)l)->value,
                          ((struct string_value_t *)r)->value);
        cmp = (cmp < 0) ? -1 : (cmp > 0 ? 1 : 0);
    }

    switch (op) {
        case 1: return newboolval(cmp > 0);
        case 2: return newboolval(cmp < 0);
        case 3: return newboolval(cmp != 0);
        case 4: return newboolval(cmp == 0);
        case 5: return newboolval(cmp >= 0);
        case 6: return newboolval(cmp <= 0);
        default: return NULL;
    }
}

namespace {

void collect_set_items(struct value_t *value,
                       std::vector<struct value_t *> &out) {
    if (!value)
        return;
    if (value->type == T_set) {
        set_values_in_order(((struct set_value_t *)value)->payload.get(),
                            out);
        return;
    }
    out.push_back(value);
}

struct value_t *make_set(const std::vector<struct value_t *> &items) {
    struct set_value_t *out = newsetval();
    for (struct value_t *item : items) {
        if (!dict_key_allowed(item)) {
            yyerror("set element must be a valid dict key, got %s",
                    typename_of(item));
            freeval((struct value_t *)out);
            return NULL;
        }
        bool added = false;
        std::shared_ptr<set_node> root =
            set_insert(out->payload->root, item, added);
        out->payload->root = std::move(root);
        if (added) {
            out->payload->order =
                deque_push_back_payload(out->payload->order, item);
            out->payload->size += 1;
        }
    }
    return (struct value_t *)out;
}

/*
 * Set union used by `|`: two enums build a new set, and a set on either
 * side keeps its members while inserting the other value or set members.
 */
struct value_t *set_union(struct value_t *left, struct value_t *right) {
    std::vector<struct value_t *> items;
    collect_set_items(left, items);
    collect_set_items(right, items);
    return make_set(items);
}

/*
 * Set intersection used by `&`: with another set keep common members, with
 * any other value keep members equal to it.
 */
struct value_t *set_intersection(struct value_t *left,
                                 struct value_t *right) {
    std::vector<struct value_t *> items;
    set_values_in_order(((struct set_value_t *)left)->payload.get(), items);
    std::vector<struct value_t *> kept;
    if (right && right->type == T_set) {
        const struct set_payload *payload =
            ((struct set_value_t *)right)->payload.get();
        for (struct value_t *item : items) {
            if (set_contains(payload, item))
                kept.push_back(item);
        }
    } else {
        for (struct value_t *item : items) {
            if (value_equals(item, right))
                kept.push_back(item);
        }
    }
    return make_set(kept);
}

struct value_t *repeat_string_value(struct value_t *text_value,
                                    struct value_t *count_value) {
    const std::string &text = ((struct string_value_t *)text_value)->value;
    const long long count = ((struct int_value_t *)count_value)->value;
    if (count <= 0 || text.empty())
        return newstrval("");
    const __int128 total = (__int128)text.size() * count;
    if (total > (__int128)std::string().max_size()) {
        yyerror("string repetition result is too large");
        return NULL;
    }
    std::string result;
    result.reserve((std::size_t)total);
    for (long long i = 0; i < count; ++i)
        result += text;
    return newstrval(result.c_str(), result.size());
}

} // namespace

static value_t *invoke_struct_method_args(value_t *receiver,
                                          const char *method_name,
                                          std::vector<value_t *> args);

static bool receiver_defines_method(const value_t *receiver,
                                    const char *method_name) {
    if (!receiver || !method_name)
        return false;
    const type_def *def = nullptr;
    if (receiver->type == T_struct)
        def = ((const struct struct_value_t *)receiver)->def;
    else if (receiver->type == T_enum)
        def = ((const struct enum_value_t *)receiver)->def;
    if (!def)
        return false;
    return structtype_method(def, method_name) != nullptr;
}

struct value_t *apply_binary_value(int op, struct value_t *l,
                                          struct value_t *r) {
    if (op == '+') {
        if (l->type == T_int && r->type == T_int) {
            long long x = ((struct int_value_t *)l)->value;
            long long y = ((struct int_value_t *)r)->value;
            return new_int_checked((__int128)x + y);
        }
        if (is_byte_int_pair(l, r)) {
            long long x = 0, y = 0;
            int_or_byte_value(l, x);
            int_or_byte_value(r, y);
            if (both_byte_values(l, r))
                return new_byte_trunc((__int128)x + y);
            return new_int_checked((__int128)x + y);
        }
        if (is_numeric(l) && is_numeric(r))
            return newfloatval(as_double(l) + as_double(r));
        if (l->type == T_string && r->type == T_string) {
            std::string s = ((struct string_value_t *)l)->value;
            s += ((struct string_value_t *)r)->value;
            return newstrval(s.c_str());
        }
        if ((l->type == T_string || l->type == T_char) &&
            (r->type == T_string || r->type == T_char)) {
            std::string s;
            if (l->type == T_string)
                s += ((struct string_value_t *)l)->value;
            else
                utf8_encode(((struct char_value_t *)l)->value, s);
            if (r->type == T_string)
                s += ((struct string_value_t *)r)->value;
            else
                utf8_encode(((struct char_value_t *)r)->value, s);
            return newstrval(s.c_str());
        }
        if (l->type == T_list && r->type == T_list) {
            struct list_value_t *ll = (struct list_value_t *)l;
            struct list_value_t *rl = (struct list_value_t *)r;
            const bool frozen = ll->payload && rl->payload &&
                                ll->payload->frozen && rl->payload->frozen;
            struct list_value_t *lv =
                frozen ? newtupleval() : newlistval();
            lv->payload->items.reserve(ll->payload->items.size() +
                                       rl->payload->items.size());
            for (size_t i = 0; i < ll->payload->items.size(); ++i)
                lv->payload->items.push_back(dupval(ll->payload->items[i]));
            for (size_t i = 0; i < rl->payload->items.size(); ++i)
                lv->payload->items.push_back(dupval(rl->payload->items[i]));
            return (struct value_t *)lv;
        }
        yyerror("cannot add %s and %s", typename_of(l), typename_of(r));
        return NULL;
    }

    if (op == '-') {
        if (!is_numeric(l) || !is_numeric(r)) {
            if (l->type == T_set || r->type == T_set) {
                yyerror("operator - is not supported for sets; use "
                        "std.set.difference");
            } else if (l->type == T_enum || r->type == T_enum) {
                yyerror("operator - is not supported for enums; use set "
                        "operations");
            } else {
                yyerror("cannot use %c on %s and %s", op, typename_of(l),
                        typename_of(r));
            }
            return NULL;
        }
        if (l->type == T_int && r->type == T_int) {
            long long x = ((struct int_value_t *)l)->value;
            long long y = ((struct int_value_t *)r)->value;
            return new_int_checked((__int128)x - y);
        }
        if (is_byte_int_pair(l, r)) {
            long long x = 0, y = 0;
            int_or_byte_value(l, x);
            int_or_byte_value(r, y);
            __int128 computed = (__int128)x - y;
            if (both_byte_values(l, r))
                return new_byte_trunc(computed);
            return new_int_checked(computed);
        }
        return newfloatval(as_double(l) - as_double(r));
    }

    if (op == '*') {
        if (l->type == T_string && r->type == T_int) {
            return repeat_string_value(l, r);
        }
        if (l->type == T_int && r->type == T_string) {
            return repeat_string_value(r, l);
        }
        if (!is_numeric(l) || !is_numeric(r)) {
            if (op == '-' &&
                (l->type == T_set || r->type == T_set)) {
                yyerror("operator - is not supported for sets; use "
                        "std.set.difference");
            } else if (op == '-' &&
                       (l->type == T_enum || r->type == T_enum)) {
                yyerror("operator - is not supported for enums; use set "
                        "operations");
            } else {
                yyerror("cannot use %c on %s and %s", op, typename_of(l),
                        typename_of(r));
            }
            return NULL;
        }
        if (l->type == T_int && r->type == T_int) {
            long long x = ((struct int_value_t *)l)->value;
            long long y = ((struct int_value_t *)r)->value;
            return new_int_checked(op == '-' ? (__int128)x - y
                                             : (__int128)x * y);
        }
        if (is_byte_int_pair(l, r)) {
            long long x = 0, y = 0;
            int_or_byte_value(l, x);
            int_or_byte_value(r, y);
            __int128 computed = op == '-' ? (__int128)x - y
                                          : (__int128)x * y;
            if (both_byte_values(l, r))
                return new_byte_trunc(computed);
            return new_int_checked(computed);
        }
        double x = as_double(l), y = as_double(r);
        return newfloatval(op == '-' ? x - y : x * y);
    }

    if (op == '/' || op == '%') {
        if (!is_numeric(l) || !is_numeric(r)) {
            yyerror(op == '/' ? "cannot divide %s by %s"
                              : "cannot take %s modulo %s",
                    typename_of(l), typename_of(r));
            return NULL;
        }
        if (as_double(r) == 0.0) {
            yyerror(op == '/' ? "division by zero" : "modulo by zero");
            return NULL;
        }
        if (l->type == T_int && r->type == T_int) {
            long long x = ((struct int_value_t *)l)->value;
            long long y = ((struct int_value_t *)r)->value;
            return new_int_checked(op == '/' ? (__int128)x / y
                                             : (__int128)x % y);
        }
        if (is_byte_int_pair(l, r)) {
            long long x = 0, y = 0;
            int_or_byte_value(l, x);
            int_or_byte_value(r, y);
            if (y == 0) {
                yyerror(op == '/' ? "division by zero" : "modulo by zero");
                return NULL;
            }
            __int128 computed = op == '/' ? (__int128)x / y
                                          : (__int128)x % y;
            if (both_byte_values(l, r))
                return new_byte_trunc(computed);
            return new_int_checked(computed);
        }
        return newfloatval(op == '/' ? as_double(l) / as_double(r)
                                     : std::fmod(as_double(l), as_double(r)));
    }

    if (op == 'P') {
        /* Protocol-typed receivers reach here without a static rewrite:
         * user overloads dispatch first, builtins keep the fast path. */
        if (receiver_defines_method(l, "op_pow"))
            return invoke_struct_method_args(l, "op_pow", {dupval(r)});
        if (receiver_defines_method(r, "op_rpow"))
            return invoke_struct_method_args(r, "op_rpow", {dupval(l)});
        if (!is_numeric(l) || !is_numeric(r)) {
            yyerror("** expects two numbers, got %s and %s", typename_of(l),
                    typename_of(r));
            return NULL;
        }
        if (l->type == T_int && r->type == T_int) {
            long long exponent = ((struct int_value_t *)r)->value;
            if (exponent >= 0)
                return apply_integer_power(
                    ((struct int_value_t *)l)->value, exponent);
        }
        if (is_byte_int_pair(l, r)) {
            long long base = 0, exponent = 0;
            int_or_byte_value(l, base);
            int_or_byte_value(r, exponent);
            if (both_byte_values(l, r))
                return new_byte_power(base, exponent);
            if (exponent >= 0)
                return apply_integer_power(base, exponent);
        }
        double base = as_double(l);
        double exponent = as_double(r);
        if (base == 0.0 && exponent < 0.0) {
            yyerror("division by zero");
            return NULL;
        }
        return newfloatval(std::pow(base, exponent));
    }

    if (op == '&' || op == '|' || op == '^') {
        const char *method = op == '&'
                                 ? "op_bitand"
                                 : (op == '|' ? "op_bitor" : "op_bitxor");
        if (receiver_defines_method(l, method))
            return invoke_struct_method_args(l, method, {dupval(r)});
        /* Set operators: enums joined by `|` form a set, `&` intersects. */
        if (op == '|' && l->type == T_enum && r->type == T_enum) {
            const struct enum_value_t *left_enum =
                (const struct enum_value_t *)l;
            const struct enum_value_t *right_enum =
                (const struct enum_value_t *)r;
            if (left_enum->def && right_enum->def &&
                left_enum->def != right_enum->def) {
                yyerror("cannot combine %s and %s with |", typename_of(l),
                        typename_of(r));
                return NULL;
            }
            return set_union(l, r);
        }
        if (op == '|' && (l->type == T_set || r->type == T_set))
            return set_union(l, r);
        if (op == '&' && l->type == T_set)
            return set_intersection(l, r);
        if (is_byte_int_pair(l, r)) {
            long long x = 0, y = 0;
            int_or_byte_value(l, x);
            int_or_byte_value(r, y);
            if (both_byte_values(l, r)) {
                unsigned int xb = (unsigned int)x & 0xFFu;
                unsigned int yb = (unsigned int)y & 0xFFu;
                if (op == '&') return newbyteval((xb & yb) & 0xFFu);
                if (op == '|') return newbyteval((xb | yb) & 0xFFu);
                return newbyteval((xb ^ yb) & 0xFFu);
            }
            if (op == '&') return newintval(x & y);
            if (op == '|') return newintval(x | y);
            return newintval(x ^ y);
        }
        if (l->type != T_int || r->type != T_int) {
            const bool set_operand =
                l->type == T_set || r->type == T_set;
            const bool enum_operand =
                l->type == T_enum || r->type == T_enum;
            const bool dict_operand =
                l->type == T_dict || r->type == T_dict;
            if (set_operand) {
                if (op == '^') {
                    yyerror("operator ^ is not supported for sets; use "
                            "std.set.union and std.set.intersect");
                } else if (op == '&') {
                    yyerror("set intersection requires a set on the left, "
                            "got %s", typename_of(l));
                } else {
                    yyerror("operator | is not supported for %s and %s",
                            typename_of(l), typename_of(r));
                }
            } else if (enum_operand) {
                if (op == '&' || op == '^') {
                    yyerror("operator %c is not supported for enums; "
                            "convert members to a set with a | b", op);
                } else {
                    yyerror("operator | combines members of the same enum "
                            "type, got %s and %s",
                            typename_of(l), typename_of(r));
                }
            } else if (dict_operand) {
                yyerror("operator %c is not supported for dicts; use "
                        "std.dict.merge", op);
            } else {
                yyerror("bitwise operator expects ints, got %s and %s",
                        typename_of(l), typename_of(r));
            }
            return NULL;
        }
        long long x = ((struct int_value_t *)l)->value;
        long long y = ((struct int_value_t *)r)->value;
        if (op == '&') return newintval(x & y);
        if (op == '|') return newintval(x | y);
        return newintval(x ^ y);
    }

    if (op == 's' || op == 'r' || op == 'z') {
        const char *method = op == 's'
                                 ? "op_shl"
                                 : (op == 'r' ? "op_shr" : "op_ushr");
        if (receiver_defines_method(l, method))
            return invoke_struct_method_args(l, method, {dupval(r)});
        long long x = 0, y = 0;
        bool left_byte = l->type == T_byte;
        if (!int_or_byte_value(l, x) || !int_or_byte_value(r, y)) {
            yyerror("shift operator expects ints, got %s and %s",
                    typename_of(l), typename_of(r));
            return NULL;
        }
        const long long limit = left_byte ? 8 : 64;
        if (y < 0 || y >= limit) {
            yyerror("shift count %lld out of range", y);
            return NULL;
        }
        if (left_byte) {
            unsigned int bits = (unsigned int)x & 0xFFu;
            if (r->type == T_byte) {
                if (op == 's')
                    return newbyteval((unsigned int)(bits << y) & 0xFFu);
                return newbyteval(bits >> y);
            }
            if (op == 's')
                return newintval((long long)(bits << y));
            return newintval((long long)(bits >> y));
        }
        if (op == 's')
            return newintval((long long)((unsigned long long)x << y));
        if (op == 'z')
            return newintval((long long)((unsigned long long)x >> y));
        return newintval(x >> y);
    }

    yyerror("unsupported compound assignment operator");
    return NULL;
}

static const char *compound_operator_method_name(int op) {
    switch (op) {
        case '+': return "op_add";
        case '-': return "op_sub";
        case '*': return "op_mul";
        case '/': return "op_div";
        case '%': return "op_mod";
        case 'P': return "op_pow";
        case '&': return "op_bitand";
        case '|': return "op_bitor";
        case '^': return "op_bitxor";
        case 's': return "op_shl";
        case 'r': return "op_shr";
        case 'z': return "op_ushr";
        default: return nullptr;
    }
}

static struct value_t *call_compound_operator_method(struct value_t *old,
                                                     struct value_t *rhs,
                                                     int op) {
    const char *method_name = compound_operator_method_name(op);
    if (!method_name || !old ||
        (old->type != T_struct && old->type != T_enum))
        return nullptr;
    const type_def *def =
        old->type == T_struct
            ? static_cast<const type_def *>(
                  ((struct struct_value_t *)old)->def)
            : static_cast<const type_def *>(
                  ((struct enum_value_t *)old)->def);
    if (!def)
        return nullptr;
    std::shared_ptr<function_def> method =
        structtype_method(def, method_name);
    if (!method || !method->code ||
        structtype_is_constructor(method.get()))
        return nullptr;
    struct value_t *callee = newmethodval(dupval(old), method);
    if (!callee)
        return nullptr;
    struct value_t *result =
        ski_call_function(callee, {dupval(rhs)});
    freeval(callee);
    return result;
}

struct value_t *apply_compound_value(int op, struct value_t *old,
                                     struct value_t *rhs) {
    if (struct value_t *method_result =
            call_compound_operator_method(old, rhs, op))
        return method_result;
    const bool old_byte = old && old->type == T_byte;
    struct value_t *result = apply_binary_value(op, old, rhs);
    if (!result)
        return NULL;
    /* Compound assignment stores back into the left operand's type, so a
     * byte lhs wraps even when the promoted operation produced an int. */
    if (old_byte && result->type == T_int) {
        long long n = ((struct int_value_t *)result)->value;
        freeval(result);
        return newbyteval((unsigned int)n & 0xFFu);
    }
    return result;
}

static void free_args(std::vector<struct value_t *> &args) {
    for (struct value_t *value : args)
        freeval(value);
    args.clear();
}

static void ensure_unique_list(struct list_value_t *list) {
    if (!list->payload) {
        list->payload = std::make_shared<list_payload>();
        return;
    }
    if (list->payload.use_count() == 1)
        return;

    std::shared_ptr<list_payload> copy = std::make_shared<list_payload>();
    copy->frozen = list->payload->frozen;
    copy->hash = list->payload->hash;
    copy->hash_valid = list->payload->hash_valid;
    copy->items.reserve(list->payload->items.size());
    for (size_t i = 0; i < list->payload->items.size(); ++i)
        copy->items.push_back(dupval(list->payload->items[i]));
    list->payload = std::move(copy);
}

static void ensure_unique_dict(struct dict_value_t *dict) {
    if (!dict->payload) {
        dict->payload = std::make_shared<dict_payload>();
        return;
    }
    if (dict->payload.use_count() == 1)
        return;

    std::shared_ptr<dict_payload> copy = std::make_shared<dict_payload>();
    copy->is_namespace = dict->payload->is_namespace;
    copy->logical_package = dict->payload->logical_package;
    copy->items.reserve(dict->payload->items.size());
    for (size_t i = 0; i < dict->payload->items.size(); ++i) {
        copy->items.push_back(std::make_pair(
            dupval(dict->payload->items[i].first),
            dupval(dict->payload->items[i].second)));
    }
    dict->payload = std::move(copy);
}

static void ensure_unique_container(struct value_t *container) {
    if (!container) return;
    if (container->type == T_list)
        ensure_unique_list((struct list_value_t *)container);
    else if (container->type == T_dict)
        ensure_unique_dict((struct dict_value_t *)container);
    else if (container->type == T_struct)
        ensure_unique_struct((struct struct_value_t *)container);
}

static struct value_t **index_slot_ptr(struct value_t *container,
                                       struct value_t *idx,
                                       bool field_access) {
    if (!container || !idx) return NULL;
    if (container->type == T_list) {
        if (idx->type != T_int) return NULL;
        long long i = ((struct int_value_t *)idx)->value;
        struct list_value_t *lv = (struct list_value_t *)container;
        if (i < 0)
            i += (long long)lv->payload->items.size();
        if (i < 0 || (unsigned long long)i >= lv->payload->items.size()) return NULL;
        return &lv->payload->items[(size_t)i];
    }
    if (container->type == T_dict) {
        struct dict_value_t *dv = (struct dict_value_t *)container;
        for (size_t i = 0; i < dv->payload->items.size(); ++i)
            if (dict_key_equals(dv->payload->items[i].first, idx))
                return &dv->payload->items[i].second;
    }
    if (container->type == T_struct) {
        if (!field_access) return NULL;
        if (idx->type != T_string) return NULL;
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (!sv->def || !sv->payload) return NULL;
        const char *name = ((struct string_value_t *)idx)->value;
        if (!private_member_access_allowed(name, sv->def->package.c_str())) {
            yyerror("private member %s", name);
            return NULL;
        }
        int field = structtype_field_index(sv->def, name);
        if (field < 0 || (size_t)field >= sv->payload->fields.size())
            return NULL;
        return &sv->payload->fields[(size_t)field];
    }
    return NULL;
}

static struct value_t *call_incdec_operator_method(struct value_t *old,
                                                   int delta) {
    if (!old || (old->type != T_struct && old->type != T_enum))
        return nullptr;
    /* `++x` is `x += 1` and `--x` is `x -= 1`; op_inc / op_dec stay available
     * as explicit protocol methods. */
    const char *method_name = delta > 0 ? "op_add" : "op_sub";
    const type_def *def =
        old->type == T_struct
            ? static_cast<const type_def *>(
                  ((struct struct_value_t *)old)->def)
            : static_cast<const type_def *>(
                  ((struct enum_value_t *)old)->def);
    if (!def)
        return nullptr;
    std::shared_ptr<function_def> method =
        structtype_method(def, method_name);
    if (!method || !method->code ||
        structtype_is_constructor(method.get()))
        return nullptr;
    struct value_t *callee = newmethodval(dupval(old), method);
    if (!callee)
        return nullptr;
    struct value_t *result =
        ski_call_function(callee, {newintval(1)});
    freeval(callee);
    return result;
}

struct value_t *apply_increment(struct value_t *v, int delta) {
    /* Keep the scalar fast path first: only structs/enums can define
     * op_add / op_sub. */
    if (v && v->type == T_int) {
        long long n = ((struct int_value_t *)v)->value;
        return new_int_checked((__int128)n + delta);
    }
    if (v && v->type == T_byte) {
        unsigned int n = ((struct byte_value_t *)v)->value;
        return newbyteval((unsigned int)(n + delta) & 0xFFu);
    }
    if (v && v->type == T_float) {
        double d = ((struct float_value_t *)v)->value;
        return newfloatval(d + (double)delta);
    }
    if (struct value_t *method_result =
            call_incdec_operator_method(v, delta))
        return method_result;
    yyerror("cannot %s %s", delta > 0 ? "increment" : "decrement",
            typename_of(v));
    return NULL;
}

static bool reject_enum_payload_write(struct value_t *container) {
    if (container && container->type == T_enum) {
        yyerror("enum payload fields are read-only");
        return true;
    }
    return false;
}

static bool reject_frozen_list_write(struct value_t *container) {
    if (container && container->type == T_list &&
        ((struct list_value_t *)container)->payload &&
        ((struct list_value_t *)container)->payload->frozen) {
        yyerror("cannot modify an immutable tuple");
        return true;
    }
    return false;
}

/*
 * Resolve the container that owns the final index of a write path.  Every
 * intermediate container is made unique before its child is inspected, so a
 * subsequent write cannot mutate a value that is still shared.
 */
static bool resolve_write_container(
    struct symbol *s, const std::vector<struct value_t *> &indices,
    const std::vector<bool> &fields, struct value_t *&container,
    std::vector<const void *> *path_payloads = NULL,
    std::vector<struct value_t *> *holds = NULL) {
    container = s ? s->val : NULL;
    if (reject_enum_payload_write(container) ||
        reject_frozen_list_write(container))
        return false;
    if (path_payloads)
        path_payloads->push_back(value_payload(container));
    for (size_t k = 0; k + 1 < indices.size(); ++k) {
        if (container->type == T_userdata) {
            struct userdata_value_t *userdata =
                (struct userdata_value_t *)container;
            if (!fields[k] || indices[k]->type != T_string ||
                !userdata->meta || !userdata->meta->get_field) {
                yyerror("invalid index assignment path");
                return false;
            }
            struct value_t *elem;
            if (userdata->meta->get_field_with_self) {
                elem = userdata->meta->get_field_with_self(
                    container, userdata->data.get(),
                    ((struct string_value_t *)indices[k])->value);
            } else {
                elem = userdata->meta->get_field(
                    userdata->data.get(),
                    ((struct string_value_t *)indices[k])->value);
            }
            if (!elem)
                return false;
            if (holds)
                holds->push_back(elem);
            container = elem;
            if (path_payloads)
                path_payloads->push_back(value_payload(container));
            continue;
        }
        if (reject_frozen_list_write(container))
            return false;
        ensure_unique_container(container);
        if (fields[k] && container->type == T_dict &&
            !((struct dict_value_t *)container)->payload->is_namespace) {
            yyerror("cannot access dict key with '.', use [\"...\"]");
            return false;
        }
        struct value_t **slot = index_slot_ptr(container, indices[k], fields[k]);
        if (!slot || !*slot) {
            yyerror("invalid index assignment path");
            return false;
        }
        struct value_t *elem = *slot;
        if (elem->type != T_list && elem->type != T_dict &&
            elem->type != T_struct) {
            yyerror("cannot index-assign into %s", typename_of(elem));
            return false;
        }
        container = elem;
        if (path_payloads)
            path_payloads->push_back(value_payload(container));
    }
    return true;
}

/* Calls an index protocol method (`at` / `set_at`) on a struct receiver.
 * Returns an owned result, or null after reporting an error. */
static value_t *invoke_index_method(value_t *receiver, value_t *index,
                                    value_t *value, const char *method_name) {
    if (!receiver || !method_name)
        return nullptr;
    const type_def *def = nullptr;
    if (receiver->type == T_struct) {
        const struct struct_value_t *sv =
            (const struct struct_value_t *)receiver;
        def = sv->def;
    } else if (receiver->type == T_enum) {
        const struct enum_value_t *ev =
            (const struct enum_value_t *)receiver;
        def = ev->def;
    }
    if (!def) {
        yyerror("invalid receiver for indexing");
        return nullptr;
    }
    std::shared_ptr<function_def> method =
        structtype_method(def, method_name);
    if (!method || structtype_is_constructor(method.get())) {
        yyerror("type %s does not implement %s", def->name.c_str(),
                method_name);
        return nullptr;
    }
    if (!private_member_access_allowed(method_name, def->package.c_str())) {
        yyerror("private member %s", method_name);
        return nullptr;
    }
    if (structtype_method_self_is_inout(method.get())) {
        yyerror("&self method %s cannot be used as a value", method_name);
        return nullptr;
    }
    struct ski_context *ctx = ski_context_current();
    if (!ctx || !ctx->call) {
        yyerror("no interpreter context for indexing");
        return nullptr;
    }
    value_t *callee = newmethodval(dupval(receiver), method);
    std::vector<value_t *> call_args;
    call_args.push_back(dupval(index));
    if (value)
        call_args.push_back(dupval(value));
    value_t *result = ctx->call(callee, std::move(call_args));
    freeval(callee);
    return result;
}

/* Calls a method on a struct/enum receiver with owned arguments.  The
 * argument vector is consumed on both success and failure. */
static value_t *invoke_struct_method_args(value_t *receiver,
                                          const char *method_name,
                                          std::vector<value_t *> args) {
    auto release = [&]() {
        for (value_t *arg : args)
            freeval(arg);
        args.clear();
    };
    if (!receiver || !method_name) {
        release();
        return nullptr;
    }
    const type_def *def = nullptr;
    if (receiver->type == T_struct) {
        const struct struct_value_t *sv =
            (const struct struct_value_t *)receiver;
        def = sv->def;
    } else if (receiver->type == T_enum) {
        const struct enum_value_t *ev =
            (const struct enum_value_t *)receiver;
        def = ev->def;
    }
    if (!def) {
        release();
        yyerror("invalid receiver for indexing");
        return nullptr;
    }
    std::shared_ptr<function_def> method =
        structtype_method(def, method_name);
    if (!method || structtype_is_constructor(method.get())) {
        release();
        yyerror("type %s does not implement %s", def->name.c_str(),
                method_name);
        return nullptr;
    }
    if (!private_member_access_allowed(method_name, def->package.c_str())) {
        release();
        yyerror("private member %s", method_name);
        return nullptr;
    }
    if (structtype_method_self_is_inout(method.get())) {
        release();
        yyerror("&self method %s cannot be used as a value", method_name);
        return nullptr;
    }
    struct ski_context *ctx = ski_context_current();
    if (!ctx || !ctx->call) {
        release();
        yyerror("no interpreter context for indexing");
        return nullptr;
    }
    value_t *callee = newmethodval(dupval(receiver), method);
    value_t *result = ctx->call(callee, std::move(args));
    freeval(callee);
    return result;
}

static bool wrapper_slice_length_runtime(value_t *container,
                                         long long &length) {
    if (!container || container->type != T_struct) {
        yyerror("cannot assign through this expression");
        return false;
    }
    const struct struct_value_t *sv =
        (const struct struct_value_t *)container;
    if (!sv->def) {
        yyerror("cannot assign through this expression");
        return false;
    }
    const char *method_name =
        structtype_method(sv->def, "slice_axis_length")
            ? "slice_axis_length"
            : "length";
    value_t *result =
        invoke_struct_method_args(container, method_name, {});
    if (!result)
        return false;
    if (result->type != T_int) {
        freeval(result);
        yyerror("slice length must be an integer");
        return false;
    }
    length = ((const struct int_value_t *)result)->value;
    freeval(result);
    return true;
}

static bool normalize_slice_assignment(value_t *container, value_t *bounds,
                                       long long &start_out,
                                       long long &stop_out,
                                       long long &step_out) {
    if (!bounds || bounds->type != T_list) {
        yyerror("invalid slice index descriptor");
        return false;
    }
    const struct list_value_t *lv = (const struct list_value_t *)bounds;
    if (!lv->payload || lv->payload->items.size() != 3) {
        yyerror("invalid slice index descriptor");
        return false;
    }
    auto read_bound = [](value_t *item, const char *name, bool &present,
                         long long &out) {
        present = false;
        out = 0;
        if (!item || item->type == T_null)
            return true;
        if (item->type != T_int) {
            yyerror("slice %s must be an integer or null, got %s", name,
                    typename_of(item));
            return false;
        }
        present = true;
        out = ((const struct int_value_t *)item)->value;
        return true;
    };
    bool start_present = false;
    bool stop_present = false;
    bool step_present = false;
    long long start = 0;
    long long stop = 0;
    long long step = 1;
    if (!read_bound(lv->payload->items[0], "start", start_present, start) ||
        !read_bound(lv->payload->items[1], "stop", stop_present, stop) ||
        !read_bound(lv->payload->items[2], "step", step_present, step))
        return false;

    long long length = 0;
    if (!wrapper_slice_length_runtime(container, length))
        return false;
    if (step_present && step == 0) {
        yyerror("slice step cannot be zero");
        return false;
    }
    if (step_present && step != 1) {
        yyerror("slice assignment with a step is not supported");
        return false;
    }

    const __int128 n = length;
    __int128 first = start_present ? start : 0;
    if (first < 0)
        first += n;
    if (first < 0)
        first = 0;
    else if (first > n)
        first = n;
    __int128 last = stop_present ? stop : n;
    if (last < 0)
        last += n;
    if (last < 0)
        last = 0;
    else if (last > n)
        last = n;
    if (last < first)
        last = first;
    start_out = (long long)first;
    stop_out = (long long)last;
    step_out = 1;
    return true;
}

struct normalized_slice {
    long long start = 0;
    long long stop = 0;
    long long step = 1;
};

/* Normalizes the evaluated `[start, stop, step]` descriptor with Python
 * slice rules.  Used by builtin containers and wrapper views. */
static bool normalize_slice_triplet(value_t *bounds, long long length,
                                    normalized_slice &out) {
    if (!bounds || bounds->type != T_list) {
        yyerror("invalid slice index descriptor");
        return false;
    }
    const struct list_value_t *lv = (const struct list_value_t *)bounds;
    if (!lv->payload || lv->payload->items.size() != 3) {
        yyerror("invalid slice index descriptor");
        return false;
    }
    auto read = [](value_t *item, const char *name, bool &present,
                   long long &number) {
        present = false;
        number = 0;
        if (!item || item->type == T_null)
            return true;
        if (item->type != T_int) {
            yyerror("slice %s must be an integer or null, got %s", name,
                    typename_of(item));
            return false;
        }
        present = true;
        number = ((const struct int_value_t *)item)->value;
        return true;
    };
    bool start_present = false;
    bool stop_present = false;
    bool step_present = false;
    long long start = 0;
    long long stop = 0;
    long long step = 1;
    if (!read(lv->payload->items[0], "start", start_present, start) ||
        !read(lv->payload->items[1], "stop", stop_present, stop) ||
        !read(lv->payload->items[2], "step", step_present, step))
        return false;
    if (!step_present)
        step = 1;
    if (step == 0) {
        yyerror("slice step cannot be zero");
        return false;
    }
    auto adjust = [length](long long index) {
        return index < 0 ? index + length : index;
    };
    if (step > 0) {
        long long first = start_present ? adjust(start) : 0;
        long long last = stop_present ? adjust(stop) : length;
        first = std::max(0LL, std::min(first, length));
        last = std::max(0LL, std::min(last, length));
        out.start = first;
        out.stop = last;
    } else {
        long long first = start_present ? adjust(start) : length - 1;
        long long last = stop_present ? adjust(stop) : -1;
        first = std::max(-1LL, std::min(first, length - 1));
        last = std::max(-1LL, std::min(last, length - 1));
        out.start = first;
        out.stop = last;
    }
    out.step = step;
    return true;
}

/* Assigns to a slice of a builtin list / bytes in place.  Consumes nothing
 * but duplicates what it stores; `value` stays owned by the caller. */
static bool assign_builtin_slice_in_place(value_t *container, value_t *bounds,
                                          value_t *value,
                                          value_t *&assigned_out) {
    if (reject_frozen_list_write(container))
        return false;
    if (container->type == T_list) {
        if (!value || value->type != T_list) {
            yyerror("list slice assignment expects a list, got %s",
                    value ? typename_of(value) : "null");
            return false;
        }
        struct list_value_t *list = (struct list_value_t *)container;
        const long long length =
            (long long)(list->payload ? list->payload->items.size() : 0);
        normalized_slice slice;
        if (!normalize_slice_triplet(bounds, length, slice))
            return false;
        /* Copy first: the right-hand side may share this payload. */
        std::vector<value_t *> incoming;
        for (value_t *item : ((struct list_value_t *)value)->payload->items)
            incoming.push_back(dupval(item));
        const std::vector<const void *> targets{value_payload(container)};
        for (value_t *item : incoming) {
            if (value_payload(item) && value_reaches_any(item, targets)) {
                for (value_t *other : incoming)
                    freeval(other);
                yyerror("recursive value would create a cycle");
                return false;
            }
        }
        ensure_unique_list(list);
        if (slice.step == 1) {
            list->payload->items.erase(
                list->payload->items.begin() + slice.start,
                list->payload->items.begin() + slice.stop);
            list->payload->items.insert(
                list->payload->items.begin() + slice.start,
                incoming.begin(), incoming.end());
        } else {
            std::vector<long long> positions;
            for (long long i = slice.start;
                 slice.step > 0 ? i < slice.stop : i > slice.stop;
                 i += slice.step)
                positions.push_back(i);
            if (positions.size() != incoming.size()) {
                for (value_t *item : incoming)
                    freeval(item);
                yyerror("slice assignment length mismatch: expected %zu, "
                        "got %zu",
                        positions.size(), incoming.size());
                return false;
            }
            for (std::size_t k = 0; k < positions.size(); ++k) {
                value_t *&slot =
                    list->payload->items[(std::size_t)positions[k]];
                freeval(slot);
                slot = incoming[k];
            }
        }
    } else if (container->type == T_bytes) {
        if (!value || value->type != T_bytes) {
            yyerror("bytes slice assignment expects bytes, got %s",
                    value ? typename_of(value) : "null");
            return false;
        }
        const std::string incoming =
            ((struct bytes_value_t *)value)->value.read();
        std::string &data = ((struct bytes_value_t *)container)->value.write();
        const long long length = (long long)data.size();
        normalized_slice slice;
        if (!normalize_slice_triplet(bounds, length, slice))
            return false;
        if (slice.step == 1) {
            data.replace((std::size_t)slice.start,
                         (std::size_t)(slice.stop - slice.start), incoming);
        } else {
            std::vector<long long> positions;
            for (long long i = slice.start;
                 slice.step > 0 ? i < slice.stop : i > slice.stop;
                 i += slice.step)
                positions.push_back(i);
            if (positions.size() != incoming.size()) {
                yyerror("slice assignment length mismatch: expected %zu, "
                        "got %zu",
                        positions.size(), incoming.size());
                return false;
            }
            for (std::size_t k = 0; k < positions.size(); ++k)
                data[(std::size_t)positions[k]] = incoming[k];
        }
    } else {
        yyerror("cannot assign through this expression");
        return false;
    }
    assigned_out = dupval(value);
    return true;
}

static value_t *invoke_slice_range(value_t *container, long long start,
                                   long long stop, long long step) {
    std::vector<value_t *> args{newintval(start), newintval(stop),
                                newintval(step)};
    return invoke_struct_method_args(container, "slice_range",
                                     std::move(args));
}

static value_t *invoke_set_slice_range(value_t *container, long long start,
                                       long long stop, long long step,
                                       value_t *value) {
    std::vector<value_t *> args{newintval(start), newintval(stop),
                                newintval(step), dupval(value)};
    return invoke_struct_method_args(container, "set_slice_range",
                                     std::move(args));
}

static bool replace_struct_payload(value_t *container, value_t *updated) {
    if (!container || container->type != T_struct || !updated ||
        updated->type != T_struct)
        return false;
    struct struct_value_t *target = (struct struct_value_t *)container;
    struct struct_value_t *source = (struct struct_value_t *)updated;
    if (!target->def || target->def != source->def || !source->payload)
        return false;
    target->payload = std::move(source->payload);
    return true;
}

/* Assigns through an index/field slot.  Ownership of `val` is consumed. */
static struct value_t *write_member_value(struct value_t *container,
                                          struct value_t *idx,
                                          struct value_t *val,
                                          bool field_access) {
    struct value_t *ret = NULL;

    if (reject_enum_payload_write(container) ||
        reject_frozen_list_write(container))
        return NULL;

    if (container->type == T_list) {
        if (field_access) {
            yyerror("cannot access a list field with '.'");
        } else if (idx->type != T_int) {
            yyerror("list index must be an integer, got %s", typename_of(idx));
        } else {
            long long i = ((struct int_value_t *)idx)->value;
            const long long original = i;
            struct list_value_t *lv = (struct list_value_t *)container;
            if (i < 0)
                i += (long long)lv->payload->items.size();
            if (i < 0 || (unsigned long long)i >= lv->payload->items.size()) {
                yyerror("list index %lld out of range", original);
            } else {
                ensure_unique_list(lv);
                freeval(lv->payload->items[(size_t)i]);
                lv->payload->items[(size_t)i] = val;
                val = NULL;
                ret = dupval(lv->payload->items[(size_t)i]);
            }
        }
    } else if (container->type == T_dict) {
        struct dict_value_t *dv = (struct dict_value_t *)container;
        if (field_access && !dv->payload->is_namespace) {
            yyerror("cannot access dict key with '.', use [\"...\"]");
        } else if (!dict_key_allowed(idx)) {
            yyerror("%s, got %s", dict_key_error(), typename_of(idx));
        } else {
            ensure_unique_dict(dv);
            int found = dict_find_index(dv, idx);
            if (found >= 0) {
                freeval(dv->payload->items[(size_t)found].second);
                dv->payload->items[(size_t)found].second = val;
                val = NULL;
                ret = dupval(dv->payload->items[(size_t)found].second);
            } else {
                dict_append_item(dv, dupval(idx), val);
                val = NULL;
                ret = dupval(dv->payload->items.back().second);
            }
        }
    } else if (container->type == T_struct) {
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (!field_access) {
            if (!sv->def) {
                yyerror("invalid struct value");
                freeval(val);
                return NULL;
            }
            value_t *updated =
                invoke_index_method(container, idx, val, "set_at");
            if (updated) {
                const bool ok = replace_struct_payload(container, updated);
                freeval(updated);
                if (ok) {
                    ret = dupval(val);
                } else {
                    yyerror("set_at must return %s",
                            sv->def->name.c_str());
                }
            }
            freeval(val);
            return ret;
        }
        const char *name = idx->type == T_string
                               ? ((struct string_value_t *)idx)->value
                               : nullptr;
        const char *private_owner = sv->def ? sv->def->package.c_str() : nullptr;
        if (!private_member_access_allowed(name, private_owner)) {
            yyerror("private member %s", name ? name : "");
        } else if (idx->type != T_string) {
            yyerror("struct field name must be a string, got %s",
                    typename_of(idx));
        } else {
            int field = sv->def ? structtype_field_index(sv->def, name) : -1;
            if (field < 0 || !sv->def ||
                (size_t)field >= sv->def->fields.size()) {
                yyerror("field %s not found in %s", name,
                        sv->def ? sv->def->name.c_str() : "struct");
            } else {
                const type_constraint &field_type =
                    sv->def->fields[(size_t)field].type;
                value_t *current =
                    sv->payload &&
                            (size_t)field < sv->payload->fields.size()
                        ? sv->payload->fields[(size_t)field]
                        : NULL;
                val = coerce_store_value(&field_type, current, val);
                if (!val)
                    return NULL;
                if (!type_constraint_matches(&field_type, val)) {
                    yyerror("field %s of %s expects %s, got %s", name,
                            sv->def->name.c_str(),
                            type_constraint_name(&field_type),
                            typename_of(val));
                } else {
                    ensure_unique_struct(sv);
                    if (!sv->payload ||
                        (size_t)field >= sv->payload->fields.size()) {
                        yyerror("invalid struct field assignment");
                    } else {
                        freeval(sv->payload->fields[(size_t)field]);
                        sv->payload->fields[(size_t)field] = val;
                        val = NULL;
                        ret = dupval(sv->payload->fields[(size_t)field]);
                    }
                }
            }
        }
    } else if (container->type == T_bytes) {
        if (idx->type != T_int) {
            yyerror("bytes index must be an integer, got %s", typename_of(idx));
        } else if (val->type != T_int && val->type != T_byte) {
            yyerror("bytes value must be byte or int, got %s",
                    typename_of(val));
        } else {
            long long i = ((struct int_value_t *)idx)->value;
            const long long original = i;
            long long byte = val->type == T_byte
                                 ? (long long)((struct byte_value_t *)val)->value
                                 : ((struct int_value_t *)val)->value;
            std::string &data = ((struct bytes_value_t *)container)->value.write();
            if (i < 0)
                i += (long long)data.size();
            if (i < 0 || (unsigned long long)i >= data.size()) {
                yyerror("bytes index %lld out of range", original);
            } else if (byte < 0 || byte > 255) {
                yyerror("bytes value %lld out of range", byte);
            } else {
                data[(size_t)i] = (char)(unsigned char)byte;
                ret = newbyteval((unsigned int)byte);
            }
        }
    } else if (container->type == T_userdata) {
        struct userdata_value_t *userdata =
            (struct userdata_value_t *)container;
        if (is_weak_value(container)) {
            yyerror("cannot write through a weak reference; upgrade it first");
            freeval(val);
            return NULL;
        }
        if (value_t *target = ref_generic_target(container)) {
            /* The target is owned by the ref object; write through it so
             * COW detach updates the object in place.  The inner write
             * consumes `val`. */
            return write_member_value(target, idx, val, field_access);
        }
        if (!field_access) {
            yyerror("cannot index-assign into %s", typename_of(container));
        } else if (idx->type != T_string) {
            yyerror("%s field name must be a string, got %s",
                    typename_of(container), typename_of(idx));
        } else if (!userdata->meta || !userdata->meta->set_field) {
            yyerror("%s fields are read-only", typename_of(container));
        } else if (userdata->meta->set_field(
                       userdata->data.get(),
                       ((struct string_value_t *)idx)->value, val)) {
            ret = dupval(val);
        }
    } else {
        yyerror("cannot index-assign into %s", typename_of(container));
    }

    freeval(val);
    return ret;
}

static struct value_t *increment_member_value(struct value_t *container,
                                              struct value_t *idx, int delta,
                                              bool prefix, bool field_access) {
    struct value_t *ret = NULL;

    if (reject_enum_payload_write(container) ||
        reject_frozen_list_write(container))
        return NULL;

    if (container->type == T_list) {
        if (field_access) {
            yyerror("cannot access a list field with '.'");
        } else if (idx->type != T_int) {
            yyerror("list index must be an integer, got %s", typename_of(idx));
        } else {
            long long i = ((struct int_value_t *)idx)->value;
            const long long original = i;
            struct list_value_t *lv = (struct list_value_t *)container;
            if (i < 0)
                i += (long long)lv->payload->items.size();
            if (i < 0 || (unsigned long long)i >= lv->payload->items.size()) {
                yyerror("list index %lld out of range", original);
            } else {
                ensure_unique_list(lv);
                struct value_t **slot = &lv->payload->items[(size_t)i];
                struct value_t *newv = apply_increment(*slot, delta);
                if (newv) {
                    ret = prefix ? dupval(newv) : dupval(*slot);
                    freeval(*slot);
                    *slot = newv;
                }
            }
        }
    } else if (container->type == T_dict) {
        struct dict_value_t *dv = (struct dict_value_t *)container;
        if (field_access && !dv->payload->is_namespace) {
            yyerror("cannot access dict key with '.', use [\"...\"]");
        } else if (!dict_key_allowed(idx)) {
            yyerror("%s, got %s", dict_key_error(), typename_of(idx));
        } else {
            ensure_unique_dict(dv);
            int index = dict_find_index(dv, idx);
            if (index >= 0) {
                struct value_t *old =
                    dv->payload->items[(size_t)index].second;
                struct value_t *newv = apply_increment(old, delta);
                if (newv) {
                    ret = prefix ? dupval(newv) : dupval(old);
                    freeval(old);
                    dv->payload->items[(size_t)index].second = newv;
                }
            } else {
                yyerror("key not found");
            }
        }
    } else if (container->type == T_struct) {
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (!field_access) {
            if (!sv->def) {
                yyerror("invalid struct value");
                return NULL;
            }
            value_t *old = invoke_index_method(container, idx, nullptr, "at");
            if (!old)
                return NULL;
            value_t *newv = apply_increment(old, delta);
            if (!newv) {
                freeval(old);
                return NULL;
            }
            ret = prefix ? dupval(newv) : dupval(old);
            freeval(old);
            value_t *updated =
                invoke_index_method(container, idx, newv, "set_at");
            freeval(newv);
            if (!updated) {
                freeval(ret);
                return NULL;
            }
            const bool ok = replace_struct_payload(container, updated);
            freeval(updated);
            if (!ok) {
                freeval(ret);
                yyerror("set_at must return %s", sv->def->name.c_str());
                return NULL;
            }
            return ret;
        }
        const char *name = idx->type == T_string
                               ? ((struct string_value_t *)idx)->value
                               : nullptr;
        const char *private_owner = sv->def ? sv->def->package.c_str() : nullptr;
        if (!private_member_access_allowed(name, private_owner)) {
            yyerror("private member %s", name ? name : "");
        } else if (idx->type != T_string) {
            yyerror("struct field name must be a string, got %s",
                    typename_of(idx));
        } else {
            int field = sv->def ? structtype_field_index(sv->def, name) : -1;
            if (field < 0 || !sv->def ||
                (size_t)field >= sv->def->fields.size()) {
                yyerror("field %s not found in %s", name,
                        sv->def ? sv->def->name.c_str() : "struct");
            } else {
                ensure_unique_struct(sv);
                if (!sv->payload ||
                    (size_t)field >= sv->payload->fields.size()) {
                    yyerror("invalid struct field assignment");
                } else {
                    struct value_t *old =
                        sv->payload->fields[(size_t)field];
                    struct value_t *newv = apply_increment(old, delta);
                    if (newv &&
                        !type_constraint_matches(
                            &sv->def->fields[(size_t)field].type, newv)) {
                        yyerror("field %s of %s expects %s, got %s", name,
                                sv->def->name.c_str(),
                                type_constraint_name(
                                    &sv->def->fields[(size_t)field].type),
                                typename_of(newv));
                        freeval(newv);
                    } else if (newv) {
                        ret = prefix ? dupval(newv) : dupval(old);
                        freeval(old);
                        sv->payload->fields[(size_t)field] = newv;
                    }
                }
            }
        }
    } else if (container->type == T_bytes) {
        if (idx->type != T_int) {
            yyerror("bytes index must be an integer, got %s", typename_of(idx));
        } else {
            long long i = ((struct int_value_t *)idx)->value;
            const long long original = i;
            std::string &data = ((struct bytes_value_t *)container)->value.write();
            if (i < 0)
                i += (long long)data.size();
            if (i < 0 || (unsigned long long)i >= data.size()) {
                yyerror("bytes index %lld out of range", original);
            } else {
                long long old = (unsigned char)data[(size_t)i];
                long long updated = (old + delta) & 0xFF;
                ret = newbyteval((unsigned int)(prefix ? updated : old));
                data[(size_t)i] = (char)(unsigned char)updated;
            }
        }
    } else {
        yyerror("cannot index-assign into %s", typename_of(container));
    }

    return ret;
}



struct path_payload_guard {
    std::vector<const void *> &paths;
    explicit path_payload_guard(std::vector<const void *> &p) : paths(p) {}
    ~path_payload_guard() { paths.pop_back(); }
};

/*
 * Walk an assignment path in place.  Containers are mutated in place (COW
 * payloads detach first); `Indexable` struct wrappers are updated through
 * `at` / `set_at` and their payload is swapped into the existing struct value
 * so slot/param/upvalue views and ref targets all observe the result.
 */
static bool assign_chain_in_place(value_t *container,
                                  const std::vector<value_t *> &indices,
                                  const std::vector<bool> &fields,
                                  const std::vector<bool> &slices,
                                  size_t pos,
                                  value_t *value,
                                  std::vector<const void *> &path_payloads,
                                  value_t *&assigned_out) {
    if (!container || pos >= indices.size()) {
        yyerror("invalid index assignment path");
        return false;
    }
    path_payloads.push_back(value_payload(container));
    path_payload_guard guard(path_payloads);

    struct value_t *idx = indices[pos];
    const bool field_access = fields[pos];
    const bool slice_access = pos < slices.size() && slices[pos];
    const bool final = pos + 1 == indices.size();
    if (container->type == T_userdata) {
        if (is_weak_value(container)) {
            yyerror("cannot write through a weak reference; upgrade it first");
            return false;
        }
        if (value_t *target = ref_generic_target(container)) {
            return assign_chain_in_place(target, indices, fields, slices,
                                         pos, value, path_payloads,
                                         assigned_out);
        }
        ref_object *object = ref_target(container);
        if (object && object->def && !object->value) {
            value_t *synthetic = newstructval(object->def, object->payload);
            const bool ok = assign_chain_in_place(
                synthetic, indices, fields, slices, pos, value, path_payloads,
                assigned_out);
            if (ok && !ref_replace_target(container, synthetic))
                freeval(synthetic);
            else
                freeval(synthetic);
            return ok;
        }
        if (!final) {
            struct userdata_value_t *userdata =
                (struct userdata_value_t *)container;
            if (slice_access) {
                yyerror("cannot assign through this expression");
                return false;
            }
            if (!field_access || idx->type != T_string || !userdata->meta ||
                !userdata->meta->get_field) {
                yyerror("invalid index assignment path");
                return false;
            }
            value_t *elem = userdata->meta->get_field_with_self
                                ? userdata->meta->get_field_with_self(
                                      container, userdata->data.get(),
                                      ((struct string_value_t *)idx)->value)
                                : userdata->meta->get_field(
                                      userdata->data.get(),
                                      ((struct string_value_t *)idx)->value);
            if (!elem)
                return false;
            const bool ok = assign_chain_in_place(
                elem, indices, fields, slices, pos + 1, value, path_payloads,
                assigned_out);
            freeval(elem);
            return ok;
        }
    }

    if (slice_access) {
        if (container->type == T_list || container->type == T_bytes) {
            if (!final) {
                yyerror("cannot assign through this expression");
                return false;
            }
            return assign_builtin_slice_in_place(container, idx, value,
                                                 assigned_out);
        }
        if (container->type == T_string) {
            yyerror("string slice is not assignable");
            return false;
        }
        if (container->type != T_struct) {
            yyerror("cannot assign through this expression");
            return false;
        }
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (!sv->def) {
            yyerror("cannot assign through this expression");
            return false;
        }
        long long start = 0;
        long long stop = 0;
        long long step = 1;
        if (!normalize_slice_assignment(container, idx, start, stop, step))
            return false;
        if (final) {
            if (value_payload(value) &&
                value_reaches_any(value, path_payloads)) {
                yyerror("recursive value would create a cycle");
                return false;
            }
            value_t *updated =
                invoke_set_slice_range(container, start, stop, step, value);
            if (!updated)
                return false;
            const bool replaced =
                replace_struct_payload(container, updated);
            freeval(updated);
            if (!replaced) {
                yyerror("set_slice_range must return %s",
                        sv->def->name.c_str());
                return false;
            }
            assigned_out = dupval(value);
            return true;
        }
        value_t *child = invoke_slice_range(container, start, stop, step);
        if (!child)
            return false;
        if (!assign_chain_in_place(child, indices, fields, slices, pos + 1,
                                   value, path_payloads, assigned_out)) {
            freeval(child);
            return false;
        }
        value_t *updated =
            invoke_set_slice_range(container, start, stop, step, child);
        freeval(child);
        if (!updated)
            return false;
        const bool replaced = replace_struct_payload(container, updated);
        freeval(updated);
        if (!replaced) {
            yyerror("set_slice_range must return %s", sv->def->name.c_str());
            return false;
        }
        return true;
    }

    if (container->type == T_struct && !field_access && idx) {
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (sv->def) {
            std::shared_ptr<function_def> set_method =
                structtype_method(sv->def, "set_at");
            if (set_method && !structtype_is_constructor(set_method.get())) {
                if (final) {
                    if (value_payload(value) &&
                        value_reaches_any(value, path_payloads)) {
                        yyerror("recursive value would create a cycle");
                        return false;
                    }
                    value_t *stored = write_member_value(
                        container, idx, dupval(value), false);
                    if (!stored)
                        return false;
                    assigned_out = stored;
                    return true;
                }
                std::shared_ptr<function_def> at_method =
                    structtype_method(sv->def, "at");
                if (!at_method ||
                    structtype_is_constructor(at_method.get())) {
                    yyerror("invalid index assignment path");
                    return false;
                }
                value_t *child =
                    invoke_index_method(container, idx, nullptr, "at");
                if (!child)
                    return false;
                if (!assign_chain_in_place(child, indices, fields, slices,
                                           pos + 1, value, path_payloads,
                                           assigned_out)) {
                    freeval(child);
                    return false;
                }
                value_t *updated =
                    invoke_index_method(container, idx, child, "set_at");
                freeval(child);
                if (!updated)
                    return false;
                const bool replaced =
                    replace_struct_payload(container, updated);
                freeval(updated);
                if (!replaced) {
                    yyerror("set_at must return %s", sv->def->name.c_str());
                    return false;
                }
                return true;
            }
        }
        if (!final) {
            yyerror("type %s does not support index assignment",
                    sv->def ? sv->def->name.c_str() : "struct");
            return false;
        }
    }

    if (reject_enum_payload_write(container) ||
        reject_frozen_list_write(container))
        return false;

    if (final) {
        if (value_payload(value) &&
            value_reaches_any(value, path_payloads)) {
            yyerror("recursive value would create a cycle");
            return false;
        }
        value_t *stored =
            write_member_value(container, idx, dupval(value), field_access);
        if (!stored)
            return false;
        assigned_out = stored;
        return true;
    }

    ensure_unique_container(container);
    if (field_access && container->type == T_dict &&
        !((struct dict_value_t *)container)->payload->is_namespace) {
        yyerror("cannot access dict key with '.', use [\"...\"]");
        return false;
    }
    struct value_t **slot = index_slot_ptr(container, idx, field_access);
    if (!slot || !*slot) {
        yyerror("invalid index assignment path");
        return false;
    }
    value_t *child = *slot;
    if (child->type != T_list && child->type != T_dict &&
        child->type != T_struct && child->type != T_userdata) {
        yyerror("cannot index-assign into %s", typename_of(child));
        return false;
    }
    return assign_chain_in_place(child, indices, fields, slices, pos + 1,
                                 value, path_payloads, assigned_out);
}

static value_t *assign_index_resolved(struct symbol *s,
                                      const char *base_name,
                                      std::vector<value_t *> &indices,
                                      const std::vector<bool> &fields,
                                      const std::vector<bool> &slices,
                                      value_t *value) {
    if (!s || !s->val) {
        yyerror("symbol not found %s", base_name ? base_name : "");
        freeval(value);
        free_args(indices);
        return NULL;
    }
    std::vector<const void *> path_payloads;
    value_t *assigned = NULL;
    if (!assign_chain_in_place(s->val, indices, fields, slices, 0, value,
                               path_payloads, assigned)) {
        freeval(assigned);
        freeval(value);
        free_args(indices);
        return NULL;
    }
    freeval(value);
    free_args(indices);
    return assigned;
}

value_t *assign_index_values(const char *base_name,
                             std::vector<value_t *> &indices,
                             const std::vector<bool> &fields,
                             value_t *value) {
    static const std::vector<bool> no_slices;
    return assign_index_resolved(lookupsym(base_name), base_name,
                                 indices, fields, no_slices, value);
}

value_t *assign_index_symbol(struct symbol *base, const char *base_name,
                             std::vector<value_t *> &indices,
                             const std::vector<bool> &fields,
                             const std::vector<bool> &slices,
                             value_t *value) {
    return assign_index_resolved(base, base_name, indices, fields, slices,
                                 value);
}

value_t *assign_dict_index_fast(value_t *container, value_t *key,
                                value_t *value) {
    if (!container || container->type != T_dict || !key || !value) {
        freeval(key);
        freeval(value);
        return NULL;
    }
    struct dict_value_t *dv = (struct dict_value_t *)container;
    if (!dict_key_allowed(key)) {
        yyerror("%s, got %s", dict_key_error(), typename_of(key));
        freeval(key);
        freeval(value);
        return NULL;
    }
    /*
     * The generic path rejects values that would make the dictionary reach
     * itself.  Scalars cannot form a cycle, so only inspect container values.
     */
    if (value_payload(value)) {
        std::vector<const void *> targets;
        targets.push_back(dv->payload.get());
        if (value_reaches_any(value, targets)) {
            yyerror("recursive value would create a cycle");
            freeval(key);
            freeval(value);
            return NULL;
        }
    }
    ensure_unique_dict(dv);
    auto &items = dv->payload->items;
    int found = dict_find_index(dv, key);
    if (found >= 0) {
        freeval(items[(size_t)found].second);
        items[(size_t)found].second = value;
        value_t *ret = dupval(value);
        freeval(key);
        return ret;
    }
    dict_append_item(dv, key, value);
    return dupval(items.back().second);
}

static value_t *compound_index_resolved(struct symbol *s,
                                        const char *base_name, int op,
                                        std::vector<value_t *> &indices,
                                        const std::vector<bool> &fields,
                                        value_t *value) {
    if (!s || !s->val) {
        yyerror("symbol not found %s", base_name ? base_name : "");
        freeval(value);
        free_args(indices);
        return NULL;
    }
    struct value_t *container = NULL;
    std::vector<struct value_t *> holds;
    if (!resolve_write_container(s, indices, fields, container, NULL,
                                 &holds)) {
        free_args(holds);
        freeval(value);
        free_args(indices);
        return NULL;
    }

    struct value_t *idx = indices.back();
    if (op == 'P' && fields.back() && container->type == T_struct &&
        idx->type == T_string) {
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (sv->def) {
            int field = structtype_field_index(
                sv->def, ((struct string_value_t *)idx)->value);
            if (field >= 0 && (size_t)field < sv->def->fields.size() &&
                power_rejects_negative_target(
                    &sv->def->fields[(size_t)field].type, base_name, value)) {
                free_args(holds);
                freeval(value);
                free_args(indices);
                return NULL;
            }
        }
    }
    struct value_t *old = read_member_value(container, idx, fields.back());
    if (!old) {
        free_args(holds);
        freeval(value);
        free_args(indices);
        return NULL;
    }
    struct value_t *result = apply_compound_value(op, old, value);
    freeval(old);
    freeval(value);
    if (!result) {
        free_args(holds);
        free_args(indices);
        return NULL;
    }

    struct value_t *ret =
        write_member_value(container, idx, result, fields.back());
    free_args(holds);
    free_args(indices);
    return ret;
}

value_t *compound_index_values(const char *base_name, int op,
                               std::vector<value_t *> &indices,
                               const std::vector<bool> &fields,
                               value_t *value) {
    return compound_index_resolved(lookupsym(base_name), base_name, op,
                                   indices, fields, value);
}

value_t *compound_index_symbol(struct symbol *base, const char *base_name,
                               int op, std::vector<value_t *> &indices,
                               const std::vector<bool> &fields,
                               value_t *value) {
    return compound_index_resolved(base, base_name, op, indices, fields,
                                   value);
}

static value_t *increment_index_resolved(struct symbol *s,
                                         const char *base_name, int delta,
                                         bool prefix,
                                         std::vector<value_t *> &indices,
                                         const std::vector<bool> &fields) {
    if (!s || !s->val) {
        yyerror("symbol not found %s", base_name ? base_name : "");
        free_args(indices);
        return NULL;
    }
    struct value_t *container = NULL;
    std::vector<struct value_t *> holds;
    if (!resolve_write_container(s, indices, fields, container, NULL,
                                 &holds)) {
        free_args(holds);
        free_args(indices);
        return NULL;
    }

    struct value_t *ret = increment_member_value(
        container, indices.back(), delta, prefix, fields.back());
    free_args(holds);
    free_args(indices);
    return ret;
}

value_t *increment_index_values(const char *base_name, int delta,
                                bool prefix,
                                std::vector<value_t *> &indices,
                                const std::vector<bool> &fields) {
    return increment_index_resolved(lookupsym(base_name), base_name, delta,
                                    prefix, indices, fields);
}

value_t *increment_index_symbol(struct symbol *base, const char *base_name,
                                int delta, bool prefix,
                                std::vector<value_t *> &indices,
                                const std::vector<bool> &fields) {
    return increment_index_resolved(base, base_name, delta, prefix,
                                    indices, fields);
}


struct value_t *default_value_for_type(
    const struct type_constraint *type) {
    if (type && type->nullable)
        return newnull();
    enum type_constraint_kind kind = type ? type->kind : TYPE_ANY;
    switch (kind) {
        case TYPE_INT:
        case TYPE_NUMBER:
            return newintval(0);
        case TYPE_FLOAT:
            return newfloatval(0.0);
        case TYPE_BOOL:
            return newboolval(false);
        case TYPE_STRING:
            return newstrval("");
        case TYPE_CHAR:
            return newcharval(0);
        case TYPE_BYTE:
            return newbyteval(0);
        case TYPE_BYTES:
            return newbytesval(std::string());
        case TYPE_LIST:
            return (struct value_t *)newlistval();
        case TYPE_DICT:
            return (struct value_t *)newdictval();
        case TYPE_DEQUE:
            return (struct value_t *)newdequeval();
        case TYPE_SET:
            return (struct value_t *)newsetval();
        case TYPE_NULL:
        case TYPE_VOID:
        case TYPE_ANY:
            return newnull();
        case TYPE_FUNCTION:
        case TYPE_BUILTIN:
        case TYPE_CALLABLE:
        case TYPE_USERDATA:
        case TYPE_INVALID:
        default:
            return NULL;
    }
}


struct value_t *upvalue_cell_value(const struct upvalue_cell *cell) {
    if (!cell)
        return NULL;
    return cell->slot ? *cell->slot : cell->value;
}

void close_upvalue_cell(struct upvalue_cell &cell) {
    if (!cell.slot)
        return;
    cell.value = *cell.slot;
    *cell.slot = NULL;
    cell.slot = nullptr;
}

struct value_t *upvalue_load(const struct upvalue_cell *cell) {
    struct value_t *value = upvalue_cell_value(cell);
    return value ? dupval(value) : NULL;
}

struct value_t *upvalue_store(struct upvalue_cell *cell,
                              struct value_t *value) {
    if (!cell || !value) {
        freeval(value);
        return NULL;
    }
    if (value->type == T_return || value->type == T_break ||
        value->type == T_continue)
        return value;
    string_refresh_cache(upvalue_cell_value(cell), value);
    if (cell->is_const) {
        yyerror("cannot assign to constant %s", cell->name.c_str());
        freeval(value);
        return NULL;
    }
    if (cell->type && !validate_type_constraint(cell->type)) {
        freeval(value);
        return NULL;
    }
    if (cell->type) {
        value = coerce_store_value(cell->type, upvalue_cell_value(cell),
                                   value);
        if (!value)
            return NULL;
    }
    if (cell->type && !type_constraint_matches(cell->type, value)) {
        yyerror("variable %s expects %s, got %s", cell->name.c_str(),
                type_constraint_name(cell->type), typename_of(value));
        freeval(value);
        return NULL;
    }
    freeval(upvalue_cell_value(cell));
    if (cell->slot)
        *cell->slot = value;
    else
        cell->value = value;
    return dupval(value);
}

struct value_t *upvalue_compound(struct upvalue_cell *cell, int op,
                                 struct value_t *value) {
    if (!cell || !value) {
        freeval(value);
        return NULL;
    }
    if (op == 'P' &&
        power_rejects_negative_target(cell->type, cell->name.c_str(), value)) {
        freeval(value);
        return NULL;
    }
    struct value_t *result =
        apply_compound_value(op, upvalue_cell_value(cell), value);
    freeval(value);
    if (!result)
        return NULL;
    if (cell->is_const) {
        yyerror("cannot assign to constant %s", cell->name.c_str());
        freeval(result);
        return NULL;
    }
    if (cell->type && !validate_type_constraint(cell->type)) {
        freeval(result);
        return NULL;
    }
    if (cell->type) {
        result = coerce_store_value(cell->type, upvalue_cell_value(cell),
                                    result);
        if (!result)
            return NULL;
    }
    if (cell->type && !type_constraint_matches(cell->type, result)) {
        yyerror("variable %s expects %s, got %s", cell->name.c_str(),
                type_constraint_name(cell->type), typename_of(result));
        freeval(result);
        return NULL;
    }
    freeval(upvalue_cell_value(cell));
    if (cell->slot)
        *cell->slot = result;
    else
        cell->value = result;
    return dupval(result);
}

struct value_t *upvalue_incdec(struct upvalue_cell *cell, int delta,
                               bool prefix) {
    if (!cell) {
        yyerror("invalid bytecode upvalue");
        return NULL;
    }
    struct value_t *old = upvalue_cell_value(cell);
    if (!old) {
        yyerror("invalid bytecode upvalue");
        return NULL;
    }
    struct value_t *result = apply_increment(old, delta);
    if (!result)
        return NULL;
    if (cell->is_const) {
        yyerror("cannot assign to constant %s", cell->name.c_str());
        freeval(result);
        return NULL;
    }
    if (cell->type && !validate_type_constraint(cell->type)) {
        freeval(result);
        return NULL;
    }
    if (cell->type && !type_constraint_matches(cell->type, result)) {
        yyerror("variable %s expects %s, got %s", cell->name.c_str(),
                type_constraint_name(cell->type), typename_of(result));
        freeval(result);
        return NULL;
    }
    struct value_t *ret = prefix ? dupval(result) : dupval(old);
    freeval(old);
    if (cell->slot)
        *cell->slot = result;
    else
        cell->value = result;
    return ret;
}

namespace {

} // namespace

inout_token::~inout_token() {
    if (value)
        freeval(value);
}

bool inout_debug_enabled() {
    static const bool enabled = [] {
        const char *value = std::getenv("SKI_INOUT_DEBUG");
        return value && *value && std::strcmp(value, "0") != 0;
    }();
    return enabled;
}

std::shared_ptr<struct inout_token> inout_token_make(bool caller_owned) {
    std::shared_ptr<struct inout_token> token =
        std::make_shared<struct inout_token>();
    token->caller_owned = caller_owned;
    return token;
}

void inout_token_publish(const std::shared_ptr<struct inout_token> &token) {
    if (!token)
        return;
    active_scope_context().inout_results.push_back(token);
}

bool inout_token_store(const std::shared_ptr<struct inout_token> &token,
                       struct value_t *self_value) {
    if (!token)
        return false;
    if (!token->alive) {
        yyerror("&self body called after its decorator returned");
        return true;
    }
    ++token->fills;
    if (inout_debug_enabled())
        std::fprintf(stderr, "[inout] token store fills=%d\n", token->fills);
    if (token->value)
        freeval(token->value);
    token->value = self_value ? dupval(self_value) : nullptr;
    /* A call-site token is published for the StoreBack that follows the
     * call.  Wrapper tokens are published by _inout.finish instead. */
    if (token->caller_owned && token->fills == 1)
        inout_token_publish(token);
    return true;
}

bool inout_top_is(const std::shared_ptr<struct inout_token> &token) {
    const std::vector<std::shared_ptr<struct inout_token>> &results =
        active_scope_context().inout_results;
    return !results.empty() && results.back() == token;
}

/* StoreBack consumes the token published by the call's Return or by
 * _inout.finish. */
struct value_t *inout_take_for_store_back() {
    std::vector<std::shared_ptr<struct inout_token>> &results =
        active_scope_context().inout_results;
    if (results.empty())
        return nullptr;
    std::shared_ptr<struct inout_token> token = std::move(results.back());
    results.pop_back();
    if (!token)
        return nullptr;
    token->alive = false;
    struct value_t *value = token->value;
    token->value = nullptr;
    if (token->fills > 1) {
        yyerror("decorated &self method called its body more than once");
        freeval(value);
        return nullptr;
    }
    if (inout_debug_enabled())
        std::fprintf(stderr, "[inout] take token fills=%d\n", token->fills);
    return value;
}

struct value_t *assign_symbol_direct(struct symbol *s,
                                     struct value_t *value) {
    if (!s) {
        freeval(value);
        return NULL;
    }
    if (!value)
        return NULL;
    string_refresh_cache(s->val, value);
    if (s->is_const) {
        yyerror("cannot assign to constant %s", s->name);
        freeval(value);
        return NULL;
    }
    if (value->type == T_return || value->type == T_break ||
        value->type == T_continue)
        return value;
    value = coerce_store_value(&s->type, s->val, value);
    if (!value)
        return NULL;
    if (!type_constraint_matches(&s->type, value)) {
        yyerror("variable %s expects %s, got %s", s->name,
                type_constraint_name(&s->type), typename_of(value));
        freeval(value);
        return NULL;
    }
    freeval(s->val);
    s->val = value;
    return dupval(value);
}

struct value_t *compound_symbol_direct(struct symbol *s, int op,
                                       struct value_t *value) {
    if (!s) {
        freeval(value);
        return NULL;
    }
    if (s->is_const) {
        yyerror("cannot assign to constant %s", s->name);
        freeval(value);
        return NULL;
    }
    if (!value)
        return NULL;
    if (value->type == T_return || value->type == T_break ||
        value->type == T_continue)
        return value;
    if (op == 'P' && power_rejects_negative_target(&s->type, s->name, value)) {
        freeval(value);
        return NULL;
    }
    struct value_t *result = apply_compound_value(op, s->val, value);
    freeval(value);
    if (!result)
        return NULL;
    result = coerce_store_value(&s->type, s->val, result);
    if (!result)
        return NULL;
    if (!type_constraint_matches(&s->type, result)) {
        yyerror("variable %s expects %s, got %s", s->name,
                type_constraint_name(&s->type), typename_of(result));
        freeval(result);
        return NULL;
    }
    freeval(s->val);
    s->val = result;
    return dupval(result);
}

struct value_t *increment_symbol_direct(struct symbol *s, int delta,
                                        bool prefix) {
    if (!s)
        return NULL;
    if (s->is_const) {
        yyerror("cannot assign to constant %s", s->name);
        return NULL;
    }
    struct value_t *newv = apply_increment(s->val, delta);
    if (!newv)
        return NULL;
    if (!type_constraint_matches(&s->type, newv)) {
        yyerror("variable %s expects %s, got %s", s->name,
                type_constraint_name(&s->type), typename_of(newv));
        freeval(newv);
        return NULL;
    }
    struct value_t *ret = prefix ? dupval(newv) : dupval(s->val);
    freeval(s->val);
    s->val = newv;
    return ret;
}

struct value_t *assign_symbol_value(const char *name, struct value_t *value) {
    struct symbol *s = lookupsym(name);
    if (!s) {
        yyerror("symbol not found %s", name ? name : "");
        freeval(value);
        return NULL;
    }
    return assign_symbol_direct(s, value);
}

struct value_t *compound_symbol_value(const char *name, int op,
                                      struct value_t *value) {
    struct symbol *s = lookupsym(name);
    if (!s) {
        yyerror("symbol not found %s", name ? name : "");
        freeval(value);
        return NULL;
    }
    return compound_symbol_direct(s, op, value);
}

struct value_t *increment_symbol_value(const char *name, int delta,
                                       bool prefix) {
    struct symbol *s = lookupsym(name);
    if (!s) {
        yyerror("symbol not found %s", name ? name : "");
        return NULL;
    }
    return increment_symbol_direct(s, delta, prefix);
}

static const char *ref_container_module(const struct value_t *value) {
    if (!value)
        return nullptr;
    switch (value->type) {
        case T_list: return "list";
        case T_dict: return "dict";
        case T_set: return "set";
        case T_deque: return "deque";
        case T_heap: return "heap";
        case T_string: return "string";
        case T_bytes: return "bytes";
        case T_tensor: return "tensor";
        default: return nullptr;
    }
}

static struct value_t *namespace_member(struct value_t *namespace_value,
                                        const char *name) {
    if (!namespace_value || namespace_value->type != T_dict || !name)
        return nullptr;
    struct dict_value_t *dict = (struct dict_value_t *)namespace_value;
    struct string_value_t key;
    key.type = T_string;
    key.value = const_cast<char *>(name);
    int found = dict_find_index(dict, (struct value_t *)&key);
    return found < 0 ? nullptr
                     : dict->payload->items[(size_t)found].second;
}

static builtin_receiver builtin_receiver_for_val_type(
    enum val_type type) {
    switch (type) {
        case T_list: return builtin_receiver::list;
        case T_dict: return builtin_receiver::dict;
        case T_set: return builtin_receiver::set;
        case T_deque: return builtin_receiver::deque;
        case T_heap: return builtin_receiver::heap;
        case T_string: return builtin_receiver::string;
        case T_bytes: return builtin_receiver::bytes;
        case T_tensor: return builtin_receiver::tensor;
        default: return builtin_receiver::none;
    }
}

/* Container methods that may be called through a ref.  The registry
 * metadata decides the write-back effect; anything without an effect is
 * rejected so a new mutating method cannot silently lose its result. */
static const builtin_method_info *find_ref_method(enum val_type type,
                                                  const char *name) {
    const builtin_method_info *info =
        find_builtin_method_info(builtin_receiver_for_val_type(type), name);
    if (!info || info->effect == builtin_effect::none)
        return nullptr;
    return info;
}

static struct value_t *make_ref_method(struct value_t *method,
                                       struct value_t *receiver,
                                       bool write_back) {
    auto method_owner = std::shared_ptr<struct value_t>(
        dupval(method), [](struct value_t *value) { freeval(value); });
    auto receiver_owner = std::shared_ptr<struct value_t>(
        dupval(receiver), [](struct value_t *value) { freeval(value); });
    return newnativeval(
        [method_owner, receiver_owner, write_back](
            const std::vector<struct value_t *> &args) -> struct value_t * {
            struct value_t *target =
                ref_generic_target(receiver_owner.get());
            if (!target) {
                yyerror("ref target is no longer available");
                return nullptr;
            }
            std::vector<struct value_t *> call_args;
            call_args.reserve(args.size() + 1);
            call_args.push_back(dupval(target));
            for (struct value_t *arg : args)
                call_args.push_back(dupval(arg));
            struct ski_context *ctx = ski_context_current();
            if (!ctx || !ctx->call) {
                for (struct value_t *arg : call_args)
                    freeval(arg);
                yyerror("no interpreter context for ref method call");
                return nullptr;
            }
            value_t *callee = dupval(method_owner.get());
            value_t *result = ctx->call(callee, std::move(call_args));
            freeval(callee);
            if (result && write_back)
                ref_replace_target(receiver_owner.get(), result);
            return result;
        },
        receiver_owner);
}

struct value_t *read_member_value(struct value_t *container,
                                         struct value_t *index,
                                         bool field_access) {
    if (!container || !index)
        return NULL;

    if (container->type == T_list) {
        if (index->type != T_int) {
            yyerror("list index must be an integer, got %s", typename_of(index));
            return NULL;
        }
        long long i = ((struct int_value_t *)index)->value;
        const long long original = i;
        struct list_value_t *lv = (struct list_value_t *)container;
        if (i < 0)
            i += (long long)lv->payload->items.size();
        if (i < 0 || (unsigned long long)i >= lv->payload->items.size()) {
            yyerror("list index %lld out of range", original);
            return NULL;
        }
        return dupval(lv->payload->items[(size_t)i]);
    }

    if (container->type == T_string) {
        if (index->type != T_int) {
            yyerror("string index must be an integer, got %s",
                    typename_of(index));
            return NULL;
        }
        long long i = ((struct int_value_t *)index)->value;
        const long long original = i;
        struct string_value_t *text = (struct string_value_t *)container;
        size_t len = string_length(text);
        if (i < 0)
            i += (long long)len;
        if (i < 0 || (unsigned long long)i >= len) {
            yyerror("string index %lld out of range", original);
            return NULL;
        }
        unsigned int codepoint = 0;
        if (!string_codepoint_at(text, (size_t)i, codepoint))
            return NULL;
        return newcharval(codepoint);
    }

    if (container->type == T_bytes) {
        if (index->type != T_int) {
            yyerror("bytes index must be an integer, got %s",
                    typename_of(index));
            return NULL;
        }
        long long i = ((struct int_value_t *)index)->value;
        const long long original = i;
        const std::string &data = ((struct bytes_value_t *)container)->value.read();
        if (i < 0)
            i += (long long)data.size();
        if (i < 0 || (unsigned long long)i >= data.size()) {
            yyerror("bytes index %lld out of range", original);
            return NULL;
        }
        return newbyteval((unsigned char)data[(size_t)i]);
    }

    if (container->type == T_builtin) {
        if (!field_access) {
            yyerror("cannot index %s", typename_of(container));
            return NULL;
        }
        if (index->type != T_string) {
            yyerror("builtin field name must be a string, got %s",
                    typename_of(index));
            return NULL;
        }
        int functype = ((struct builtin_value_t *)container)->functype;
        const char *name = ((struct string_value_t *)index)->value;
        auto owner = kBuiltinMembers.find(functype);
        if (owner != kBuiltinMembers.end()) {
            auto member = owner->second.find(name);
            if (member != owner->second.end())
                return newbuiltinval(member->second);
        }
        yyerror("builtin has no field %s", name);
        return NULL;
    }

    if (container->type == T_dict) {
        struct dict_value_t *dv = (struct dict_value_t *)container;
        if (field_access && !dv->payload->is_namespace) {
            yyerror("cannot access dict key with '.', use [\"...\"]");
            return NULL;
        }
        if (!dict_key_allowed(index)) {
            yyerror("%s, got %s", dict_key_error(), typename_of(index));
            return NULL;
        }
        int found = dict_find_index(dv, index);
        if (found >= 0)
            return dupval(dv->payload->items[(size_t)found].second);
        yyerror("key not found");
        return NULL;
    }

    if (container->type == T_struct) {
        struct struct_value_t *sv = (struct struct_value_t *)container;
        if (!field_access) {
            if (sv->def)
                return invoke_index_method(container, index, nullptr, "at");
            yyerror("cannot index struct");
            return NULL;
        }
        if (index->type != T_string) {
            yyerror("struct field name must be a string, got %s",
                    typename_of(index));
            return NULL;
        }
        if (!sv->def) {
            yyerror("invalid struct value");
            return NULL;
        }
        const char *name = ((struct string_value_t *)index)->value;
        if (!private_member_access_allowed(name,
                                           sv->def->package.c_str())) {
            yyerror("private member %s", name);
            return NULL;
        }
        int field = structtype_field_index(sv->def, name);
        if (field >= 0 && sv->payload &&
            (size_t)field < sv->payload->fields.size())
            return dupval(sv->payload->fields[(size_t)field]);
        std::shared_ptr<function_def> method =
            structtype_method(sv->def, name);
        if (method && !structtype_is_constructor(method.get())) {
            if (structtype_method_self_is_inout(method.get())) {
                yyerror("&self method %s cannot be used as a value", name);
                return NULL;
            }
            return newmethodval(dupval(container), method);
        }
        yyerror("field %s not found in %s", name, sv->def->name.c_str());
        return NULL;
    }

    if (container->type == T_enum) {
        struct enum_value_t *ev = (struct enum_value_t *)container;
        if (!field_access) {
            if (ev->def)
                return invoke_index_method(container, index, nullptr, "at");
            yyerror("cannot index enum");
            return NULL;
        }
        if (index->type != T_string) {
            yyerror("enum field name must be a string, got %s",
                    typename_of(index));
            return NULL;
        }
        if (!ev->def || ev->variant < 0 ||
            (size_t)ev->variant >= ev->def->variants.size()) {
            yyerror("invalid enum value");
            return NULL;
        }
        const struct variant_def &variant =
            ev->def->variants[(size_t)ev->variant];
        const char *name = ((struct string_value_t *)index)->value;
        if (!private_member_access_allowed(name,
                                           ev->def->package.c_str())) {
            yyerror("private member %s", name);
            return NULL;
        }
        int field = structtype_variant_field_index(&variant, name);
        if (field >= 0 && ev->payload &&
            (size_t)field < ev->payload->fields.size())
            return dupval(ev->payload->fields[(size_t)field]);
        std::shared_ptr<function_def> method =
            structtype_method(ev->def, name);
        if (method && !structtype_is_constructor(method.get()))
            return newmethodval(dupval(container), method);
        yyerror("field %s not found in %s.%s", name,
                ev->def->name.c_str(), variant.name.c_str());
        return NULL;
    }

    if (container->type == T_userdata) {
        struct userdata_value_t *userdata =
            (struct userdata_value_t *)container;
        if (!field_access && !is_weak_value(container)) {
            ref_object *object = ref_target(container);
            if (object && object->def && !object->value) {
                value_t *synthetic =
                    newstructval(object->def, object->payload);
                value_t *result = read_member_value(synthetic, index,
                                                    field_access);
                freeval(synthetic);
                return result;
            }
        }
        if (is_weak_value(container)) {
            value_t *strong = ref_upgrade(container);
            if (strong && strong->type != T_null &&
                ref_generic_target(strong)) {
                value_t *result =
                    read_member_value(strong, index, field_access);
                freeval(strong);
                return result;
            }
            freeval(strong);
        }
        if (value_t *target = ref_generic_target(container)) {
            if (field_access && index->type == T_string) {
                const char *name =
                    ((struct string_value_t *)index)->value;
                if (std::strcmp(name, "length") == 0 ||
                    std::strcmp(name, "size") == 0) {
                    int id = builtin_length_method_id(target);
                    if (id >= 0) {
                        value_t *builtin = newbuiltinval(id);
                        value_t *method =
                            make_ref_method(builtin, container, false);
                        freeval(builtin);
                        return method;
                    }
                }
                if (std::strcmp(name, "iter") == 0) {
                    int id = builtin_iter_method_id(target);
                    if (id >= 0) {
                        value_t *builtin = newbuiltinval(id);
                        value_t *method =
                            make_ref_method(builtin, container, false);
                        freeval(builtin);
                        return method;
                    }
                }
                if (const char *module = ref_container_module(target)) {
                    const builtin_method_info *spec =
                        find_ref_method(target->type, name);
                    if (!spec) {
                        yyerror("method %s through a ref is not supported; "
                                "use std.inplace helpers or "
                                "std.ref.snapshot(target)",
                                name);
                        return nullptr;
                    }
                    struct value_t *std_ns =
                        lookupsym("std") ? lookupsym("std")->val : nullptr;
                    struct value_t *module_ns =
                        namespace_member(std_ns, module);
                    if (struct value_t *method =
                            namespace_member(module_ns, name)) {
                        return make_ref_method(
                            method, container,
                            spec->effect == builtin_effect::replace_target);
                    }
                    yyerror("method %s is not available through a ref; "
                            "use std.inplace helpers or "
                            "std.ref.snapshot(target)",
                            name);
                    return nullptr;
                }
            }
            return read_member_value(target, index, field_access);
        }
        if (!field_access) {
            yyerror("cannot index %s", typename_of(container));
            return NULL;
        }
        if (index->type != T_string) {
            yyerror("%s field name must be a string, got %s",
                    typename_of(container), typename_of(index));
            return NULL;
        }
        if (!userdata->meta || !userdata->meta->get_field) {
            yyerror("%s values do not have fields", typename_of(container));
            return NULL;
        }
        if (userdata->meta->get_field_with_self) {
            return userdata->meta->get_field_with_self(
                container, userdata->data.get(),
                ((struct string_value_t *)index)->value);
        }
        return userdata->meta->get_field(
            userdata->data.get(), ((struct string_value_t *)index)->value);
    }

    yyerror("cannot index %s", typename_of(container));
    return NULL;
}

bool validate_type_constraint(const struct type_constraint *type) {
    if (!type) return true;
    if (type->kind == TYPE_NAMED) {
        if (!type->name || !named_type_visible(type->source, type->name)) {
            yyerror("unknown type name %s",
                    type->name ? type->name : "invalid");
            return false;
        }
        return true;
    }
    if (type->kind == TYPE_INVALID) {
        yyerror("invalid type");
        return false;
    }
    return true;
}

bool validate_field_type_constraint(const struct type_constraint *type) {
    if (type && type->kind == TYPE_NAMED &&
        (!type->name || !named_type_visible(type->source, type->name))) {
        const char *name = type->name ? type->name : "invalid";
        yyerror("unknown type name %s in field declaration; mutually "
                "recursive fields require ref %s? or weak %s?",
                name, name, name);
        return false;
    }
    return validate_type_constraint(type);
}

bool switch_value_supported(const struct value_t *v) {
    if (!v) return false;
    switch (v->type) {
        case T_int:
        case T_bool:
        case T_string:
        case T_char:
        case T_byte:
        case T_bytes:
        case T_null:
            return true;
        default:
            return false;
    }
}

const char *import_binding_name(const char *path) {
    while (path && (*path == '.' || *path == '@'))
        ++path;
    if (!path || !*path)
        return "";
    const char *dot = std::strrchr(path, '.');
    return dot ? dot + 1 : path;
}

bool validate_function_params(const char *name, struct symlist *params) {
    const char *display_name = name && *name ? name : "<anonymous>";
    bool bad = false;
    for (struct symlist *p = params; p && !bad; p = p->next) {
        for (struct symlist *q = p->next; q; q = q->next) {
            if (!std::strcmp(p->sym->name, q->sym->name)) {
                yyerror("duplicate parameter %s in function %s",
                        p->sym->name, display_name);
                bad = true;
                break;
            }
        }
    }
    for (struct symlist *p = params; p && !bad; p = p->next) {
        if (!validate_type_constraint(p->type))
            bad = true;
        if (p->variadic && p->next) {
            yyerror("variadic parameter must be last");
            bad = true;
        }
    }
    bool seen_default = false;
    for (struct symlist *p = params; p && !bad; p = p->next) {
        if (p->variadic)
            continue;
        if (p->has_default) {
            seen_default = true;
        } else if (seen_default) {
            yyerror("parameter %s without default cannot follow a "
                    "parameter with default",
                    p->sym->name);
            bad = true;
        }
    }
    return !bad;
}
