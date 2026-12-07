"""End-to-end smoke scenario for the SSF2T HD Remix Test RPC + MCP stack.

Exercises the full automation path a real agent would take:

    launch -> ping -> get_build_info -> set_cvar("ssf2t_show_move_overlay", "true")
           -> send_macro(side=0, macro="qcf", button="HP")
           -> wait for move_label "Hadoken" (via ``step_frames`` in mock mode,
              via a blocking ``wait_until`` against the real game)
           -> get_events (assert a ``move_started`` event for "Hadoken")
           -> capture_frame (save PNG to ``<out_dir>/hadoken.png``)
           -> save_snapshot / load_snapshot
           -> clean ``stop_all()``

Two ways to run it::

    # Against the built-in Python mock RPC server (no game build needed):
    python -m tools.mcp_server.scenarios.move_overlay_smoke --mock

    # Against a real binary built with SSF2T_ENABLE_TEST_RPC=ON:
    python -m tools.mcp_server.scenarios.move_overlay_smoke --executable build/ssf2t_hd_remix.exe

In mock mode, this script launches itself with ``--mock-server`` to run a
minimal loopback NDJSON server implementing the scenario's RPC surface so the
scenario and InstanceManager/RpcClient stack can be verified without a game
install.

Exit codes: 0 on success, 1 on scenario failure, 2 on usage/argument errors.
"""
from __future__ import annotations

import argparse
import base64
import json
import os
import socket
import sys
import threading
import time
import traceback
import zlib
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.mcp_server.instance_manager import InstanceManager, LaunchConfig  # noqa: E402
from tools.mcp_server.visual_diff import _PNG_SIGNATURE, encode_png_rgba  # noqa: E402

__all__ = ["main"]

_SMOKE_TAG = "[move-overlay-smoke]"
_MOVE_LABEL = "Hadoken"
_SNAPSHOT_NAME = "smoke_baseline"
_CVAR_NAME = "ssf2t_show_move_overlay"
_REAL_WAIT_MS = 15_000
_MOCK_WAIT_MS = 2_000
_MOCK_STEP_BUDGET = 120
_STARTUP_TIMEOUT_MOCK = 10.0
_STARTUP_TIMEOUT_REAL = 30.0


class ScenarioError(RuntimeError):
    """Raised when an end-to-end smoke assertion fails."""


def _log(message: str) -> None:
    print(f"{_SMOKE_TAG} {message}", flush=True)


def _expect(condition: bool, message: str) -> None:
    if not condition:
        raise ScenarioError(message)


# ===========================================================================
# Scenario driver
# ===========================================================================


def _launch(manager: InstanceManager, args: argparse.Namespace) -> Any:
    if args.mock:
        config = LaunchConfig(
            executable=sys.executable,
            extra_args=[str(Path(__file__).resolve()), "--mock-server"],
            token="smoke-mock-token",
            startup_timeout=_STARTUP_TIMEOUT_MOCK,
        )
    else:
        config = LaunchConfig(
            executable=str(Path(args.executable).resolve()),
            cwd=ROOT,
            startup_timeout=_STARTUP_TIMEOUT_REAL,
        )
    return manager.launch("smoke", config)


def _advance_mock(client: Any) -> str:
    """Mock mode: step the full budget in one call; the mock keeps the move label once it appears."""
    result = client.call("step_frames", {"count": _MOCK_STEP_BUDGET}, timeout=5.0)
    fighters = result.get("state", {}).get("fighters", [])
    return fighters[0].get("move_label", "") if fighters else ""


def run_scenario(args: argparse.Namespace) -> None:
    out_dir: Path = args.out_dir
    out_dir.mkdir(parents=True, exist_ok=True)
    mode = "mock" if args.mock else f"executable={args.executable}"
    _log(f"starting smoke scenario (mode={mode}, out_dir={out_dir})")

    manager = InstanceManager(work_dir=out_dir / "instances")
    try:
        instance = _launch(manager, args)
        client = instance.client
        _expect(client is not None, "instance launched without an RPC client")
        _log(f"launched instance pid={instance.process.pid if instance.process else '?'} port={instance.port}")

        # -- 1. ping ------------------------------------------------------------
        result = client.call("ping", timeout=5.0)
        _expect(isinstance(result, dict) and result.get("pong") is True,
                f"ping did not return {{'pong': true}} (got {result!r})")
        _log("ping ok")

        # -- 2. get_build_info --------------------------------------------------
        info = client.call("get_build_info", timeout=5.0)
        _expect(isinstance(info, dict) and info.get("product"),
                f"get_build_info returned no product field (got {info!r})")
        _log("build info: product=%r version=%r config=%r guest=%r"
             % (info.get("product"), info.get("version"), info.get("build_config"), info.get("guest")))

        # -- 3. set_cvar("ssf2t_show_move_overlay", "true") ---------------------
        result = client.call("set_cvar", {"name": _CVAR_NAME, "value": "true"}, timeout=5.0)
        _expect(isinstance(result, dict) and result.get("name") == _CVAR_NAME
                and result.get("value") == "true",
                f"set_cvar did not echo name/value (got {result!r})")
        current = client.call("get_cvar", {"name": _CVAR_NAME}, timeout=5.0)
        _expect(isinstance(current, dict) and current.get("value") == "true",
                f"get_cvar did not report 'true' after set_cvar (got {current!r})")
        state = client.call("get_state", timeout=5.0)
        overlay_on = bool(state.get("overlays", {}).get("move_overlay_enabled"))
        _expect(overlay_on,
                "game state does not report overlays.move_overlay_enabled=true after "
                f"setting {_CVAR_NAME} (the cvar is not wired to the overlay)")
        _log("move overlay cvar set and visible in game state")

        # -- 4. send_macro(qcf + HP on side 0) ---------------------------------
        if args.mock:
            client.call("pause", timeout=5.0)
        result = client.call(
            "send_macro",
            {"side": 0, "macro": "qcf", "button": "HP", "replace": True},
            timeout=5.0,
        )
        queued = result.get("queued_frames", 0) if isinstance(result, dict) else 0
        _expect(isinstance(queued, int) and queued > 0,
                f"send_macro queued no frames (got {result!r})")
        _log(f"qcf+HP macro queued ({queued} frames)")

        # -- 5. wait for the Hadoken move label ---------------------------------
        if args.mock:
            label = _advance_mock(client)
            _expect(label == _MOVE_LABEL,
                    f"mock never produced move_label {_MOVE_LABEL!r} within "
                    f"{_MOCK_STEP_BUDGET} stepped frames (last label {label!r})")
        wait_ms = _MOCK_WAIT_MS if args.mock else _REAL_WAIT_MS
        waited = client.call(
            "wait_until",
            {"move_label": _MOVE_LABEL, "side": 0, "timeout_ms": wait_ms},
            timeout=wait_ms / 1000.0 + 5.0,
        )
        _expect(isinstance(waited, dict) and waited.get("matched") is True,
                f"wait_until did not confirm {_MOVE_LABEL!r} within {wait_ms} ms (got {waited!r})")
        _log(f"move label {_MOVE_LABEL!r} observed")

        # -- 6. get_events confirms move_started --------------------------------
        events = client.call("get_events", {"since_seq": 0}, timeout=5.0)
        _expect(isinstance(events, dict) and isinstance(events.get("events"), list),
                f"get_events returned a malformed result (got {events!r})")
        started = [
            event for event in events["events"]
            if event.get("type") == "move_started"
            and event.get("side") == 0
            and event.get("detail") == _MOVE_LABEL
        ]
        _expect(bool(started),
                f"no move_started event for {_MOVE_LABEL!r} on side 0 in "
                f"{len(events['events'])} event(s): {events['events']!r}")
        _log(f"event bus confirmed move_started (latest_seq={events.get('latest_seq')})")

        # -- 7. capture_frame -> out_dir/hadoken.png -----------------------------
        frame = client.call("capture_frame", timeout=10.0)
        _expect(isinstance(frame, dict) and frame.get("png_base64"),
                f"capture_frame returned no png_base64 (got keys {list(frame) if isinstance(frame, dict) else frame!r})")
        png = base64.b64decode(frame["png_base64"])
        _expect(png.startswith(_PNG_SIGNATURE), "capture_frame payload is not a PNG (bad magic)")
        shot = out_dir / "hadoken.png"
        shot.write_bytes(png)
        _expect(shot.stat().st_size > 0, "written hadoken.png is empty")
        _log(f"captured frame {frame.get('width')}x{frame.get('height')} -> {shot}")

        # -- 8. save_snapshot / load_snapshot ------------------------------------
        saved = client.call("save_snapshot", {"name": _SNAPSHOT_NAME}, timeout=10.0)
        _expect(isinstance(saved, dict) and saved.get("name") == _SNAPSHOT_NAME,
                f"save_snapshot did not store {_SNAPSHOT_NAME!r} (got {saved!r})")
        loaded = client.call("load_snapshot", {"name": _SNAPSHOT_NAME}, timeout=10.0)
        _expect(isinstance(loaded, dict) and loaded.get("loaded") is True,
                f"load_snapshot did not restore {_SNAPSHOT_NAME!r} (got {loaded!r})")
        _expect(loaded.get("checksum") == saved.get("checksum"),
                f"snapshot checksum changed across save/load ({saved.get('checksum')} -> {loaded.get('checksum')})")
        _log(f"snapshot {_SNAPSHOT_NAME!r} round-tripped (checksum={saved.get('checksum')})")

        # -- 9. clean shutdown -----------------------------------------------------
        manager.stop_all()
        deadline = time.monotonic() + 5.0
        while instance.is_running() and time.monotonic() < deadline:
            time.sleep(0.1)
        _expect(not instance.is_running(), "game/mock process did not exit after stop_all()")
        _log("stop_all() confirmed: process exited")
    except Exception:
        try:
            manager.stop_all()
        except Exception:
            pass
        raise


# ===========================================================================
# Minimal scenario mock RPC server (--mock-server)
# ===========================================================================
# Implements only the RPC subset exercised by run_scenario() + request_quit.
# Full C++ <-> Python wire parity is tested by tests/test_cross_language.py.


class _MockRpcError(Exception):
    def __init__(self, code: int, message: str) -> None:
        super().__init__(message)
        self.code = code


class _MockServer:
    """Minimal loopback NDJSON JSON-RPC mock for move_overlay_smoke --mock."""

    def __init__(self, token: str = "") -> None:
        self._lock = threading.RLock()
        self._cv = threading.Condition(self._lock)
        self._stop = threading.Event()
        self._quit = threading.Event()
        self._token = token
        self._start = time.monotonic()
        self._frame = 0
        self._paused = False
        self._screen = "fight_active"
        self._cvars = {"ssf2t_show_move_overlay": "false"}
        self._overlays = {"move_overlay_enabled": False}
        self._fighters = [
            {"character_id": 0, "character_name": "Ryu", "move_label": "", "facing_right": True},
            {"character_id": 4, "character_name": "Ken", "move_label": "", "facing_right": False},
        ]
        self._events: list[dict] = []
        self._next_seq = 1
        self._pending_frames = [0, 0]
        self._pending_label: list[str | None] = [None, None]
        self._snapshots: dict[str, tuple[bytes, int]] = {}

    def _state_snapshot(self) -> dict:
        return {
            "guest": "base013",
            "screen": self._screen,
            "frame": self._frame,
            "paused": self._paused,
            "fight_active": True,
            "fighters": [dict(f) for f in self._fighters],
            "overlays": dict(self._overlays),
        }

    def _step_one_frame(self) -> None:
        self._frame += 1
        for side in (0, 1):
            if self._pending_frames[side] > 0:
                self._pending_frames[side] -= 1
                if self._pending_frames[side] == 0 and self._pending_label[side]:
                    prev = self._fighters[side]["move_label"]
                    label = self._pending_label[side]
                    self._pending_label[side] = None
                    self._fighters[side]["move_label"] = label
                    if label != prev:
                        self._events.append({
                            "seq": self._next_seq,
                            "frame": self._frame,
                            "type": "move_started",
                            "side": side,
                            "detail": label,
                            "previous": prev,
                        })
                        self._next_seq += 1
        self._cv.notify_all()

    def _handle(self, method: str, params: dict) -> dict:
        if method == "ping":
            return {"pong": True, "protocol_version": 1}
        if method == "get_build_info":
            return {
                "product": "Super Street Fighter II Turbo HD Remix",
                "version": "mock-1.0.0",
                "build_config": "test-rpc-mock",
                "guest": "base013",
                "pid": os.getpid(),
                "uptime_ms": int((time.monotonic() - self._start) * 1000),
            }
        if method == "get_state":
            return self._state_snapshot()
        if method == "pause":
            self._paused = True
            return {"paused": True}
        if method == "step_frames":
            count = int(params.get("count", 1))
            for _ in range(max(1, count)):
                self._step_one_frame()
            return {"stepped": count, "state": self._state_snapshot()}
        if method == "set_cvar":
            name, value = str(params["name"]), str(params["value"])
            self._cvars[name] = value
            if name == _CVAR_NAME:
                self._overlays["move_overlay_enabled"] = value.lower() in ("true", "1", "yes", "on")
            return {"name": name, "value": value}
        if method == "get_cvar":
            name = str(params["name"])
            if name not in self._cvars:
                raise _MockRpcError(-32003, f"unknown cvar: {name}")
            return {"name": name, "value": self._cvars[name]}
        if method == "send_macro":
            side = int(params.get("side", 0))
            macro = str(params.get("macro", "")).lower()
            step_frames = max(1, int(params.get("step_frames", 2)))
            queued = step_frames * 4
            self._pending_frames[side] = queued
            self._pending_label[side] = _MOVE_LABEL if macro == "qcf" else macro
            return {"queued_frames": queued, "pending_frames": queued}
        if method == "wait_until":
            side = int(params.get("side", 0))
            target_label = params.get("move_label")
            timeout_ms = int(params.get("timeout_ms", 2000))
            deadline = time.monotonic() + timeout_ms / 1000.0
            while target_label is not None and self._fighters[side]["move_label"] != target_label:
                remaining = deadline - time.monotonic()
                if remaining <= 0 or self._stop.is_set() or self._quit.is_set():
                    return {"matched": False, "state": self._state_snapshot()}
                self._cv.wait(timeout=min(remaining, 0.05))
            return {"matched": True, "state": self._state_snapshot()}
        if method == "get_events":
            since_seq = int(params.get("since_seq", 0))
            events = [e for e in self._events if e["seq"] > since_seq]
            return {"latest_seq": self._next_seq - 1, "events": events}
        if method == "capture_frame":
            width, height = 64, 48
            rgba = bytes([24, 96, 180, 255]) * (width * height)
            png = encode_png_rgba(width, height, rgba)
            return {
                "width": width,
                "height": height,
                "bytes": len(png),
                "png_base64": base64.b64encode(png).decode("ascii"),
            }
        if method == "save_snapshot":
            name = str(params["name"])
            blob = json.dumps(self._state_snapshot(), sort_keys=True).encode("utf-8")
            checksum = zlib.crc32(blob) & 0xFFFFFFFF
            self._snapshots[name] = (blob, checksum)
            return {"name": name, "guest": "base013", "checksum": checksum, "bytes": len(blob)}
        if method == "load_snapshot":
            name = str(params["name"])
            if name not in self._snapshots:
                raise _MockRpcError(-32003, f"snapshot not available: {name}")
            blob, checksum = self._snapshots[name]
            restored = json.loads(blob.decode("utf-8"))
            self._fighters = restored["fighters"]
            self._overlays = restored["overlays"]
            return {"loaded": True, "checksum": checksum}
        if method == "request_quit":
            self._quit.set()
            self._cv.notify_all()
            return {"quitting": True}
        raise _MockRpcError(-32601, f"unknown method: {method}")

    def handle_line(self, raw: bytes) -> bytes | None:
        try:
            request = json.loads(raw.decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as exc:
            return self._error_response(None, -32700, f"parse error: {exc}")
        if not isinstance(request, dict) or not isinstance(request.get("method"), str):
            return self._error_response(request.get("id") if isinstance(request, dict) else None, -32600, "invalid Request")
        request_id = request.get("id")
        if self._token and request.get("token") != self._token:
            return self._error_response(request_id, -32001, "unauthorized")
        params = request.get("params") or {}
        if not isinstance(params, dict):
            return self._error_response(request_id, -32602, "params must be an object")
        try:
            with self._lock:
                result = self._handle(request["method"], params)
        except _MockRpcError as exc:
            return self._error_response(request_id, exc.code, str(exc))
        except Exception as exc:
            return self._error_response(request_id, -32603, f"internal mock error: {exc}")
        if request_id is None:
            return None
        return (json.dumps({"jsonrpc": "2.0", "id": request_id, "result": result}) + "\n").encode("utf-8")

    @staticmethod
    def _error_response(request_id: Any, code: int, message: str) -> bytes:
        return (json.dumps({"jsonrpc": "2.0", "id": request_id, "error": {"code": code, "message": message}}) + "\n").encode("utf-8")

    def serve(self, port_file: str | None) -> None:
        server_socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server_socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server_socket.bind(("127.0.0.1", 0))
        server_socket.listen(4)
        server_socket.settimeout(0.2)
        port = server_socket.getsockname()[1]
        if port_file:
            path = Path(port_file)
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"{port}\n", encoding="utf-8")
        try:
            while not self._quit.is_set() and not self._stop.is_set():
                try:
                    conn, _ = server_socket.accept()
                except socket.timeout:
                    continue
                except OSError:
                    break
                with conn:
                    self._serve_connection(conn)
        finally:
            self._stop.set()
            server_socket.close()

    def _serve_connection(self, conn: socket.socket) -> None:
        conn.settimeout(0.5)
        buffer = b""
        while not self._quit.is_set() and not self._stop.is_set():
            try:
                chunk = conn.recv(65536)
            except socket.timeout:
                continue
            except OSError:
                break
            if not chunk:
                break
            buffer += chunk
            while b"\n" in buffer:
                line, buffer = buffer.split(b"\n", 1)
                if not line.strip():
                    continue
                response = self.handle_line(line)
                if response is not None:
                    try:
                        conn.sendall(response)
                    except OSError:
                        return


def _run_mock_server(argv: list[str]) -> int:
    port_file = ""
    token = ""
    for arg in argv:
        if arg.startswith("--test_rpc_port_file="):
            port_file = arg.split("=", 1)[1]
        elif arg.startswith("--test_rpc_token="):
            token = arg.split("=", 1)[1]
    _MockServer(token=token).serve(port_file or None)
    return 0


# ===========================================================================
# CLI
# ===========================================================================


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m tools.mcp_server.scenarios.move_overlay_smoke",
        description="End-to-end move-overlay smoke scenario for the SSF2T HD Remix Test RPC stack.",
    )
    parser.add_argument("--executable", default=None,
                        help="Path to a game binary built with SSF2T_ENABLE_TEST_RPC=ON "
                             "(required unless --mock is given).")
    parser.add_argument("--out-dir", default=str(ROOT / "build" / "move_overlay_smoke"),
                        help="Directory for hadoken.png and instance data "
                             "(default: <repo>/build/move_overlay_smoke).")
    parser.add_argument("--mock", action="store_true",
                        help="Run against the built-in Python mock RPC server instead of a real binary.")
    return parser


def main(argv: list[str] | None = None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    if "--mock-server" in argv:
        return _run_mock_server([a for a in argv if a != "--mock-server"])

    parser = build_parser()
    args = parser.parse_args(argv)

    if args.mock and args.executable:
        parser.error("--mock and --executable are mutually exclusive")
    if not args.mock and not args.executable:
        parser.error("--executable is required unless --mock is given")
    if not args.mock:
        executable = Path(args.executable)
        if not executable.is_file():
            parser.error(f"executable not found: {executable}")

    args.out_dir = Path(args.out_dir)
    try:
        run_scenario(args)
    except ScenarioError as exc:
        print(f"{_SMOKE_TAG} FAILED: {exc}", file=sys.stderr)
        return 1
    except Exception as exc:  # noqa: BLE001
        print(f"{_SMOKE_TAG} UNEXPECTED ERROR: {type(exc).__name__}: {exc}", file=sys.stderr)
        traceback.print_exc()
        return 1
    print(f"{_SMOKE_TAG} SMOKE PASSED (artifacts in {args.out_dir})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
