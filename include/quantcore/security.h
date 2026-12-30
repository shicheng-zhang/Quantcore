/* Control endpoint guard (port of web/backend/security.py).
 *
 * Same-origin check applies to every control request. Loopback clients are
 * trusted only when no forwarding header is present (X-Forwarded-For,
 * Forwarded, X-Real-IP), because behind a local reverse proxy every request
 * appears to come from loopback. Remote control requires the env token
 * QUANTCORE_CONTROL_TOKEN, matched in constant time.
 */
#ifndef QUANTCORE_SECURITY_H
#define QUANTCORE_SECURITY_H

#include "http_server.h"

/* Returns 1 if ip is loopback (127.0.0.0/8, ::1, ::ffff:127.*). */
int qc_security_is_loopback_ip(const char *ip);

/* Returns 1 when Origin is absent or its host matches Host. */
int qc_security_same_origin(const qc_http_request_t *req);

/* Constant-time string compare (equal length only). */
int qc_security_token_equal(const char *a, const char *b);

/* Returns 0 when the request may use a control endpoint; on refusal returns
 * -1 and writes a message into err. */
int qc_security_check_control(const qc_http_request_t *req, char *err, size_t errcap);

#endif /* QUANTCORE_SECURITY_H */
