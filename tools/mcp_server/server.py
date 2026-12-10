"""MCP stdio server for SSF2T HD Remix test automation.

Implements the Model Context Protocol subset needed by MCP clients over
newline-delimited JSON-RPC 2.0 on stdin/stdout: ``initialize``,
``notifications/initialized``, ``ping``, ``tools/list`` and ``tools/call``.

Run standalone with::

    python -m tools.mcp_server.server
"""
from __future__ import annotations

import json
import sys
from typing import Any, IO

from .instance_manager import InstanceManager
from .mcp_tools import TOOLS, dispatch_tool

__all__ = ["McpServer", "main"]

PROTOCOL_VERSION = "2024-11-05"
SERVER_INFO = {"name": "ssf2t-hd-remix-test-rpc", "version": "1.0.0"}


class McpServer:
    """JSON-RPC 2.0 server exposing the game-control tool catalog."""

    def __init__(self, manager: Any | None = None) -> None:
        self._manager = manager if manager is not None else InstanceManager()

    # -- request handling ------------------------------------------------------

    def handle_message(self, msg: dict) -> dict | None:
        """Handle one decoded JSON-RPC message; return the response or ``None``.

        ``None`` means "no response" (notifications). Unknown methods produce a
        standard JSON-RPC ``-32601`` error response.
        """
        if not isinstance(msg, dict):
            return self._error(None, -32600, "invalid Request")
        if "id" not in msg:
            # JSON-RPC 2.0 notification: never reply. No notification here has a side effect.
            return None
        msg_id = msg.get("id")
        method = msg.get("method")
        if not isinstance(method, str):
            return self._error(msg_id, -32600, "invalid Request: missing method")

        params = msg.get("params")
        if params is None:
            params = {}
        if not isinstance(params, dict):
            return self._error(msg_id, -32602, "invalid params: expected an object")

        if method == "initialize":
            return self._result(
                msg_id,
                {
                    "protocolVersion": PROTOCOL_VERSION,
                    "capabilities": {"tools": {"listChanged": False}},
                    "serverInfo": SERVER_INFO,
                },
            )
        if method == "ping":
            return self._result(msg_id, {})
        if method == "tools/list":
            return self._result(msg_id, {"tools": TOOLS})
        if method == "tools/call":
            return self._handle_tool_call(msg_id, params)

        return self._error(msg_id, -32601, f"method not found: {method}")

    def _handle_tool_call(self, msg_id: Any, params: dict) -> dict:
        name = params.get("name")
        if not isinstance(name, str) or not name:
            return self._error(msg_id, -32602, "invalid params: tools/call requires a non-empty string 'name'")
        arguments = params.get("arguments")
        if arguments is None:
            arguments = {}
        if not isinstance(arguments, dict):
            return self._error(msg_id, -32602, "invalid params: 'arguments' must be an object")
        result = dispatch_tool(self._manager, name, arguments)
        return self._result(msg_id, result)

    @staticmethod
    def _result(msg_id: Any, result: Any) -> dict:
        return {"jsonrpc": "2.0", "id": msg_id, "result": result}

    @staticmethod
    def _error(msg_id: Any, code: int, message: str) -> dict:
        return {"jsonrpc": "2.0", "id": msg_id, "error": {"code": code, "message": message}}

    # -- stdio loop ---------------------------------------------------------------

    def run_stdio(
        self, stdin: IO[str] | IO[bytes] | None = None, stdout: IO[str] | None = None
    ) -> None:
        """Read NDJSON requests from ``stdin`` and write responses to ``stdout``.

        Blocks until the input stream is exhausted. Lines that are not valid
        UTF-8 JSON produce a ``-32700`` parse-error response. By default reads raw
        bytes from ``sys.stdin.buffer`` and decodes each line as UTF-8, so the
        console code page (ANSI on Windows) never touches the input.
        """
        inp = stdin if stdin is not None else sys.stdin.buffer
        out = stdout if stdout is not None else sys.stdout
        try:
            for line in inp:
                try:
                    if isinstance(line, bytes):
                        line = line.decode("utf-8")
                    line = line.strip()
                    if not line:
                        continue
                    msg = json.loads(line)
                except ValueError as exc:  # includes UnicodeDecodeError
                    response = self._error(None, -32700, f"parse error: {exc}")
                else:
                    response = self.handle_message(msg)
                if response is not None:
                    out.write(json.dumps(response) + "\n")
                    out.flush()
        finally:
            # Stop launched game children so they are not orphaned when this server exits.
            stop_all = getattr(self._manager, "stop_all", None)
            if callable(stop_all):
                try:
                    stop_all()
                except Exception:
                    pass


def main() -> None:
    McpServer().run_stdio()


if __name__ == "__main__":
    main()