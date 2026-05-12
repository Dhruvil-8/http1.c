#include "../http1_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_header_crlf_rejected(void) {
    Conn c;
    http1_conn_init_bare(&c);
    res_set_header(&c.res, "X-Test", "ok");
    res_set_header(&c.res, "X-Bad", "bad\r\nInjected: yes");
    assert(c.res.header_count == 1);
    assert(strcmp(c.res.headers[0].name, "X-Test") == 0);
    http1_response_clear(&c.res);
    http1_conn_free_buffers(&c);
}

static void test_form_parse(void) {
    Conn c;
    http1_conn_init_bare(&c);
    char body[] = "name=Ada+Lovelace&lang=C";
    c.req.body = body;
    c.req.body_len = strlen(c.req.body);
    c.req.headers[0].name = "Content-Type";
    c.req.headers[0].name_len = strlen(c.req.headers[0].name);
    c.req.headers[0].value = "application/x-www-form-urlencoded";
    c.req.headers[0].value_len = strlen(c.req.headers[0].value);
    c.req.header_count = 1;
    assert(req_parse_form(&c.req) == 0);
    assert(strcmp(req_form_field(&c.req, "name"), "Ada Lovelace") == 0);
    assert(strcmp(req_form_field(&c.req, "lang"), "C") == 0);
    http1_conn_free_buffers(&c);
}

static void test_cookie_lookup_stable(void) {
    Conn c;
    http1_conn_init_bare(&c);
    c.req.headers[0].name = "Cookie";
    c.req.headers[0].name_len = strlen(c.req.headers[0].name);
    c.req.headers[0].value = "session=abc123; theme=dark";
    c.req.headers[0].value_len = strlen(c.req.headers[0].value);
    c.req.header_count = 1;
    const char *session = req_cookie(&c.req, "session");
    const char *theme = req_cookie(&c.req, "theme");
    assert(strcmp(session, "abc123") == 0);
    assert(strcmp(theme, "dark") == 0);
    assert(strcmp(session, "abc123") == 0);
    http1_conn_free_buffers(&c);
}

static void test_multiple_set_cookie_headers(void) {
    Conn c;
    http1_conn_init_bare(&c);
    res_set_cookie(&c.res, "session", "abc", -1, "/", 1, 0);
    res_set_cookie(&c.res, "theme", "dark", -1, "/", 0, 0);
    assert(c.res.header_count == 2);
    assert(strcmp(c.res.headers[0].name, "Set-Cookie") == 0);
    assert(strcmp(c.res.headers[1].name, "Set-Cookie") == 0);
    assert(strstr(c.res.headers[0].value, "session=abc"));
    assert(strstr(c.res.headers[1].value, "theme=dark"));
    http1_response_clear(&c.res);
    http1_conn_free_buffers(&c);
}

static void test_res_printf_does_not_leave_dangling_body(void) {
    Conn c;
    http1_conn_init_bare(&c);
    res_printf(&c.res, 200, "text/plain", "hello %s", "world");
    assert(c.res.body == NULL);
    assert(c.res.body_len == 0);
    http1_response_clear(&c.res);
    http1_conn_free_buffers(&c);
}

int main(void) {
    test_header_crlf_rejected();
    test_form_parse();
    test_cookie_lookup_stable();
    test_multiple_set_cookie_headers();
    test_res_printf_does_not_leave_dangling_body();
    puts("test_response: ok");
    return 0;
}
