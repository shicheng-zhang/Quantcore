/* Minimal HTTP/1.1 server over POSIX sockets (replaces FastAPI/Uvicorn).
 *
 * - One detached thread per connection, 10 s socket timeout, 1 MB body limit.
 * - Route table with exact paths and "{param}" segments; params are copied
 *   into req->params in order.
 * - Static files are served from <web_dir>/static with a traversal guard and
 *   an explicit MIME table. No directory listing.
 * - Single origin JSON API, so the browser side (HTML/CSS/JS) stays unchanged
 *   in spirit: it fetches JSON and polls instead of using WebSockets.
 */
#ifndef QUANTCORE_HTTP_SERVER_H
#define QUANTCORE_HTTP_SERVER_H

#include <stddef.h>
#include <stdint.h>

#define QC_HTTP_MAX_HEADERS 64
#define QC_HTTP_MAX_PARAMS 4
#define QC_HTTP_MAX_BODY (1024 * 1024)

typedef struct {
    char method[12];
    char path[512];
    char query[1024];
    struct {
        char name[64];
        char value[1024];
    } headers[QC_HTTP_MAX_HEADERS];
    int n_headers;
    char params[QC_HTTP_MAX_PARAMS][64];
    int n_params;
    char client_ip[64];
    int client_port;
    char *body;
    size_t body_len;
} qc_http_request_t;

typedef struct {
    int status;
    char content_type[64];
    char *body;
    size_t len;
} qc_http_response_t;

typedef int (*qc_http_handler_fn)(void *ctx, const qc_http_request_t *req, qc_http_response_t *res);

typedef struct {
    const char *method;
    const char *pattern;
    qc_http_handler_fn handler;
} qc_route_t;

typedef struct {
    const char *bind_host;
    int port;
    const char *web_dir;
    const qc_route_t *routes;
    size_t n_routes;
    void *ctx;
    volatile int *stop_flag;
} qc_http_server_config_t;

/* Runs the accept loop until *stop_flag becomes non-zero or accept fails. */
int qc_http_serve(const qc_http_server_config_t *cfg);

void qc_http_res_json(qc_http_response_t *res, int status, const char *json);
void qc_http_res_text(qc_http_response_t *res, int status, const char *content_type,
                      const char *body, size_t len);
void qc_http_res_error(qc_http_response_t *res, int status, const char *detail);
/* Builds a JSON error with extra space-separated key=value pairs? Not needed:
 * callers build their own JSON via qc_http_res_json. */

const char *qc_http_header(const qc_http_request_t *req, const char *name);
int qc_http_query_get(const qc_http_request_t *req, const char *name, char *out, size_t cap);
double qc_http_query_double(const qc_http_request_t *req, const char *name, double def,
                            double min_v, double max_v);
long qc_http_query_long(const qc_http_request_t *req, const char *name, long def, long min_v,
                        long max_v);
const char *qc_http_param(const qc_http_request_t *req, int index);

/* Serves a file under root_dir. rel_path must be relative (no leading '/'). */
int qc_http_serve_static_file(const char *root_dir, const char *rel_path,
                              qc_http_response_t *res);

#endif /* QUANTCORE_HTTP_SERVER_H */
