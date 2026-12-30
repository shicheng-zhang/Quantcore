#include "quantcore/security.h"

#include <openssl/crypto.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int qc_security_is_loopback_ip(const char *ip) {
    if (ip == NULL || ip[0] == '\0') return 0;
    if (strcmp(ip, "::1") == 0 || strcmp(ip, "localhost") == 0) return 1;
    if (strncmp(ip, "127.", 4) == 0) return 1;
    if (strncasecmp(ip, "::ffff:127.", 11) == 0) return 1;
    return 0;
}

int qc_security_same_origin(const qc_http_request_t *req) {
    const char *origin = qc_http_header(req, "origin");
    if (origin == NULL || origin[0] == '\0') return 1;
    const char *sep = strstr(origin, "://");
    const char *host_start = sep != NULL ? sep + 3 : origin;
    const char *path = strchr(host_start, '/');
    const size_t host_len = path != NULL ? (size_t)(path - host_start) : strlen(host_start);
    if (host_len == 0 || (host_len == 4 && strncasecmp(host_start, "null", 4) == 0)) return 0;
    const char *host = qc_http_header(req, "host");
    if (host == NULL || host[0] == '\0') return 0;
    const size_t hlen = strlen(host);
    if (hlen != host_len) return 0;
    return strncasecmp(host, host_start, host_len) == 0;
}

int qc_security_token_equal(const char *a, const char *b) {
    if (a == NULL || b == NULL) return 0;
    const size_t la = strlen(a), lb = strlen(b);
    if (la != lb) return 0;
    return CRYPTO_memcmp(a, b, la) == 0;
}

static int has_forwarding_header(const qc_http_request_t *req) {
    static const char *names[] = {"x-forwarded-for", "forwarded", "x-real-ip"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        const char *v = qc_http_header(req, names[i]);
        if (v != NULL && v[0] != '\0') return 1;
    }
    return 0;
}

int qc_security_check_control(const qc_http_request_t *req, char *err, size_t errcap) {
    if (!qc_security_same_origin(req)) {
        if (err != NULL && errcap > 0)
            snprintf(err, errcap,
                     "Cross-origin control request blocked. Use the dashboard origin or the control token.");
        return -1;
    }
    if (qc_security_is_loopback_ip(req->client_ip) && !has_forwarding_header(req)) return 0;
    const char *expected = getenv("QUANTCORE_CONTROL_TOKEN");
    const char *provided = qc_http_header(req, "x-quantcore-token");
    if (expected != NULL && expected[0] != '\0' && qc_security_token_equal(provided, expected)) return 0;
    if (err != NULL && errcap > 0)
        snprintf(err, errcap,
                 "Control endpoints are local-only. Set QUANTCORE_CONTROL_TOKEN for remote access.");
    return -1;
}
