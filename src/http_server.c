#include "quantcore/http_server.h"
#include "quantcore/json.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

/* ---------- Response helpers ---------- */

void qc_http_res_text(qc_http_response_t *res, int status, const char *content_type,
                      const char *body, size_t len) {
    memset(res, 0, sizeof(*res));
    res->status = status;
    snprintf(res->content_type, sizeof(res->content_type), "%s",
             content_type != NULL ? content_type : "text/plain; charset=utf-8");
    res->body = malloc(len + 1);
    if (res->body != NULL) {
        if (len > 0) memcpy(res->body, body, len);
        res->body[len] = '\0';
        res->len = len;
    } else {
        res->len = 0;
    }
}

void qc_http_res_json(qc_http_response_t *res, int status, const char *json) {
    const char *text = json != NULL ? json : "{\"error\":\"empty response\"}";
    qc_http_res_text(res, status, "application/json", text, strlen(text));
}

void qc_http_res_error(qc_http_response_t *res, int status, const char *detail) {
    qc_sb_t sb;
    qc_sb_init(&sb);
    qc_sb_append(&sb, "{\"detail\":");
    qc_sb_append_json_string(&sb, detail != NULL ? detail : "Error");
    qc_sb_append(&sb, "}");
    qc_http_res_json(res, status, qc_sb_cstr(&sb));
    qc_sb_free(&sb);
}

const char *qc_http_header(const qc_http_request_t *req, const char *name) {
    if (req == NULL || name == NULL) return NULL;
    for (int i = 0; i < req->n_headers; ++i) {
        if (strcasecmp(req->headers[i].name, name) == 0) return req->headers[i].value;
    }
    return NULL;
}

const char *qc_http_param(const qc_http_request_t *req, int index) {
    if (req == NULL || index < 0 || index >= req->n_params) return "";
    return req->params[index];
}

/* ---------- Query helpers ---------- */

static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void url_decode(const char *src, char *dst, size_t cap) {
    if (cap == 0) return;
    size_t i = 0;
    while (*src && i + 1 < cap) {
        if (*src == '%' && hex_val((unsigned char)src[1]) >= 0 && hex_val((unsigned char)src[2]) >= 0) {
            dst[i++] = (char)(hex_val((unsigned char)src[1]) * 16 + hex_val((unsigned char)src[2]));
            src += 3;
        } else if (*src == '+') {
            dst[i++] = ' ';
            ++src;
        } else {
            dst[i++] = *src++;
        }
    }
    dst[i] = '\0';
}

int qc_http_query_get(const qc_http_request_t *req, const char *name, char *out, size_t cap) {
    if (req == NULL || name == NULL || req->query[0] == '\0') return 0;
    const size_t nlen = strlen(name);
    const char *p = req->query;
    while (*p) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        const char *eq = memchr(p, '=', (size_t)(end - p));
        const size_t klen = eq ? (size_t)(eq - p) : (size_t)(end - p);
        if (klen == nlen && strncmp(p, name, nlen) == 0) {
            char raw[1024];
            if (eq != NULL) {
                const size_t vlen = (size_t)(end - eq - 1);
                if (vlen >= sizeof(raw)) return 0;
                memcpy(raw, eq + 1, vlen);
                raw[vlen] = '\0';
            } else {
                raw[0] = '\0';
            }
            url_decode(raw, out, cap);
            return 1;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
}

double qc_http_query_double(const qc_http_request_t *req, const char *name, double def,
                            double min_v, double max_v) {
    char buf[64];
    if (!qc_http_query_get(req, name, buf, sizeof(buf)) || buf[0] == '\0') return def;
    char *end = NULL;
    const double x = strtod(buf, &end);
    if (end == buf || !isfinite(x) || x < min_v || x > max_v) return def;
    return x;
}

long qc_http_query_long(const qc_http_request_t *req, const char *name, long def, long min_v,
                        long max_v) {
    char buf[64];
    if (!qc_http_query_get(req, name, buf, sizeof(buf)) || buf[0] == '\0') return def;
    char *end = NULL;
    const long x = strtol(buf, &end, 10);
    if (end == buf || x < min_v || x > max_v) return def;
    return x;
}

/* ---------- Static files ---------- */

static const char *mime_for(const char *path) {
    const char *dot = strrchr(path, '.');
    if (dot == NULL) return "application/octet-stream";
    if (strcasecmp(dot, ".html") == 0 || strcasecmp(dot, ".htm") == 0) return "text/html; charset=utf-8";
    if (strcasecmp(dot, ".css") == 0) return "text/css; charset=utf-8";
    if (strcasecmp(dot, ".js") == 0 || strcasecmp(dot, ".mjs") == 0) return "application/javascript; charset=utf-8";
    if (strcasecmp(dot, ".json") == 0) return "application/json";
    if (strcasecmp(dot, ".svg") == 0) return "image/svg+xml";
    if (strcasecmp(dot, ".png") == 0) return "image/png";
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(dot, ".gif") == 0) return "image/gif";
    if (strcasecmp(dot, ".webp") == 0) return "image/webp";
    if (strcasecmp(dot, ".ico") == 0) return "image/x-icon";
    if (strcasecmp(dot, ".woff2") == 0) return "font/woff2";
    if (strcasecmp(dot, ".woff") == 0) return "font/woff";
    if (strcasecmp(dot, ".txt") == 0) return "text/plain; charset=utf-8";
    if (strcasecmp(dot, ".map") == 0) return "application/json";
    return "application/octet-stream";
}

static int path_has_traversal(const char *path) {
    if (path == NULL) return 1;
    if (path[0] == '/') return 1;
    if (strchr(path, '\\') != NULL) return 1;
    if (strstr(path, "..") != NULL) return 1;
    if (strchr(path, '\0') == NULL) return 1;
    return 0;
}

int qc_http_serve_static_file(const char *root_dir, const char *rel_path, qc_http_response_t *res) {
    if (root_dir == NULL || rel_path == NULL || res == NULL) return -1;
    if (path_has_traversal(rel_path)) {
        qc_http_res_error(res, 403, "Forbidden");
        return 0;
    }
    char root_real[PATH_MAX];
    if (realpath(root_dir, root_real) == NULL) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    char candidate[PATH_MAX];
    if (snprintf(candidate, sizeof(candidate), "%s/%s", root_real, rel_path) >= (int)sizeof(candidate)) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    char target_real[PATH_MAX];
    if (realpath(candidate, target_real) == NULL) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    const size_t rlen = strlen(root_real);
    if (strncmp(target_real, root_real, rlen) != 0 || target_real[rlen] != '/') {
        qc_http_res_error(res, 403, "Forbidden");
        return 0;
    }
    struct stat st;
    if (stat(target_real, &st) != 0 || !S_ISREG(st.st_mode)) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    FILE *f = fopen(target_real, "rb");
    if (f == NULL) {
        qc_http_res_error(res, 404, "Not Found");
        return 0;
    }
    if (st.st_size > 16 * 1024 * 1024) {
        fclose(f);
        qc_http_res_error(res, 413, "File too large");
        return 0;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    if (buf == NULL) {
        fclose(f);
        qc_http_res_error(res, 500, "Out of memory");
        return 0;
    }
    const size_t n = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    qc_http_res_text(res, 200, mime_for(target_real), buf, n);
    free(buf);
    return 0;
}

/* ---------- Route matching ---------- */

static int match_pattern(const char *pattern, const char *path, char params[][64], int *n_params) {
    const char *p = pattern;
    const char *q = path;
    int np = 0;
    if (*p == '/' && p[1] == '\0') return *q == '\0' || strcmp(q, "/") == 0;
    while (*p && *q) {
        if (*p == '/') {
            if (*q != '/') return 0;
            ++p;
            ++q;
            continue;
        }
        const char *p_end = strchr(p, '/');
        const char *q_end = strchr(q, '/');
        const size_t plen = p_end ? (size_t)(p_end - p) : strlen(p);
        const size_t qlen = q_end ? (size_t)(q_end - q) : strlen(q);
        if (plen >= 2 && p[0] == '{' && p[plen - 1] == '}') {
            if (np >= QC_HTTP_MAX_PARAMS || qlen == 0 || qlen >= 64) return 0;
            char raw[128];
            if (qlen >= sizeof(raw)) return 0;
            memcpy(raw, q, qlen);
            raw[qlen] = '\0';
            url_decode(raw, params[np], 64);
            ++np;
        } else {
            if (plen != qlen || strncmp(p, q, plen) != 0) return 0;
        }
        p += plen;
        q += qlen;
    }
    if (*p == '/' && p[1] == '\0' && *q == '\0') ++p;
    if (*p != '\0' || *q != '\0') return 0;
    *n_params = np;
    return 1;
}

/* ---------- Connection handling ---------- */

typedef struct {
    int fd;
    char ip[64];
    int port;
    const qc_http_server_config_t *cfg;
} conn_ctx_t;

static void send_all(int fd, const char *data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        const ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

static const char *status_text(int code) {
    switch (code) {
        case 200: return "OK";
        case 204: return "No Content";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        case 503: return "Service Unavailable";
        default: return "OK";
    }
}

static void send_response(int fd, const qc_http_response_t *res) {
    char header[2048];
    const char *ct = res->content_type[0] ? res->content_type : "application/json";
    const int hn = snprintf(header, sizeof(header),
                            "HTTP/1.1 %d %s\r\n"
                            "Content-Type: %s\r\n"
                            "Content-Length: %zu\r\n"
                            "Connection: close\r\n"
                            "Cache-Control: no-store\r\n"
                            "X-Content-Type-Options: nosniff\r\n"
                            "X-Frame-Options: DENY\r\n"
                            "Referrer-Policy: same-origin\r\n"
                            "\r\n",
                            res->status, status_text(res->status), ct, res->len);
    if (hn > 0) send_all(fd, header, (size_t)hn);
    if (res->len > 0 && res->body != NULL) send_all(fd, res->body, res->len);
}

static char *find_header_end(char *buf, size_t len) {
    for (size_t i = 0; i + 3 < len; ++i) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') return buf + i;
    }
    return NULL;
}

static int parse_request(char *raw, size_t header_len, char *body, size_t body_len,
                         qc_http_request_t *req) {
    memset(req, 0, sizeof(*req));
    char *line_end = strstr(raw, "\r\n");
    if (line_end == NULL) return -1;
    *line_end = '\0';
    char method[12], target[1600], version[16];
    if (sscanf(raw, "%11s %1599s %15s", method, target, version) != 3) return -1;
    if (strncmp(version, "HTTP/", 5) != 0) return -1;
    snprintf(req->method, sizeof(req->method), "%s", method);
    char *q = strchr(target, '?');
    char path_raw[1024];
    if (q != NULL) {
        const size_t plen = (size_t)(q - target);
        if (plen >= sizeof(path_raw)) return -1;
        memcpy(path_raw, target, plen);
        path_raw[plen] = '\0';
        snprintf(req->query, sizeof(req->query), "%s", q + 1);
    } else {
        snprintf(path_raw, sizeof(path_raw), "%.1023s", target);
    }
    url_decode(path_raw, req->path, sizeof(req->path));

    char *p = line_end + 2;
    char *header_end = raw + header_len;
    while (p < header_end) {
        char *next = strstr(p, "\r\n");
        if (next == NULL || next == header_end) break;
        *next = '\0';
        char *colon = strchr(p, ':');
        if (colon != NULL && req->n_headers < QC_HTTP_MAX_HEADERS) {
            *colon = '\0';
            char *v = colon + 1;
            while (*v == ' ' || *v == '\t') ++v;
            snprintf(req->headers[req->n_headers].name, sizeof(req->headers[0].name), "%s", p);
            snprintf(req->headers[req->n_headers].value, sizeof(req->headers[0].value), "%s", v);
            ++req->n_headers;
        }
        p = next + 2;
    }
    req->body = body;
    req->body_len = body_len;
    return 0;
}

static void *handle_connection(void *arg) {
    conn_ctx_t *c = arg;
    struct timeval tv = {10, 0};
    setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    size_t cap = 16384, len = 0;
    char *buf = malloc(cap);
    if (buf == NULL) {
        close(c->fd);
        free(c);
        return NULL;
    }
    char *hend = NULL;
    const size_t max_request = QC_HTTP_MAX_BODY + 65536;
    int bad = 0;
    while (hend == NULL) {
        if (len + 8192 > cap) {
            if (cap >= max_request) {
                bad = 431;
                break;
            }
            size_t ncap = cap * 2;
            if (ncap > max_request) ncap = max_request;
            char *nb = realloc(buf, ncap);
            if (nb == NULL) { bad = 500; break; }
            buf = nb;
            cap = ncap;
        }
        const ssize_t n = recv(c->fd, buf + len, cap - len, 0);
        if (n <= 0) { bad = 1; break; }
        len += (size_t)n;
        hend = find_header_end(buf, len);
        if (hend == NULL && len >= max_request) bad = 431;
    }
    if (bad) {
        if (bad > 1) {
            qc_http_response_t res;
            char msg[96];
            snprintf(msg, sizeof(msg), "{\"detail\":\"%s\"}", status_text(bad));
            qc_http_res_json(&res, bad, msg);
            send_response(c->fd, &res);
            free(res.body);
        }
        free(buf);
        close(c->fd);
        free(c);
        return NULL;
    }

    const size_t header_len = (size_t)(hend - buf);
    char *body_start = hend + 4;
    size_t body_have = len - (header_len + 4);

    /* Quick parse of headers first to get Content-Length. */
    char *hdr_copy = malloc(header_len + 8);
    if (hdr_copy == NULL) {
        free(buf);
        close(c->fd);
        free(c);
        return NULL;
    }
    memcpy(hdr_copy, buf, header_len);
    memcpy(hdr_copy + header_len, "\r\n\r\n", 5);
    qc_http_request_t req;
    /* Parse header section with an empty body first. The extra "\r\n" gives
     * the last header line its terminator, then header_end points at the
     * appended blank-line CRLF. */
    if (parse_request(hdr_copy, header_len + 2, NULL, 0, &req) != 0) {
        qc_http_response_t res;
        qc_http_res_json(&res, 400, "{\"detail\":\"Malformed request\"}");
        send_response(c->fd, &res);
        free(res.body);
        free(hdr_copy);
        free(buf);
        close(c->fd);
        free(c);
        return NULL;
    }
    long content_length = 0;
    const char *cl = qc_http_header(&req, "content-length");
    if (cl != NULL) {
        char *end = NULL;
        content_length = strtol(cl, &end, 10);
        if (end == cl || content_length < 0) content_length = -1;
    }
    if (content_length > QC_HTTP_MAX_BODY) {
        qc_http_response_t res;
        qc_http_res_json(&res, 413, "{\"detail\":\"Request body too large\"}");
        send_response(c->fd, &res);
        free(res.body);
        free(hdr_copy);
        free(buf);
        close(c->fd);
        free(c);
        return NULL;
    }
    if (content_length > 0) {
        /* Make sure the full body is present; copy it out of buf because the
         * body may already be partially in buf after the header. */
        char *body = malloc((size_t)content_length + 1);
        if (body == NULL) {
            free(hdr_copy);
            free(buf);
            close(c->fd);
            free(c);
            return NULL;
        }
        size_t have = body_have > (size_t)content_length ? (size_t)content_length : body_have;
        if (have > 0) memcpy(body, body_start, have);
        while (have < (size_t)content_length) {
            const ssize_t n = recv(c->fd, body + have, (size_t)content_length - have, 0);
            if (n <= 0) break;
            have += (size_t)n;
        }
        body[have] = '\0';
        req.body = body;
        req.body_len = have;
        if (have < (size_t)content_length) {
            qc_http_response_t res;
            qc_http_res_json(&res, 400, "{\"detail\":\"Incomplete request body\"}");
            send_response(c->fd, &res);
            free(res.body);
            free(body);
            free(hdr_copy);
            free(buf);
            close(c->fd);
            free(c);
            return NULL;
        }
    } else {
        req.body = (char *)"";
        req.body_len = 0;
    }
    free(hdr_copy);
    free(buf);
    snprintf(req.client_ip, sizeof(req.client_ip), "%s", c->ip);
    req.client_port = c->port;

    qc_http_response_t res;
    memset(&res, 0, sizeof(res));
    int handled = 0;
    int method_mismatch = 0;
    const qc_http_server_config_t *cfg = c->cfg;
    for (size_t i = 0; i < cfg->n_routes; ++i) {
        const qc_route_t *rt = &cfg->routes[i];
        char params[QC_HTTP_MAX_PARAMS][64];
        int np = 0;
        if (!match_pattern(rt->pattern, req.path, params, &np)) continue;
        if (strcmp(rt->method, req.method) != 0) {
            method_mismatch = 1;
            continue;
        }
        req.n_params = np;
        for (int k = 0; k < np; ++k) snprintf(req.params[k], sizeof(req.params[k]), "%s", params[k]);
        rt->handler(cfg->ctx, &req, &res);
        handled = 1;
        break;
    }
    if (!handled) {
        if (method_mismatch) {
            qc_http_res_error(&res, 405, "Method Not Allowed");
        } else if (strncmp(req.path, "/static/", 8) == 0) {
            char static_root[600];
            snprintf(static_root, sizeof(static_root), "%s/static", cfg->web_dir);
            qc_http_serve_static_file(static_root, req.path + 8, &res);
        } else if (strcmp(req.path, "/favicon.ico") == 0) {
            char static_root[600];
            snprintf(static_root, sizeof(static_root), "%s/static", cfg->web_dir);
            if (qc_http_serve_static_file(static_root, "favicon.ico", &res) != 0) {
                qc_http_res_error(&res, 404, "Not Found");
            }
        } else {
            qc_http_res_error(&res, 404, "Not Found");
        }
    }
    send_response(c->fd, &res);
    free(res.body);
    if (content_length > 0) free(req.body);
    close(c->fd);
    free(c);
    return NULL;
}

/* ---------- Server loop ---------- */

int qc_http_serve(const qc_http_server_config_t *cfg) {
    if (cfg == NULL) return -1;
    signal(SIGPIPE, SIG_IGN);
    const char *bind_host = cfg->bind_host != NULL ? cfg->bind_host : "127.0.0.1";
    int family = AF_INET;
    struct in_addr v4;
    if (strcmp(bind_host, "::1") == 0 || strcmp(bind_host, "::") == 0) family = AF_INET6;

    int srv = socket(family, SOCK_STREAM, 0);
    if (srv < 0) return -1;
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    int rc;
    if (family == AF_INET) {
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)cfg->port);
        if (inet_pton(AF_INET, bind_host, &v4) == 1) addr.sin_addr = v4;
        else addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        rc = bind(srv, (struct sockaddr *)&addr, sizeof(addr));
    } else {
        struct sockaddr_in6 addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin6_family = AF_INET6;
        addr.sin6_port = htons((uint16_t)cfg->port);
        if (strcmp(bind_host, "::") == 0) addr.sin6_addr = in6addr_any;
        else addr.sin6_addr = in6addr_loopback;
        rc = bind(srv, (struct sockaddr *)&addr, sizeof(addr));
    }
    if (rc != 0 || listen(srv, 64) != 0) {
        close(srv);
        return -1;
    }
    printf("[quantcore] listening on http://%s:%d\n", bind_host, cfg->port);
    fflush(stdout);

    while (cfg->stop_flag == NULL || !(*cfg->stop_flag)) {
        if (cfg->stop_flag != NULL) {
            struct pollfd pfd;
            pfd.fd = srv;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (poll(&pfd, 1, 250) <= 0) continue;
        }
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        const int fd = accept(srv, (struct sockaddr *)&ss, &slen);
        if (fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        conn_ctx_t *c = calloc(1, sizeof(*c));
        if (c == NULL) {
            close(fd);
            continue;
        }
        c->fd = fd;
        c->cfg = cfg;
        if (ss.ss_family == AF_INET) {
            const struct sockaddr_in *a = (const struct sockaddr_in *)&ss;
            inet_ntop(AF_INET, &a->sin_addr, c->ip, sizeof(c->ip));
            c->port = ntohs(a->sin_port);
        } else if (ss.ss_family == AF_INET6) {
            const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)&ss;
            inet_ntop(AF_INET6, &a->sin6_addr, c->ip, sizeof(c->ip));
            c->port = ntohs(a->sin6_port);
        }
        pthread_t th;
        if (pthread_create(&th, NULL, handle_connection, c) != 0) {
            close(fd);
            free(c);
            continue;
        }
        pthread_detach(th);
    }
    close(srv);
    return 0;
}
