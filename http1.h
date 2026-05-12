#ifndef HTTP1_H
#define HTTP1_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef HTTP1_MAX_HEADERS
#define HTTP1_MAX_HEADERS 64
#endif

#ifndef HTTP1_MAX_ROUTES
#define HTTP1_MAX_ROUTES 256
#endif

#ifndef HTTP1_MAX_MIDDLEWARE
#define HTTP1_MAX_MIDDLEWARE 16
#endif

#ifndef HTTP1_MAX_PARAMS
#define HTTP1_MAX_PARAMS 16
#endif

#ifndef HTTP1_MAX_FORM_FIELDS
#define HTTP1_MAX_FORM_FIELDS 64
#endif

#ifndef HTTP1_MAX_URL_LEN
#define HTTP1_MAX_URL_LEN 8192
#endif

#ifndef HTTP1_MAX_HEADER_LEN
#define HTTP1_MAX_HEADER_LEN 8192
#endif

#ifndef HTTP1_MAX_BODY_SIZE
#define HTTP1_MAX_BODY_SIZE (16 * 1024 * 1024)
#endif

#ifndef HTTP1_MAX_CONNECTIONS
#define HTTP1_MAX_CONNECTIONS 4096
#endif

#ifndef HTTP1_KEEP_ALIVE_TIMEOUT_SEC
#define HTTP1_KEEP_ALIVE_TIMEOUT_SEC 30
#endif

#ifndef HTTP1_WRITE_TIMEOUT_MS
#define HTTP1_WRITE_TIMEOUT_MS 30000
#endif

typedef enum {
    HTTP_GET = 0,
    HTTP_POST = 1,
    HTTP_PUT = 2,
    HTTP_DELETE = 3,
    HTTP_PATCH = 4,
    HTTP_HEAD = 5,
    HTTP_OPTIONS = 6,
    HTTP_UNKNOWN = 7
} HttpMethod;

typedef struct {
    char *name;
    size_t name_len;
    char *value;
    size_t value_len;
} Header;

typedef struct {
    char *name;
    char *value;
} HttpPair;

typedef struct Request {
    HttpMethod method;
    char *path;
    char *query;
    char *version;
    Header headers[HTTP1_MAX_HEADERS];
    int header_count;
    char *body;
    size_t body_len;

    char *params[HTTP1_MAX_PARAMS];
    char *param_names[HTTP1_MAX_PARAMS];
    int param_count;

    HttpPair form[HTTP1_MAX_FORM_FIELDS];
    int form_count;

    void *_conn;
} Request;

typedef struct Response {
    int status;
    Header headers[HTTP1_MAX_HEADERS];
    int header_count;
    char *body;
    size_t body_len;
    int _headers_sent;
    void *_conn;
} Response;

typedef struct HttpServer HttpServer;
typedef void (*Handler)(Request *req, Response *res);
typedef int (*Middleware)(Request *req, Response *res);

HttpServer *http_new(int port);
void http_free(HttpServer *s);
void http_tls(HttpServer *s, const char *cert, const char *key);
int http_serve(HttpServer *s);
void http_stop(HttpServer *s);

void http_route(HttpServer *s, HttpMethod method, const char *pattern, Handler handler);
void http_use(HttpServer *s, Middleware mw);
void http_not_found(HttpServer *s, Handler h);
void http_method_not_allowed(HttpServer *s, Handler h);

const char *req_header(Request *req, const char *name);
const char *req_query(Request *req, const char *key);
const char *req_param(Request *req, const char *name);
const char *req_cookie(Request *req, const char *name);
int req_parse_form(Request *req);
const char *req_form_field(Request *req, const char *name);

void res_send(Response *res, int status, const char *ct, const char *body, size_t len);
void res_json(Response *res, int status, const char *json);
void res_html(Response *res, int status, const char *html);
void res_printf(Response *res, int status, const char *ct, const char *fmt, ...);
void res_file(Response *res, const char *filepath);
void res_file_from(Response *res, const char *root, const char *url_path);
void res_redirect(Response *res, int status, const char *location);
void res_no_content(Response *res);
void res_set_header(Response *res, const char *name, const char *value);
void res_set_cookie(Response *res, const char *name, const char *value,
                    int max_age, const char *path, int http_only, int secure);

void res_chunk_start(Response *res);
void res_chunk_write(Response *res, const char *data, size_t len);
void res_chunk_end(Response *res);
void res_sse_start(Response *res);
void res_sse_event(Response *res, const char *event, const char *data, const char *id);

const char *http_method_name(HttpMethod method);

#ifdef __cplusplus
}
#endif

#endif
