#include "http.h"
#include "builtins_support.h"
#include "http_url.h"
#include "http_header.h"
#include "http_cookie.h"
#include "http_async.h"
#include "http_body.h"
#include "http_response.h"
#include "http_capabilities.h"
#include "http_enum.h"
#include "http_message.h"
#include "http1_message.h"
#include "http1_client_util.h"
#include "http1_pool.h"
#include "http1_client_sync.h"
#include "http1_client_async.h"
#include "http1_server_io.h"
#include "http1_server_host.h"
#include "http_server_internal.h"
#include "tls_server_options.h"
#include "io_options.h"

#include "net_internal.h"
#include "text_internal.h"
#include "runtime_context.h"
#include "ast.h"
#include "builtin_enum.h"
#include "compression.h"
#include "cookie.h"
#include "encoding.h"
#include "eval.h"
#include "fiber.h"
#include "gc_roots.h"
#include "event_loop.h"
#include "http1_parser.h"
#include "json.h"
#include "net.h"
#include "os_info_builtin.h"
#include "package.h"
#include "parser_lock.h"
#include "path.h"
#include "path_option.h"
#include "platform.h"
#include "process_spawn.h"
#include "repl.h"
#include "runtime_state.h"
#include "symbol.h"
#include "task.h"
#include "thread_channel.h"
#include "worker_pool.h"
#ifdef SKI_ENABLE_HTTP2
#include "http2.h"
#endif
#ifdef SKI_ENABLE_TLS
#include "tls.h"
#endif
#include "valuetype.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <chrono>
#include <cstring>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using ski::http_internal::await_task_value;
using ski::http_internal::drain_http1_pull_body;
using ski::http_internal::http1_pull_body;
using ski::http_internal::read_request_headers_async;
using ski::http_internal::read_message;
using ski::http_internal::read_message_async;
using ski::http_internal::pool_acquire;
using ski::http_internal::pool_add;
using ski::http_internal::pool_discard;
using ski::http_internal::pool_release;
using ski::http_internal::pool_shutdown;
using ski::http_internal::pooled_connection;
using ski::http_internal::async_write;
using ski::http_internal::await_task_timeout;
using ski::http_internal::await_task_value_timeout;
using ski::http_internal::hex_size;
using ski::http_internal::is_redirect_status;
using ski::http_internal::redirect_headers;
using ski::http_internal::write_chunked_body;
using ski::http_internal::write_stream_data;
using ski::http_internal::apply_response_decompression;
using ski::http_internal::do_request;
using ski::http_internal::do_request_once;
using ski::http_internal::http_get_async;
using ski::http_internal::http_post_async;
using ski::http_internal::http_accept;
using ski::http_internal::http_accept_async;
using ski::http_internal::http_listen;
using ski::http_internal::http_listen_tls;
using ski::http_internal::http_respond;
using ski::http_internal::http_respond_async;
using ski::http_internal::http_close_tracked_connections;
using ski::http_internal::http_force_stopping;
using ski::http_internal::http_connection_fn;
using ski::http_internal::http_protocol_config;
using ski::http_internal::make_http_protocol_config;
using ski::http_internal::read_protocol_option;
using ski::http_internal::start_http_server;
using ski::http_internal::parse_tls_certs;
using ski::http_internal::tls_certs_value;
using ski::http_internal::build_server_tls_options;
using ski::http_internal::http_request_async;
using ski::http_internal::http_get;
using ski::http_internal::http_post;
using ski::http_internal::http_request;
using ski::http_internal::build_request;
using ski::http_internal::copy_headers;
using ski::http_internal::redirect_options;
using ski::http_internal::body_value;
using ski::http_internal::fill_request_context;
using ski::http_internal::make_request;
using ski::http_internal::build_response;
using ski::http_internal::make_response;
using ski::http_internal::reason_phrase;
using ski::http_internal::http_close;
using ski::http_internal::http_protocol_name_from_enum;
using ski::http_internal::http_same_site_name_from_enum;
using ski::http_internal::http_set_cookie;
using ski::http_internal::http_upgrade;
using ski::http_internal::http_json_error;
using ski::http_internal::make_capabilities;
using ski::http_internal::capability_enabled;
using ski::http_internal::capabilities_value;
using ski::http_internal::thread_server_response;
using ski::http_internal::request_unsupported_feature;
using ski::http_internal::http_platform_name;
using ski::http_internal::http_json_response;
using ski::http_internal::json_error_response;
using ski::http_internal::json_response_value;
using ski::http_internal::cookies_from_header_values;
using ski::http_internal::http_cookies;
using ski::http_internal::set_cookie_list;
using ski::http_internal::add_header_value;
using ski::http_internal::add_trace_context;
using ski::http_internal::append_headers;
using ski::http_internal::compute_request_id;
using ski::http_internal::first_header_value;
using ski::http_internal::header_exists;
using ski::http_internal::header_value;
using ski::http_internal::headers_dict;
using ski::http_internal::headers_request_close;
using ski::http_internal::make_header_values_dict;
using ski::http_internal::trim_header_text;

using tls_sni_cert = ski_tls_server_options::sni_cert;

namespace {

using ski::builtins_internal::free_args;

using ski::http_internal::connection_key;
using ski::http_internal::parse_url;
using ski::http_internal::resolve_redirect_url;
using ski::http_internal::same_http_origin;
using ski::http_internal::split_request_target;
using ski::http_internal::url_parts;

using ski::builtins_internal::call_net;
using ski::builtins_internal::close_socket;

using ski::builtins_internal::dict_get;
using ski::builtins_internal::dict_set;
using ski::builtins_internal::positive_size_option;

bool callable_value(value_t *value) {
    return value && (value->type == T_func || value->type == T_builtin ||
                     value->type == T_method);
}

using ski::builtins_internal::lower_ascii;

value_t *http_serve(const std::vector<value_t *> &args,
                    std::shared_ptr<http_server_state> *out_state = nullptr,
                    task_ptr *out_task = nullptr) {
    if (args.size() < 2 || args.size() > 5 || args[0]->type != T_dict ||
        (args[1]->type != T_func && args[1]->type != T_builtin &&
         args[1]->type != T_method && args[1]->type != T_native)) {
        yyerror("std.server expects server, handler, optional "
                "max_requests, max_per_connection, idle_timeout_ms");
        return NULL;
    }
    value_t *socket = dict_get(args[0], "socket");
    if (!socket) {
        yyerror("std.server expects a std.http server");
        return NULL;
    }
    long long max_requests = 0;
    long long max_per_connection = 100;
    long long idle_timeout_ms = 0;
    for (size_t i = 2; i < args.size(); ++i) {
        if (args[i]->type != T_int ||
            ((int_value_t *)args[i])->value < 0) {
            yyerror("std.server limits must be non-negative integers");
            return NULL;
        }
        long long value = ((int_value_t *)args[i])->value;
        if (i == 2)
            max_requests = value;
        else if (i == 3)
            max_per_connection = value;
        else
            idle_timeout_ms = value;
    }

    std::string cert_file;
    std::string key_file;
    std::string client_ca_file;
    std::string client_auth;
    if (!ski_path::option_server_tls_paths(args[0], "std.server",
                                             cert_file, key_file,
                                             client_ca_file))
        return NULL;
    value_t *client_auth_value = dict_get(args[0], "client_auth");
    if (!ski_tls_server_options::client_auth_string(client_auth_value,
                                                      client_auth)) {
        yyerror("std.server: invalid client_auth");
        return NULL;
    }

    std::vector<tls_sni_cert> sni_certs;
    if (!parse_tls_certs(args[0], "std.server", sni_certs))
        return NULL;

    value_t *on_request_body = dict_get(args[0], "on_request_body");
    if (on_request_body && on_request_body->type == T_null)
        on_request_body = NULL;
    if (on_request_body && !callable_value(on_request_body)) {
        yyerror("std.server on_request_body must be a function");
        return NULL;
    }
    bool stream_request_body = false;
    value_t *stream_body_value =
        dict_get(args[0], "stream_request_body");
    if (stream_body_value && stream_body_value->type != T_null) {
        if (stream_body_value->type != T_bool) {
            yyerror("std.server stream_request_body must be a bool");
            return NULL;
        }
        stream_request_body =
            ((bool_value_t *)stream_body_value)->value;
    }
    if (stream_request_body && on_request_body) {
        yyerror("std.server cannot combine stream_request_body with "
                "on_request_body");
        return NULL;
    }

    long long max_connections = 0;
    value_t *max_connections_value = dict_get(args[0], "max_connections");
    if (max_connections_value) {
        if (max_connections_value->type != T_int ||
            ((int_value_t *)max_connections_value)->value < 0) {
            yyerror("std.server max_connections must be a "
                    "non-negative integer");
            return NULL;
        }
        max_connections = ((int_value_t *)max_connections_value)->value;
    }
    std::size_t max_header_bytes = 64 * 1024;
    std::size_t max_headers = 100;
    std::size_t max_body_bytes = 16 * 1024 * 1024;
    if (!positive_size_option(args[0], "max_header_bytes",
                              max_header_bytes) ||
        !positive_size_option(args[0], "max_headers", max_headers) ||
        !positive_size_option(args[0], "max_body_bytes", max_body_bytes))
        return NULL;

    long long handler_timeout_ms = 0;
    value_t *handler_timeout_value =
        dict_get(args[0], "handler_timeout_ms");
    if (handler_timeout_value &&
        handler_timeout_value->type != T_null) {
        if (handler_timeout_value->type != T_int ||
            ((int_value_t *)handler_timeout_value)->value < 0) {
            yyerror("std.server handler_timeout_ms must be a "
                    "non-negative integer");
            return NULL;
        }
        handler_timeout_ms =
            ((int_value_t *)handler_timeout_value)->value;
    }

    http_server_state state;
    state.max_requests = max_requests;
    state.max_per_connection = max_per_connection;
    state.idle_timeout_ms = idle_timeout_ms;
    state.handler_timeout_ms = handler_timeout_ms;
    state.max_connections = max_connections;
    state.stream_request_body = stream_request_body;
    state.on_request_body = on_request_body;
    state.max_header_bytes = max_header_bytes;
    state.max_headers = max_headers;
    state.max_body_bytes = max_body_bytes;
    state.shared = std::make_shared<http_shared_state>();
    state.protocol = read_protocol_option(nullptr, args[0], "http1");
    if (state.protocol.empty())
        return NULL;
#ifdef SKI_ENABLE_HTTP2
    state.http2_enabled = state.protocol != "http1";
#else
    if (state.protocol == "http2") {
        yyerror("std.server: HTTP/2 is not available in this build");
        return NULL;
    }
#endif

    value_t *handler = args[1];
    std::shared_ptr<http_server_state> shared_state =
        std::make_shared<http_server_state>(state);
    http_protocol_config protocol =
        make_http_protocol_config(shared_state.get(), !cert_file.empty());
    if (out_state)
        *out_state = shared_state;
    task_ptr server_task = start_http_server(
        socket, handler, shared_state, cert_file, key_file, client_ca_file,
        client_auth, protocol.alpn, sni_certs, protocol.connection);
    if (!server_task)
        return NULL;
    if (out_task) {
        *out_task = server_task;
        return newnull();
    }
    return await_task_value(new_task_value(std::move(server_task)));
}



} // namespace

#if SKI_HAS_REUSE_PORT

void reuse_port_worker_fail(
    const std::shared_ptr<reuse_port_server_state> &server,
    const std::string &error) {
    {
        std::lock_guard<std::mutex> lock(server->mutex);
        if (!server->startup_failed) {
            server->startup_failed = true;
            server->startup_error = error;
        }
    }
    server->cv.notify_all();
}

value_t *make_reuse_handler(
    const std::shared_ptr<reuse_port_server_state> &server,
    value_t *handler, std::size_t worker_index) {
    return newnativeval(
        [server, handler, worker_index](
            const std::vector<value_t *> &args) -> value_t * {
            if (args.empty() || !args[0] || args[0]->type != T_dict)
                return nullptr;
            if (server->unsupported_501)
                return thread_server_response(
                    501, server->unsupported_message);
            server->active.fetch_add(1);
            value_t *source = args[0];
            std::string unsupported;
            if (request_unsupported_feature(source, unsupported, true,
                                            true)) {
                server->active.fetch_sub(1);
                return thread_server_response(501, unsupported);
            }
            value_t *request = (value_t *)newdictval();
            const char *fields[] = {
                "method", "path", "target", "query", "cookies",
                "header_values", "request_id", "client_ip",
                "forwarded_for", "forwarded_proto", "trace_id", "span_id",
                "parent_span_id", "trace_flags", "traceparent", "headers",
                "body", "http_major", "http_minor", "keep_alive",
                "body_reader", "socket", "connection_id", "scheme",
                "authority"};
            for (const char *field : fields) {
                value_t *value = dict_get(source, field);
                if (value)
                    dict_set(request, field, dupval(value));
            }
            value_t *socket = dict_get(source, "socket");
            if (socket) {
                value_t *peer =
                    call_net(B_net_tcp_peer_addr, {dupval(socket)});
                if (peer && peer->type == T_dict) {
                    value_t *address = dict_get(peer, "address");
                    value_t *port = dict_get(peer, "port");
                    if (address)
                        dict_set(request, "remote_addr",
                                 dupval(address));
                    if (port)
                        dict_set(request, "remote_port",
                                 dupval(port));
                }
                freeval(peer);
            }
            dict_set(request, "worker_id",
                     newintval((long long)worker_index));

            value_t *response =
                ski_call_function(handler, {request});
            if (response && is_task_value(response))
                response = await_task_value(response);
            if (response)
                server->completed.fetch_add(1);
            else
                server->failed.fetch_add(1);
            server->active.fetch_sub(1);
            return response;
        },
        server);
}

void reuse_port_worker_main(
    std::shared_ptr<reuse_port_server_state> server,
    std::size_t worker_index,
    std::shared_ptr<const thread_env_snapshot> env_snapshot) {
    thread_env_install(env_snapshot);
    server->alive.fetch_add(1);
    std::string error;
    thread_worker_begin(server->worker_vm, error);

    struct value_t *handler = nullptr;
    bool loaded = false;
    try {
        package_configure(server->script, {});
        if (parse_worker_source(server->script, error)) {
            handler = lookup_global_symbol(server->entry.c_str());
            if (!callable_value(handler))
                error = "worker entry function not found: " +
                        server->entry;
            else
                loaded = true;
        }
    } catch (const std::exception &e) {
        error = e.what();
    } catch (...) {
        error = "worker startup failed";
    }

    if (!loaded) {
        reuse_port_worker_fail(server, error);
        thread_worker_end();
        server->alive.fetch_sub(1);
        return;
    }

    std::vector<value_t *> listen_args;
    listen_args.push_back(newstrval(server->host.c_str()));
    listen_args.push_back(newintval(server->port));
    listen_args.push_back(newintval(0));
    listen_args.push_back(newstrval("any"));
    value_t *options = (value_t *)newdictval();
    dict_set(options, "reuse_port", newboolval(true));
    listen_args.push_back(options);
    value_t *listener = call_net(B_net_tcp_listen, listen_args);
    if (!listener) {
        reuse_port_worker_fail(
            server, "could not bind reuse_port listener");
        thread_worker_end();
        server->alive.fetch_sub(1);
        return;
    }

    {
        std::lock_guard<std::mutex> lock(server->mutex);
        ++server->ready;
    }
    server->cv.notify_all();

    std::shared_ptr<http_server_state> state =
        std::make_shared<http_server_state>(*server->config);
    state->shared = server->shared;
    state->tracked_connections =
        std::make_shared<http_connection_registry>();
    value_t *wrapped = make_reuse_handler(server, handler, worker_index);

    http_protocol_config protocol =
        make_http_protocol_config(state.get(), !server->cert_file.empty());

    task_ptr task = start_http_server(
        listener, wrapped, state, server->cert_file, server->key_file,
        server->client_ca_file, server->client_auth, protocol.alpn,
        server->certs, protocol.connection);
    if (task) {
        value_t *result = fiber_await_task(task);
        freeval(result);
    }
    freeval(wrapped);
    freeval(listener);
    thread_worker_end();
    server->alive.fetch_sub(1);
}

std::shared_ptr<reuse_port_server_state> create_reuse_port_server(
    const std::string &host, int port, const std::string &script,
    const std::string &entry, std::size_t workers, bool worker_vm,
    const std::string &cert_file, const std::string &key_file,
    const std::string &client_ca_file, const std::string &client_auth,
    const std::vector<tls_sni_cert> &sni_certs,
    std::shared_ptr<http_server_state> config, std::string &error) {
    std::shared_ptr<reuse_port_server_state> server =
        std::make_shared<reuse_port_server_state>();
    server->shared = config->shared;
    server->config = std::move(config);
    server->http2_enabled = server->config->http2_enabled;
    server->unsupported_501 = server->config->unsupported_501;
    server->unsupported_message = server->config->unsupported_message;
    server->host = host;
    server->port = port;
    server->script = script;
    server->entry = entry;
    server->worker_vm = worker_vm;
    server->worker_count = workers;
    server->cert_file = cert_file;
    server->key_file = key_file;
    server->client_ca_file = client_ca_file;
    server->client_auth = client_auth;
    server->certs = sni_certs;

    try {
        for (std::size_t i = 0; i < workers; ++i)
            server->threads.emplace_back(reuse_port_worker_main, server, i,
                                         thread_env_capture());
    } catch (const std::exception &) {
        error = "could not start reuse_port workers";
        server->stop_server();
        server->join_server();
        return nullptr;
    }

    std::unique_lock<std::mutex> lock(server->mutex);
    {
        parser_lock_suspend parse_suspend;
        server->cv.wait(lock, [&server, workers] {
            return server->startup_failed || server->ready >= workers;
        });
    }
    if (server->startup_failed) {
        error = server->startup_error;
        lock.unlock();
        server->stop_server();
        server->join_server();
        return nullptr;
    }
    return server;
}

#endif

namespace ski {
namespace http_internal {

value_t *http_serve(const std::vector<value_t *> &args,
                    std::shared_ptr<http_server_state> *out_state,
                    task_ptr *out_task) {
    return ::http_serve(args, out_state, out_task);
}

#if SKI_HAS_REUSE_PORT
std::shared_ptr<reuse_port_server_state> create_reuse_port_server(
    const std::string &host, int port, const std::string &script,
    const std::string &entry, std::size_t workers, bool worker_vm,
    const std::string &cert_file, const std::string &key_file,
    const std::string &client_ca_file, const std::string &client_auth,
    const std::vector<ski_tls_server_options::sni_cert> &sni_certs,
    std::shared_ptr<http_server_state> config, std::string &error) {
    return ::create_reuse_port_server(host, port, script, entry, workers,
                                      worker_vm, cert_file, key_file,
                                      client_ca_file, client_auth, sni_certs,
                                      std::move(config), error);
}
#endif

} // namespace http_internal
} // namespace ski
