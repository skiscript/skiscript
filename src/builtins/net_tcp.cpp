#include "net_tcp.h"

#include "net.h"
#include "net_address.h"
#include "net_udp.h"
#include "platform.h"
#include "ast.h"
#include "diagnostics.h"
#include "runtime_state.h"

#include <cstring>
#include <limits>

namespace ski {
namespace net_internal {

using async_state = ski_async::state;
using ski_async::async_complete;
using ski_async::async_fail;
using ski_async::async_cancel;
using ski_async::async_timeout;
using ski_async::start_async_timeout;
using ski_async::prepare_async;
using ski_async::async_timeout_error;

void on_tcp_close(uv_handle_t *handle) {
    delete (uv_tcp_t *)handle;
}







void remove_accept_async(accept_async_op *op) {
    if (!op || !op->listener)
        return;
    std::deque<accept_async_op *> &queue =
        op->listener->pending_async_accepts;
    std::erase(queue, op);
}

void cancel_accept_async(accept_async_op *op) {
    remove_accept_async(op);
}

void fail_async_accept(net_socket *listener, const std::string &error) {
    if (!listener || listener->pending_async_accepts.empty())
        return;
    accept_async_op *op = listener->pending_async_accepts.front();
    listener->pending_async_accepts.pop_front();
    async_fail(op, error);
}

void cancel_recv_async(recv_async_op *op) {
    if (!op || !op->socket)
        return;
    net_socket *socket = op->socket.get();
    if (socket->pending_async_read == op)
        socket->pending_async_read = NULL;
    if (socket->handle)
        uv_read_stop((uv_stream_t *)socket->handle);
    socket->reading = false;
    socket->read_done = true;
}

std::shared_ptr<net_socket> new_socket() {
    if (!event_loop_init())
        return NULL;
    std::shared_ptr<net_socket> socket = std::make_shared<net_socket>();
    socket->handle = new uv_tcp_t;
    int rc = uv_tcp_init(event_loop_handle(), socket->handle);
    if (rc < 0) {
        delete socket->handle;
        socket->handle = NULL;
        return NULL;
    }
    socket->handle->data = socket.get();
    return socket;
}

std::string net_describe(const void *data) {
    const net_socket *socket = (const net_socket *)data;
    if (!socket || !socket->handle)
        return "<tcp_socket closed>";
    return "<tcp_socket>";
}

std::string net_listener_describe(const void *data) {
    const net_socket *socket = (const net_socket *)data;
    if (!socket || !socket->handle)
        return "<tcp_listener closed>";
    return "<tcp_listener>";
}

bool net_stream_read(void *data, std::size_t max_bytes,
                     long long timeout_ms, std::string &out, bool &eof,
                     std::string &error);
bool net_stream_write(void *data, const std::string &bytes,
                      long long timeout_ms, std::size_t &written,
                      std::string &error);
bool net_stream_flush(void *data, std::string &error);
bool net_stream_close(void *data, bool &was_open, std::string &error);
bool net_stream_eof(void *data, bool &eof, std::string &error);
bool net_stream_seekable(void *data);
value_t *net_stream_read_async(void *data,
                               const std::shared_ptr<void> &owner,
                               std::size_t max_bytes, long long timeout_ms,
                               std::string &error);
value_t *net_stream_write_async(void *data,
                                const std::shared_ptr<void> &owner,
                                const std::string &bytes,
                                long long timeout_ms, std::string &error);

const struct stream_ops net_stream_ops = {
    net_stream_read,
    net_stream_write,
    net_stream_flush,
    net_stream_close,
    net_stream_eof,
    net_stream_seekable,
    NULL,
    NULL,
    net_stream_read_async,
    net_stream_write_async,
};

const struct listener_ops network_listener_capabilities = {};

const struct native_type net_socket_type = {
    "tcp_socket",
    net_describe,
    &net_stream_ops,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    &network_socket_capabilities,
    nullptr,
};

const struct native_type net_listener_type = {
    "tcp_listener",
    net_listener_describe,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    &network_socket_capabilities,
    &network_listener_capabilities,
};

value_t *new_socket_value(std::shared_ptr<net_socket> socket) {
    return newuserdataval(&net_socket_type, socket);
}

value_t *new_listener_value(std::shared_ptr<net_socket> socket) {
    return newuserdataval(&net_listener_type, socket);
}

bool get_tcp_handle(struct value_t *value,
                    std::shared_ptr<net_socket> &socket,
                    bool allow_listener, const char *expected) {
    if (!value || value->type != T_userdata) {
        yyerror("expected %s, got %s", expected, typename_of(value));
        return false;
    }
    struct userdata_value_t *userdata = (struct userdata_value_t *)value;
    if (!userdata->meta ||
        (userdata->meta != &net_socket_type &&
         !(allow_listener && userdata->meta == &net_listener_type))) {
        yyerror("expected %s, got %s", expected, typename_of(value));
        return false;
    }
    socket = std::static_pointer_cast<net_socket>(userdata->data);
    if (!socket || !socket->handle) {
        yyerror("%s is closed", expected);
        return false;
    }
    return true;
}

bool get_tcp_socket(struct value_t *value,
                    std::shared_ptr<net_socket> &socket) {
    return get_tcp_handle(value, socket, false, "a tcp socket");
}

bool get_tcp_listener(struct value_t *value,
                      std::shared_ptr<net_socket> &listener) {
    return get_tcp_handle(value, listener, true, "a tcp listener");
}

bool get_tcp_socket_or_listener(struct value_t *value,
                                std::shared_ptr<net_socket> &socket) {
    return get_tcp_handle(value, socket, true,
                          "a tcp socket or listener");
}











struct connect_state {
    bool done = false;
    int status = 0;
    uv_connect_t request = {};
};

void on_connect(uv_connect_t *request, int status) {
    connect_state *state = (connect_state *)request->data;
    state->status = status;
    state->done = true;
}

struct write_state {
    bool done = false;
    int status = 0;
    uv_write_t request = {};
    std::string data;
};

void on_write(uv_write_t *request, int status) {
    write_state *state = (write_state *)request->data;
    state->status = status;
    state->done = true;
}

struct shutdown_state {
    bool done = false;
    int status = 0;
    uv_shutdown_t request = {};
};

void on_socket_shutdown(uv_shutdown_t *request, int status) {
    shutdown_state *state = (shutdown_state *)request->data;
    state->status = status;
    state->done = true;
}

void on_connection(uv_stream_t *server, int status) {
    net_socket *listener = (net_socket *)server->data;
    if (!listener)
        return;

    if (status < 0) {
        if (listener->pending_accept &&
            !listener->pending_accept->done) {
            listener->pending_accept->status = status;
            listener->pending_accept->done = true;
        } else {
            fail_async_accept(
                listener, std::string("tcp_accept_async: ") +
                              uv_strerror(status));
        }
        return;
    }

    std::shared_ptr<net_socket> client = new_socket();
    if (!client) {
        if (listener->pending_accept &&
            !listener->pending_accept->done) {
            listener->pending_accept->status = UV_ENOMEM;
            listener->pending_accept->done = true;
        } else {
            fail_async_accept(listener, "tcp_accept_async: out of memory");
        }
        return;
    }

    int rc = uv_accept(server, (uv_stream_t *)client->handle);
    if (rc < 0) {
        client->close();
        if (listener->pending_accept &&
            !listener->pending_accept->done) {
            listener->pending_accept->status = rc;
            listener->pending_accept->done = true;
        } else {
            fail_async_accept(listener, std::string("tcp_accept_async: ") +
                                            uv_strerror(rc));
        }
        return;
    }

    if (listener->pending_accept && !listener->pending_accept->done) {
        listener->pending_accept->client = client;
        listener->pending_accept->status = 0;
        listener->pending_accept->done = true;
    } else if (!listener->pending_async_accepts.empty()) {
        accept_async_op *op = listener->pending_async_accepts.front();
        listener->pending_async_accepts.pop_front();
        async_complete(op, new_socket_value(client));
    } else if (listener->pending_clients.size() < 16) {
        listener->pending_clients.push_back(std::move(client));
    } else {
        client->close();
    }
}

void on_alloc(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
    net_socket *socket = (net_socket *)handle->data;
    if (!socket || !socket->reading) {
        buf->base = NULL;
        buf->len = 0;
        return;
    }
    size_t size = suggested_size;
    if (size > socket->read_requested)
        size = socket->read_requested;
    if (size == 0)
        size = 1;
    socket->read_buffer.resize(size);
    buf->base = &socket->read_buffer[0];
    buf->len = socket->read_buffer.size();
}

void on_read(uv_stream_t *stream, ssize_t nread, const uv_buf_t *) {
    net_socket *socket = (net_socket *)stream->data;
    if (!socket || !socket->reading)
        return;

    // nread == 0 means EAGAIN/EWOULDBLOCK, not EOF. Keep reading.
    if (nread == 0)
        return;

    if (nread > 0) {
        size_t size = (size_t)nread;
        if (size > socket->read_requested)
            size = socket->read_requested;
        socket->read_result.assign(&socket->read_buffer[0], size);
        socket->read_status = 0;
    } else if (nread == UV_EOF) {
        socket->read_result.clear();
        socket->read_status = 0;
        socket->read_eof = true;
    } else {
        socket->read_result.clear();
        socket->read_status = (int)nread;
        socket->read_error = (int)nread;
        socket->read_failed = true;
    }

    socket->reading = false;
    uv_read_stop(stream);

    recv_async_op *op = socket->pending_async_read;
    if (!op) {
        socket->read_done = true;
        return;
    }

    socket->pending_async_read = NULL;
    if (socket->read_status < 0) {
        async_fail(op, std::string("tcp_recv_async: ") +
                           uv_strerror(socket->read_status));
    } else if (op->stream_mode && socket->read_eof &&
               socket->read_result.empty()) {
        async_complete(op, newnull());
    } else {
        async_complete(op, newbytesval(std::move(socket->read_result)));
    }
}

value_t *net_tcp_connect(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 4) {
        yyerror("std.net.tcp_connect expects 2 to 4 arguments");
        return NULL;
    }
    if (args[0]->type != T_string) {
        yyerror("tcp_connect host must be a string");
        return NULL;
    }
    int port = 0;
    if (!get_port(args[1], port))
        return NULL;
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 2, timeout_ms))
        return NULL;
    int family = AF_UNSPEC;
    if (!get_optional_family(args, 3, family))
        return NULL;
    if (g_interrupted)
        return NULL;

    struct addrinfo hints = {};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;

    event_timeout timeout = make_event_timeout(timeout_ms);
    std::string service = service_string(port);
    const char *host = ((struct string_value_t *)args[0])->value;
    resolve_state resolved;
    if (!getaddrinfo_async(host, service.c_str(), &hints, timeout,
                           resolved)) {
        if (g_interrupted)
            return NULL;
        if (resolved.wait_result == EVENT_WAIT_TIMEOUT) {
            report_timeout("tcp_connect", timeout_ms);
            return NULL;
        }
        yyerror("tcp_connect: %s", uv_strerror(resolved.status));
        return NULL;
    }

    int last_status = 0;
    event_wait_result wait_result = EVENT_WAIT_OK;
    for (struct addrinfo *address = resolved.addresses; address;
         address = address->ai_next) {
        if (g_interrupted) {
            wait_result = EVENT_WAIT_INTERRUPTED;
            break;
        }
        if (event_timeout_expired(timeout)) {
            wait_result = EVENT_WAIT_TIMEOUT;
            break;
        }

        std::shared_ptr<net_socket> socket = new_socket();
        if (!socket) {
            last_status = UV_ENOMEM;
            continue;
        }

        connect_state state;
        state.request.data = &state;
        int rc = uv_tcp_connect(&state.request, socket->handle,
                                address->ai_addr, on_connect);
        if (rc < 0) {
            last_status = rc;
            socket->close();
            continue;
        }

        wait_result = event_wait(state.done, [&socket] {
            socket->close();
        }, timeout);
        if (wait_result != EVENT_WAIT_OK) {
            socket->close();
            break;
        }
        if (state.status == 0) {
            uv_freeaddrinfo(resolved.addresses);
            return new_socket_value(socket);
        }
        last_status = state.status;
        socket->close();
    }

    uv_freeaddrinfo(resolved.addresses);
    if (wait_result == EVENT_WAIT_INTERRUPTED || g_interrupted)
        return NULL;
    if (wait_result == EVENT_WAIT_TIMEOUT || event_timeout_expired(timeout)) {
        report_timeout("tcp_connect", timeout_ms);
        return NULL;
    }
    yyerror("tcp_connect: %s",
            uv_strerror(last_status ? last_status : UV_EINVAL));
    return NULL;
}

value_t *net_tcp_listen(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 5) {
        yyerror("std.net.tcp_listen expects 2 to 5 arguments");
        return NULL;
    }
    if (args[0]->type != T_string) {
        yyerror("tcp_listen host must be a string");
        return NULL;
    }
    int port = 0;
    if (!get_port(args[1], port))
        return NULL;
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 2, timeout_ms))
        return NULL;
    int family = AF_UNSPEC;
    if (!get_optional_family(args, 3, family))
        return NULL;
    bool reuse_port = false;
    if (args.size() == 5) {
        if (args[4]->type != T_dict) {
            yyerror("tcp_listen options must be a dict");
            return NULL;
        }
        value_t *flag = NULL;
        struct dict_value_t *options = (struct dict_value_t *)args[4];
        for (const auto &entry : options->payload->items) {
            if (entry.first->type == T_string &&
                std::strcmp(
                    ((struct string_value_t *)entry.first)->value,
                    "reuse_port") == 0) {
                flag = entry.second;
                break;
            }
        }
        if (flag) {
            if (flag->type != T_bool) {
                yyerror("tcp_listen reuse_port must be a bool");
                return NULL;
            }
            reuse_port = ((bool_value_t *)flag)->value;
        }
    }
    if (reuse_port && !SKI_HAS_REUSE_PORT) {
        yyerror("tcp_listen: reuse_port is not supported on this platform");
        return NULL;
    }
    if (g_interrupted)
        return NULL;

    struct addrinfo hints = {};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    event_timeout timeout = make_event_timeout(timeout_ms);
    std::string service = service_string(port);
    const char *host = ((struct string_value_t *)args[0])->value;
    resolve_state resolved;
    if (!getaddrinfo_async(host[0] ? host : NULL, service.c_str(),
                           &hints, timeout, resolved)) {
        if (g_interrupted)
            return NULL;
        if (resolved.wait_result == EVENT_WAIT_TIMEOUT) {
            report_timeout("tcp_listen", timeout_ms);
            return NULL;
        }
        yyerror("tcp_listen: %s", uv_strerror(resolved.status));
        return NULL;
    }

    unsigned int bind_flags = 0;
#if SKI_HAS_REUSE_PORT
    if (reuse_port)
        bind_flags |= UV_TCP_REUSEPORT;
#endif

    int last_status = 0;
    for (struct addrinfo *address = resolved.addresses; address;
         address = address->ai_next) {
        if (g_interrupted)
            break;
        if (event_timeout_expired(timeout))
            break;

        std::shared_ptr<net_socket> socket = new_socket();
        if (!socket) {
            last_status = UV_ENOMEM;
            continue;
        }

        int rc = uv_tcp_bind(socket->handle, address->ai_addr, bind_flags);
        if (rc == 0)
            rc = uv_listen((uv_stream_t *)socket->handle, 16,
                           on_connection);
        if (rc < 0) {
            last_status = rc;
            socket->close();
            continue;
        }

        socket->listening = true;
        uv_freeaddrinfo(resolved.addresses);
        return new_listener_value(socket);
    }

    uv_freeaddrinfo(resolved.addresses);
    if (g_interrupted)
        return NULL;
    if (event_timeout_expired(timeout)) {
        report_timeout("tcp_listen", timeout_ms);
        return NULL;
    }
    yyerror("tcp_listen: %s",
            uv_strerror(last_status ? last_status : UV_EINVAL));
    return NULL;
}

value_t *net_accept(const std::vector<value_t *> &args) {
    if (args.size() < 1 || args.size() > 2) {
        yyerror("std.net.tcp_accept expects 1 or 2 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> listener;
    if (!get_tcp_listener(args[0], listener))
        return NULL;
    if (!listener->listening) {
        yyerror("tcp_accept expects a listening tcp socket");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 1, timeout_ms))
        return NULL;

    if (g_interrupted)
        return NULL;

    if (!listener->pending_clients.empty()) {
        std::shared_ptr<net_socket> client =
            std::move(listener->pending_clients.front());
        listener->pending_clients.pop_front();
        return new_socket_value(std::move(client));
    }

    event_timeout timeout = make_event_timeout(timeout_ms);
    accept_state state;
    listener->pending_accept = &state;
    event_wait_result wait_result = event_wait(state.done,
        [&listener, &state] {
            listener->pending_accept = NULL;
            state.done = true;
        }, timeout);
    listener->pending_accept = NULL;

    if (wait_result != EVENT_WAIT_OK) {
        if (state.client)
            listener->pending_clients.push_front(std::move(state.client));
        if (wait_result == EVENT_WAIT_TIMEOUT)
            report_timeout("tcp_accept", timeout_ms);
        return NULL;
    }
    if (state.status < 0) {
        yyerror("tcp_accept: %s", uv_strerror(state.status));
        return NULL;
    }
    if (!state.client) {
        yyerror("tcp_accept: no client");
        return NULL;
    }
    return new_socket_value(std::move(state.client));
}

bool net_send_data(net_socket *socket, std::string data,
                   long long timeout_ms, std::size_t &written,
                   std::string &error) {
    written = 0;
    if (!socket || !socket->handle) {
        error = "tcp socket is closed";
        return false;
    }
    if (socket->listening) {
        error = "tcp_send expects a connected tcp socket";
        return false;
    }
    if (data.empty())
        return true;
    if (g_interrupted)
        return false;
    if (data.size() > (size_t)std::numeric_limits<unsigned int>::max()) {
        error = "tcp_send data is too large";
        return false;
    }

    write_state state;
    state.data = std::move(data);
    state.request.data = &state;
    uv_buf_t buffer = uv_buf_init(
        &state.data[0], (unsigned int)state.data.size());
    int rc = uv_write(&state.request, (uv_stream_t *)socket->handle,
                      &buffer, 1, on_write);
    if (rc < 0) {
        error = std::string("tcp_send: ") + uv_strerror(rc);
        return false;
    }

    event_timeout timeout = make_event_timeout(timeout_ms);
    event_wait_result wait_result = event_wait(state.done, [socket] {
        socket->close();
    }, timeout);
    if (wait_result == EVENT_WAIT_TIMEOUT) {
        error = "tcp_send: timed out after " + std::to_string(timeout_ms) + " ms";
        return false;
    }
    if (wait_result != EVENT_WAIT_OK)
        return false;
    if (state.status < 0) {
        error = std::string("tcp_send: ") + uv_strerror(state.status);
        return false;
    }
    written = state.data.size();
    return true;
}

value_t *net_send(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 3) {
        yyerror("std.net.tcp_send expects 2 or 3 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> socket;
    if (!get_tcp_socket(args[0], socket))
        return NULL;
    if (socket->listening) {
        yyerror("tcp_send expects a connected tcp socket");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 2, timeout_ms))
        return NULL;

    std::string data;
    if (args[1]->type == T_string) {
        data = ((struct string_value_t *)args[1])->value;
    } else if (args[1]->type == T_bytes) {
        data = ((struct bytes_value_t *)args[1])->value;
    } else {
        yyerror("tcp_send data must be string or bytes");
        return NULL;
    }

    std::size_t written = 0;
    std::string error;
    if (!net_send_data(socket.get(), std::move(data), timeout_ms, written,
                       error)) {
        if (g_interrupted)
            return NULL;
        yyerror("%s", error.empty() ? "tcp_send failed" : error.c_str());
        return NULL;
    }
    return newintval((long long)written);
}

bool net_recv_data(net_socket *socket, std::size_t requested,
                   long long timeout_ms, std::string &out, bool &eof,
                   std::string &error) {
    out.clear();
    eof = false;
    if (!socket || !socket->handle) {
        error = "tcp socket is closed";
        return false;
    }
    if (socket->listening) {
        error = "tcp_recv expects a connected tcp socket";
        return false;
    }
    if (requested == 0)
        return true;
    if (requested > (std::size_t)std::numeric_limits<int>::max()) {
        error = "tcp_recv size is too large";
        return false;
    }
    if (socket->read_eof) {
        eof = true;
        return true;
    }
    if (socket->read_failed) {
        error = std::string("tcp_recv: ") + uv_strerror(socket->read_error);
        return false;
    }
    if (socket->reading || socket->pending_async_read) {
        error = "tcp_recv: another read is already pending";
        return false;
    }
    if (g_interrupted)
        return false;

    socket->read_done = false;
    socket->read_status = 0;
    socket->read_requested = requested;
    socket->read_buffer.clear();
    socket->read_result.clear();
    socket->reading = true;

    int rc = uv_read_start((uv_stream_t *)socket->handle, on_alloc, on_read);
    if (rc < 0) {
        socket->reading = false;
        error = std::string("tcp_recv: ") + uv_strerror(rc);
        return false;
    }

    event_timeout timeout = make_event_timeout(timeout_ms);
    event_wait_result wait_result = event_wait(socket->read_done, [socket] {
        uv_read_stop((uv_stream_t *)socket->handle);
        socket->reading = false;
        socket->read_done = true;
    }, timeout);
    socket->reading = false;
    if (wait_result == EVENT_WAIT_TIMEOUT) {
        error = "tcp_recv: timed out after " + std::to_string(timeout_ms) + " ms";
        return false;
    }
    if (wait_result != EVENT_WAIT_OK)
        return false;
    if (socket->read_status < 0) {
        error = std::string("tcp_recv: ") + uv_strerror(socket->read_status);
        return false;
    }
    out = std::move(socket->read_result);
    eof = socket->read_eof && out.empty();
    return true;
}

value_t *net_recv(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 3) {
        yyerror("std.net.tcp_recv expects 2 or 3 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> socket;
    if (!get_tcp_socket(args[0], socket))
        return NULL;
    if (socket->listening) {
        yyerror("tcp_recv expects a connected tcp socket");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 2, timeout_ms))
        return NULL;
    if (args[1]->type != T_int ||
        ((struct int_value_t *)args[1])->value < 0) {
        yyerror("tcp_recv size must be a non-negative integer");
        return NULL;
    }
    long long requested = ((struct int_value_t *)args[1])->value;
    if (requested == 0)
        return newbytesval(std::string());
    std::string out;
    bool eof = false;
    std::string error;
    if (!net_recv_data(socket.get(), (std::size_t)requested, timeout_ms, out,
                       eof, error)) {
        if (g_interrupted)
            return NULL;
        yyerror("%s", error.empty() ? "tcp_recv failed" : error.c_str());
        return NULL;
    }
    return newbytesval(std::move(out));
}

bool net_stream_read(void *data, std::size_t max_bytes,
                     long long timeout_ms, std::string &out, bool &eof,
                     std::string &error) {
    return net_recv_data(static_cast<net_socket *>(data), max_bytes,
                         timeout_ms, out, eof, error);
}

bool net_stream_write(void *data, const std::string &bytes,
                      long long timeout_ms, std::size_t &written,
                      std::string &error) {
    return net_send_data(static_cast<net_socket *>(data), bytes, timeout_ms,
                         written, error);
}

bool net_stream_flush(void *data, std::string &error) {
    net_socket *socket = static_cast<net_socket *>(data);
    if (!socket || !socket->handle) {
        error = "tcp socket is closed";
        return false;
    }
    return true;
}

void close_net_socket(net_socket *socket) {
    if (!socket)
        return;
    socket->pending_accept = NULL;
    socket->pending_clients.clear();
    std::deque<accept_async_op *> accepts =
        std::move(socket->pending_async_accepts);
    socket->pending_async_accepts.clear();
    for (size_t i = 0; i < accepts.size(); ++i) {
        async_fail(accepts[i], "tcp_accept_async: listener closed");
    }
    recv_async_op *read_op = socket->pending_async_read;
    socket->pending_async_read = NULL;
    if (read_op) {
        if (socket->handle)
            uv_read_stop((uv_stream_t *)socket->handle);
        socket->reading = false;
        async_fail(read_op, "tcp_recv_async: socket closed");
    }
    socket->listening = false;
    socket->reading = false;
    socket->read_buffer.clear();
    socket->read_result.clear();
    socket->close();
}

bool net_stream_close(void *data, bool &was_open, std::string &error) {
    (void)error;
    net_socket *socket = static_cast<net_socket *>(data);
    was_open = socket && socket->handle != NULL;
    close_net_socket(socket);
    return true;
}

bool net_stream_eof(void *data, bool &eof, std::string &error) {
    net_socket *socket = static_cast<net_socket *>(data);
    if (!socket || !socket->handle) {
        error = "tcp socket is closed";
        return false;
    }
    eof = socket->read_eof;
    return true;
}

bool net_stream_seekable(void *data) {
    (void)data;
    return false;
}

value_t *net_socket_shutdown(const std::vector<value_t *> &args) {
    if (args.size() < 1 || args.size() > 2) {
        yyerror("std.net.tcp_shutdown expects 1 or 2 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> socket;
    if (!get_tcp_socket(args[0], socket))
        return NULL;
    if (socket->listening) {
        yyerror("tcp_shutdown expects a connected tcp socket");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 1, timeout_ms))
        return NULL;
    if (g_interrupted)
        return NULL;

    shutdown_state state;
    state.request.data = &state;
    int rc = uv_shutdown(&state.request, (uv_stream_t *)socket->handle,
                         on_socket_shutdown);
    if (rc < 0) {
        yyerror("tcp_shutdown: %s", uv_strerror(rc));
        return NULL;
    }

    event_timeout timeout = make_event_timeout(timeout_ms);
    event_wait_result wait_result = event_wait(state.done, [&socket] {
        socket->close();
    }, timeout);
    if (wait_result == EVENT_WAIT_TIMEOUT) {
        report_timeout("tcp_shutdown", timeout_ms);
        return NULL;
    }
    if (wait_result != EVENT_WAIT_OK)
        return NULL;
    if (state.status < 0) {
        yyerror("tcp_shutdown: %s", uv_strerror(state.status));
        return NULL;
    }
    return newnull();
}

value_t *net_address(const std::vector<value_t *> &args, bool peer) {
    if (args.size() != 1) {
        yyerror(peer ? "std.net.tcp_peer_addr expects 1 argument"
                     : "std.net.local_addr expects 1 argument");
        return NULL;
    }
    if (is_udp_socket(args[0])) {
        if (peer) {
            yyerror("tcp_peer_addr is not available for udp sockets");
            return NULL;
        }
        std::shared_ptr<udp_socket_obj> udp = get_udp_socket(args[0]);
        if (!udp)
            return NULL;
        return udp_local_address(udp.get());
    }
    std::shared_ptr<net_socket> socket;
    if (peer) {
        if (!get_tcp_socket(args[0], socket))
            return NULL;
    } else if (!get_tcp_socket_or_listener(args[0], socket)) {
        return NULL;
    }

    struct sockaddr_storage storage = {};
    int length = (int)sizeof storage;
    int rc = peer
        ? uv_tcp_getpeername(socket->handle,
                             (struct sockaddr *)&storage, &length)
        : uv_tcp_getsockname(socket->handle,
                             (struct sockaddr *)&storage, &length);
    if (rc < 0) {
        yyerror("%s: %s", peer ? "tcp_peer_addr" : "local_addr",
                uv_strerror(rc));
        return NULL;
    }
    value_t *result = address_value((const struct sockaddr *)&storage);
    if (!result) {
        yyerror("%s: unsupported address family",
                peer ? "tcp_peer_addr" : "local_addr");
        return NULL;
    }
    return result;
}


value_t *net_resolve(const std::vector<value_t *> &args) {
    if (args.size() < 1 || args.size() > 3) {
        yyerror("std.net.resolve expects 1 to 3 arguments");
        return NULL;
    }
    if (args[0]->type != T_string) {
        yyerror("resolve host must be a string");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 1, timeout_ms))
        return NULL;
    int family = AF_UNSPEC;
    if (!get_optional_family(args, 2, family))
        return NULL;
    if (g_interrupted)
        return NULL;

    struct addrinfo hints = {};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;

    event_timeout timeout = make_event_timeout(timeout_ms);
    resolve_state resolved;
    if (!getaddrinfo_async(
            ((struct string_value_t *)args[0])->value, NULL,
            &hints, timeout, resolved)) {
        if (g_interrupted)
            return NULL;
        if (resolved.wait_result == EVENT_WAIT_TIMEOUT) {
            report_timeout("resolve", timeout_ms);
            return NULL;
        }
        yyerror("resolve: %s", uv_strerror(resolved.status));
        return NULL;
    }

    value_t *list = address_list_from_addrinfo(resolved.addresses);
    uv_freeaddrinfo(resolved.addresses);
    return list;
}

} // namespace net_internal
} // namespace ski
