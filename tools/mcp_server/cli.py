"""Command-line client for talking directly to a running game's RPC server.

Usage::

    python -m tools.mcp_server.cli --port <port> [--token <tok>] <method> [--params '<json>']

Examples::

    python -m tools.mcp_server.cli --port 51234 get_state
    python -m tools.mcp_server.cli --port 51234 --token secret wait_until --params '{"screen": "fight_active", "timeout_ms": 5000}'
"""
from __future__ import annotations

import argparse
import json
import sys
from typing import Sequence

try:  # package import (python -m tools.mcp_server.cli)
    from .rpc_client import RpcClient, RpcError
except ImportError:  # direct script execution
    from rpc_client import RpcClient, RpcError  # type: ignore[no-redef]


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m tools.mcp_server.cli",
        description="Invoke one JSON-RPC method on a running SSF2T HD Remix test RPC server.",
    )
    parser.add_argument("--host", default="127.0.0.1", help="Server host (default: 127.0.0.1).")
    parser.add_argument("--port", type=int, required=True, help="Server TCP port.")
    parser.add_argument("--token", default="", help="Auth token, if the server requires one.")
    parser.add_argument("--timeout", type=float, default=10.0, help="Per-call timeout in seconds (default: 10).")
    parser.add_argument("method", help="RPC method name, e.g. get_state or capture_frame.")
    parser.add_argument(
        "--params",
        default=None,
        help="Optional JSON object passed as the method params, e.g. '{\"count\": 6}'.",
    )
    return parser


def main(argv: Sequence[str] | None = None) -> int:
    args = build_parser().parse_args(argv)

    params = None
    if args.params is not None:
        try:
            params = json.loads(args.params)
        except ValueError as exc:
            print(f"error: --params is not valid JSON: {exc}", file=sys.stderr)
            return 2

    client = RpcClient(args.host, args.port, token=args.token, timeout=args.timeout)
    try:
        result = client.call(args.method, params)
    except RpcError as exc:
        print(
            json.dumps({"error": {"code": exc.code, "message": exc.message, "data": exc.data}}, indent=2),
            file=sys.stderr,
        )
        return 1
    except (OSError, TimeoutError) as exc:
        print(f"error: {type(exc).__name__}: {exc}", file=sys.stderr)
        return 1
    finally:
        client.close()

    print(json.dumps(result, indent=2, default=str))
    return 0


if __name__ == "__main__":
    sys.exit(main())