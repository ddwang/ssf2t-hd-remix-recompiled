"""NDJSON JSON-RPC 2.0 client for talking to a running SSF2T HD Remix instance.

Standard library only. Transport is a single TCP connection per client that
carries newline-delimited JSON requests/responses. The connection is (re)established
lazily and re-opened transparently on a broken pipe / reset, so callers can treat
``RpcClient.call`` as a plain request/response.
"""
from __future__ import annotations

import json
import math
import socket
import threading
import time
from pathlib import Path
from typing import Any

__all__ = ["RpcError", "RpcClient", "discover_port_file", "DEFAULT_TIMEOUT"]

# Default per-call socket timeout in seconds; blocking RPCs pass a longer per-call timeout.
DEFAULT_TIMEOUT = 10.0


class RpcError(Exception):
    """Raised when the peer returns a JSON-RPC ``error`` object (or the wire is unusable)."""

    def __init__(self, code: int, message: str, data: Any = None) -> None:
        super().__init__(f"[{code}] {message}")
        self.code = code
        self.message = message
        self.data = data


def discover_port_file(
    path: Path | str, timeout: float = 10.0
) -> int:
    """Wait until ``path`` exists and holds a valid integer port in ``1..65535``.

    Returns the port. Raises :class:`TimeoutError` if ``timeout`` seconds elapse
    first, or :class:`ValueError` if ``timeout`` is negative or not finite.
    """
    if not (math.isfinite(timeout) and timeout >= 0):
        raise ValueError("timeout must be a finite number >= 0")
    p = Path(path)
    deadline = time.monotonic() + timeout
    while True:
        try:
            port = int(p.read_text(encoding="utf-8").strip())
        except (OSError, ValueError):
            pass
        else:
            if 1 <= port <= 65535:
                return port
        if time.monotonic() >= deadline:
            break
        time.sleep(0.05)
    raise TimeoutError(f"timed out after {timeout}s waiting for a valid port in {p}")


class RpcClient:
    """Thread-safe NDJSON JSON-RPC 2.0 client over a single TCP connection."""

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 0,
        token: str = "",
        timeout: float = DEFAULT_TIMEOUT,
    ) -> None:
        self._host = host
        self._port = int(port)
        self._token = token
        self._timeout = float(timeout)
        self._lock = threading.Lock()
        self._sock: socket.socket | None = None
        self._file: Any = None
        self._next_id = 1

    # -- public API ---------------------------------------------------------

    def call(
        self,
        method: str,
        params: dict | list | None = None,
        timeout: float | None = None,
    ) -> Any:
        """Invoke ``method`` and return the ``result`` field of the response.

        Raises :class:`RpcError` when the server returns an ``error`` object.
        """
        eff_timeout = self._timeout if timeout is None else float(timeout)
        with self._lock:
            # Allocate the request id under the lock so concurrent callers can never
            # emit duplicate ids, then serialize + send while still holding it.
            request_id = self._next_id
            self._next_id += 1
            payload: dict[str, Any] = {"jsonrpc": "2.0", "id": request_id, "method": method}
            if params is not None:
                payload["params"] = params
            if self._token:
                payload["token"] = self._token
            data = (json.dumps(payload) + "\n").encode("utf-8")
            return self._send(data, request_id, eff_timeout)

    def close(self) -> None:
        """Close the underlying connection (idempotent)."""
        with self._lock:
            self._close_socket()

    # -- internals ----------------------------------------------------------

    def _send(self, data: bytes, request_id: int, timeout: float) -> Any:
        for attempt in range(2):
            try:
                if self._sock is None or self._file is None:
                    self._connect(timeout)
                else:
                    self._sock.settimeout(timeout)
                self._file.write(data)
                self._file.flush()
                break
            except socket.timeout:
                # A connect/write timeout means we never got a response; surface it.
                self._close_socket()
                raise
            except OSError as exc:  # broken pipe, reset, connect refused, ...
                self._close_socket()
                if attempt == 0:
                    continue
                raise RpcError(-32000, f"transport failure: {exc}") from exc

        # Write succeeded: read exactly one response line. Do not retry here,
        # because the request may already have been processed server-side.
        try:
            line = self._file.readline()
        except socket.timeout:
            self._close_socket()
            raise TimeoutError(f"no response within {timeout}s") from None
        except OSError as exc:
            self._close_socket()
            raise RpcError(-32000, f"read failed: {exc}") from exc
        if not line:
            self._close_socket()
            raise RpcError(-32000, "connection closed by peer before a response")
        if not line.endswith(b"\n"):
            self._close_socket()
            raise RpcError(-32000, "connection closed by peer mid-response (truncated line)")
        return self._parse(line, request_id)

    def _connect(self, timeout: float) -> None:
        self._close_socket()
        sock = socket.create_connection((self._host, self._port), timeout=timeout)
        sock.settimeout(timeout)
        self._sock = sock
        self._file = sock.makefile("rwb")

    def _close_socket(self) -> None:
        for obj in (self._file, self._sock):
            if obj is not None:
                try:
                    obj.close()
                except OSError:
                    pass
        self._file = None
        self._sock = None

    def _parse(self, line: bytes, request_id: int) -> Any:
        # A malformed or mismatched response leaves the stream in an unknown state,
        # so those paths drop the connection and the next call opens a fresh one.
        try:
            resp = json.loads(line.decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as exc:
            self._close_socket()
            raise RpcError(-32700, f"invalid JSON response: {exc}") from exc
        if not isinstance(resp, dict):
            self._close_socket()
            raise RpcError(-32603, "malformed JSON-RPC response (not an object)")
        err = resp.get("error")
        resp_id = resp.get("id")
        # A server that cannot read the request id replies with "id": null, so only
        # treat a null id as a mismatch when the response is not an error.
        if resp_id != request_id and not (resp_id is None and err is not None):
            self._close_socket()
            raise RpcError(-32603, f"response id {resp_id!r} does not match request id {request_id!r}")
        if err is not None:
            if isinstance(err, dict):
                try:
                    code = int(err.get("code", -32603))
                except (TypeError, ValueError):
                    code = -32603
                raise RpcError(code, str(err.get("message", "error")), err.get("data"))
            raise RpcError(-32603, str(err))
        if "result" in resp:
            return resp["result"]
        raise RpcError(-32603, "response contains neither 'result' nor 'error'")