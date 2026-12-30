/* HTTP server tests (Phase 6): route matching with params, query strings,
 * POST bodies, static files with MIME types and traversal guard, method
 * mismatch and clean stop-flag shutdown. */
#include "quantcore/http_server.h"
#include "quantcore/json.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        ++g_checks;                                                                \
        if (!(cond)) {                                                             \
            fprintf(stderr, "FAILED: %s\n  at %s:%d\n", #cond, __FILE__, __LINE__); \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

typedef struct {
    int port;
    int stop;
} server_state_t;

static int h_ping(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    (void)req;
    qc_http_res_json(res, 200, "{\"status\":\"ok\"}");
    return 0;
}

static int h_echo(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"name\":");
    qc_sb_append_json_string(&sb, qc_http_param(req, 0));
    qc_sb_append(&sb, ",\"n\":");
    const long n = qc_http_query_long(req, "n", 7, 0, 1000);
    qc_sb_appendf(&sb, "%ld", n);
    qc_sb_append(&sb, ",\"body\":");
    qc_sb_append_json_string(&sb, req->body != NULL ? req->body : "");
    qc_sb_append(&sb, ",\"hdr\":");
    const char *h = qc_http_header(req, "x-test");
    qc_sb_append_json_string(&sb, h != NULL ? h : "");
    qc_sb_append(&sb, "}");
    qc_http_res_json(res, 200, qc_sb_cstr(&sb));
    qc_sb_free(&sb);
    return 0;
}

static int h_created(void *ctx, const qc_http_request_t *req, qc_http_response_t *res) {
    (void)ctx;
    (void)req;
    qc_http_res_text(res, 201, "text/plain; charset=utf-8", "made", 4);
    return 0;
}

static void *server_thread(void *arg) {
    server_state_t *s = arg;
    static const qc_route_t routes[] = {
        {"GET", "/api/ping", h_ping},
        {"POST", "/api/echo/{name}", h_echo},
        {"POST", "/api/created", h_created},
    };
    char web_dir[512];
    snprintf(web_dir, sizeof(web_dir), "/tmp/qc_http_web_%d", (int)getpid());
    qc_http_server_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.bind_host = "127.0.0.1";
    cfg.port = s->port;
    cfg.web_dir = web_dir;
    cfg.routes = routes;
    cfg.n_routes = sizeof(routes) / sizeof(routes[0]);
    cfg.ctx = s;
    cfg.stop_flag = &s->stop;
    qc_http_serve(&cfg);
    return NULL;
}

static int connect_to(int port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

/* Sends a raw request and returns the full raw response in out. */
static int raw_request(int port, const char *request, char *out, size_t cap) {
    int fd = connect_to(port);
    if (fd < 0) return -1;
    const size_t rlen = strlen(request);
    if (send(fd, request, rlen, 0) != (ssize_t)rlen) {
        close(fd);
        return -1;
    }
    size_t n = 0;
    while (n + 1 < cap) {
        const ssize_t r = recv(fd, out + n, cap - 1 - n, 0);
        if (r <= 0) break;
        n += (size_t)r;
    }
    out[n] = '\0';
    close(fd);
    return (int)n;
}

static int status_of(const char *resp) {
    const char *sp = strchr(resp, ' ');
    if (sp == NULL) return -1;
    return atoi(sp + 1);
}

static const char *body_of(const char *resp) {
    const char *p = strstr(resp, "\r\n\r\n");
    return p != NULL ? p + 4 : "";
}

int main(void) {
    const int port = 20000 + (int)(getpid() % 20000);
    server_state_t state;
    memset(&state, 0, sizeof(state));
    state.port = port;

    char web_dir[512], static_dir[640], pages_dir[640], secret_path[640], file_path[1024];
    snprintf(web_dir, sizeof(web_dir), "/tmp/qc_http_web_%d", (int)getpid());
    snprintf(static_dir, sizeof(static_dir), "%s/static", web_dir);
    snprintf(pages_dir, sizeof(pages_dir), "%s/static/sub", web_dir);
    mkdir(web_dir, 0755);
    mkdir(static_dir, 0755);
    mkdir(pages_dir, 0755);
    snprintf(file_path, sizeof(file_path), "%s/hello.txt", static_dir);
    FILE *f = fopen(file_path, "wb");
    if (f != NULL) {
        fputs("hello static\n", f);
        fclose(f);
    }
    snprintf(secret_path, sizeof(secret_path), "%s/secret.txt", web_dir);
    f = fopen(secret_path, "wb");
    if (f != NULL) {
        fputs("secret\n", f);
        fclose(f);
    }
    snprintf(file_path, sizeof(file_path), "%s/page.html", pages_dir);
    f = fopen(file_path, "wb");
    if (f != NULL) {
        fputs("<h1>ok</h1>\n", f);
        fclose(f);
    }

    pthread_t th;
    CHECK(pthread_create(&th, NULL, server_thread, &state) == 0);
    int ready = 0;
    for (int i = 0; i < 100 && !ready; ++i) {
        int fd = connect_to(port);
        if (fd >= 0) {
            close(fd);
            ready = 1;
        } else {
            usleep(20000);
        }
    }
    CHECK(ready);

    char resp[8192];
    static const char *ping_req =
        "GET /api/ping HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, ping_req, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 200);
    CHECK(strstr(resp, "application/json") != NULL);
    CHECK(strcmp(body_of(resp), "{\"status\":\"ok\"}") == 0);

    /* Param route, query string, header, POST body. */
    const char *echo_body = "{\"hello\":\"world\"}";
    char echo_req[1024];
    snprintf(echo_req, sizeof(echo_req),
             "POST /api/echo/Alpha%%20Beta?n=42&unused=1 HTTP/1.1\r\n"
             "Host: 127.0.0.1\r\nX-Test: yes\r\nContent-Length: %zu\r\n"
             "Connection: close\r\n\r\n%s",
             strlen(echo_body), echo_body);
    CHECK(raw_request(port, echo_req, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 200);
    CHECK(strcmp(body_of(resp), "{\"name\":\"Alpha Beta\",\"n\":42,\"body\":\"{\\\"hello\\\":\\\"world\\\"}\",\"hdr\":\"yes\"}") == 0);

    /* Method mismatch -> 405; unknown route -> 404. */
    const char *wrong_method =
        "GET /api/created HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, wrong_method, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 405);
    const char *missing =
        "GET /api/does-not-exist HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, missing, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 404);
    const char *created =
        "POST /api/created HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, created, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 201);
    CHECK(strcmp(body_of(resp), "made") == 0);

    /* Static files: MIME table and nested path. */
    const char *hello =
        "GET /static/hello.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, hello, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 200);
    CHECK(strstr(resp, "text/plain") != NULL);
    CHECK(strcmp(body_of(resp), "hello static\n") == 0);
    const char *page =
        "GET /static/sub/page.html HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, page, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 200);
    CHECK(strstr(resp, "text/html") != NULL);
    CHECK(strcmp(body_of(resp), "<h1>ok</h1>\n") == 0);
    const char *missing_static =
        "GET /static/nope.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, missing_static, resp, sizeof(resp)) > 0);
    CHECK(status_of(resp) == 404);

    /* Path traversal is blocked by the route layer or the static guard. */
    const char *traversal =
        "GET /static/../secret.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, traversal, resp, sizeof(resp)) > 0);
    const int tstatus = status_of(resp);
    CHECK(tstatus == 403 || tstatus == 404);
    CHECK(strstr(resp, "secret\n") == NULL);
    const char *encoded_traversal =
        "GET /static/..%2fsecret.txt HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
    CHECK(raw_request(port, encoded_traversal, resp, sizeof(resp)) > 0);
    const int estatus = status_of(resp);
    CHECK(estatus == 403 || estatus == 404);
    CHECK(strstr(resp, "secret\n") == NULL);

    /* Static file helper rejects traversal directly. */
    qc_http_response_t direct;
    memset(&direct, 0, sizeof(direct));
    CHECK(qc_http_serve_static_file(static_dir, "../secret.txt", &direct) == 0);
    CHECK(direct.status == 403);
    free(direct.body);
    memset(&direct, 0, sizeof(direct));
    CHECK(qc_http_serve_static_file(static_dir, "hello.txt", &direct) == 0);
    CHECK(direct.status == 200 && direct.len == 13);
    free(direct.body);

    /* Unknown HTTP method/body cap behavior is left to request parsing; check
     * oversized body is refused (413/400/connection close without echo). */
    char big_header[256];
    snprintf(big_header, sizeof(big_header),
             "POST /api/echo/x HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: %d\r\n"
             "Connection: close\r\n\r\n",
             QC_HTTP_MAX_BODY + 10);
    int bigfd = connect_to(port);
    CHECK(bigfd >= 0);
    if (bigfd >= 0) {
        send(bigfd, big_header, strlen(big_header), 0);
        char small[2048];
        const ssize_t r = recv(bigfd, small, sizeof(small) - 1, 0);
        if (r > 0) {
            small[r] = '\0';
            const int st = status_of(small);
            CHECK(st == 413 || st == 400);
        } else {
            CHECK(1); /* server closed the connection, also acceptable */
        }
        close(bigfd);
    }

    /* Stop flag ends the accept loop without an incoming request. */
    state.stop = 1;
    CHECK(pthread_join(th, NULL) == 0);

    unlink(file_path);
    snprintf(file_path, sizeof(file_path), "%s/page.html", pages_dir);
    unlink(file_path);
    rmdir(pages_dir);
    snprintf(file_path, sizeof(file_path), "%s/hello.txt", static_dir);
    unlink(file_path);
    rmdir(static_dir);
    unlink(secret_path);
    rmdir(web_dir);

    printf("test_http: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
