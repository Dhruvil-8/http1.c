#include "../http1.h"

#include <signal.h>
#include <stdio.h>

static HttpServer *server;

static void list_users(Request *req, Response *res) {
    (void)req;
    res_json(res, 200, "[{\"id\":1,\"name\":\"Ada\"},{\"id\":2,\"name\":\"Grace\"}]");
}

static void get_user(Request *req, Response *res) {
    const char *id = req_param(req, "id");
    res_printf(res, 200, "application/json; charset=utf-8", "{\"id\":%s,\"name\":\"Ada\"}", id ? id : "0");
}

static void create_user(Request *req, Response *res) {
    res_send(res, 201, "application/json; charset=utf-8", req->body, req->body_len);
}

static int cors(Request *req, Response *res) {
    res_set_header(res, "Access-Control-Allow-Origin", "*");
    res_set_header(res, "Access-Control-Allow-Headers", "Content-Type");
    if (req->method == HTTP_OPTIONS) {
        res_no_content(res);
        return 1;
    }
    return 0;
}

static void on_signal(int sig) {
    (void)sig;
    http_stop(server);
}

int main(void) {
    server = http_new(8080);
    if (!server) return 1;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    http_use(server, cors);
    http_route(server, HTTP_GET, "/users", list_users);
    http_route(server, HTTP_GET, "/users/:id", get_user);
    http_route(server, HTTP_POST, "/users", create_user);
    printf("listening on http://localhost:8080\n");
    int rc = http_serve(server);
    http_free(server);
    return rc == 0 ? 0 : 1;
}
