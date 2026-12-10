# Test RPC + MCP stack

This document covers the automation stack that lets an AI agent (or a test
script) drive a running `ssf2t_hd_remix` binary: the in-game **Test RPC**
server, the Python **MCP server** that exposes it as Model Context Protocol
tools, and the **smoke scenarios** that verify the whole path without a game
build.

```
game binary (SSF2T_ENABLE_TEST_RPC=ON)
   │  NDJSON JSON-RPC 2.0 over TCP loopback (127.0.0.1)
   ▼
tools/mcp_server/rpc_client.py + instance_manager.py
   │  launches games, discovers ports, issues calls
   ▼
tools/mcp_server/server.py  (MCP stdio server)
   │  tools/list + tools/call (MCP protocol 2024-11-05)
   ▼
Claude / Codex / OpenCode / Antigravity / any MCP client
```

Key source files:

| Path | Role |
|---|---|
| `src/test_rpc/rpc_dispatcher.cpp` | In-game RPC dispatcher (authoritative wire contract) |
| `src/test_rpc/contracts.h` | Protocols, state/event structs, error codes |
| `tools/mcp_server/rpc_client.py` | NDJSON JSON-RPC client (stdlib only) |
| `tools/mcp_server/instance_manager.py` | Launches/stops named game instances |
| `tools/mcp_server/mcp_tools.py` | MCP tool catalog + dispatch |
| `tools/mcp_server/server.py` | MCP stdio server (`python -m tools.mcp_server.server`) |
| `tools/mcp_server/cli.py` | One-shot RPC caller for debugging |
| `tools/mcp_server/scenarios/move_overlay_smoke.py` | End-to-end smoke scenario (+ built-in mock server) |
| `tools/test-rpc-smoke.ps1` | PowerShell runner for the Python suites and smoke scenario |
| `tests/test_rpc_*.cpp` | C++ unit and conformance suites (CMake targets `ssf2t_test_rpc_*`) |

## Building a game binary with Test RPC

The RPC server is compiled in behind `SSF2T_ENABLE_TEST_RPC` (default `OFF`):

```powershell
cmake -B build -DSSF2T_ENABLE_TEST_RPC=ON
cmake --build build --config Release
```

At runtime the game publishes its RPC port when started with:

```
build\ssf2t_hd_remix.exe --test_rpc_port=0 --test_rpc_port_file=<path> [--test_rpc_token=<tok>]
```

(`--test_rpc_port=0` picks an ephemeral port; the file is written once the
server is accepting connections. `--ssf2t_skip_launcher=true` boots straight
into the game.) The Python stack does all of this for you via
`InstanceManager.launch`.

## RPC wire protocol

Newline-delimited JSON-RPC 2.0 over a single TCP connection. Requests carry
an optional `"token"` field that must match `--test_rpc_token` when set.
Standard JSON-RPC errors plus app codes: `-32001` unauthorized, `-32002`
timeout, `-32003` not available, `-32004` snapshot error, `-32005` out of
bounds.

### Methods

| Method | Params | Result |
|---|---|---|
| `ping` | – | `{pong, protocol_version}` |
| `get_capabilities` | – | `{protocol_version, methods[]}` |
| `get_build_info` | – | `{product, version, build_config, guest, pid, uptime_ms}` |
| `get_state` | – | full `GameStateSnapshot` JSON (screen, frame, fighters[], overlays, netplay) |
| `pause` / `resume` | – | `{paused}` |
| `step_frames` | `count` (1–3600) | `{stepped, state}` |
| `queue_inputs` | `side` (0/1), `steps[]` (`{tokens[]\|word, frames}`), `replace`, `facing_right` | `{queued_frames, pending_frames}` |
| `send_macro` | `side`, `macro`, `button`, `charge_frames`, `step_frames`, `replace`, `facing_right` | `{queued_frames, pending_frames}` |
| `clear_inputs` | `side` (-1/0/1) | `{cleared}` |
| `get_input_queue` | – | `{p1_pending_frames, p2_pending_frames}` |
| `wait_until` | `screen`, `fight_active`, `modal_open`, `min_frame`, `side`, `move_label`, `min_round_wins`, `timeout_ms` (≤60000) | `{matched, state}` |
| `get_events` | `since_seq`, `max_count` | `{latest_seq, events[]}` (`{seq, frame, type, side, detail, previous}`) |
| `clear_events` | – | `{cleared}` |
| `save_snapshot` | `name`, optional `path` | `{name, guest, checksum, bytes}` |
| `load_snapshot` | `name` or `path` | `{loaded, checksum}` |
| `list_snapshots` | – | `{snapshots[]}` |
| `delete_snapshot` | `name` | `{deleted}` |
| `get_checksum` | – | `{available, checksum}` |
| `get_cvar` | `name` | `{name, value}` |
| `set_cvar` | `name`, `value` | `{name, value}` |
| `list_cvars` | `prefix` | `{cvars[]}` |
| `read_guest_memory` | `address` (<2^32), `length` (1–65536) | `{address, length, hex}` |
| `get_recent_logs` | `max_lines` (clamped to 1000) | `{lines[]}` |
| `capture_frame` | optional `crop {x,y,width,height}`, `output_path`, `include_base64` | `{width, height, bytes, png_base64?}` |
| `request_quit` | – | `{quitting}` (game exits) |

Macros: `qcf`, `qcb`, `dp`, `hcf`, `hcb`, `360`, `charge_bf`, `charge_du`,
`super_qcf2`, `raging_demon`, `ashura_senku`. Event types emitted by the
state-diff detector: `screen_changed`, `move_started`, `round_won`,
`match_over`, `custom`.

Behavior notes:

- Test RPC drives offline fights only. During an online fight the rollback
  core owns the simulation, so pause, stepping and input injection do
  nothing, and `move_label` does not tell fake Hadokens from real ones.
- `step_frames` steps only while paused and returns the number of frames it
  actually advanced. Outside a fight it returns `0` after its timeout.
- While paused, the state's `frame` stays put, and each stepped frame adds one.
- Injected input words use the game's pad bits: right `0x1`, left `0x2`,
  down `0x4`, up `0x8`, LP `0x10`, MP `0x20`, HP `0x40`, LK `0x80`,
  MK `0x100`, HK `0x200`, Start `0x8000`. Tokens `F` and `B` resolve from the
  fighter's facing. An injected Start does not open the pause menu.
  Training mode's dummy (side 1) ignores pad input. When a side's queued
  inputs run out, it gets no buttons for two more frames, so the game sees
  every button released.
- Events and `wait_until` advance once per presented frame.
- `request_quit` sends its reply, then exits the process as closing the
  window does.

## MCP tools

`python -m tools.mcp_server.server` speaks MCP over stdio and exposes these
tools (every tool takes an optional `instance` name, default `"default"`):

| Tool | Maps to | Purpose |
|---|---|---|
| `game_launch` | – | Launch a game instance (`executable` required) |
| `game_stop` / `game_restart` | – | Lifecycle |
| `game_list_instances` | – | pid/port/running per instance |
| `game_tail_logs` | – | Tail an instance log |
| `game_get_state` | `get_state` | Machine-readable game state |
| `game_wait_until` | `wait_until` | Block on screen/frame/move predicates |
| `game_get_events` | `get_events` | Event queue since a sequence number |
| `game_send_inputs` | `queue_inputs` | Frame-exact input timelines |
| `game_send_macro` | `send_macro` | Motion macros (qcf, dp, …) |
| `game_clear_inputs` | `clear_inputs` | Drop queued inputs |
| `game_pause` / `game_resume` / `game_step_frames` | matching methods | Deterministic stepping |
| `game_save_snapshot` / `game_load_snapshot` / `game_list_snapshots` | matching methods | State snapshots |
| `game_get_cvar` / `game_set_cvar` | matching methods | Console variables |
| `game_read_memory` | `read_guest_memory` | Raw guest memory reads |
| `game_screenshot` | `capture_frame` | PNG frame as an MCP image block |
| `game_compare_screenshot` | `capture_frame` + diff | Pixel-compare against a golden PNG |

### MCP client configuration

All clients launch the server as a stdio subprocess. Because the server is a
module inside this repository, the working directory (or `PYTHONPATH`) must
point at the repo root — the snippets below assume
`C:\path\to\hammerhead`; adjust to your checkout.

**Claude Code** (`.mcp.json` in the repo root, or `claude mcp add`):

```json
{
  "mcpServers": {
    "ssf2t-test-rpc": {
      "command": "python",
      "args": ["-m", "tools.mcp_server.server"],
      "cwd": "C:/path/to/hammerhead"
    }
  }
}
```

**Claude Desktop** (`claude_desktop_config.json`; Desktop does not honor a
`cwd`, so wrap it):

```json
{
  "mcpServers": {
    "ssf2t-test-rpc": {
      "command": "C:/path/to/hammerhead/run-mcp.cmd"
    }
  }
}
```

with `run-mcp.cmd` containing:

```bat
@echo off
cd /d C:\path\to\hammerhead
python -m tools.mcp_server.server
```

**Codex CLI** (`~/.codex/config.toml`):

```toml
[mcp_servers.ssf2t_test_rpc]
command = "python"
args = ["-m", "tools.mcp_server.server"]
cwd = "C:/path/to/hammerhead"
```

(If your Codex build lacks `cwd`, use the wrapper-script trick from Claude
Desktop above, or set `PYTHONPATH` and run from the repo root.)

**OpenCode** (`opencode.json` in the project, or global config):

```json
{
  "mcp": {
    "ssf2t-test-rpc": {
      "type": "local",
      "command": ["python", "-m", "tools.mcp_server.server"],
      "environment": { "PYTHONPATH": "C:/path/to/hammerhead" },
      "enabled": true
    }
  }
}
```

OpenCode launches local MCP servers from the project directory, so simply
opening this repo in OpenCode is usually enough.

**Antigravity**: add the server in the MCP settings panel (or its
`mcp_config.json`) using the same stdio shape:

```json
{
  "mcpServers": {
    "ssf2t-test-rpc": {
      "command": "python",
      "args": ["-m", "tools.mcp_server.server"],
      "cwd": "C:/path/to/hammerhead"
    }
  }
}
```

## Verifying the stack

### C++ and Python suites

Test RPC is Windows-only developer tooling. `tools/test.ps1` builds its C++
suites with the other `ssf2t_runtime_tests`, runs them, then runs the Python
tests against the C++ fake game server. Their results appear under the
`Test RPC (developer tools)` area of the summary. `tools/test.sh` does not
build or run them. The suites compile
the Test RPC sources directly, so they need no `SSF2T_ENABLE_TEST_RPC=ON`
build. To run one suite on its own in a configured build folder:

```powershell
cmake --build build --target ssf2t_test_rpc_dispatcher_tests
.\build\ssf2t_test_rpc_dispatcher_tests.exe
```

### Quick mock check (no game build needed)

```powershell
.\tools\test-rpc-smoke.ps1 -Mock
```

This runs, in order:

1. **Python unittests** — `python -m unittest discover -s tools/mcp_server/tests -v`
   (rpc_client, instance_manager, MCP server, tools dispatch, visual diff, CLI).
2. **Mock smoke scenario** — `python -m tools.mcp_server.scenarios.move_overlay_smoke --mock`.

### Real-binary smoke check

Build with `-DSSF2T_ENABLE_TEST_RPC=ON`, then:

```powershell
.\tools\test-rpc-smoke.ps1 -Executable build\ssf2t_hd_remix.exe
```

or directly:

```powershell
python -m tools.mcp_server.scenarios.move_overlay_smoke --executable build\ssf2t_hd_remix.exe
```

### What the smoke scenario does

`tools/mcp_server/scenarios/move_overlay_smoke.py` exercises the exact path
an agent takes:

1. Launch (real binary, or the built-in Python mock RPC server in `--mock`
   mode — the mock re-implements the `rpc_dispatcher.cpp` wire contract, so
   the scenario runs without a game build).
2. `ping`, then `get_build_info`.
3. `set_cvar("ssf2t_show_move_overlay", "true")` and verifies via `get_cvar`
   and `get_state` that the move overlay is actually enabled.
4. `send_macro(side=0, macro="qcf", button="HP")`.
5. Wait for `move_label == "Hadoken"` — in mock mode by deterministically
   stepping frames (`pause` + `step_frames`), against a real binary by a
   blocking `wait_until`.
6. `get_events` and assert a `move_started` event for Hadoken on side 0.
7. `capture_frame` and save the PNG to `build/move_overlay_smoke/hadoken.png`
   (override with `--out-dir`).
8. `save_snapshot` / `load_snapshot` round-trip with checksum comparison.
9. Clean `stop_all()`; the scenario fails if the process does not exit.

Exit codes: `0` success, `1` scenario failure (message on stderr),
`2` usage error.

Note: against a real binary the game must be in an active fight for the macro
to produce a move; the scenario launches with `--ssf2t_skip_launcher=true`
and expects the automation-oriented fight flow. If `wait_until` times out,
check that the binary was built with Test RPC enabled and that a match is
actually running.