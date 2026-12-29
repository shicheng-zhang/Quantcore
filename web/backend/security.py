"""Small, explicit guard for endpoints that mutate trading or process state.

The dashboard is intended to run locally.  Remote control is opt-in through a
dedicated token, rather than accidentally exposing broker and process controls
when Uvicorn is bound to a public interface.
"""
import hmac
import os
from urllib.parse import urlsplit

from fastapi import Header, HTTPException, Request

_LOOPBACK_HOSTS = {"127.0.0.1", "::1", "localhost"}
_PROXY_HEADERS = ("x-forwarded-for", "forwarded", "x-real-ip")


def _headers(request) -> dict:
    return getattr(request, "headers", None) or {}


def _is_loopback(request) -> bool:
    """Loopback trust is disabled when a forwarding header is present.

    Behind a local reverse proxy every request appears to come from loopback,
    so the control token must be used whenever the request was forwarded.
    """
    headers = _headers(request)
    for name in _PROXY_HEADERS:
        try:
            if headers.get(name):
                return False
        except AttributeError:
            continue
    host = request.client.host if request.client else ""
    return host in _LOOPBACK_HOSTS


def _same_origin(request) -> bool:
    """Reject cross-site browser requests: a present Origin must match Host.

    Browsers send Origin on cross-origin POSTs (including form posts). A
    mismatch means another site is trying to drive the local control plane.
    """
    headers = _headers(request)
    try:
        origin = headers.get("origin")
    except AttributeError:
        return True
    if not origin:
        return True
    origin_host = urlsplit(origin).netloc
    if not origin_host or origin_host == "null":
        return False
    try:
        host = headers.get("host")
    except AttributeError:
        host = None
    return bool(host) and origin_host == host


def require_control_access(
    request: Request,
    x_quantcore_token: str | None = Header(default=None),
) -> None:
    """Allow same-origin loopback clients, or a caller with the control token."""
    if not _same_origin(request):
        raise HTTPException(
            status_code=403,
            detail="Cross-origin control request blocked. Use the dashboard origin or the control token.",
        )

    if _is_loopback(request):
        return

    expected = os.getenv("QUANTCORE_CONTROL_TOKEN")
    if expected and x_quantcore_token and hmac.compare_digest(x_quantcore_token, expected):
        return

    raise HTTPException(
        status_code=403,
        detail="Control endpoints are local-only. Set QUANTCORE_CONTROL_TOKEN for remote access.",
    )
