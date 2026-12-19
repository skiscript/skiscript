#include "valuetype.h"
#include "value_ops.h"
#include "dict.h"
#include "refvalue.h"
#include "structtype.h"
#include "cycle.h"
#include "unicode.h"

#include <cmath>
#include <cstddef>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

/* Type arguments attached to function/method values: compare by identity
 * first, then by the interned display text.  Constraints without display
 * text only compare equal when they are the same object. */
bool type_args_equal(
    const std::vector<std::shared_ptr<const struct type_constraint>> &a,
    const std::vector<std::shared_ptr<const struct type_constraint>> &b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] == b[i])
            continue;
        if (!a[i] || !b[i])
            return false;
        const char *da = a[i]->display;
        const char *db = b[i]->display;
        if (da && db && std::strcmp(da, db) == 0)
            continue;
        if (std::strcmp(type_constraint_name(a[i].get()),
                        type_constraint_name(b[i].get())) != 0)
            return false;
    }
    return true;
}

} // namespace

bool is_numeric(const struct value_t *v) {
    return v && (v->type == T_int || v->type == T_float ||
                 v->type == T_byte);
}

double as_double(const struct value_t *v) {
    if (!v) return 0.0;
    if (v->type == T_int) return (double)((struct int_value_t *)v)->value;
    if (v->type == T_float) return ((struct float_value_t *)v)->value;
    if (v->type == T_byte)
        return (double)((struct byte_value_t *)v)->value;
    return 0.0;
}

static int compare_int_double(long long i, double d, bool &unordered) {
    unordered = false;
    if (std::isnan(d)) {
        unordered = true;
        return 0;
    }
    if (std::isinf(d))
        return d > 0 ? -1 : 1;

    /* 2^63, the first double that is outside the int64 range. */
    const double two63 = 9223372036854775808.0;
    if (d >= two63) return -1;
    if (d < -two63) return 1;

    double truncated = std::trunc(d);
    long long ti = (long long)truncated;
    if (i < ti) return -1;
    if (i > ti) return 1;
    if (d > truncated) return -1;
    if (d < truncated) return 1;
    return 0;
}

static long long integer_like_value(const struct value_t *v) {
    if (v->type == T_byte)
        return (long long)((const struct byte_value_t *)v)->value;
    return ((const struct int_value_t *)v)->value;
}

int compare_numeric(const struct value_t *a, const struct value_t *b,
                    bool &unordered) {
    unordered = false;
    const bool a_integer_like =
        a->type == T_int || a->type == T_byte;
    const bool b_integer_like =
        b->type == T_int || b->type == T_byte;
    if (a_integer_like && b_integer_like) {
        long long x = integer_like_value(a);
        long long y = integer_like_value(b);
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    if (a->type == T_float && b->type == T_float) {
        double x = ((const struct float_value_t *)a)->value;
        double y = ((const struct float_value_t *)b)->value;
        if (std::isnan(x) || std::isnan(y)) {
            unordered = true;
            return 0;
        }
        return x < y ? -1 : (x > y ? 1 : 0);
    }
    if (a_integer_like) {
        return compare_int_double(integer_like_value(a),
                                  ((const struct float_value_t *)b)->value,
                                  unordered);
    }
    int cmp = compare_int_double(integer_like_value(b),
                                 ((const struct float_value_t *)a)->value,
                                 unordered);
    return unordered ? 0 : -cmp;
}

size_t utf8_sequence_length(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

size_t utf8_valid_sequence_length(const char *s, size_t available) {
    size_t n = utf8_sequence_length((unsigned char)s[0]);
    if (n > available) return 1;
    for (size_t i = 1; i < n; ++i) {
        if (((unsigned char)s[i] & 0xC0) != 0x80)
            return 1;
    }
    return n;
}

size_t utf8_length(const char *s) {
    size_t len = std::strlen(s);
    size_t count = 0;
    for (size_t i = 0; i < len; ++count)
        i += utf8_valid_sequence_length(s + i, len - i);
    return count;
}

bool utf8_char_at(const char *s, size_t index, std::string &out) {
    size_t len = std::strlen(s);
    size_t pos = 0;
    size_t current = 0;
    while (pos < len) {
        size_t n = utf8_valid_sequence_length(s + pos, len - pos);
        if (current == index) {
            out.assign(s + pos, n);
            return true;
        }
        pos += n;
        ++current;
    }
    return false;
}

namespace {

/* Short strings are cheap to scan directly, so only pay for an offset table
 * once a string has enough codepoints to benefit.  Sampling every 16
 * codepoints keeps random access bounded while using roughly half a byte per
 * codepoint instead of a full offset table. */
constexpr std::size_t kSparseIndexThreshold = 64;
constexpr std::size_t kSparseIndexStride = 16;

bool string_index_valid(const string_index *index,
                        const string_value_t *text) {
    if (!index || !text->storage)
        return false;
    return index->value == text->value &&
           index->storage_size == text->storage->data.size();
}

/* Build or refresh codepoint metadata.  Offsets stay empty until the first
 * random access so `len` and ordinary string use only pay for one scan. */
const string_index *ensure_string_metadata(const string_value_t *text) {
    if (!text || !text->storage || !text->value)
        return nullptr;
    if (string_index_valid(text->storage->index.get(), text))
        return text->storage->index.get();

    auto fresh = std::make_shared<string_index>();
    fresh->value = text->value;
    fresh->byte_length = std::strlen(text->value);
    fresh->storage_size = text->storage->data.size();
    fresh->ascii = true;
    std::size_t pos = 0;
    std::size_t count = 0;
    while (pos < fresh->byte_length) {
        const std::size_t n = utf8_valid_sequence_length(
            fresh->value + pos, fresh->byte_length - pos);
        if (n != 1 || (unsigned char)fresh->value[pos] >= 0x80)
            fresh->ascii = false;
        pos += n;
        ++count;
    }
    fresh->codepoint_count = count;
    text->storage->index = fresh;
    return text->storage->index.get();
}

void ensure_sparse_offsets(const string_index *index) {
    if (!index || index->ascii || index->offsets_ready ||
        index->codepoint_count <= kSparseIndexThreshold)
        return;

    string_index *mutable_index = const_cast<string_index *>(index);
    mutable_index->offsets_ready = true;
    mutable_index->offsets.clear();
    mutable_index->offsets.reserve(
        (index->codepoint_count + kSparseIndexStride - 1) /
        kSparseIndexStride);
    std::size_t pos = 0;
    for (std::size_t codepoint = 0; codepoint < index->codepoint_count;
         ++codepoint) {
        if (codepoint % kSparseIndexStride == 0)
            mutable_index->offsets.push_back(pos);
        pos += utf8_valid_sequence_length(index->value + pos,
                                          index->byte_length - pos);
    }
}

}  // namespace

size_t string_length(const struct string_value_t *text) {
    if (!text)
        return 0;
    const string_index *index = ensure_string_metadata(text);
    if (index)
        return index->ascii ? index->byte_length : index->codepoint_count;
    return utf8_length(text->value ? text->value : "");
}

bool string_codepoint_at(const struct string_value_t *text, size_t index,
                         unsigned int &codepoint) {
    if (!text || !text->value)
        return false;

    const string_index *meta = ensure_string_metadata(text);
    if (!meta) {
        std::string ch;
        if (!utf8_char_at(text->value, index, ch))
            return false;
        std::size_t consumed = 0;
        return utf8_decode_one(ch.data(), ch.size(), consumed, codepoint);
    }

    const std::size_t count =
        meta->ascii ? meta->byte_length : meta->codepoint_count;
    if (index >= count)
        return false;
    if (meta->ascii) {
        codepoint = (unsigned char)meta->value[index];
        return true;
    }

    ensure_sparse_offsets(meta);

    std::size_t pos = 0;
    std::size_t skip = index;
    if (meta->offsets_ready && !meta->offsets.empty()) {
        const std::size_t base = index / kSparseIndexStride;
        if (base < meta->offsets.size()) {
            pos = meta->offsets[base];
            skip = index - base * kSparseIndexStride;
        }
    }
    for (std::size_t i = 0; i < skip; ++i) {
        pos += utf8_valid_sequence_length(meta->value + pos,
                                          meta->byte_length - pos);
    }
    const std::size_t n = utf8_valid_sequence_length(
        meta->value + pos, meta->byte_length - pos);
    std::size_t consumed = 0;
    return utf8_decode_one(meta->value + pos, n, consumed, codepoint);
}

void string_index_invalidate(struct string_value_t *text) {
    if (text && text->storage)
        text->storage->index.reset();
}

bool truthy(const struct value_t *v) {
    if (!v) return false;
    switch (v->type) {
        case T_int: return ((struct int_value_t *)v)->value != 0;
        case T_float: return ((struct float_value_t *)v)->value != 0.0;
        case T_bool: return ((struct bool_value_t *)v)->value;
        case T_string: {
            const char *s = ((struct string_value_t *)v)->value;
            return s && *s;
        }
        case T_char: return true;
        case T_byte: return ((struct byte_value_t *)v)->value != 0;
        case T_bytes: return !((struct bytes_value_t *)v)->value.empty();
        case T_tensor: {
            const tensor_storage_ptr &storage =
                ((struct tensor_value_t *)v)->value.read();
            return storage && !storage->empty();
        }
        case T_list: return !((struct list_value_t *)v)->payload->items.empty();
        case T_dict: return !((struct dict_value_t *)v)->payload->items.empty();
        case T_struct: return true;
        case T_deque:
            return ((struct deque_value_t *)v)->payload->front_size +
                       ((struct deque_value_t *)v)->payload->back_size >
                   0;
        case T_heap:
            return ((struct heap_value_t *)v)->payload->size > 0;
        case T_set:
            return ((struct set_value_t *)v)->payload->size > 0;
        case T_method: return true;
        case T_func: return true;
        case T_builtin: return true;
        case T_native: return true;
        case T_userdata: return true;
        case T_result: return ((struct result_value_t *)v)->ok;
        case T_error: return true;
        case T_null: return false;
        default: return false;
    }
}

namespace {
thread_local int equals_depth = 0;
struct equals_depth_guard {
    equals_depth_guard() { ++equals_depth; }
    ~equals_depth_guard() { --equals_depth; }
};

/* Active ref pairs while comparing cyclic object graphs.  A pair already on
 * the stack is assumed equal (bisimulation), and a mismatch elsewhere in the
 * graph still rejects the whole comparison. */
thread_local std::vector<std::pair<const void *, const void *>>
    equals_ref_pairs;
struct equals_ref_pair_guard {
    bool pushed = false;
    bool cycle = false;
    equals_ref_pair_guard(const void *a, const void *b) {
        for (const auto &pair : equals_ref_pairs) {
            if ((pair.first == a && pair.second == b) ||
                (pair.first == b && pair.second == a)) {
                cycle = true;
                return;
            }
        }
        equals_ref_pairs.emplace_back(a, b);
        pushed = true;
    }
    ~equals_ref_pair_guard() {
        if (pushed)
            equals_ref_pairs.pop_back();
    }
};
} // namespace

bool value_equals(struct value_t *a, struct value_t *b) {
    if (!a || !b) return a == b;
    if (equals_depth > 512)
        return false;
    equals_depth_guard guard;
    /* Keep byte keys distinct from int/float keys even though the numeric
     * operators compare byte values with other numbers. */
    if (a->type != T_byte && b->type != T_byte &&
        is_numeric(a) && is_numeric(b)) {
        bool unordered = false;
        int cmp = compare_numeric(a, b, unordered);
        return !unordered && cmp == 0;
    }
    if (a->type == T_error && b->type == T_string) {
        struct string_value_t *sb = (struct string_value_t *)b;
        return ((struct error_value_t *)a)->message ==
               (sb->value ? sb->value : "");
    }
    if (a->type == T_string && b->type == T_error)
        return value_equals(b, a);
    if (is_weak_value(a) || is_weak_value(b)) {
        /* A weak handle compares as the ref it upgrades to while the target
         * is alive, including against ordinary values.  Expired handles only
         * equal the same observed identity (and never null). */
        if (is_weak_value(a) && is_weak_value(b) &&
            weak_value_same_target(a, b))
            return true;
        struct value_t *left = ref_upgrade(a);
        struct value_t *right = ref_upgrade(b);
        bool equal = false;
        if (left && right && left->type != T_null &&
            right->type != T_null)
            equal = value_equals(left, right);
        freeval(left);
        freeval(right);
        return equal;
    }
    if ((is_ref_value(a) && !is_ref_value(b)) ||
        (is_ref_value(b) && !is_ref_value(a))) {
        struct value_t *target =
            ref_iteration_target(is_ref_value(a) ? a : b);
        if (!target)
            return false;
        bool equal = value_equals(target, is_ref_value(a) ? b : a);
        freeval(target);
        return equal;
    }
    if (a->type != b->type) return false;
    switch (a->type) {
        case T_bool:
            return ((struct bool_value_t *)a)->value ==
                   ((struct bool_value_t *)b)->value;
        case T_string:
            return std::strcmp(((struct string_value_t *)a)->value,
                               ((struct string_value_t *)b)->value) == 0;
        case T_char:
            return ((struct char_value_t *)a)->value ==
                   ((struct char_value_t *)b)->value;
        case T_byte:
            return ((struct byte_value_t *)a)->value ==
                   ((struct byte_value_t *)b)->value;
        case T_bytes:
            return ((struct bytes_value_t *)a)->value.read() ==
                   ((struct bytes_value_t *)b)->value.read();
        case T_tensor: {
            const tensor_storage_ptr &left =
                ((struct tensor_value_t *)a)->value.read();
            const tensor_storage_ptr &right =
                ((struct tensor_value_t *)b)->value.read();
            if (!left || !right)
                return left == right;
            return tensor_equal(*left, *right);
        }
        case T_list: {
            struct list_value_t *la = (struct list_value_t *)a;
            struct list_value_t *lb = (struct list_value_t *)b;
            if (la->payload == lb->payload) return true;
            if (la->payload->items.size() != lb->payload->items.size()) return false;
            for (size_t i = 0; i < la->payload->items.size(); ++i)
                if (!value_equals(la->payload->items[i], lb->payload->items[i])) return false;
            return true;
        }
        case T_dict: {
            struct dict_value_t *da = (struct dict_value_t *)a;
            struct dict_value_t *db = (struct dict_value_t *)b;
            if (da->payload == db->payload) return true;
            if (da->payload->items.size() != db->payload->items.size()) return false;
            for (const auto &entry : da->payload->items) {
                int found = dict_find_index(db, entry.first);
                if (found < 0) return false;
                if (!value_equals(entry.second,
                                  db->payload->items[(size_t)found].second))
                    return false;
            }
            return true;
        }
        case T_func: {
            struct func_value_t *fa = (struct func_value_t *)a;
            struct func_value_t *fb = (struct func_value_t *)b;
            return fa->def == fb->def &&
                   type_args_equal(fa->type_args, fb->type_args);
        }
        case T_builtin:
            return ((struct builtin_value_t *)a)->functype ==
                   ((struct builtin_value_t *)b)->functype;
        case T_native: {
            struct native_function_value *fa =
                (struct native_function_value *)a;
            struct native_function_value *fb =
                (struct native_function_value *)b;
            return fa->owner.get() == fb->owner.get();
        }
        case T_userdata: {
            struct userdata_value_t *ua = (struct userdata_value_t *)a;
            struct userdata_value_t *ub = (struct userdata_value_t *)b;
            const bool a_ref = is_ref_value(a);
            const bool b_ref = is_ref_value(b);
            if (a_ref || b_ref) {
                /* A strong ref compares as the value it points at. */
                if (!a_ref || !b_ref) {
                    struct value_t *target =
                        ref_iteration_target(a_ref ? a : b);
                    if (!target)
                        return false;
                    bool equal =
                        value_equals(target, a_ref ? b : a);
                    freeval(target);
                    return equal;
                }
                ref_object *oa = ref_target(a);
                ref_object *ob = ref_target(b);
                if (!oa || !ob)
                    return false;
                if (oa == ob)
                    return true;
                equals_ref_pair_guard pair(oa, ob);
                if (pair.cycle)
                    return true;
                struct value_t *ta = ref_iteration_target(a);
                struct value_t *tb = ref_iteration_target(b);
                bool equal = ta && tb && value_equals(ta, tb);
                freeval(ta);
                freeval(tb);
                return equal;
            }
            return ua->meta == ub->meta && ua->data == ub->data;
        }
        case T_error: {
            struct error_value_t *ea = (struct error_value_t *)a;
            struct error_value_t *eb = (struct error_value_t *)b;
            return ea->kind == eb->kind && ea->message == eb->message;
        }
        case T_result: {
            struct result_value_t *ra = (struct result_value_t *)a;
            struct result_value_t *rb = (struct result_value_t *)b;
            if (ra->ok != rb->ok) return false;
            if (!ra->ok) return value_equals(ra->error, rb->error);
            return value_equals(ra->value, rb->value);
        }
        case T_struct: {
            struct struct_value_t *sa = (struct struct_value_t *)a;
            struct struct_value_t *sb = (struct struct_value_t *)b;
            if (sa->def != sb->def) return false;
            /* A known instance must agree; a null instance is erased and
             * stays compatible with any instantiation. */
            if (sa->instance && sb->instance && sa->instance != sb->instance)
                return false;
            if (!sa->payload || !sb->payload) return sa->payload == sb->payload;
            if (sa->payload == sb->payload) return true;
            if (sa->payload->fields.size() != sb->payload->fields.size())
                return false;
            for (size_t i = 0; i < sa->payload->fields.size(); ++i)
                if (!value_equals(sa->payload->fields[i],
                                  sb->payload->fields[i]))
                    return false;
            return true;
        }
        case T_enum: {
            struct enum_value_t *ea = (struct enum_value_t *)a;
            struct enum_value_t *eb = (struct enum_value_t *)b;
            if (ea->def != eb->def || ea->variant != eb->variant)
                return false;
            if (ea->instance && eb->instance && ea->instance != eb->instance)
                return false;
            if (!ea->payload || !eb->payload)
                return ea->payload == eb->payload;
            if (ea->payload == eb->payload) return true;
            if (ea->payload->fields.size() != eb->payload->fields.size())
                return false;
            for (size_t i = 0; i < ea->payload->fields.size(); ++i)
                if (!value_equals(ea->payload->fields[i],
                                  eb->payload->fields[i]))
                    return false;
            return true;
        }
        case T_deque: {
            struct deque_value_t *da = (struct deque_value_t *)a;
            struct deque_value_t *db = (struct deque_value_t *)b;
            if (da->payload == db->payload) return true;
            if (da->payload->front_size + da->payload->back_size !=
                db->payload->front_size + db->payload->back_size)
                return false;
            std::vector<value_t *> left;
            std::vector<value_t *> right;
            deque_items_in_order(da->payload.get(), left);
            deque_items_in_order(db->payload.get(), right);
            for (size_t i = 0; i < left.size(); ++i)
                if (!value_equals(left[i], right[i]))
                    return false;
            return true;
        }
        case T_heap: {
            struct heap_value_t *ha = (struct heap_value_t *)a;
            struct heap_value_t *hb = (struct heap_value_t *)b;
            if (ha->payload == hb->payload) return true;
            if (ha->payload->size != hb->payload->size) return false;
            std::vector<value_t *> left;
            std::vector<value_t *> right;
            heap_items_level_order(ha->payload.get(), left);
            heap_items_level_order(hb->payload.get(), right);
            for (size_t i = 0; i < left.size(); ++i)
                if (!value_equals(left[i], right[i]))
                    return false;
            return true;
        }
        case T_set: {
            struct set_value_t *sa = (struct set_value_t *)a;
            struct set_value_t *sb = (struct set_value_t *)b;
            if (sa->payload == sb->payload) return true;
            if (sa->payload->size != sb->payload->size) return false;
            std::vector<value_t *> items;
            set_values_in_order(sa->payload.get(), items);
            for (value_t *item : items)
                if (!set_contains(sb->payload.get(), item))
                    return false;
            return true;
        }
        case T_method: {
            struct method_value_t *ma = (struct method_value_t *)a;
            struct method_value_t *mb = (struct method_value_t *)b;
            if (ma->method != mb->method)
                return false;
            if (!type_args_equal(ma->type_args, mb->type_args))
                return false;
            if (ma->receiver == mb->receiver)
                return true;
            if (!ma->receiver || !mb->receiver)
                return false;
            const void *pa = value_payload(ma->receiver);
            const void *pb = value_payload(mb->receiver);
            if (pa || pb)
                return pa == pb;
            return value_equals(ma->receiver, mb->receiver);
        }
        case T_null:
            return true;
        default:
            return false;
    }

}
