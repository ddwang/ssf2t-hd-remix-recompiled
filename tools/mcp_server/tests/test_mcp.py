"""Authoritative conformance tests for tools/mcp_server/{visual_diff,mcp_tools,server,cli}.py (W3-mcp).
Workers must NOT weaken or delete assertions in this file.
"""

from __future__ import annotations

import base64
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.mcp_server.visual_diff import compare_png_bytes, decode_png_rgba, encode_png_rgba  # noqa: E402
from tools.mcp_server.server import McpServer  # noqa: E402


def make_solid_png(width: int, height: int, rgba: tuple[int, int, int, int]) -> bytes:
    return encode_png_rgba(width, height, bytes(rgba) * (width * height))


class FakeInstanceManager:
    def __init__(self) -> None:
        self.calls: list[tuple[str, str, Any]] = []
        self.png_bytes = make_solid_png(4, 4, (10, 20, 30, 255))
        self.launched: list[str] = []

    def launch(self, name: str, config: Any) -> Any:
        self.launched.append(name)

        class _Inst:
            port = 12345
            process = type("P", (), {"pid": 999})()
            log_file = Path("fake.log")

        return _Inst()

    def stop(self, name: str = "default", timeout: float = 3.0) -> None:
        self.calls.append((name, "__stop__", None))

    def restart(self, name: str = "default") -> Any:
        self.calls.append((name, "__restart__", None))
        return self.launch(name, None)

    def list_instances(self) -> list[dict[str, Any]]:
        return [{"name": "default", "pid": 999, "port": 12345, "running": True, "exit_code": None, "log_file": "fake.log"}]

    def tail_logs(self, name: str = "default", max_lines: int = 50) -> list[str]:
        return [f"{name}:log1", f"{name}:log2"][-max_lines:]

    def call(self, name: str, method: str, params: Any = None, timeout: float | None = None) -> Any:
        self.calls.append((name, method, params))
        if method == "get_state":
            return {"screen": "fight_active", "frame": 120, "fighters": [{"move_label": "Hadoken"}, {"move_label": ""}]}
        if method == "capture_frame":
            return {
                "width": 4,
                "height": 4,
                "bytes": len(self.png_bytes),
                "png_base64": base64.b64encode(self.png_bytes).decode("ascii"),
            }
        if method == "send_macro":
            return {"queued_frames": 6, "pending_frames": 6}
        if method == "wait_until":
            return {"matched": True, "state": {"screen": "fight_active", "frame": 126}}
        return {"ok": True, "method": method, "params": params}


class TestVisualDiff(unittest.TestCase):
    def test_decode_and_compare_identical_and_different(self) -> None:
        a = make_solid_png(4, 4, (100, 120, 140, 255))
        b = make_solid_png(4, 4, (100, 120, 140, 255))
        c = make_solid_png(4, 4, (200, 120, 140, 255))

        w, h, pixels = decode_png_rgba(a)
        self.assertEqual((w, h), (4, 4))
        self.assertEqual(len(pixels), 4 * 4 * 4)

        same = compare_png_bytes(a, b, tolerance=0)
        self.assertTrue(same["match"])
        self.assertEqual(same["diff_pixels"], 0)
        self.assertEqual(same["max_channel_diff"], 0)

        diff = compare_png_bytes(a, c, tolerance=5)
        self.assertFalse(diff["match"])
        self.assertEqual(diff["diff_pixels"], 16)
        self.assertEqual(diff["max_channel_diff"], 100)

        # Within tolerance passes
        within = compare_png_bytes(a, c, tolerance=100)
        self.assertTrue(within["match"])


class TestMcpServerProtocol(unittest.TestCase):
    def test_initialize_tools_list_and_calls(self) -> None:
        mgr = FakeInstanceManager()
        srv = McpServer(mgr)

        # 1. initialize
        init_resp = srv.handle_message({
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": "2024-11-05", "capabilities": {}, "clientInfo": {"name": "test", "version": "1"}},
        })
        self.assertIsNotNone(init_resp)
        assert init_resp is not None
        self.assertEqual(init_resp["id"], 1)
        self.assertIn("protocolVersion", init_resp["result"])
        self.assertIn("tools", init_resp["result"]["capabilities"])

        # 2. notifications/initialized returns None (no response for notification)
        notif_resp = srv.handle_message({"jsonrpc": "2.0", "method": "notifications/initialized"})
        self.assertIsNone(notif_resp)

        # 3. tools/list contains full tool catalog
        list_resp = srv.handle_message({"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        assert list_resp is not None
        tool_names = {t["name"] for t in list_resp["result"]["tools"]}
        expected_tools = {
            "game_launch",
            "game_stop",
            "game_restart",
            "game_list_instances",
            "game_tail_logs",
            "game_get_state",
            "game_wait_until",
            "game_get_events",
            "game_send_inputs",
            "game_send_macro",
            "game_send_ui_key",
            "game_clear_inputs",
            "game_pause",
            "game_resume",
            "game_step_frames",
            "game_save_snapshot",
            "game_load_snapshot",
            "game_list_snapshots",
            "game_get_cvar",
            "game_set_cvar",
            "game_read_memory",
            "game_screenshot",
            "game_compare_screenshot",
        }
        self.assertTrue(expected_tools.issubset(tool_names), f"Missing tools: {expected_tools - tool_names}")

        # 4. game_get_state returns JSON text content
        st_resp = srv.handle_message({
            "jsonrpc": "2.0",
            "id": 3,
            "method": "tools/call",
            "params": {"name": "game_get_state", "arguments": {"instance": "p1"}},
        })
        assert st_resp is not None
        self.assertFalse(st_resp["result"].get("isError", False))
        content = st_resp["result"]["content"]
        self.assertEqual(content[0]["type"], "text")
        parsed = json.loads(content[0]["text"])
        self.assertEqual(parsed["screen"], "fight_active")
        self.assertEqual(mgr.calls[-1][0], "p1")

        # 5. game_screenshot returns an MCP image content block!
        shot_resp = srv.handle_message({
            "jsonrpc": "2.0",
            "id": 4,
            "method": "tools/call",
            "params": {"name": "game_screenshot", "arguments": {"instance": "default"}},
        })
        assert shot_resp is not None
        blocks = shot_resp["result"]["content"]
        img_blocks = [b for b in blocks if b.get("type") == "image"]
        self.assertEqual(len(img_blocks), 1)
        self.assertEqual(img_blocks[0]["mimeType"], "image/png")
        self.assertEqual(base64.b64decode(img_blocks[0]["data"]), mgr.png_bytes)

        # 6. game_compare_screenshot compares live capture against golden PNG file
        with tempfile.TemporaryDirectory() as tmp:
            golden = Path(tmp) / "golden.png"
            golden.write_bytes(mgr.png_bytes)
            cmp_resp = srv.handle_message({
                "jsonrpc": "2.0",
                "id": 5,
                "method": "tools/call",
                "params": {
                    "name": "game_compare_screenshot",
                    "arguments": {"instance": "default", "golden_path": str(golden), "tolerance": 0},
                },
            })
            assert cmp_resp is not None
            cmp_data = json.loads(cmp_resp["result"]["content"][0]["text"])
            self.assertTrue(cmp_data["match"])

        # 7. stdio loop test (run_stdio with StringIO)
        stdin = io.StringIO(
            json.dumps({"jsonrpc": "2.0", "id": 9, "method": "ping"}) + "\n"
        )
        stdout = io.StringIO()
        srv.run_stdio(stdin=stdin, stdout=stdout)
        out_line = stdout.getvalue().strip()
        self.assertEqual(json.loads(out_line)["id"], 9)


if __name__ == "__main__":
    unittest.main()
