#include "builtin_registry.h"

#include "builtin_ids.h"

#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

namespace ski {
namespace builtins {

namespace {

constexpr builtin_signature kNumToNum{
    1, {builtin_kind::Number, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Number};
constexpr builtin_signature kNumToInt{
    1, {builtin_kind::Number, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Int};
constexpr builtin_signature kNumToBool{
    1, {builtin_kind::Number, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Bool};
constexpr builtin_signature kNum2ToNum{
    2, {builtin_kind::Number, builtin_kind::Number, builtin_kind::Any},
    builtin_kind::Number};
constexpr builtin_signature kNum3ToNum{
    3, {builtin_kind::Number, builtin_kind::Number, builtin_kind::Number},
    builtin_kind::Number};
constexpr builtin_signature kIntToInt{
    1, {builtin_kind::Int, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Int};
constexpr builtin_signature kInt2ToInt{
    2, {builtin_kind::Int, builtin_kind::Int, builtin_kind::Any},
    builtin_kind::Int};
constexpr builtin_signature kTextToText{
    1, {builtin_kind::String, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::String};
constexpr builtin_signature kText2ToBool{
    2, {builtin_kind::String, builtin_kind::String, builtin_kind::Any},
    builtin_kind::Bool};
constexpr builtin_signature kText3ToText{
    3, {builtin_kind::String, builtin_kind::String, builtin_kind::String},
    builtin_kind::String};
constexpr builtin_signature kTextIntToText{
    2, {builtin_kind::String, builtin_kind::Int, builtin_kind::Any},
    builtin_kind::String};
constexpr builtin_signature kText2ToInt{
    2, {builtin_kind::String, builtin_kind::String, builtin_kind::Any},
    builtin_kind::Int};
constexpr builtin_signature kBytesIntToByte{
    2, {builtin_kind::Bytes, builtin_kind::Int, builtin_kind::Any},
    builtin_kind::Byte};
constexpr builtin_signature kBytes2ToBytes{
    2, {builtin_kind::Bytes, builtin_kind::Bytes, builtin_kind::Any},
    builtin_kind::Bytes};
constexpr builtin_signature kBytesAnyToBytes{
    2, {builtin_kind::Bytes, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Bytes};
constexpr builtin_signature kBytesToText{
    1, {builtin_kind::Bytes, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::String};
constexpr builtin_signature kTextToBytes{
    1, {builtin_kind::String, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Bytes};
constexpr builtin_signature kCharToBytes{
    1, {builtin_kind::Char, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Bytes};
constexpr builtin_signature kBytesToChar{
    1, {builtin_kind::Bytes, builtin_kind::Any, builtin_kind::Any},
    builtin_kind::Char};

constexpr builtin_module_spec kModules[] = {
    {"_math", "std.math"},
    {"_string", "std.string"},
    {"_bytes", "std.bytes"},
    {"_list", "std.list"},
    {"_tuple", "std.tuple"},
    {"_pair", "std.pair"},
    {"_fn", "std.fn"},
    {"_iter", "std.iter"},
    {"_dict", "std.dict"},
    {"_deque", "std.deque"},
    {"_heap", "std.heap"},
    {"_set", "std.set"},
    {"_json", "std.json"},
    {"_encoding", "std.encoding"},
    {"_unicode", "std.unicode"},
    {"_regex", "std.regex"},
    {"_time", "std.time"},
    {"_random", "std.random"},
    {"_ffi", "std.ffi"},
    {"_db", "std.db"},
    {"_tls", "std.tls"},
    {"_http", "std.http"},
    {"_tensor", "std.tensor"},
    {"_net", "std.net"},
    {"_thread", "std.thread"},
    {"_gc", "std.gc"},
    {"_io", "std.io"},
    {"_fs", "std.fs"},
    {"_process", "std.process"},
    {"_ipc_shared", "std.ipc"},
    {"_server", "std.server"},
    {"_websocket", "std.websocket"},
    {"_complex", "std.complex"},
    {"_linalg", "std.linalg"},
    {"_console", "std.console"},
    {"_env", "std.env"},
    {"_sys", "std.sys"},
    {"_crypto", "std.crypto"},
    {"_password", "std.password"},
    {"_compress", "std.compress"},
    {"_worker", "std.worker"},
    {"_entry", "std.entry"},
    {"_kv_rocks", "std.kv"},
    {"_kv_leveldb", "std.kv"},
    {"_type", "std.type"},
    {"_utils", "std.utils"},
    {"_ref", "std.ref"},
    {"_meta", "std.meta"},
    {"_enum", "std.enum"},
    {"_struct", "std.struct"},
    {"_native", "std.native"},
    {"_module", "std.module"},
    {"_generator", "std.generator"},
    {"_result", "std.result"},
    {"_error", "std.error"},
    {"_assert", "std.assert"},
    {"_log", "std.log"},
    {"_task", "std.task"},
    {"_script", nullptr},
    {"_path", "std.path"},
};

constexpr builtin_spec kSpecs[] = {
    {B_sqrt, "_math", "sqrt", &kNumToNum},
    {B_exp, "_math", "exp", &kNumToNum},
    {B_math_exp2, "_math", "exp2", &kNumToNum},
    {B_math_expm1, "_math", "expm1", &kNumToNum},
    {B_log, "_math", "log", &kNumToNum},
    {B_math_log1p, "_math", "log1p", &kNumToNum},
    {B_abs, "_math", "abs", &kNumToNum},
    {B_sin, "_math", "sin", &kNumToNum},
    {B_cos, "_math", "cos", &kNumToNum},
    {B_tan, "_math", "tan", &kNumToNum},
    {B_asin, "_math", "asin", &kNumToNum},
    {B_acos, "_math", "acos", &kNumToNum},
    {B_atan, "_math", "atan", &kNumToNum},
    {B_atan2, "_math", "atan2", &kNum2ToNum},
    {B_math_sinh, "_math", "sinh", &kNumToNum},
    {B_math_cosh, "_math", "cosh", &kNumToNum},
    {B_math_tanh, "_math", "tanh", &kNumToNum},
    {B_math_asinh, "_math", "asinh", &kNumToNum},
    {B_math_acosh, "_math", "acosh", &kNumToNum},
    {B_math_atanh, "_math", "atanh", &kNumToNum},
    {B_pow, "_math", "pow", &kNum2ToNum},
    {B_floor, "_math", "floor", &kNumToInt},
    {B_ceil, "_math", "ceil", &kNumToInt},
    {B_round, "_math", "round", &kNumToInt},
    {B_trunc, "_math", "trunc", &kNumToInt},
    {B_log2, "_math", "log2", &kNumToNum},
    {B_log10, "_math", "log10", &kNumToNum},
    {B_hypot, "_math", "hypot", &kNum2ToNum},
    {B_min, "_math", "min", nullptr},
    {B_max, "_math", "max", nullptr},
    {B_math_sign, "_math", "sign", &kNumToNum},
    {B_math_clamp, "_math", "clamp", &kNum3ToNum},
    {B_math_fmod, "_math", "fmod", &kNum2ToNum},
    {B_math_mod, "_math", "mod", &kNum2ToNum},
    {B_math_is_nan, "_math", "is_nan", &kNumToBool},
    {B_math_is_inf, "_math", "is_inf", &kNumToBool},
    {B_math_is_finite, "_math", "is_finite", &kNumToBool},
    {B_math_cbrt, "_math", "cbrt", &kNumToNum},
    {B_math_erf, "_math", "erf", &kNumToNum},
    {B_math_erfc, "_math", "erfc", &kNumToNum},
    {B_math_gamma, "_math", "gamma", &kNumToNum},
    {B_math_lgamma, "_math", "lgamma", &kNumToNum},
    {B_math_copysign, "_math", "copysign", &kNum2ToNum},
    {B_math_nextafter, "_math", "nextafter", &kNum2ToNum},
    {B_math_fma, "_math", "fma", &kNum3ToNum},
    {B_math_gcd, "_math", "gcd", &kInt2ToInt},
    {B_math_lcm, "_math", "lcm", &kInt2ToInt},
    {B_math_isqrt, "_math", "isqrt", &kIntToInt},
    {B_math_ipow, "_math", "ipow", &kInt2ToInt},
    {B_math_degrees, "_math", "degrees", &kNumToNum},
    {B_math_radians, "_math", "radians", &kNumToNum},

    {B_len, "_string", "length", nullptr},
    {B_find, "_string", "find", &kText2ToInt},
    {B_substr, "_string", "substr", nullptr},
    {B_split, "_string", "split", nullptr},
    {B_trim, "_string", "trim", &kTextToText},
    {B_string_join, "_string", "join", nullptr},
    {B_string_replace, "_string", "replace", &kText3ToText},
    {B_string_starts_with, "_string", "starts_with", &kText2ToBool},
    {B_string_ends_with, "_string", "ends_with", &kText2ToBool},
    {B_string_contains, "_string", "contains", &kText2ToBool},
    {B_string_repeat, "_string", "repeat", &kTextIntToText},
    {B_string_trim_start, "_string", "trim_start", &kTextToText},
    {B_string_trim_end, "_string", "trim_end", &kTextToText},
    {B_string_to_lower, "_string", "to_lower", &kTextToText},
    {B_string_to_upper, "_string", "to_upper", &kTextToText},
    {B_string_builder, "_string", "builder", nullptr},
    {B_format, "_string", "format", nullptr},

    {B_len, "_bytes", "length", nullptr},
    {B_bytes_get, "_bytes", "get", &kBytesIntToByte},
    {B_bytes_slice, "_bytes", "slice", nullptr},
    {B_bytes_concat, "_bytes", "concat", &kBytes2ToBytes},
    {B_bytes_builder, "_bytes", "builder", nullptr},
    {B_bytes_extend_in_place, "_bytes", "extend_in_place", &kBytesAnyToBytes},
    {B_bytes_find, "_bytes", "find", nullptr},
    {B_bytes_hex, "_bytes", "hex", &kBytesToText},
    {B_bytes_from_hex, "_bytes", "from_hex", &kTextToBytes},
    {B_bytes_to_int, "_bytes", "to_int", nullptr},
    {B_int_to_bytes, "_bytes", "from_int", nullptr},
    {B_bytes_byte_order, "_bytes", "byte_order", nullptr},
    {B_bytes_to_string, "_bytes", "to_string", &kBytesToText},
    {B_bytes_from_string, "_bytes", "from_string", &kTextToBytes},
    {B_bytes_from_char, "_bytes", "from_char", &kCharToBytes},
    {B_char_from_bytes, "_bytes", "to_char", &kBytesToChar},
    {B_bytes_from_f16, "_bytes", "from_f16", nullptr},
    {B_bytes_from_f32, "_bytes", "from_f32", nullptr},
    {B_bytes_from_f64, "_bytes", "from_f64", nullptr},
    {B_bytes_from_bf16, "_bytes", "from_bf16", nullptr},
    {B_bytes_from_i32, "_bytes", "from_i32", nullptr},
    {B_bytes_from_byte, "_bytes", "from_byte", nullptr},

    {B_list, "_list", "new", nullptr},
    {B_len, "_list", "length", nullptr},
    {B_iter_elements, "_list", "iter", nullptr},
    {B_list_slice, "_list", "slice", nullptr},
    {B_list_contains, "_list", "contains", nullptr},
    {B_list_index, "_list", "index", nullptr},
    {B_list_reverse, "_list", "reverse", nullptr},
    {B_list_reverse_in_place, "_list", "reverse_in_place", nullptr},
    {B_list_sort, "_list", "sort", nullptr},
    {B_list_sort_in_place, "_list", "sort_in_place", nullptr},
    {B_list_sort_by, "_list", "sort_by", nullptr},
    {B_list_sort_desc, "_list", "sort_desc", nullptr},
    {B_list_is_sorted, "_list", "is_sorted", nullptr},
    {B_list_append, "_list", "append", nullptr},
    {B_list_append_in_place, "_list", "append_in_place", nullptr},
    {B_list_map, "_list", "map", nullptr},
    {B_list_filter, "_list", "filter", nullptr},
    {B_list_reduce, "_list", "reduce", nullptr},
    {B_list_unique, "_list", "unique", nullptr},
    {B_list_unique_in_place, "_list", "unique_in_place", nullptr},
    {B_list_unique_by, "_list", "unique_by", nullptr},
    {B_list_group_by, "_list", "group_by", nullptr},
    {B_list_chunk, "_list", "chunk", nullptr},
    {B_list_window, "_list", "window", nullptr},
    {B_list_zip, "_list", "zip", nullptr},
    {B_list_top_k, "_list", "top_k", nullptr},
    {B_list_binary_search, "_list", "binary_search", nullptr},
    {B_list_builder, "_list", "builder", nullptr},
    {B_list_insert, "_list", "insert", nullptr},
    {B_list_insert, "_list", "insert_in_place", nullptr},
    {B_list_remove_at, "_list", "remove_at", nullptr},
    {B_list_remove_at, "_list", "remove_at_in_place", nullptr},

    {B_tuple, "_tuple", "new", nullptr},
    {B_len, "_tuple", "length", nullptr},
    {B_iter_elements, "_tuple", "iter", nullptr},

    {B_pair, "_pair", "new", nullptr},
    {B_len, "_pair", "length", nullptr},
    {B_iter_elements, "_pair", "iter", nullptr},

    {B_fn_compose, "_fn", "compose", nullptr},
    {B_fn_pipe, "_fn", "pipe", nullptr},
    {B_fn_partial, "_fn", "partial", nullptr},
    {B_fn_identity, "_fn", "identity", nullptr},
    {B_fn_always, "_fn", "always", nullptr},

    {B_iter_map, "_iter", "map", nullptr},
    {B_iter_filter, "_iter", "filter", nullptr},
    {B_iter_take, "_iter", "take", nullptr},
    {B_iter_drop, "_iter", "drop", nullptr},
    {B_iter_enumerate, "_iter", "enumerate", nullptr},
    {B_iter_collect, "_iter", "collect", nullptr},
    {B_iter_for_each, "_iter", "for_each", nullptr},
    {B_iter_elements, "_iter", "elements", nullptr},
    {B_iter_keys, "_iter", "keys", nullptr},
    {B_iter_values, "_iter", "values", nullptr},
    {B_iter_items, "_iter", "items", nullptr},

    {B_dict, "_dict", "new", nullptr},
    {B_len, "_dict", "length", nullptr},
    {B_dict_get, "_dict", "get", nullptr},
    {B_dict_has, "_dict", "has", nullptr},
    {B_dict_keys, "_dict", "keys", nullptr},
    {B_dict_values, "_dict", "values", nullptr},
    {B_dict_items, "_dict", "items", nullptr},
    {B_iter_items, "_dict", "iter", nullptr},
    {B_iter_keys, "_dict", "iter_keys", nullptr},
    {B_iter_values, "_dict", "iter_values", nullptr},
    {B_iter_items, "_dict", "iter_items", nullptr},
    {B_dict_delete, "_dict", "delete", nullptr},
    {B_dict_delete_in_place, "_dict", "delete_in_place", nullptr},
    {B_dict_merge, "_dict", "merge", nullptr},
    {B_dict_merge, "_dict", "merge_in_place", nullptr},
    {B_dict_index_by, "_dict", "index_by", nullptr},

    {B_deque_new, "_deque", "new", nullptr},
    {B_deque_from_list, "_deque", "from_list", nullptr},
    {B_iter_elements, "_deque", "iter", nullptr},
    {B_deque_size, "_deque", "size", nullptr},
    {B_len, "_deque", "length", nullptr},
    {B_deque_push_front, "_deque", "push_front", nullptr},
    {B_deque_push_front, "_deque", "push_front_in_place", nullptr},
    {B_deque_push_back, "_deque", "push_back", nullptr},
    {B_deque_push_back, "_deque", "push_back_in_place", nullptr},
    {B_deque_peek_front, "_deque", "peek_front", nullptr},
    {B_deque_peek_back, "_deque", "peek_back", nullptr},
    {B_deque_pop_front, "_deque", "pop_front", nullptr},
    {B_deque_pop_back, "_deque", "pop_back", nullptr},
    {B_deque_to_list, "_deque", "to_list", nullptr},

    {B_heap_new, "_heap", "new", nullptr},
    {B_heap_from_list, "_heap", "from_list", nullptr},
    {B_iter_elements, "_heap", "iter", nullptr},
    {B_heap_size, "_heap", "size", nullptr},
    {B_len, "_heap", "length", nullptr},
    {B_heap_peek, "_heap", "peek", nullptr},
    {B_heap_push, "_heap", "push", nullptr},
    {B_heap_push, "_heap", "push_in_place", nullptr},
    {B_heap_pop, "_heap", "pop", nullptr},
    {B_heap_to_list, "_heap", "to_list", nullptr},

    {B_set_new, "_set", "new", nullptr},
    {B_set_from_list, "_set", "from_list", nullptr},
    {B_iter_elements, "_set", "iter", nullptr},
    {B_set_add, "_set", "add", nullptr},
    {B_set_add, "_set", "add_in_place", nullptr},
    {B_set_remove, "_set", "remove", nullptr},
    {B_set_remove, "_set", "remove_in_place", nullptr},
    {B_set_has, "_set", "has", nullptr},
    {B_set_size, "_set", "size", nullptr},
    {B_len, "_set", "length", nullptr},
    {B_set_values, "_set", "values", nullptr},
    {B_set_union, "_set", "union", nullptr},
    {B_set_union, "_set", "union_in_place", nullptr},
    {B_set_intersect, "_set", "intersect", nullptr},
    {B_set_intersect, "_set", "intersect_in_place", nullptr},
    {B_set_difference, "_set", "difference", nullptr},
    {B_set_difference, "_set", "difference_in_place", nullptr},
    {B_set_is_subset, "_set", "is_subset", nullptr},

    {B_json_parse, "_json", "parse", nullptr},
    {B_json_try_parse, "_json", "try_parse", nullptr},
    {B_json_stringify, "_json", "stringify", nullptr},

    {B_encoding_decode, "_encoding", "decode", nullptr},
    {B_encoding_encode, "_encoding", "encode", nullptr},
    {B_encoding_supports, "_encoding", "supports", nullptr},
    {B_encoding_error_mode, "_encoding", "error_mode", nullptr},
    {B_encoding_base64_encode, "_encoding", "base64_encode", nullptr},
    {B_encoding_base64_decode, "_encoding", "base64_decode", nullptr},
    {B_encoding_url_encode, "_encoding", "url_encode", nullptr},
    {B_encoding_url_decode, "_encoding", "url_decode", nullptr},

    {B_unicode_normalize, "_unicode", "normalize", nullptr},
    {B_unicode_is_normalized, "_unicode", "is_normalized", nullptr},
    {B_unicode_normalization_form, "_unicode", "normalization_form", nullptr},
    {B_unicode_version, "_unicode", "version", nullptr},
    {B_unicode_casefold, "_unicode", "casefold", nullptr},

    {B_regex_match, "_regex", "match", nullptr},
    {B_regex_search, "_regex", "search", nullptr},
    {B_regex_find_all, "_regex", "find_all", nullptr},
    {B_regex_replace, "_regex", "replace", nullptr},
    {B_regex_split, "_regex", "split", nullptr},

    {B_time_now, "_time", "now", nullptr},
    {B_time_now_ms, "_time", "now_ms", nullptr},
    {B_time_monotonic_ms, "_time", "monotonic_ms", nullptr},
    {B_time_utc_offset, "_time", "utc_offset", nullptr},
    {B_time_format, "_time", "format", nullptr},
    {B_time_parse, "_time", "parse", nullptr},
    {B_time_sleep, "_time", "sleep", nullptr},

    {B_random_seed, "_random", "seed", nullptr},
    {B_random_int, "_random", "int", nullptr},
    {B_random_float, "_random", "float", nullptr},
    {B_random_bytes, "_random", "bytes", nullptr},
    {B_random_choice, "_random", "choice", nullptr},
    {B_random_shuffle, "_random", "shuffle", nullptr},
    {B_random_uuid, "_random", "uuid", nullptr},

    {B_ffi_open, "_ffi", "open", nullptr},
    {B_ffi_close, "_ffi", "close", nullptr},
    {B_ffi_call, "_ffi", "call", nullptr},
    {B_ffi_call_async, "_ffi", "call_async", nullptr},
    {B_ffi_call_address, "_ffi", "call_address", nullptr},
    {B_ffi_call_variadic, "_ffi", "call_variadic", nullptr},
    {B_ffi_buffer, "_ffi", "buffer", nullptr},
    {B_ffi_buffer_len, "_ffi", "buffer_len", nullptr},
    {B_ffi_buffer_bytes, "_ffi", "buffer_bytes", nullptr},
    {B_ffi_buffer_free, "_ffi", "buffer_free", nullptr},
    {B_ffi_struct, "_ffi", "struct", nullptr},
    {B_ffi_pointer, "_ffi", "pointer", nullptr},
    {B_ffi_array, "_ffi", "array", nullptr},
    {B_ffi_signature, "_ffi", "signature", nullptr},
    {B_ffi_new, "_ffi", "new", nullptr},
    {B_ffi_alloc, "_ffi", "alloc", nullptr},
    {B_ffi_ptr, "_ffi", "ptr", nullptr},
    {B_ffi_deref, "_ffi", "deref", nullptr},
    {B_ffi_offset, "_ffi", "offset", nullptr},
    {B_ffi_cast, "_ffi", "cast", nullptr},
    {B_ffi_get, "_ffi", "get", nullptr},
    {B_ffi_set, "_ffi", "set", nullptr},
    {B_ffi_to_dict, "_ffi", "to_dict", nullptr},
    {B_ffi_sizeof, "_ffi", "sizeof", nullptr},
    {B_ffi_alignof, "_ffi", "alignof", nullptr},
    {B_ffi_offsetof, "_ffi", "offsetof", nullptr},
    {B_ffi_address_of, "_ffi", "address_of", nullptr},
    {B_ffi_callback, "_ffi", "callback", nullptr},
    {B_ffi_manifest, "_ffi", "manifest", nullptr},
    {B_ffi_constant, "_ffi", "constant", nullptr},
    {B_ffi_symbol, "_ffi", "symbol", nullptr},
    {B_ffi_string, "_ffi", "string", nullptr},
    {B_ffi_variable, "_ffi", "variable", nullptr},
    {B_ffi_set_variable, "_ffi", "set_variable", nullptr},
    {B_ffi_retain, "_ffi", "retain", nullptr},
    {B_ffi_errno, "_ffi", "errno", nullptr},
    {B_ffi_set_errno, "_ffi", "set_errno", nullptr},
    {B_ffi_type_lookup, "_ffi", "type", nullptr},
    {B_ffi_function, "_ffi", "function", nullptr},
    {B_ffi_declare, "_ffi", "declare", nullptr},

    {B_db_open, "_db", "open", nullptr},
    {B_db_exec, "_db", "exec", nullptr},
    {B_db_query, "_db", "query", nullptr},
    {B_db_begin, "_db", "begin", nullptr},
    {B_db_commit, "_db", "commit", nullptr},
    {B_db_rollback, "_db", "rollback", nullptr},
    {B_db_close, "_db", "close", nullptr},
    {B_db_migrate, "_db", "migrate", nullptr},
    {B_db_pool, "_db", "pool", nullptr},
    {B_db_drivers, "_db", "drivers", nullptr},
    {B_db_available, "_db", "available", nullptr},

    {B_tls_client, "_tls", "client", nullptr},
    {B_tls_server, "_tls", "server", nullptr},
    {B_tls_alpn, "_tls", "alpn", nullptr},
    {B_tls_reused, "_tls", "reused", nullptr},
    {B_tls_peer_subject, "_tls", "peer_subject", nullptr},
    {B_tls_server_name, "_tls", "server_name", nullptr},
    {B_script_eval, "_script", "eval", nullptr},
    {B_path_host_style, "_path", "host_style", nullptr},
    {B_tls_client_auth, "_tls", "client_auth", nullptr},
    {B_http_client_request, "_http", "request", nullptr},
    {B_http_client_get, "_http", "get", nullptr},
    {B_http_client_post, "_http", "post", nullptr},
    {B_http_client_request_async, "_http", "request_async", nullptr},
    {B_http_client_get_async, "_http", "get_async", nullptr},
    {B_http_client_post_async, "_http", "post_async", nullptr},
    {B_http_request_many, "_http", "request_many", nullptr},
    {B_http_request_many_async, "_http", "request_many_async", nullptr},
    {B_http_server, "_http", "server", nullptr},
    {B_http_listen, "_http", "listen", nullptr},
    {B_http_listen_tls, "_http", "listen_tls", nullptr},
    {B_http_accept, "_http", "accept", nullptr},
    {B_http_accept_async, "_http", "accept_async", nullptr},
    {B_http_respond, "_http", "respond", nullptr},
    {B_http_respond_async, "_http", "respond_async", nullptr},
    {B_http_upgrade, "_http", "upgrade", nullptr},
    {B_http_cookies, "_http", "cookies", nullptr},
    {B_http_read_body, "_http", "read_body", nullptr},
    {B_http_close, "_http", "close", nullptr},
    {B_http_json_response, "_http", "json_response", nullptr},
    {B_http_json_error, "_http", "json_error", nullptr},
    {B_http_set_cookie, "_http", "set_cookie", nullptr},
    {B_http_protocol, "_http", "protocol", nullptr},
    {B_http_protocol_name, "_http", "protocol_name", nullptr},
    {B_http_same_site, "_http", "same_site", nullptr},
    {B_http_same_site_name, "_http", "same_site_name", nullptr},
    {B_http_multipart, "_http", "multipart", nullptr},
    {B_http2_h2_session, "_http", "h2_session", nullptr, stdlib::std_feature::http2},
    {B_tensor_zeros, "_tensor", "zeros", nullptr},
    {B_tensor_full, "_tensor", "full", nullptr},
    {B_tensor_from_list, "_tensor", "from_list", nullptr},
    {B_tensor_copy, "_tensor", "copy", nullptr},
    {B_tensor_shape, "_tensor", "shape", nullptr},
    {B_tensor_rank, "_tensor", "rank", nullptr},
    {B_tensor_dtype, "_tensor", "dtype", nullptr},
    {B_tensor_dtype_name, "_tensor", "dtype_name", nullptr},
    {B_tensor_dtype_from_string, "_tensor", "dtype_from_string", nullptr},
    {B_tensor_strides, "_tensor", "strides", nullptr},
    {B_tensor_numel, "_tensor", "numel", nullptr},
    {B_tensor_is_contiguous, "_tensor", "is_contiguous", nullptr},
    {B_tensor_get, "_tensor", "get", nullptr},
    {B_tensor_set, "_tensor", "set", nullptr},
    {B_tensor_set_many, "_tensor", "set_many", nullptr},
    {B_tensor_set_slice, "_tensor", "set_slice", nullptr},
    {B_tensor_set_slice_in_place, "_tensor", "set_slice_assign", nullptr},
    {B_tensor_set_at, "_tensor", "set_at", nullptr},
    {B_tensor_set_many_at, "_tensor", "set_many_at", nullptr},
    {B_tensor_get_pair, "_tensor", "get_pair", nullptr},
    {B_tensor_set_pair, "_tensor", "set_pair", nullptr},
    {B_tensor_real, "_tensor", "real", nullptr},
    {B_tensor_imag, "_tensor", "imag", nullptr},
    {B_tensor_conj, "_tensor", "conj", nullptr},
    {B_tensor_from_parts, "_tensor", "from_parts", nullptr},
    {B_tensor_bmm, "_tensor", "bmm", nullptr},
    {B_tensor_broadcast_to, "_tensor", "broadcast_to", nullptr},
    {B_tensor_concat, "_tensor", "concat", nullptr},
    {B_tensor_split, "_tensor", "split", nullptr},
    {B_tensor_gather, "_tensor", "gather", nullptr},
    {B_tensor_quantize_symmetric, "_tensor", "quantize_symmetric", nullptr},
    {B_tensor_quantize_symmetric_axis, "_tensor", "quantize_symmetric_axis", nullptr},
    {B_tensor_dequantize_symmetric, "_tensor", "dequantize_symmetric", nullptr},
    {B_tensor_unfold2d, "_tensor", "unfold2d", nullptr},
    {B_tensor_atan2, "_tensor", "atan2", nullptr},
    {B_tensor_matmul_i8_scaled, "_tensor", "matmul_i8_scaled", nullptr},
    {B_tensor_to_list, "_tensor", "to_list", nullptr},
    {B_tensor_slice, "_tensor", "slice", nullptr},
    {B_tensor_transpose, "_tensor", "transpose", nullptr},
    {B_tensor_reshape, "_tensor", "reshape", nullptr},
    {B_tensor_contiguous, "_tensor", "contiguous", nullptr},
    {B_tensor_astype, "_tensor", "astype", nullptr},
    {B_tensor_add, "_tensor", "add", nullptr},
    {B_tensor_sub, "_tensor", "sub", nullptr},
    {B_tensor_mul, "_tensor", "mul", nullptr},
    {B_tensor_div, "_tensor", "div", nullptr},
    {B_tensor_neg, "_tensor", "neg", nullptr},
    {B_tensor_scale, "_tensor", "scale", nullptr},
    {B_tensor_fill_in_place, "_tensor", "fill_assign", nullptr},
    {B_tensor_add_assign, "_tensor", "add_assign", nullptr},
    {B_tensor_scale_assign, "_tensor", "scale_assign", nullptr},
    {B_tensor_sub_assign, "_tensor", "sub_assign", nullptr},
    {B_tensor_mul_assign, "_tensor", "mul_assign", nullptr},
    {B_tensor_copy_from, "_tensor", "copy_assign", nullptr},
    {B_tensor_div_assign, "_tensor", "div_assign", nullptr},
    {B_tensor_abs_assign, "_tensor", "abs_assign", nullptr},
    {B_tensor_clamp_assign, "_tensor", "clamp_assign", nullptr},
    {B_tensor_sum, "_tensor", "sum", nullptr},
    {B_tensor_mean, "_tensor", "mean", nullptr},
    {B_tensor_min, "_tensor", "min", nullptr},
    {B_tensor_max, "_tensor", "max", nullptr},
    {B_tensor_sum_axis, "_tensor", "sum_axis", nullptr},
    {B_tensor_mean_axis, "_tensor", "mean_axis", nullptr},
    {B_tensor_min_axis, "_tensor", "min_axis", nullptr},
    {B_tensor_max_axis, "_tensor", "max_axis", nullptr},
    {B_tensor_argmax, "_tensor", "argmax", nullptr},
    {B_tensor_argmin, "_tensor", "argmin", nullptr},
    {B_tensor_argmax_axis, "_tensor", "argmax_axis", nullptr},
    {B_tensor_argmin_axis, "_tensor", "argmin_axis", nullptr},
    {B_tensor_permute, "_tensor", "permute", nullptr},
    {B_tensor_squeeze, "_tensor", "squeeze", nullptr},
    {B_tensor_unsqueeze, "_tensor", "unsqueeze", nullptr},
    {B_tensor_slice_multi, "_tensor", "slice_multi", nullptr},
    {B_tensor_at, "_tensor", "at", nullptr},
    {B_tensor_take, "_tensor", "take", nullptr},
    {B_tensor_abs, "_tensor", "abs", nullptr},
    {B_tensor_sqrt, "_tensor", "sqrt", nullptr},
    {B_tensor_exp, "_tensor", "exp", nullptr},
    {B_tensor_log, "_tensor", "log", nullptr},
    {B_tensor_pow, "_tensor", "pow", nullptr},
    {B_tensor_where, "_tensor", "where", nullptr},
    {B_tensor_clamp, "_tensor", "clamp", nullptr},
    {B_tensor_to_bytes, "_tensor", "to_bytes", nullptr},
    {B_tensor_from_bytes, "_tensor", "from_bytes", nullptr},
    {B_tensor_rand, "_tensor", "rand", nullptr},
    {B_tensor_randn, "_tensor", "randn", nullptr},
    {B_tensor_randint, "_tensor", "randint", nullptr},
    {B_tensor_seed, "_tensor", "seed", nullptr},
    {B_tensor_sort, "_tensor", "sort", nullptr},
    {B_tensor_argsort, "_tensor", "argsort", nullptr},
    {B_tensor_top_k, "_tensor", "top_k", nullptr},
    {B_tensor_matmul, "_tensor", "matmul", nullptr},
    {B_tensor_equal, "_tensor", "equal", nullptr},
    {B_tensor_all_close, "_tensor", "all_close", nullptr},
    {B_tensor_call, "_tensor", "call", nullptr},
    {B_tensor_has_op, "_tensor", "has_op", nullptr},
    {B_tensor_ops, "_tensor", "ops", nullptr},
    {B_tensor_plugin_load, "_tensor", "plugin_load", nullptr},
    {B_tensor_plugin_unload, "_tensor", "plugin_unload", nullptr},
    {B_tensor_plugin_list, "_tensor", "plugin_list", nullptr},
    {B_tensor_bind, "_tensor", "bind", nullptr},
    {B_tensor_call_bound, "_tensor", "call_bound", nullptr},
    {B_tensor_op_close, "_tensor", "op_close", nullptr},
    {B_tensor_set_backend, "_tensor", "set_backend", nullptr},
    {B_tensor_clear_backend, "_tensor", "clear_backend", nullptr},
    {B_tensor_backend, "_tensor", "backend", nullptr},
    {B_tensor_backends, "_tensor", "backends", nullptr},
    {B_net_tcp_connect, "_net", "tcp_connect", nullptr},
    {B_net_tcp_listen, "_net", "tcp_listen", nullptr},
    {B_net_tcp_accept, "_net", "tcp_accept", nullptr},
    {B_net_tcp_send, "_net", "tcp_send", nullptr},
    {B_net_tcp_recv, "_net", "tcp_recv", nullptr},
    {B_net_close, "_net", "close", nullptr},
    {B_net_resolve, "_net", "resolve", nullptr},
    {B_net_address_family, "_net", "address_family", nullptr},
    {B_net_tcp_shutdown, "_net", "tcp_shutdown", nullptr},
    {B_net_local_addr, "_net", "local_addr", nullptr},
    {B_net_tcp_peer_addr, "_net", "tcp_peer_addr", nullptr},
    {B_net_tcp_connect_async, "_net", "tcp_connect_async", nullptr},
    {B_net_tcp_listen_async, "_net", "tcp_listen_async", nullptr},
    {B_net_tcp_accept_async, "_net", "tcp_accept_async", nullptr},
    {B_net_tcp_send_async, "_net", "tcp_send_async", nullptr},
    {B_net_tcp_recv_async, "_net", "tcp_recv_async", nullptr},
    {B_net_resolve_async, "_net", "resolve_async", nullptr},
    {B_net_tcp_shutdown_async, "_net", "tcp_shutdown_async", nullptr},
    {B_net_udp_open, "_net", "udp_open", nullptr},
    {B_net_udp_bind, "_net", "udp_bind", nullptr},
    {B_net_udp_sendto, "_net", "udp_sendto", nullptr},
    {B_net_udp_recvfrom, "_net", "udp_recvfrom", nullptr},
    {B_net_udp_set_broadcast, "_net", "udp_set_broadcast", nullptr},
    {B_net_udp_set_multicast_loop, "_net", "udp_set_multicast_loop", nullptr},
    {B_net_udp_set_ttl, "_net", "udp_set_ttl", nullptr},
    {B_net_udp_set_multicast_ttl, "_net", "udp_set_multicast_ttl", nullptr},
    {B_net_udp_set_membership, "_net", "udp_set_membership", nullptr},
    {B_net_udp_bind_async, "_net", "udp_bind_async", nullptr},
    {B_net_udp_sendto_async, "_net", "udp_sendto_async", nullptr},
    {B_net_udp_recvfrom_async, "_net", "udp_recvfrom_async", nullptr},
    {B_net_connection_registry, "_net", "connection_registry", nullptr},
    {B_thread_channel, "_thread", "Channel", nullptr},
    {B_thread_mutex, "_thread", "mutex", nullptr},
    {B_thread_pool, "_thread", "pool", nullptr},
    {B_thread_spawn_script, "_thread", "spawn_script", nullptr},
    {B_thread_spawn_source, "_thread", "spawn_source", nullptr},
    {B_thread_spawn_function, "_thread", "spawn_function", nullptr},
    {B_thread_spawn_entry, "_thread", "spawn_entry", nullptr},
    {B_thread_debug_counts, "_thread", "debug_counts", nullptr},
    {B_gc_stats, "_gc", "stats", nullptr},
    {B_thread_select, "_thread", "select", nullptr},
    {B_thread_try_broadcast, "_thread", "try_broadcast", nullptr},
    {B_thread_broadcast, "_thread", "broadcast", nullptr},
    {B_io_read, "_io", "read", nullptr},
    {B_io_write, "_io", "write", nullptr},
    {B_io_write_all, "_io", "write_all", nullptr},
    {B_io_flush, "_io", "flush", nullptr},
    {B_io_close, "_io", "close", nullptr},
    {B_io_eof, "_io", "eof", nullptr},
    {B_io_readable, "_io", "readable", nullptr},
    {B_io_writable, "_io", "writable", nullptr},
    {B_io_seekable, "_io", "seekable", nullptr},
    {B_io_seek, "_io", "seek", nullptr},
    {B_io_seek_whence, "_io", "seek_whence", nullptr},
    {B_io_tell, "_io", "tell", nullptr},
    {B_io_read_exact, "_io", "read_exact", nullptr},
    {B_io_read_all, "_io", "read_all", nullptr},
    {B_io_read_line, "_io", "read_line", nullptr},
    {B_io_read_text, "_io", "read_text", nullptr},
    {B_io_read_line_text, "_io", "read_line_text", nullptr},
    {B_io_write_text, "_io", "write_text", nullptr},
    {B_io_copy, "_io", "copy", nullptr},
    {B_io_buffered, "_io", "buffered", nullptr},
    {B_io_read_async, "_io", "read_async", nullptr},
    {B_io_read_exact_async, "_io", "read_exact_async", nullptr},
    {B_io_read_all_async, "_io", "read_all_async", nullptr},
    {B_io_read_line_async, "_io", "read_line_async", nullptr},
    {B_io_read_text_async, "_io", "read_text_async", nullptr},
    {B_io_read_line_text_async, "_io", "read_line_text_async", nullptr},
    {B_io_write_async, "_io", "write_async", nullptr},
    {B_io_write_all_async, "_io", "write_all_async", nullptr},
    {B_io_write_text_async, "_io", "write_text_async", nullptr},
    {B_io_copy_async, "_io", "copy_async", nullptr},
    {B_io_flush_async, "_io", "flush_async", nullptr},
    {B_io_close_async, "_io", "close_async", nullptr},
    {B_read_bytes, "_fs", "read_bytes", nullptr},
    {B_read_text, "_fs", "read_text", nullptr},
    {B_write_bytes, "_fs", "write_bytes", nullptr},
    {B_write_text, "_fs", "write_text", nullptr},
    {B_append_bytes, "_fs", "append_bytes", nullptr},
    {B_fs_append_text, "_fs", "append_text", nullptr},
    {B_fs_exists, "_fs", "exists", nullptr},
    {B_fs_open, "_fs", "open", nullptr},
    {B_fs_open_mode, "_fs", "open_mode", nullptr},
    {B_fs_listdir, "_fs", "listdir", nullptr},
    {B_fs_mkdir, "_fs", "mkdir", nullptr},
    {B_fs_remove, "_fs", "remove", nullptr},
    {B_fs_rename, "_fs", "rename", nullptr},
    {B_fs_stat, "_fs", "stat", nullptr},
    {B_fs_cwd, "_fs", "cwd", nullptr},
    {B_fs_chdir, "_fs", "chdir", nullptr},
    {B_fs_copy, "_fs", "copy", nullptr},
    {B_fs_which, "_fs", "which", nullptr},
    {B_fs_glob, "_fs", "glob", nullptr},
    {B_fs_mkdtemp, "_fs", "mkdtemp", nullptr},
    {B_fs_read_bytes_async, "_fs", "read_bytes_async", nullptr},
    {B_fs_read_text_async, "_fs", "read_text_async", nullptr},
    {B_fs_write_bytes_async, "_fs", "write_bytes_async", nullptr},
    {B_fs_write_text_async, "_fs", "write_text_async", nullptr},
    {B_fs_append_bytes_async, "_fs", "append_bytes_async", nullptr},
    {B_fs_append_text_async, "_fs", "append_text_async", nullptr},
    {B_fs_exists_async, "_fs", "exists_async", nullptr},
    {B_fs_stat_async, "_fs", "stat_async", nullptr},
    {B_fs_listdir_async, "_fs", "listdir_async", nullptr},
    {B_fs_mkdir_async, "_fs", "mkdir_async", nullptr},
    {B_fs_remove_async, "_fs", "remove_async", nullptr},
    {B_fs_rename_async, "_fs", "rename_async", nullptr},
    {B_fs_copy_async, "_fs", "copy_async", nullptr},
    {B_fs_glob_async, "_fs", "glob_async", nullptr},
    {B_fs_which_async, "_fs", "which_async", nullptr},
    {B_fs_mkdtemp_async, "_fs", "mkdtemp_async", nullptr},
    {B_fs_watch, "_fs", "watch", nullptr},
    {B_command, "_process", "command", nullptr},
    {B_command_status, "_process", "command_status", nullptr},
    {B_process_run_command, "_process", "run_command", nullptr},
    {B_process_spawn_command, "_process", "spawn_command", nullptr},
    {B_process_spawn_pipe, "_process", "spawn_pipe", nullptr},
    {B_process_io, "_process", "io", nullptr},
    {B_process_run_entry, "_process", "run_entry", nullptr},
    {B_process_spawn_entry, "_process", "spawn_entry", nullptr},
    {B_process_run_function, "_process", "run_function", nullptr},
    {B_process_spawn_function, "_process", "spawn_function", nullptr},
    {B_process_result, "_process", "result", nullptr},
    {B_process_wait, "_process", "wait", nullptr},
    {B_process_kill, "_process", "kill", nullptr},
    {B_process_close, "_process", "close", nullptr},
    {B_process_pid, "_process", "pid", nullptr},
    {B_process_rss, "_process", "rss", nullptr},
    {B_process_children, "_process", "children", nullptr},
    {B_process_tree_rss, "_process", "tree_rss", nullptr},
    {B_process_stderr_mode, "_process", "stderr_mode", nullptr},
    {B_ipc_shared_open, "_ipc_shared", "open", nullptr},
    {B_ipc_lock, "_ipc_shared", "lock", nullptr},
    {B_http_server, "_server", "new", nullptr},
    {B_ws_connect, "_websocket", "connect", nullptr},
    {B_ws_connect_async, "_websocket", "connect_async", nullptr},
    {B_ws_accept, "_websocket", "accept", nullptr},
    {B_ws_send, "_websocket", "send", nullptr},
    {B_ws_send_async, "_websocket", "send_async", nullptr},
    {B_ws_receive, "_websocket", "receive", nullptr},
    {B_ws_receive_async, "_websocket", "receive_async", nullptr},
    {B_ws_ping, "_websocket", "ping", nullptr},
    {B_ws_close, "_websocket", "close", nullptr},
    {B_complex_exp, "_complex", "exp", nullptr},
    {B_complex_log, "_complex", "log", nullptr},
    {B_complex_sqrt, "_complex", "sqrt", nullptr},
    {B_complex_sin, "_complex", "sin", nullptr},
    {B_complex_cos, "_complex", "cos", nullptr},
    {B_complex_tan, "_complex", "tan", nullptr},
    {B_complex_sinh, "_complex", "sinh", nullptr},
    {B_complex_cosh, "_complex", "cosh", nullptr},
    {B_complex_tanh, "_complex", "tanh", nullptr},
    {B_complex_pow, "_complex", "pow", nullptr},
    {B_linalg_det, "_linalg", "det", nullptr},
    {B_linalg_solve, "_linalg", "solve", nullptr},
    {B_linalg_inverse, "_linalg", "inverse", nullptr},
    {B_linalg_identity, "_linalg", "identity", nullptr},
    {B_linalg_diag, "_linalg", "diag", nullptr},
    {B_linalg_qr, "_linalg", "qr", nullptr},
    {B_linalg_svd, "_linalg", "svd", nullptr},
    {B_linalg_cholesky, "_linalg", "cholesky", nullptr},
    {B_linalg_lstsq, "_linalg", "lstsq", nullptr},
    {B_console_write, "_console", "write", nullptr},
    {B_console_write_line, "_console", "write_line", nullptr},
    {B_print, "_console", "print", nullptr},
    {B_println, "_console", "print_line", nullptr},
    {B_console_read_line, "_console", "read_line", nullptr},
    {B_input, "_console", "input", nullptr},
    {B_env_get, "_env", "get", nullptr},
    {B_env_has, "_env", "has", nullptr},
    {B_env_set, "_env", "set", nullptr},
    {B_env_unset, "_env", "unset", nullptr},
    {B_env_all, "_env", "all", nullptr},
    {B_sys_args, "_sys", "args", nullptr},
    {B_sys_script, "_sys", "script", nullptr},
    {B_sys_executable, "_sys", "executable", nullptr},
    {B_sys_exit, "_sys", "exit", nullptr},
    {B_sys_is_main, "_sys", "is_main", nullptr},
    {B_sys_os_info, "_sys", "os_info", nullptr},
    {B_sys_capabilities, "_sys", "capabilities", nullptr},
    {B_sys_drain_requested, "_sys", "drain_requested", nullptr},
    {B_sys_drain_remaining_ms, "_sys", "drain_remaining_ms", nullptr},
    {B_sys_drain_expired, "_sys", "drain_expired", nullptr},
    {B_sys_drain_effective_timeout, "_sys", "drain_effective_timeout", nullptr},
    {B_crypto_sha256, "_crypto", "sha256", nullptr},
    {B_crypto_hmac_sha256, "_crypto", "hmac_sha256", nullptr},
    {B_crypto_sha256_bytes, "_crypto", "sha256_bytes", nullptr},
    {B_crypto_hmac_sha256_bytes, "_crypto", "hmac_sha256_bytes", nullptr},
    {B_password_hash, "_password", "hash", nullptr},
    {B_password_verify, "_password", "verify", nullptr},
    {B_compress_gzip, "_compress", "gzip", nullptr},
    {B_compress_gunzip, "_compress", "gunzip", nullptr},
    {B_compress_zlib, "_compress", "zlib", nullptr},
    {B_compress_unzlib, "_compress", "unzlib", nullptr},
    {B_compress_deflate, "_compress", "deflate", nullptr},
    {B_compress_inflate, "_compress", "inflate", nullptr},
    {B_worker_pool, "_worker", "pool", nullptr},
    {B_worker_call, "_worker", "call", nullptr},
    {B_worker_map, "_worker", "map", nullptr},
    {B_worker_submit, "_worker", "submit", nullptr},
    {B_worker_submit_bytes, "_worker", "submit_bytes", nullptr},
    {B_worker_call_bytes, "_worker", "call_bytes", nullptr},
    {B_worker_wait, "_worker", "wait", nullptr},
    {B_worker_shutdown, "_worker", "shutdown", nullptr},
    {B_worker_stats, "_worker", "stats", nullptr},
    {B_entry_encode, "_entry", "encode", nullptr},
    {B_entry_encode_value, "_entry", "encode_value", nullptr},
    {B_entry_decode_value, "_entry", "decode_value", nullptr},
    {B_kv_rocks_available, "_kv_rocks", "available", nullptr},
    {B_kv_rocks_open, "_kv_rocks", "open", nullptr},
    {B_kv_rocks_put, "_kv_rocks", "put", nullptr},
    {B_kv_rocks_get, "_kv_rocks", "get", nullptr},
    {B_kv_rocks_delete, "_kv_rocks", "delete", nullptr},
    {B_kv_rocks_has, "_kv_rocks", "has", nullptr},
    {B_kv_rocks_scan, "_kv_rocks", "scan", nullptr},
    {B_kv_rocks_count, "_kv_rocks", "count", nullptr},
    {B_kv_rocks_clear, "_kv_rocks", "clear", nullptr},
    {B_kv_rocks_close, "_kv_rocks", "close", nullptr},
    {B_kv_leveldb_available, "_kv_leveldb", "available", nullptr},
    {B_kv_leveldb_open, "_kv_leveldb", "open", nullptr},
    {B_kv_leveldb_put, "_kv_leveldb", "put", nullptr},
    {B_kv_leveldb_get, "_kv_leveldb", "get", nullptr},
    {B_kv_leveldb_delete, "_kv_leveldb", "delete", nullptr},
    {B_kv_leveldb_has, "_kv_leveldb", "has", nullptr},
    {B_kv_leveldb_scan, "_kv_leveldb", "scan", nullptr},
    {B_kv_leveldb_count, "_kv_leveldb", "count", nullptr},
    {B_kv_leveldb_clear, "_kv_leveldb", "clear", nullptr},
    {B_kv_leveldb_close, "_kv_leveldb", "close", nullptr},
    {B_kind_of, "_type", "kind_of", nullptr},
    {B_type_name, "_type", "name", nullptr},
    {B_type_package, "_type", "package_name", nullptr},
    {B_type_module_name, "_type", "module_name", nullptr},
    {B_type_source, "_type", "source", nullptr},
    {B_range, "_utils", "range", nullptr},
    {B_utils_die, "_utils", "die", nullptr},
    {B_ref_set, "_ref", "set", nullptr},
    {B_ref_upgrade, "_ref", "upgrade", nullptr},
    {B_ref_snapshot, "_ref", "snapshot", nullptr},
    {B_ref_get, "_ref", "get", nullptr},
    {B_meta_type_info, "_meta", "type_info", nullptr},
    {B_meta_fields, "_meta", "fields", nullptr},
    {B_meta_variants, "_meta", "variants", nullptr},
    {B_meta_methods, "_meta", "methods", nullptr},
    {B_meta_protocols, "_meta", "protocols", nullptr},
    {B_meta_implements, "_meta", "implements", nullptr},
    {B_meta_has_type, "_meta", "has_type", nullptr},
    {B_meta_has_method, "_meta", "has_method", nullptr},
    {B_meta_has_field, "_meta", "has_field", nullptr},
    {B_meta_has_variant, "_meta", "has_variant", nullptr},
    {B_meta_field, "_meta", "field", nullptr},
    {B_meta_method, "_meta", "method", nullptr},
    {B_meta_variant, "_meta", "variant", nullptr},
    {B_meta_generic_info, "_meta", "generic_info", nullptr},
    {B_meta_type_args, "_meta", "type_args", nullptr},
    {B_meta_type_params, "_meta", "type_params", nullptr},
    {B_enum_decode, "_enum", "decode", nullptr},
    {B_enum_encode, "_enum", "encode", nullptr},
    {B_enum_tag, "_enum", "tag", nullptr},
    {B_struct_decode, "_struct", "decode", nullptr},
    {B_struct_encode, "_struct", "encode", nullptr},
    {B_module_load, "_native", "load", nullptr},
    {B_module_unload, "_native", "unload", nullptr},
    {B_module_dir, "_module", "dir", nullptr},
    {B_module_native, "_module", "native", nullptr},
    {B_generator_next, "_generator", "next", nullptr},
    {B_generator_done, "_generator", "done", nullptr},
    {B_generator_close, "_generator", "close", nullptr},
    {B_result_ok, "_result", "ok", nullptr},
    {B_result_err, "_result", "err", nullptr},
    {B_result_is_ok, "_result", "is_ok", nullptr},
    {B_result_is_err, "_result", "is_err", nullptr},
    {B_result_unwrap, "_result", "unwrap", nullptr},
    {B_result_unwrap_or, "_result", "unwrap_or", nullptr},
    {B_result_value, "_result", "value", nullptr},
    {B_result_error, "_result", "error", nullptr},
    {B_result_capture, "_result", "capture", nullptr},
    {B_error_new, "_error", "new", nullptr},
    {B_error_kind, "_error", "kind", nullptr},
    {B_error_message, "_error", "message", nullptr},
    {B_error_trace, "_error", "trace", nullptr},
    {B_error_location, "_error", "location", nullptr},
    {B_error_format_trace, "_error", "format_trace", nullptr},
    {B_assert_that, "_assert", "that", nullptr},
    {B_assert_schema, "_assert", "schema", nullptr},
    {B_log_new, "_log", "new", nullptr},
    {B_log_emit, "_log", "emit", nullptr},
    {B_log_enabled, "_log", "enabled", nullptr},
    {B_log_levels, "_log", "levels", nullptr},
    {B_log_flush, "_log", "flush", nullptr},
    {B_log_set_level, "_log", "set_level", nullptr},
    {B_log_format, "_log", "format", nullptr},
    {B_log_output, "_log", "output", nullptr},
    {B_log_timezone, "_log", "timezone", nullptr},
    {B_log_on_error, "_log", "on_error", nullptr},
    {B_task_sleep, "_task", "sleep", nullptr},
    {B_task_yield, "_task", "yield", nullptr},
    {B_task_scope, "_task", "scope", nullptr},
    {B_task_launch, "_task", "launch", nullptr},
    {B_task_wait, "_task", "wait", nullptr},
    {B_task_wait_all, "_task", "wait_all", nullptr},
    {B_task_cancel, "_task", "cancel", nullptr},
    {B_task_done, "_task", "done", nullptr},
    {B_task_detach, "_task", "detach", nullptr},
    {B_task_catch, "_task", "catch", nullptr},
    {B_task_try_wait, "_task", "try_wait", nullptr},
    {B_task_try_wait_all, "_task", "try_wait_all", nullptr},
    {B_task_retry, "_task", "retry", nullptr},
    {B_task_timeout, "_task", "timeout", nullptr},
    {B_task_rate_limit, "_task", "rate_limit", nullptr},
    {B_task_acquire, "_task", "acquire", nullptr},
    {B_task_bounded_parallel_map, "_task", "bounded_parallel_map", nullptr},
    {B_task_in_fiber, "_task", "in_fiber", nullptr},
};

const builtin_spec *find_module_spec(const char *module, const char *name) {
    if (!module || !name)
        return nullptr;
    for (const builtin_spec &spec : kSpecs) {
        if (std::strcmp(spec.module, module) == 0 &&
            std::strcmp(spec.name, name) == 0)
            return &spec;
    }
    return nullptr;
}

const char *public_module_name(const char *module) {
    if (module) {
        for (const builtin_module_spec &spec : kModules) {
            if (std::strcmp(spec.name, module) == 0 && spec.public_name)
                return spec.public_name;
        }
    }
    return module ? module : "";
}

} // namespace

const builtin_spec *builtin_specs(std::size_t &count) {
    /* Tag entries that did not declare a feature from their native module,
     * so capability gating only needs one mapping instead of thousands of
     * table annotations. */
    static const std::vector<builtin_spec> tagged = [] {
        std::vector<builtin_spec> out(std::begin(kSpecs),
                                     std::end(kSpecs));
        for (builtin_spec &spec : out) {
            if (spec.feature != stdlib::std_feature::always)
                continue;
            spec.feature = stdlib::std_feature_for_module(spec.module);
        }
        return out;
    }();
    count = tagged.size();
    return tagged.data();
}

const builtin_method_spec *builtin_method_specs(std::size_t &count) {
    static const std::vector<builtin_method_spec> table = [] {
        std::size_t count = 0;
        const builtin_method_info *infos = builtin_method_infos(count);
        std::vector<builtin_method_spec> out;
        out.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            const builtin_method_info &meta = infos[i];
            const builtin_spec *spec =
                meta.canonical ? find_builtin_spec_path(meta.canonical)
                               : find_module_spec(meta.module, meta.name);
            if (!spec)
                continue;
            const std::string path =
                meta.canonical
                    ? std::string(meta.canonical)
                    : std::string(public_module_name(meta.module)) + "." +
                          meta.name;
            out.push_back({meta.receiver, meta.name, path, spec->id,
                           meta.callable, meta.effect});
        }
        return out;
    }();
    count = table.size();
    return table.data();
}

const builtin_method_spec *find_builtin_method(builtin_receiver receiver,
                                              const char *name) {
    if (!name)
        return nullptr;
    std::size_t count = 0;
    const builtin_method_spec *specs = builtin_method_specs(count);
    for (std::size_t i = 0; i < count; ++i) {
        if (specs[i].callable && specs[i].receiver == receiver &&
            std::strcmp(specs[i].name, name) == 0)
            return &specs[i];
    }
    return nullptr;
}

const builtin_spec *find_builtin_spec(int id) {
    for (const builtin_spec &spec : kSpecs) {
        if (spec.id == id)
            return &spec;
    }
    return nullptr;
}

const builtin_module_spec *find_builtin_module(const char *name) {
    if (!name)
        return nullptr;
    for (const builtin_module_spec &module : kModules) {
        if (std::strcmp(module.name, name) == 0)
            return &module;
    }
    return nullptr;
}

const builtin_spec *find_builtin_spec_path(const char *path) {
    if (!path || std::strncmp(path, "std.", 4) != 0)
        return nullptr;
    const char *module = path + 4;
    const char *dot = std::strchr(module, '.');
    if (!dot || dot == module || dot[1] == '\0')
        return nullptr;
    const std::size_t module_length = (std::size_t)(dot - module);
    const char *name = dot + 1;
    for (const builtin_spec &spec : kSpecs) {
        if (!spec.module || spec.module[0] != '_')
            continue;
        if (std::strlen(spec.module) != module_length + 1)
            continue;
        if (std::strncmp(spec.module + 1, module, module_length) != 0)
            continue;
        if (std::strcmp(spec.name, name) == 0)
            return &spec;
    }
    return nullptr;
}

bool validate_builtin_specs(std::string &error) {
    std::unordered_map<int, const builtin_signature *> signatures;
    std::unordered_map<std::string, int> paths;
    for (const builtin_spec &spec : kSpecs) {
        std::string path = std::string(spec.module) + "." + spec.name;
        auto seen = paths.find(path);
        if (seen != paths.end() && seen->second != spec.id) {
            error = "duplicate builtin path " + path;
            return false;
        }
        paths[path] = spec.id;
        if (!spec.signature)
            continue;
        auto found = signatures.find(spec.id);
        if (found != signatures.end() && found->second != spec.signature) {
            error = "builtin id " + std::to_string(spec.id) +
                    " has conflicting signatures";
            return false;
        }
        signatures[spec.id] = spec.signature;
    }
    std::unordered_map<std::string, int> methods;
    std::size_t method_count = 0;
    const builtin_method_info *method_infos =
        builtin_method_infos(method_count);
    for (std::size_t i = 0; i < method_count; ++i) {
        const builtin_method_info &meta = method_infos[i];
        const std::string path =
            meta.canonical
                ? std::string(meta.canonical)
                : std::string(public_module_name(meta.module)) + "." +
                      meta.name;
        const builtin_spec *spec =
            meta.canonical ? find_builtin_spec_path(meta.canonical)
                           : find_module_spec(meta.module, meta.name);
        if (!spec) {
            error = std::string("method metadata references unknown builtin ") +
                    path;
            return false;
        }
        if (meta.receiver == builtin_receiver::none ||
            (!meta.callable && meta.effect == builtin_effect::none)) {
            error = std::string("method metadata has no receiver or use for ") +
                    path;
            return false;
        }
        if (find_builtin_spec_path(path.c_str()) != spec) {
            error = "method metadata path does not resolve: " + path;
            return false;
        }
        const std::string key =
            std::to_string(static_cast<int>(meta.receiver)) + ":" + meta.name;
        if (!methods.emplace(key, spec->id).second) {
            error = "duplicate method metadata for " + path;
            return false;
        }
    }
    return true;
}

} // namespace builtins
} // namespace ski
