#include "../http1.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static HttpServer *server;
static const char *root = ".";

static void static_file(Request *req, Response *res) {
    char path[1024];
    const char *suffix = req->path;
    if (strncmp(suffix, "/static/", 8) == 0) suffix += 8;
    if (*suffix == '\0') suffix = "index.html";
    snprintf(path, sizeof(path), "%s/%s", root, suffix);
    res_file(res, path);
}

static void on_signal(int sig) {
    (void)sig;
    http_stop(server);
}

int main(int argc, char **argv) {
    if (argc > 1) root = argv[1];
    server = http_new(8080);
    if (!server) return 1;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    http_route(server, HTTP_GET, "/static/*", static_file);
    printf("serving %s at http://localhost:8080/static/\n", root);
    int rc = http_serve(server);
    http_free(server);
    return rc == 0 ? 0 : 1;
}
