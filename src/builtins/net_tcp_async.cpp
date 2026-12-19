#include "net_tcp.h"

#include "net.h"
#include "net_address.h"
#include "platform.h"

#include "ast.h"
#include "diagnostics.h"
#include "runtime_state.h"

#include <cstring>
#include <limits>

namespace ski {
namespace net_internal {

using ski_async::async_complete;
using ski_async::async_fail;
using ski_async::async_cancel;
using ski_async::async_timeout;
using ski_async::start_async_timeout;
using ski_async::prepare_async;
using ski_async::async_timeout_error;

value_t *completed_task(value_t *value) {
    task_ptr task = task_create();
    task_complete(task, value);
    return new_task_value(std::move(task));
}

value_t *failed_task(const std::string &error) {
    task_ptr task = task_create();
    task_fail(task, error);
    return new_task_value(std::move(task));
}

struct resolve_async_op : async_state {
    uv_getaddrinfo_t request = {};
};

void on_resolve_async(uv_getaddrinfo_t *request, int status,
                      struct addrinfo *addresses) {
    resolve_async_op *op = (resolve_async_op *)request->data;
    if (op->finished) {
        if (addresses)
            uv_freeaddrinfo(addresses);
        delete op;
        return;
    }
    if (status < 0) {
        if (addresses)
            uv_freeaddrinfo(addresses);
        async_fail(op, std::string("resolve_async: ") +
                          uv_strerror(status));
        return;
    }
    value_t *list = address_list_from_addrinfo(addresses);
    if (addresses)
        uv_freeaddrinfo(addresses);
    async_complete(op, list);
}

value_t *net_resolve_async(const std::vector<value_t *> &args) {
    if (args.size() < 1 || args.size() > 3) {
        yyerror("std.net.resolve_async expects 1 to 3 arguments");
        return NULL;
    }
    if (args[0]->type != T_string) {
        yyerror("resolve_async host must be a string");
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

    resolve_async_op *op = new resolve_async_op;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("resolve_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        yyerror("resolve_async: cannot initialize event loop");
        return NULL;
    }
    op->callback_after_cancel = true;
    op->cancel_operation = [op] {
        uv_cancel((uv_req_t *)&op->request);
    };
    op->request.data = op;

    int rc = uv_getaddrinfo(event_loop_handle(), &op->request,
                            on_resolve_async,
                            ((struct string_value_t *)args[0])->value,
                            NULL, &hints);
    if (rc < 0)
        async_fail(op, std::string("resolve_async: ") + uv_strerror(rc));
    return new_task_value(std::move(task));
}

enum connect_async_phase {
    CONNECT_ASYNC_RESOLVE,
    CONNECT_ASYNC_CONNECT
};

struct connect_async_op : async_state {
    uv_getaddrinfo_t resolve_request = {};
    uv_connect_t connect_request = {};
    std::shared_ptr<net_socket> socket;
    struct addrinfo *addresses = NULL;
    struct addrinfo *current = NULL;
    int phase = CONNECT_ASYNC_RESOLVE;
    int last_status = 0;

    ~connect_async_op() override {
        if (addresses)
            uv_freeaddrinfo(addresses);
    }
};

void start_next_connect(connect_async_op *op);

void on_connect_async(uv_connect_t *request, int status) {
    connect_async_op *op = (connect_async_op *)request->data;
    if (op->finished) {
        delete op;
        return;
    }
    if (status == 0) {
        async_complete(op, new_socket_value(std::move(op->socket)));
        return;
    }
    op->last_status = status;
    if (op->socket) {
        op->socket->close();
        op->socket.reset();
    }
    op->current = op->current ? op->current->ai_next : NULL;
    start_next_connect(op);
}

void start_next_connect(connect_async_op *op) {
    while (!op->finished && op->current) {
        op->socket = new_socket();
        if (!op->socket) {
            op->last_status = UV_ENOMEM;
            op->current = op->current->ai_next;
            continue;
        }

        op->connect_request.data = op;
        int rc = uv_tcp_connect(&op->connect_request, op->socket->handle,
                                op->current->ai_addr, on_connect_async);
        if (rc == 0) {
            op->phase = CONNECT_ASYNC_CONNECT;
            return;
        }
        op->last_status = rc;
        op->socket->close();
        op->socket.reset();
        op->current = op->current->ai_next;
    }
    if (op->finished)
        return;
    async_fail(op, std::string("tcp_connect_async: ") +
                      uv_strerror(op->last_status ?
                                  op->last_status : UV_EINVAL));
}

void on_connect_async_resolve(uv_getaddrinfo_t *request, int status,
                              struct addrinfo *addresses) {
    connect_async_op *op = (connect_async_op *)request->data;
    if (op->finished) {
        if (addresses)
            uv_freeaddrinfo(addresses);
        delete op;
        return;
    }
    if (status < 0) {
        if (addresses)
            uv_freeaddrinfo(addresses);
        async_fail(op, std::string("tcp_connect_async: ") +
                          uv_strerror(status));
        return;
    }
    op->addresses = addresses;
    op->current = addresses;
    start_next_connect(op);
}

value_t *net_tcp_connect_async(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 4) {
        yyerror("std.net.tcp_connect_async expects 2 to 4 arguments");
        return NULL;
    }
    if (args[0]->type != T_string) {
        yyerror("tcp_connect_async host must be a string");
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

    connect_async_op *op = new connect_async_op;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("tcp_connect_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        yyerror("tcp_connect_async: cannot initialize event loop");
        return NULL;
    }
    op->phase = CONNECT_ASYNC_RESOLVE;
    op->callback_after_cancel = true;
    op->cancel_operation = [op] {
        if (op->phase == CONNECT_ASYNC_RESOLVE) {
            uv_cancel((uv_req_t *)&op->resolve_request);
        } else if (op->socket) {
            op->socket->close();
        }
    };
    op->resolve_request.data = op;

    std::string service = service_string(port);
    int rc = uv_getaddrinfo(
        event_loop_handle(), &op->resolve_request,
        on_connect_async_resolve,
        ((struct string_value_t *)args[0])->value,
        service.c_str(), &hints);
    if (rc < 0)
        async_fail(op, std::string("tcp_connect_async: ") +
                          uv_strerror(rc));
    return new_task_value(std::move(task));
}

struct listen_async_op : async_state {
    uv_getaddrinfo_t request = {};
    struct addrinfo *addresses = NULL;
    bool reuse_port = false;

    ~listen_async_op() override {
        if (addresses)
            uv_freeaddrinfo(addresses);
    }
};

void on_listen_async_resolve(uv_getaddrinfo_t *request, int status,
                             struct addrinfo *addresses) {
    listen_async_op *op = (listen_async_op *)request->data;
    if (op->finished) {
        if (addresses)
            uv_freeaddrinfo(addresses);
        delete op;
        return;
    }
    if (status < 0) {
        if (addresses)
            uv_freeaddrinfo(addresses);
        async_fail(op, std::string("tcp_listen_async: ") +
                          uv_strerror(status));
        return;
    }
    op->addresses = addresses;

    int last_status = 0;
    unsigned int bind_flags = 0;
#if SKI_HAS_REUSE_PORT
    if (op->reuse_port)
        bind_flags |= UV_TCP_REUSEPORT;
#endif
    for (struct addrinfo *address = addresses; address;
         address = address->ai_next) {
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
        async_complete(op, new_listener_value(std::move(socket)));
        return;
    }

    async_fail(op, std::string("tcp_listen_async: ") +
                      uv_strerror(last_status ? last_status : UV_EINVAL));
}

value_t *net_tcp_listen_async(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 5) {
        yyerror("std.net.tcp_listen_async expects 2 to 5 arguments");
        return NULL;
    }
    if (args[0]->type != T_string) {
        yyerror("tcp_listen_async host must be a string");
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
            yyerror("tcp_listen_async options must be a dict");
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
                yyerror("tcp_listen_async reuse_port must be a bool");
                return NULL;
            }
            reuse_port = ((bool_value_t *)flag)->value;
        }
    }
    if (reuse_port && !SKI_HAS_REUSE_PORT) {
        yyerror("tcp_listen_async: reuse_port is not supported on this "
                "platform");
        return NULL;
    }
    if (g_interrupted)
        return NULL;

    struct addrinfo hints = {};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;

    listen_async_op *op = new listen_async_op;
    op->reuse_port = reuse_port;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("tcp_listen_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        yyerror("tcp_listen_async: cannot initialize event loop");
        return NULL;
    }
    op->callback_after_cancel = true;
    op->cancel_operation = [op] {
        uv_cancel((uv_req_t *)&op->request);
    };
    op->request.data = op;

    std::string service = service_string(port);
    const char *host = ((struct string_value_t *)args[0])->value;
    int rc = uv_getaddrinfo(event_loop_handle(), &op->request,
                            on_listen_async_resolve,
                            host[0] ? host : NULL, service.c_str(), &hints);
    if (rc < 0)
        async_fail(op, std::string("tcp_listen_async: ") +
                          uv_strerror(rc));
    return new_task_value(std::move(task));
}

value_t *net_accept_async(const std::vector<value_t *> &args) {
    if (args.size() < 1 || args.size() > 2) {
        yyerror("std.net.tcp_accept_async expects 1 or 2 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> listener;
    if (!get_tcp_listener(args[0], listener))
        return NULL;
    if (!listener->listening) {
        yyerror("tcp_accept_async expects a listening tcp socket");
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
        return completed_task(new_socket_value(std::move(client)));
    }

    accept_async_op *op = new accept_async_op;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("tcp_accept_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        yyerror("tcp_accept_async: cannot initialize event loop");
        return NULL;
    }
    op->listener = listener;
    op->callback_after_cancel = false;
    op->cancel_operation = [op] {
        cancel_accept_async(op);
    };
    listener->pending_async_accepts.push_back(op);
    return new_task_value(std::move(task));
}

struct send_async_op : async_state {
    uv_write_t request = {};
    std::string data;
    std::shared_ptr<net_socket> socket;
};

void on_send_async(uv_write_t *request, int status) {
    send_async_op *op = (send_async_op *)request->data;
    if (op->finished) {
        delete op;
        return;
    }
    if (status < 0) {
        async_fail(op, std::string("tcp_send_async: ") + uv_strerror(status));
        return;
    }
    async_complete(op, newintval((long long)op->data.size()));
}

value_t *net_send_async_task(std::shared_ptr<net_socket> socket,
                              std::string data, long long timeout_ms,
                              std::string &error) {
    if (!socket || !socket->handle) {
        error = "tcp socket is closed";
        return NULL;
    }
    if (socket->listening) {
        error = "tcp_send_async expects a connected tcp socket";
        return NULL;
    }
    if (data.empty())
        return completed_task(newintval(0));
    if (g_interrupted)
        return NULL;
    if (data.size() >
        (size_t)std::numeric_limits<unsigned int>::max()) {
        error = "tcp_send_async data is too large";
        return NULL;
    }

    send_async_op *op = new send_async_op;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("tcp_send_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        error = "tcp_send_async: cannot initialize event loop";
        return NULL;
    }
    op->socket = socket;
    op->data = std::move(data);
    op->callback_after_cancel = true;
    op->cancel_operation = [op] {
        if (op->socket)
            op->socket->close();
    };
    op->request.data = op;

    uv_buf_t buffer = uv_buf_init(
        &op->data[0], (unsigned int)op->data.size());
    int rc = uv_write(&op->request, (uv_stream_t *)socket->handle,
                      &buffer, 1, on_send_async);
    if (rc < 0)
        async_fail(op, std::string("tcp_send_async: ") + uv_strerror(rc));
    return new_task_value(std::move(task));
}

value_t *net_send_async(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 3) {
        yyerror("std.net.tcp_send_async expects 2 or 3 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> socket;
    if (!get_tcp_socket(args[0], socket))
        return NULL;
    if (socket->listening) {
        yyerror("tcp_send_async expects a connected tcp socket");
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
        yyerror("tcp_send_async data must be string or bytes");
        return NULL;
    }

    std::string error;
    value_t *task = net_send_async_task(socket, std::move(data),
                                        timeout_ms, error);
    if (!task && !error.empty())
        yyerror("%s", error.c_str());
    return task;
}

value_t *net_recv_async_task(std::shared_ptr<net_socket> socket,
                             std::size_t requested, long long timeout_ms,
                             bool stream_mode, std::string &error) {
    if (!socket || !socket->handle) {
        error = "tcp socket is closed";
        return NULL;
    }
    if (socket->listening) {
        error = "tcp_recv_async expects a connected tcp socket";
        return NULL;
    }
    if (requested == 0)
        return completed_task(newbytesval(std::string()));
    if (requested > (std::size_t)std::numeric_limits<int>::max()) {
        error = "tcp_recv_async size is too large";
        return NULL;
    }
    if (socket->read_eof) {
        if (stream_mode)
            return completed_task(newnull());
        return completed_task(newbytesval(std::string()));
    }
    if (socket->read_failed) {
        return failed_task(std::string("tcp_recv_async: ") +
                           uv_strerror(socket->read_error));
    }
    if (socket->reading || socket->pending_async_read) {
        error = "tcp_recv_async: another read is already pending";
        return NULL;
    }
    if (g_interrupted)
        return NULL;

    recv_async_op *op = new recv_async_op;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("tcp_recv_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        error = "tcp_recv_async: cannot initialize event loop";
        return NULL;
    }
    op->socket = socket;
    op->stream_mode = stream_mode;
    op->callback_after_cancel = false;
    op->cancel_operation = [op] {
        cancel_recv_async(op);
    };

    socket->read_done = false;
    socket->read_status = 0;
    socket->read_requested = requested;
    socket->read_buffer.clear();
    socket->read_result.clear();
    socket->reading = true;
    socket->pending_async_read = op;

    int rc = uv_read_start((uv_stream_t *)socket->handle,
                           on_alloc, on_read);
    if (rc < 0) {
        socket->pending_async_read = NULL;
        socket->reading = false;
        async_fail(op, std::string("tcp_recv_async: ") + uv_strerror(rc));
    }
    return new_task_value(std::move(task));
}

value_t *net_recv_async(const std::vector<value_t *> &args) {
    if (args.size() < 2 || args.size() > 3) {
        yyerror("std.net.tcp_recv_async expects 2 or 3 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> socket;
    if (!get_tcp_socket(args[0], socket))
        return NULL;
    if (socket->listening) {
        yyerror("tcp_recv_async expects a connected tcp socket");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 2, timeout_ms))
        return NULL;
    if (args[1]->type != T_int ||
        ((struct int_value_t *)args[1])->value < 0) {
        yyerror("tcp_recv_async size must be a non-negative integer");
        return NULL;
    }
    long long requested = ((struct int_value_t *)args[1])->value;

    std::string error;
    value_t *task = net_recv_async_task(socket, (std::size_t)requested,
                                        timeout_ms, false, error);
    if (!task && !error.empty())
        yyerror("%s", error.c_str());
    return task;
}

value_t *net_stream_read_async(void *data,
                               const std::shared_ptr<void> &owner,
                               std::size_t max_bytes, long long timeout_ms,
                               std::string &error) {
    (void)data;
    std::shared_ptr<net_socket> socket =
        std::static_pointer_cast<net_socket>(owner);
    return net_recv_async_task(std::move(socket), max_bytes, timeout_ms,
                               true, error);
}

value_t *net_stream_write_async(void *data,
                                const std::shared_ptr<void> &owner,
                                const std::string &bytes,
                                long long timeout_ms, std::string &error) {
    (void)data;
    std::shared_ptr<net_socket> socket =
        std::static_pointer_cast<net_socket>(owner);
    return net_send_async_task(std::move(socket), bytes, timeout_ms, error);
}

struct shutdown_async_op : async_state {
    uv_shutdown_t request = {};
    std::shared_ptr<net_socket> socket;
};

void on_shutdown_async(uv_shutdown_t *request, int status) {
    shutdown_async_op *op = (shutdown_async_op *)request->data;
    if (op->finished) {
        delete op;
        return;
    }
    if (status < 0) {
        async_fail(op, std::string("tcp_shutdown_async: ") +
                          uv_strerror(status));
        return;
    }
    async_complete(op, newnull());
}

value_t *net_shutdown_async(const std::vector<value_t *> &args) {
    if (args.size() < 1 || args.size() > 2) {
        yyerror("std.net.tcp_shutdown_async expects 1 or 2 arguments");
        return NULL;
    }
    std::shared_ptr<net_socket> socket;
    if (!get_tcp_socket(args[0], socket))
        return NULL;
    if (socket->listening) {
        yyerror("tcp_shutdown_async expects a connected tcp socket");
        return NULL;
    }
    long long timeout_ms = 0;
    if (!get_optional_timeout(args, 1, timeout_ms))
        return NULL;
    if (g_interrupted)
        return NULL;

    shutdown_async_op *op = new shutdown_async_op;
    task_ptr task;
    std::string timeout_error =
        async_timeout_error("tcp_shutdown_async", timeout_ms);
    if (!prepare_async(op, task, timeout_ms, timeout_error)) {
        delete op;
        yyerror("tcp_shutdown_async: cannot initialize event loop");
        return NULL;
    }
    op->socket = socket;
    op->callback_after_cancel = true;
    op->cancel_operation = [op] {
        if (op->socket)
            op->socket->close();
    };
    op->request.data = op;

    int rc = uv_shutdown(&op->request, (uv_stream_t *)socket->handle,
                         on_shutdown_async);
    if (rc < 0)
        async_fail(op, std::string("tcp_shutdown_async: ") +
                          uv_strerror(rc));
    return new_task_value(std::move(task));
}

} // namespace net_internal
} // namespace ski
