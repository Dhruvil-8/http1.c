#include "../http1.h"

#include <signal.h>
#include <stdio.h>

static HttpServer *server;

static void hello(Request *req, Response *res) {
    (void)req;
    res_send(res, 200, "text/plain; charset=utf-8", "hello", 5);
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
    http_route(server, HTTP_GET, "/", hello);
    printf("listening on http://localhost:8080\n");
    int rc = http_serve(server);
    http_free(server);
    return rc == 0 ? 0 : 1;
}
