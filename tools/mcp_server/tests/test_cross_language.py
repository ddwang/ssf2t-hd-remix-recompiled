"""Layer 4 Cross-Language Integration Test: Real Python McpServer <-> Real C++ LoopbackServer + RpcDispatcher.

Spawns the compiled C++ fake-game server (CMake target `ssf2t_test_rpc_fake_game_server`, built with
`ssf2t_runtime_tests`) named by SSF2T_TEST_RPC_FAKE_SERVER, else the one in `build/`,
via `InstanceManager` and drives EVERY MCP tool through `McpServer.handle_message` over real TCP.
"""

from __future__ import annotations

import base64
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from tools.mcp_server.instance_manager import InstanceManager  # noqa: E402
from tools.mcp_server.server import McpServer  # noqa: E402
from tools.mcp_server.visual_diff import decode_png_rgba  # noqa: E402

# tools/test.ps1 and tools/test.sh name the server they built, so there the test runs or fails; it never skips.
_NAMED_FAKE_SERVER = os.environ.get("SSF2T_TEST_RPC_FAKE_SERVER")
CPP_FAKE_SERVER = Path(_NAMED_FAKE_SERVER) if _NAMED_FAKE_SERVER else (
    ROOT / "build" / ("ssf2t_test_rpc_fake_game_server" + (".exe" if os.name == "nt" else ""))
)


@unittest.skipUnless(
    _NAMED_FAKE_SERVER or CPP_FAKE_SERVER.exists(),
    f"Build {CPP_FAKE_SERVER} (cmake --build build --target ssf2t_test_rpc_fake_game_server) first",
)
class TestCrossLanguageCppPythonMcp(unittest.TestCase):
    def test_full_mcp_tool_roundtrip_against_real_cpp_server(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            mgr = InstanceManager(work_dir=Path(tmp) / "instances")
            srv = McpServer(mgr)
            req_id = 0

            def call_tool(name: str, arguments: dict | None = None) -> dict:
                nonlocal req_id
                req_id += 1
                resp = srv.handle_message({
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "method": "tools/call",
                    "params": {"name": name, "arguments": arguments or {}},
                })
                self.assertIsNotNone(resp)
                assert resp is not None
                self.assertNotIn("error", resp)
                res = resp["result"]
                self.assertFalse(res.get("isError", False), f"Tool {name} failed: {res}")
                return res

            try:
                # 1. Launch real C++ binary with auth token
                launch = json.loads(call_tool("game_launch", {
                    "instance": "cpp_p1",
                    "executable": str(CPP_FAKE_SERVER),
                    "token": "cross-lang-tok",
                })["content"][0]["text"])
                self.assertGreater(launch["port"], 0)

                # 2. Pause + queue_inputs + send_macro + step_frames -> Hadoken
                call_tool("game_pause", {"instance": "cpp_p1"})
                qi = json.loads(call_tool("game_send_inputs", {
                    "instance": "cpp_p1",
                    "side": 0,
                    "buttons": ["D", "LP"],
                    "hold_frames": 2,
                })["content"][0]["text"])
                self.assertEqual(qi["queued_frames"], 2)

                mac = json.loads(call_tool("game_send_macro", {
                    "instance": "cpp_p1",
                    "side": 0,
                    "macro": "qcf",
                    "button": "HP",
                    "step_frames": 2,
                    "replace": True,
                })["content"][0]["text"])
                self.assertEqual(mac["queued_frames"], 6)

                step = json.loads(call_tool("game_step_frames", {
                    "instance": "cpp_p1",
                    "count": 6,
                })["content"][0]["text"])
                self.assertEqual(step["state"]["frame"], 106)
                self.assertEqual(step["state"]["fighters"][0]["move_label"], "Hadoken")

                # 3. wait_until + get_events
                wu = json.loads(call_tool("game_wait_until", {
                    "instance": "cpp_p1",
                    "screen": "fight_active",
                    "side": 0,
                    "move_label": "Hadoken",
                    "timeout_ms": 500,
                })["content"][0]["text"])
                self.assertTrue(wu["matched"])

                ev = json.loads(call_tool("game_get_events", {
                    "instance": "cpp_p1",
                    "since_seq": 0,
                })["content"][0]["text"])
                self.assertTrue(any(e["type"] == "move_started" and e["detail"] == "Hadoken" for e in ev["events"]))

                # 4. Snapshots save -> step -> load -> verify restored frame
                call_tool("game_save_snapshot", {"instance": "cpp_p1", "name": "s1"})
                snaps = json.loads(call_tool("game_list_snapshots", {"instance": "cpp_p1"})["content"][0]["text"])
                self.assertEqual([s["name"] for s in snaps["snapshots"]], ["s1"])
                call_tool("game_step_frames", {"instance": "cpp_p1", "count": 4})
                call_tool("game_load_snapshot", {"instance": "cpp_p1", "name": "s1"})
                st = json.loads(call_tool("game_get_state", {"instance": "cpp_p1"})["content"][0]["text"])
                self.assertEqual(st["frame"], 106)

                # 5. CVars + memory read
                call_tool("game_set_cvar", {"instance": "cpp_p1", "name": "ssf2t_show_move_overlay", "value": "true"})
                cv = json.loads(call_tool("game_get_cvar", {"instance": "cpp_p1", "name": "ssf2t_show_move_overlay"})["content"][0]["text"])
                self.assertEqual(cv["value"], "true")

                mem = json.loads(call_tool("game_read_memory", {"instance": "cpp_p1", "address": 0x83000000, "length": 4})["content"][0]["text"])
                self.assertEqual(mem["hex"], "deadbeef")

                # 6. Real C++ miniz PNG -> MCP image block -> Python visual_diff decode & golden compare!
                shot = call_tool("game_screenshot", {"instance": "cpp_p1"})
                img_block = [b for b in shot["content"] if b["type"] == "image"][0]
                png_bytes = base64.b64decode(img_block["data"])
                w, h, rgba = decode_png_rgba(png_bytes)
                self.assertEqual((w, h), (4, 4))
                self.assertEqual(tuple(rgba[:4]), (20, 140, 220, 255))

                golden = Path(tmp) / "golden.png"
                golden.write_bytes(png_bytes)
                cmp = json.loads(call_tool("game_compare_screenshot", {
                    "instance": "cpp_p1",
                    "golden_path": str(golden),
                    "tolerance": 0,
                })["content"][0]["text"])
                self.assertTrue(cmp["match"])

                # 7. Logs & graceful stop (request_quit)
                logs = json.loads(call_tool("game_tail_logs", {"instance": "cpp_p1", "max_lines": 5})["content"][0]["text"])
                self.assertIn("cpp_fake_game_boot_2", logs["lines"])

                call_tool("game_stop", {"instance": "cpp_p1"})
                self.assertFalse(mgr.get("cpp_p1").is_running())
            finally:
                mgr.stop_all()


if __name__ == "__main__":
    unittest.main()
