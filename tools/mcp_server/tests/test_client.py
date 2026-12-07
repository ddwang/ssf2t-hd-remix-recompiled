"""Authoritative conformance tests for tools/mcp_server/rpc_client.py and instance_manager.py (W3-client).
Workers must NOT weaken or delete assertions in this file.
"""

from __future__ import annotations

import json
import socket
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.mcp_server.rpc_client import RpcClient, RpcError, discover_port_file  # noqa: E402
from tools.mcp_server.instance_manager import InstanceManager, LaunchConfig  # noqa: E402


class FakeNdjsonServer:
    def __init__(self, expected_token: str = "") -> None:
        self.expected_token = expected_token
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(4)
        self.sock.settimeout(0.1)
        self.port = self.sock.getsockname()[1]
        self._stop = threading.Event()
        self.calls: list[dict] = []
        self._thread = threading.Thread(target=self._run, daemon=True)
        self._thread.start()

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                conn.settimeout(0.2)
                buf = b""
                while not self._stop.is_set():
                    try:
                        chunk = conn.recv(4096)
                    except socket.timeout:
                        continue
                    except OSError:
                        break
                    if not chunk:
                        break
                    buf += chunk
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        if not line.strip():
                            continue
                        req = json.loads(line.decode("utf-8"))
                        self.calls.append(req)
                        req_id = req.get("id")
                        if self.expected_token and req.get("token") != self.expected_token:
                            resp = {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32001, "message": "unauthorized"}}
                        elif req.get("method") == "ping":
                            resp = {"jsonrpc": "2.0", "id": req_id, "result": {"pong": True}}
                        elif req.get("method") == "echo":
                            resp = {"jsonrpc": "2.0", "id": req_id, "result": req.get("params", {})}
                        elif req.get("method") == "fail_me":
                            resp = {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32602, "message": "bad params"}}
                        else:
                            resp = {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": "not found"}}
                        conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))

    def close(self) -> None:
        self._stop.set()
        try:
            self.sock.close()
        except OSError:
            pass
        self._thread.join(timeout=2.0)


FAKE_GAME_SCRIPT = r'''
import json, socket, sys, threading, time
from pathlib import Path

port_file = None
token = ""
log_file = None
for arg in sys.argv[1:]:
    if arg.startswith("--test_rpc_port_file=") or arg.startswith("--test-rpc-port-file="):
        port_file = Path(arg.split("=", 1)[1])
    elif arg.startswith("--test_rpc_token=") or arg.startswith("--test-rpc-token="):
        token = arg.split("=", 1)[1]
    elif arg.startswith("--log_file="):
        log_file = Path(arg.split("=", 1)[1])

if log_file:
    log_file.parent.mkdir(parents=True, exist_ok=True)
    log_file.write_text("boot line 1\nboot line 2\nboot line 3\n", encoding="utf-8")

s = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
s.bind(("127.0.0.1", 0))
s.listen(4)
s.settimeout(0.1)
port = s.getsockname()[1]
if port_file:
    port_file.parent.mkdir(parents=True, exist_ok=True)
    port_file.write_text(f"{port}\n", encoding="utf-8")

stop = False
while not stop:
    try:
        conn, _ = s.accept()
    except socket.timeout:
        continue
    with conn:
        buf = b""
        while not stop:
            chunk = conn.recv(4096)
            if not chunk:
                break
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                if not line.strip():
                    continue
                req = json.loads(line.decode("utf-8"))
                req_id = req.get("id")
                m = req.get("method")
                if token and req.get("token") != token:
                    resp = {"jsonrpc": "2.0", "id": req_id, "error": {"code": -32001, "message": "unauthorized"}}
                elif m == "ping":
                    resp = {"jsonrpc": "2.0", "id": req_id, "result": {"pong": True}}
                elif m == "request_quit":
                    resp = {"jsonrpc": "2.0", "id": req_id, "result": {"quitting": True}}
                    stop = True
                else:
                    resp = {"jsonrpc": "2.0", "id": req_id, "result": {"method": m}}
                conn.sendall((json.dumps(resp) + "\n").encode("utf-8"))
s.close()
'''


class TestRpcClient(unittest.TestCase):
    def test_call_auth_and_error(self) -> None:
        srv = FakeNdjsonServer(expected_token="tok123")
        try:
            client = RpcClient("127.0.0.1", srv.port, token="tok123", timeout=2.0)
            self.assertEqual(client.call("ping"), {"pong": True})
            self.assertEqual(client.call("echo", {"x": 42}), {"x": 42})
            with self.assertRaises(RpcError) as ctx:
                client.call("fail_me")
            self.assertEqual(ctx.exception.code, -32602)
            client.close()

            bad = RpcClient("127.0.0.1", srv.port, token="wrong", timeout=2.0)
            with self.assertRaises(RpcError) as ctx2:
                bad.call("ping")
            self.assertEqual(ctx2.exception.code, -32001)
            bad.close()
        finally:
            srv.close()

    def test_discover_port_file_waits(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            pf = Path(tmp) / "port.txt"

            def writer() -> None:
                time.sleep(0.15)
                pf.write_text("54321\n", encoding="utf-8")

            t = threading.Thread(target=writer, daemon=True)
            t.start()
            port = discover_port_file(pf, timeout=2.0)
            self.assertEqual(port, 54321)
            t.join(timeout=1.0)


class TestInstanceManager(unittest.TestCase):
    def test_launch_two_instances_call_logs_and_stop(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            fake_script = Path(tmp) / "fake_game.py"
            fake_script.write_text(FAKE_GAME_SCRIPT, encoding="utf-8")

            mgr = InstanceManager(work_dir=Path(tmp) / "instances")
            try:
                cfg1 = LaunchConfig(
                    executable=sys.executable,
                    extra_args=[str(fake_script)],
                    token="secret-a",
                    skip_launcher=True,
                    startup_timeout=5.0,
                )
                cfg2 = LaunchConfig(
                    executable=sys.executable,
                    extra_args=[str(fake_script)],
                    token="secret-b",
                    skip_launcher=True,
                    startup_timeout=5.0,
                )
                inst1 = mgr.launch("host", cfg1)
                inst2 = mgr.launch("joiner", cfg2)

                self.assertNotEqual(inst1.port, inst2.port)
                self.assertEqual(mgr.call("host", "ping"), {"pong": True})
                self.assertEqual(mgr.call("joiner", "ping"), {"pong": True})

                listed = mgr.list_instances()
                names = sorted(item["name"] for item in listed)
                self.assertEqual(names, ["host", "joiner"])
                self.assertTrue(all(item["running"] for item in listed))

                tail = mgr.tail_logs("host", max_lines=2)
                self.assertEqual(tail, ["boot line 2", "boot line 3"])

                mgr.stop("host")
                self.assertFalse(mgr.get("host").is_running())
                mgr.stop_all()
                self.assertFalse(mgr.get("joiner").is_running())
            finally:
                mgr.stop_all()


if __name__ == "__main__":
    unittest.main()
