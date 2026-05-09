#include "../http1.h"

#include <signal.h>
#include <stdio.h>

static HttpServer *server;

static void hello_tls(Request *req, Response *res) {
    (void)req;
    res_json(res, 200, "{\"ok\":true}");
}

static void on_signal(int sig) {
    (void)sig;
    http_stop(server);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s cert.pem key.pem\n", argv[0]);
        return 2;
    }
    server = http_new(8443);
    if (!server) return 1;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    http_tls(server, argv[1], argv[2]);
    http_route(server, HTTP_GET, "/", hello_tls);
    printf("listening on https://localhost:8443\n");
    int rc = http_serve(server);
    http_free(server);
    return rc == 0 ? 0 : 1;
}
