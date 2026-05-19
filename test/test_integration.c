#include "../http1.h"

#ifndef __linux__
#include <stdio.h>
int main(void) {
    puts("test_integration: skipped (requires Linux/POSIX sockets)");
    return 0;
}
#else

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>

static HttpServer *server;
static char static_path[256];
static char empty_path[256];
static char static_root[256];
static char outside_path[256];

static void hello(Request *req, Response *res) {
    (void)req;
    res_send(res, 200, "text/plain; charset=utf-8", "hello", 5);
}

static void echo(Request *req, Response *res) {
    res_send(res, 200, "application/octet-stream", req->body, req->body_len);
}

static void file_handler(Request *req, Response *res) {
    (void)req;
    res_file(res, static_path);
}

static void empty_file_handler(Request *req, Response *res) {
    (void)req;
    res_file(res, empty_path);
}

static void root_file_handler(Request *req, Response *res) {
    const char *suffix = req->path;
    if (strncmp(suffix, "/root/", 6) == 0) suffix += 6;
    res_file_from(res, static_root, suffix);
}

static void *serve_thread(void *arg) {
    (void)arg;
    http_serve(server);
    return NULL;
}

static int connect_local(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    return fd;
}

static ssize_t read_response(int fd, char *buf, size_t cap) {
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t n = read(fd, buf + used, cap - used - 1);
        if (n < 0) return n;
        if (n == 0) break;
        used += (size_t)n;
        buf[used] = '\0';
    }
    buf[used] = '\0';
    return (ssize_t)used;
}

static void write_all(int fd, const char *s) {
    size_t len = strlen(s);
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, s + off, len - off);
        assert(n > 0);
        off += (size_t)n;
    }
}

static int count_substr(const char *s, const char *needle) {
    int count = 0;
    const char *p = s;
    while ((p = strstr(p, needle)) != NULL) {
        count++;
        p += strlen(needle);
    }
    return count;
}

static int count_open_fds(void) {
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) return -1;
    int count = 0;
    while (readdir(dir)) count++;
    closedir(dir);
    return count;
}

static void read_one_hello_response(int fd) {
    char buf[1024];
    size_t used = 0;
    while (used + 1 < sizeof(buf)) {
        ssize_t n = read(fd, buf + used, sizeof(buf) - used - 1);
        assert(n > 0);
        used += (size_t)n;
        buf[used] = '\0';
        if (strstr(buf, "\r\n\r\nhello")) {
            assert(strstr(buf, "HTTP/1.1 200 OK"));
            return;
        }
    }
    assert(0 && "response did not contain expected hello body");
}

int main(void) {
    snprintf(static_path, sizeof(static_path), "/tmp/http1-test-%ld.txt", (long)getpid());
    FILE *fp = fopen(static_path, "wb");
    assert(fp);
    assert(fwrite("0123456789abcdef", 1, 16, fp) == 16);
    fclose(fp);

    snprintf(empty_path, sizeof(empty_path), "/tmp/http1-empty-%ld.txt", (long)getpid());
    fp = fopen(empty_path, "wb");
    assert(fp);
    fclose(fp);

    snprintf(static_root, sizeof(static_root), "/tmp/http1-root-%ld-XXXXXX", (long)getpid());
    assert(mkdtemp(static_root));
    char inside_path[512];
    snprintf(inside_path, sizeof(inside_path), "%s/inside.txt", static_root);
    fp = fopen(inside_path, "wb");
    assert(fp);
    assert(fwrite("inside", 1, 6, fp) == 6);
    fclose(fp);
    snprintf(outside_path, sizeof(outside_path), "/tmp/http1-outside-%ld.txt", (long)getpid());
    fp = fopen(outside_path, "wb");
    assert(fp);
    assert(fwrite("outside", 1, 7, fp) == 7);
    fclose(fp);
    char link_path[512];
    snprintf(link_path, sizeof(link_path), "%s/link.txt", static_root);
    assert(symlink(outside_path, link_path) == 0);

    int port = 18081;
    server = http_new(port);
    assert(server);
    http_route(server, HTTP_GET, "/", hello);
    http_route(server, HTTP_HEAD, "/", hello);
    http_route(server, HTTP_POST, "/echo", echo);
    http_route(server, HTTP_GET, "/file", file_handler);
    http_route(server, HTTP_HEAD, "/file", file_handler);
    http_route(server, HTTP_GET, "/empty-file", empty_file_handler);
    http_route(server, HTTP_GET, "/root/*", root_file_handler);

    pthread_t th;
    assert(pthread_create(&th, NULL, serve_thread, NULL) == 0);
    usleep(200000);

    int fd = connect_local(port);
    const char *req = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, req);
    char buf[8192];
    ssize_t n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "\r\n\r\nhello"));
    close(fd);

    fd = connect_local(port);
    const char *post = "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 3\r\nConnection: close\r\n\r\nabc";
    write_all(fd, post);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "\r\n\r\nabc"));
    close(fd);

    fd = connect_local(port);
    const char *head = "HEAD / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, head);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "Content-Length: 5"));
    assert(!strstr(buf, "\r\n\r\nhello"));
    close(fd);

    fd = connect_local(port);
    const char *pipeline =
        "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, pipeline);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(count_substr(buf, "HTTP/1.1 200 OK") == 2);
    assert(count_substr(buf, "hello") == 2);
    close(fd);

    fd = connect_local(port);
    const char *absolute_pipeline =
        "GET http://localhost HTTP/1.1\r\nHost: localhost\r\n\r\n"
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, absolute_pipeline);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(count_substr(buf, "HTTP/1.1 200 OK") == 2);
    assert(count_substr(buf, "hello") == 2);
    close(fd);

    fd = connect_local(port);
    for (int i = 0; i < 9; i++) {
        write_all(fd, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n");
        read_one_hello_response(fd);
    }
    write_all(fd, "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "\r\n\r\nhello"));
    close(fd);

    enum { CONCURRENT = 100 };
    int fds[CONCURRENT];
    for (int i = 0; i < CONCURRENT; i++) fds[i] = connect_local(port);
    for (int i = 0; i < CONCURRENT; i++) {
        write_all(fds[i], "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    }
    for (int i = 0; i < CONCURRENT; i++) {
        n = read_response(fds[i], buf, sizeof(buf));
        assert(n > 0);
        assert(strstr(buf, "HTTP/1.1 200 OK"));
        assert(strstr(buf, "\r\n\r\nhello"));
        close(fds[i]);
    }

    int fd_count_before = count_open_fds();
    assert(fd_count_before >= 0);
    for (int i = 0; i < 100; i++) {
        fd = connect_local(port);
        write_all(fd, "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
        n = read_response(fd, buf, sizeof(buf));
        assert(n > 0);
        close(fd);
    }
    usleep(200000);
    int fd_count_after = count_open_fds();
    assert(fd_count_after >= 0);
    assert(fd_count_after <= fd_count_before + 2);

    fd = connect_local(port);
    const char *close_wins =
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive, close\r\n\r\n"
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, close_wins);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(count_substr(buf, "HTTP/1.1 200 OK") == 1);
    assert(count_substr(buf, "hello") == 1);
    close(fd);

    fd = connect_local(port);
    const char *range = "GET /file HTTP/1.1\r\nHost: localhost\r\nRange: bytes=4-7\r\nConnection: close\r\n\r\n";
    write_all(fd, range);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 206 Partial Content"));
    assert(strstr(buf, "Content-Range: bytes 4-7/16"));
    assert(strstr(buf, "\r\n\r\n4567"));
    close(fd);

    fd = connect_local(port);
    const char *file_pipeline =
        "GET /file HTTP/1.1\r\nHost: localhost\r\n\r\n"
        "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, file_pipeline);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(count_substr(buf, "HTTP/1.1 200 OK") == 2);
    assert(strstr(buf, "\r\n\r\n0123456789abcdef"));
    assert(strstr(buf, "hello"));
    close(fd);

    fd = connect_local(port);
    const char *bad_range = "GET /file HTTP/1.1\r\nHost: localhost\r\nRange: bytes=99-100\r\nConnection: close\r\n\r\n";
    write_all(fd, bad_range);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 416 Range Not Satisfiable"));
    close(fd);

    fd = connect_local(port);
    const char *empty_req = "GET /empty-file HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, empty_req);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "Content-Length: 0"));
    assert(strstr(buf, "\r\n\r\n"));
    assert(strstr(buf, "\r\n\r\n")[4] == '\0');
    close(fd);

    fd = connect_local(port);
    const char *root_ok = "GET /root/inside.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, root_ok);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "\r\n\r\ninside"));
    close(fd);

    fd = connect_local(port);
    char traversal_req[512];
    snprintf(traversal_req, sizeof(traversal_req),
             "GET /root/../http1-outside-%ld.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n",
             (long)getpid());
    write_all(fd, traversal_req);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 403 Forbidden"));
    close(fd);

    fd = connect_local(port);
    const char *symlink_req = "GET /root/link.txt HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    write_all(fd, symlink_req);
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 403 Forbidden"));
    close(fd);

    fd = connect_local(port);
    const char *expect_headers =
        "POST /echo HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Expect: 100-continue\r\n"
        "Content-Length: 3\r\n"
        "Connection: close\r\n"
        "\r\n";
    write_all(fd, expect_headers);
    n = read(fd, buf, sizeof(buf) - 1);
    assert(n > 0);
    buf[n] = '\0';
    assert(strstr(buf, "HTTP/1.1 100 Continue"));
    write_all(fd, "xyz");
    n = read_response(fd, buf, sizeof(buf));
    assert(n > 0);
    assert(strstr(buf, "HTTP/1.1 200 OK"));
    assert(strstr(buf, "\r\n\r\nxyz"));
    close(fd);

    http_stop(server);
    pthread_join(th, NULL);
    http_free(server);
    unlink(static_path);
    unlink(empty_path);
    unlink(link_path);
    unlink(inside_path);
    rmdir(static_root);
    unlink(outside_path);
    puts("test_integration: ok");
    return 0;
}

#endif
