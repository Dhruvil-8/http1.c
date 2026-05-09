#include "../http1_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void noop(Request *req, Response *res) {
    (void)req;
    (void)res;
}

static Request req_for(const char *path) {
    Request req;
    memset(&req, 0, sizeof(req));
    req.path = (char *)path;
    return req;
}

static void test_static_route(void) {
    Route r;
    Request req = req_for("/users");
    http1_prepare_route(&r, HTTP_GET, "/users", noop);
    assert(http1_route_match(&r, &req) == 1);
    assert(http1_route_match(&r, &(Request){ .path = "/users/1" }) == 0);
}

static void test_param_route(void) {
    Route r;
    Request req = req_for("/users/42/profile");
    http1_prepare_route(&r, HTTP_GET, "/users/:id/profile", noop);
    assert(http1_route_match(&r, &req) == 1);
    assert(strcmp(req_param(&req, "id"), "42") == 0);
    http1_request_clear_params(&req);
}

static void test_wildcard_route(void) {
    Route r;
    Request req = req_for("/assets/css/app.css");
    http1_prepare_route(&r, HTTP_GET, "/assets/*", noop);
    assert(http1_route_match(&r, &req) == 1);
}

int main(void) {
    test_static_route();
    test_param_route();
    test_wildcard_route();
    puts("test_router: ok");
    return 0;
}
