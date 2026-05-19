#ifndef HTTP1_INTERNAL_H
#define HTTP1_INTERNAL_H

#include "http1.h"

#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#ifndef HTTP1_CONN_BUF_SIZE
#define HTTP1_CONN_BUF_SIZE 16384
#endif

#ifndef HTTP1_MAX_ROUTE_SEGMENTS
#define HTTP1_MAX_ROUTE_SEGMENTS 32
#endif

typedef enum {
    PARSE_REQUEST_LINE,
    PARSE_HEADERS,
    PARSE_BODY_CONTENT_LENGTH,
    PARSE_BODY_CHUNKED,
    PARSE_COMPLETE,
    PARSE_ERROR
} ParseState;

typedef struct Conn {
    int fd;
    ParseState parse_state;

    char buf[HTTP1_CONN_BUF_SIZE];
    size_t buf_start;
    size_t buf_end;

    Request req;
    Response res;
    char default_path[2];

    char *body_buf;
    size_t body_capacity;
    size_t body_received;
    size_t body_expected;

    char *query_buf;
    HttpPair query_params[HTTP1_MAX_FORM_FIELDS];
    int query_count;
    int query_parsed;

    char *cookie_buf;
    HttpPair cookies[HTTP1_MAX_FORM_FIELDS];
    int cookie_count;
    int cookies_parsed;

    char *out_buf;
    size_t out_len;
    size_t out_sent;
    size_t out_capacity;
    int file_fd;
    int file_is_tls;
    int64_t file_offset;
    int64_t file_remaining;

    int chunk_in_size;
    size_t chunk_remaining;

    uint64_t last_active_ms;
    int keep_alive;
    int close_after_write;
    int response_started;
    int tls_handshake_done;

    void *tls;
    struct Conn *next_free;
} Conn;

typedef struct {
    HttpMethod method;
    char pattern[256];
    char *segments[HTTP1_MAX_ROUTE_SEGMENTS];
    int segment_count;
    int is_param[HTTP1_MAX_ROUTE_SEGMENTS];
    int is_wildcard[HTTP1_MAX_ROUTE_SEGMENTS];
    Handler handler;
} Route;

struct HttpServer {
    int fd;
    int epoll_fd;
    int port;
    Route routes[HTTP1_MAX_ROUTES];
    int route_count;
    Middleware middlewares[HTTP1_MAX_MIDDLEWARE];
    int middleware_count;
    Handler not_found_handler;
    Handler method_not_allowed_handler;
    int keep_alive_timeout_sec;
    int tls_enabled;
    void *ssl_ctx;
    Conn conn_pool[HTTP1_MAX_CONNECTIONS];
    Conn *free_list;
    volatile sig_atomic_t running;
};

void http1_conn_init_bare(Conn *c);
void http1_conn_free_buffers(Conn *c);
void http1_request_clear_params(Request *req);
void http1_response_clear(Response *res);
ParseState http1_feed(Conn *c, const char *buf, size_t len);
int http1_route_match(Route *r, Request *req);
void http1_prepare_route(Route *r, HttpMethod method, const char *pattern, Handler handler);

#endif
