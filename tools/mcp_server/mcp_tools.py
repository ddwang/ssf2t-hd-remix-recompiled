"""MCP tool catalog and dispatch for SSF2T HD Remix test automation.

Defines ``TOOLS`` (the JSON-Schema tool list returned by ``tools/list``) and
:func:`dispatch_tool`, which executes one tool against an ``InstanceManager``
(or anything with the same ``launch/stop/call/list_instances/tail_logs``
surface) and returns a standard MCP tool result::

    {"content": [...blocks...], "isError": bool}

Only the Python standard library is used.
"""
from __future__ import annotations

import base64
import json
import math
from pathlib import Path
from typing import Any

from .instance_manager import LaunchConfig
from .rpc_client import DEFAULT_TIMEOUT
from .visual_diff import compare_png_bytes

__all__ = ["TOOLS", "dispatch_tool"]

DEFAULT_INSTANCE = "default"

# Server-side blocking budgets (src/test_rpc/rpc_dispatcher.cpp, game_bridge.cpp).
_WAIT_UNTIL_DEFAULT_MS = 5000  # kDefaultWaitTimeoutMs
_STEP_FRAMES_BASE_MS = 2000  # step_frames waits up to base + count * per-frame
_STEP_FRAMES_PER_FRAME_MS = 34
# The longest any call blocks server-side: step_frames at its 3600-frame limit (wait_until stops at 60000 ms).
_MAX_SERVER_BLOCK_MS = _STEP_FRAMES_BASE_MS + 3600 * _STEP_FRAMES_PER_FRAME_MS
# Extra socket time on top of a server-side deadline so the server's own
# "timed out" reply arrives before the client gives up.
_SOCKET_GRACE_S = 2.0


def _blocking_timeout(server_ms: float) -> float:
    """Socket timeout (s) for an RPC that may block server-side for ``server_ms``."""
    if not math.isfinite(server_ms) or server_ms > _MAX_SERVER_BLOCK_MS:
        server_ms = _MAX_SERVER_BLOCK_MS
    return max(DEFAULT_TIMEOUT, server_ms / 1000.0 + _SOCKET_GRACE_S)


# --------------------------------------------------------------------------
# Tool catalog
# --------------------------------------------------------------------------


def _tool(name: str, description: str, properties: dict, required: list[str] | None = None) -> dict:
    schema: dict[str, Any] = {"type": "object", "properties": properties}
    if required:
        schema["required"] = required
    return {"name": name, "description": description, "inputSchema": schema}


_INSTANCE_PROP = {"type": "string", "description": "Instance name selected with game_launch (default: 'default')."}

TOOLS: list[dict] = [
    # -- lifecycle ----------------------------------------------------------
    _tool(
        "game_launch",
        "Launch a new game instance and register it under a name.",
        {
            "executable": {"type": "string", "description": "Path to the game executable."},
            "instance": {"type": "string", "description": "Name to register the instance under (default: 'default')."},
            "extra_args": {"type": "array", "items": {"type": "string"}, "description": "Extra command-line arguments."},
            "token": {"type": "string", "description": "RPC auth token for the child process."},
            "skip_launcher": {"type": "boolean", "description": "Skip the game launcher (default: true)."},
            "startup_timeout": {"type": "number", "description": "Seconds to wait for the RPC port (default: 15)."},
            "user_data_root": {"type": "string", "description": "Optional user-data root directory."},
            "game_data_root": {"type": "string", "description": "Optional game-data root directory."},
            "cwd": {"type": "string", "description": "Optional working directory for the process."},
        },
        ["executable"],
    ),
    _tool("game_stop", "Stop a running instance.", {"instance": _INSTANCE_PROP}),
    _tool("game_restart", "Restart an instance, preserving its launch configuration.", {"instance": _INSTANCE_PROP}),
    _tool(
        "game_list_instances",
        "List all known instances with pid, port and running state.",
        {},
    ),
    _tool(
        "game_tail_logs",
        "Return the tail of an instance's log file.",
        {"instance": _INSTANCE_PROP, "max_lines": {"type": "integer", "description": "Lines to return (default: 50)."}},
    ),
    # -- play / observation ---------------------------------------------------
    _tool(
        "game_get_state",
        "Get the current machine-readable game state (screen, frame, fighters).",
        {"instance": _INSTANCE_PROP},
    ),
    _tool(
        "game_wait_until",
        "Block until the game state matches the given predicate (screen/move_label/etc.) or times out.",
        {
            "instance": _INSTANCE_PROP,
            "screen": {"type": "string", "description": "Expected screen, e.g. 'fight_active'."},
            "fight_active": {"type": "boolean", "description": "Require fight_active flag state."},
            "modal_open": {"type": "boolean", "description": "Require modal_open state."},
            "min_frame": {"type": "integer", "description": "Wait until frame >= this value."},
            "side": {"type": "integer", "description": "Player side 0 or 1."},
            "move_label": {"type": "string", "description": "Expected move label, e.g. 'Hadoken'."},
            "min_round_wins": {"type": "integer", "description": "Wait until side's round_wins >= this value."},
            "timeout_ms": {"type": "integer", "description": "Maximum time to wait in milliseconds (default: 5000, max: 60000)."},
        },
    ),
    _tool(
        "game_get_events",
        "Read the event queue produced by the game since a sequence number.",
        {
            "instance": _INSTANCE_PROP,
            "since_seq": {"type": "integer", "description": "Return events with seq > this (default: 0)."},
            "max_count": {"type": "integer", "description": "Max number of events to return (0 = all)."},
        },
    ),
    # -- input ---------------------------------------------------------------
    _tool(
        "game_send_inputs",
        "Queue frame-exact controller inputs on a side (either a full 'steps' timeline or single-step 'buttons'+'hold_frames').",
        {
            "instance": _INSTANCE_PROP,
            "side": {"type": "integer", "description": "Player side 0 or 1 (default: 0)."},
            "steps": {
                "type": "array",
                "description": "Timeline of {tokens: ['F','HP'], frames: 2} or {word: 0x0048, frames: 2}.",
                "items": {
                    "type": "object",
                    "properties": {
                        "tokens": {"type": "array", "items": {"type": "string"}, "description": "Button/direction tokens held together."},
                        "word": {"type": "integer", "description": "Raw 16-bit input word (used when 'tokens' is absent)."},
                        "frames": {"type": "integer", "description": "Frames to hold this step (default: 1)."},
                    },
                },
            },
            "buttons": {"type": "array", "items": {"type": "string"}, "description": "Shorthand single-step token list, e.g. ['D','LP']."},
            "hold_frames": {"type": "integer", "description": "Frames for shorthand 'buttons' (default: 1)."},
            "replace": {"type": "boolean", "description": "Clear existing queued inputs for this side first (default: false)."},
            "facing_right": {"type": "boolean", "description": "Override facing direction for F/B relative tokens."},
        },
    ),
    _tool(
        "game_send_macro",
        "Queue a fighting-game motion macro (qcf, qcb, dp, hcf, hcb, 360, charge_bf, charge_du, super_qcf2, raging_demon, ashura_senku).",
        {
            "instance": _INSTANCE_PROP,
            "side": {"type": "integer", "description": "Player side 0 or 1 (default: 0)."},
            "macro": {"type": "string", "description": "Macro name, e.g. 'qcf', 'dp', 'raging_demon'."},
            "button": {"type": "string", "description": "Button to finish the motion, e.g. 'HP' (optional for raging_demon)."},
            "charge_frames": {"type": "integer", "description": "Charge duration in frames for charge macros (default: 45)."},
            "step_frames": {"type": "integer", "description": "Frames per motion step (default: 2)."},
            "replace": {"type": "boolean", "description": "Clear existing queue first (default: false)."},
            "facing_right": {"type": "boolean", "description": "Override facing direction."},
        },
        ["macro"],
    ),
    _tool(
        "game_clear_inputs",
        "Clear any queued or held inputs for an instance.",
        {
            "instance": _INSTANCE_PROP,
            "side": {"type": "integer", "description": "Player side 0 or 1, or -1 for both (default: -1)."},
        },
    ),
    # -- paused stepping -------------------------------------------------------
    _tool("game_pause", "Pause the game loop.", {"instance": _INSTANCE_PROP}),
    _tool("game_resume", "Resume a paused game loop.", {"instance": _INSTANCE_PROP}),
    _tool(
        "game_step_frames",
        "Advance the paused game by a number of frames.",
        {"instance": _INSTANCE_PROP, "count": {"type": "integer", "description": "Frames to advance, 1-3600 (default: 1)."}},
    ),
    # -- save states -----------------------------------------------------------
    _tool(
        "game_save_snapshot",
        "Save a named snapshot of the current game state.",
        {
            "instance": _INSTANCE_PROP,
            "name": {"type": "string", "description": "Snapshot name."},
            "path": {"type": "string", "description": "Optional file path to also write the snapshot to."},
        },
        ["name"],
    ),
    _tool(
        "game_load_snapshot",
        "Restore a snapshot by name (in-memory store) or from a snapshot file path; one of 'name' or 'path' is required.",
        {
            "instance": _INSTANCE_PROP,
            "name": {"type": "string", "description": "Snapshot name."},
            "path": {"type": "string", "description": "Snapshot file path (takes precedence over 'name')."},
        },
    ),
    _tool("game_list_snapshots", "List all saved snapshots for an instance.", {"instance": _INSTANCE_PROP}),
    # -- cvars / memory ---------------------------------------------------------
    _tool(
        "game_get_cvar",
        "Read the current value of a console variable (cvar).",
        {"instance": _INSTANCE_PROP, "name": {"type": "string", "description": "Cvar name, e.g. 'ssf2t_show_move_overlay'."}},
        ["name"],
    ),
    _tool(
        "game_set_cvar",
        "Set a console variable (cvar) to a new string value.",
        {
            "instance": _INSTANCE_PROP,
            "name": {"type": "string", "description": "Cvar name."},
            "value": {"type": "string", "description": "New value, e.g. 'true' or '0.5'."},
        },
        ["name", "value"],
    ),
    _tool(
        "game_read_memory",
        "Read raw bytes from guest memory at an address.",
        {
            "instance": _INSTANCE_PROP,
            "address": {"type": "integer", "description": "Guest memory address to read from."},
            "length": {"type": "integer", "description": "Number of bytes to read (default: 1)."},
        },
        ["address"],
    ),
    # -- capture ---------------------------------------------------------------
    _tool(
        "game_screenshot",
        "Capture the current frame as a PNG and return it as an MCP image block.",
        {
            "instance": _INSTANCE_PROP,
            "crop": {
                "type": "object",
                "description": "Optional crop rectangle: {x, y, width, height}.",
                "properties": {
                    "x": {"type": "integer"},
                    "y": {"type": "integer"},
                    "width": {"type": "integer"},
                    "height": {"type": "integer"},
                },
                "required": ["x", "y", "width", "height"],
            },
        },
    ),
    _tool(
        "game_compare_screenshot",
        "Capture the current frame and compare it pixel-by-pixel against a golden PNG file.",
        {
            "instance": _INSTANCE_PROP,
            "golden_path": {"type": "string", "description": "Path to the golden PNG file."},
            "tolerance": {"type": "integer", "description": "Per-channel tolerance (default: 0)."},
            "max_diff_ratio": {"type": "number", "description": "Max allowed fraction of differing pixels (default: 0.0)."},
        },
        ["golden_path"],
    ),
]


# --------------------------------------------------------------------------
# Dispatch
# --------------------------------------------------------------------------


def _instance(args: dict) -> str:
    name = args.get("instance")
    if not name:
        return DEFAULT_INSTANCE
    return str(name)


def _pass_params(args: dict, keys: tuple[str, ...]) -> dict | None:
    """Build an RPC params dict from ``args``, keeping only present keys."""
    params = {k: args[k] for k in keys if k in args}
    return params or None


def _json_result(payload: Any) -> list[dict]:
    return [{"type": "text", "text": json.dumps(payload, default=str)}]


def _tool_launch(manager: Any, args: dict) -> list[dict]:
    executable = args.get("executable")
    if not executable:
        raise ValueError("game_launch requires an 'executable' argument")
    config = LaunchConfig(
        executable=str(executable),
        extra_args=[str(a) for a in (args.get("extra_args") or [])],
        token=str(args.get("token") or ""),
        skip_launcher=bool(args.get("skip_launcher", True)),
        startup_timeout=float(args.get("startup_timeout", 15.0)),
        user_data_root=Path(args["user_data_root"]) if args.get("user_data_root") else None,
        game_data_root=Path(args["game_data_root"]) if args.get("game_data_root") else None,
        cwd=Path(args["cwd"]) if args.get("cwd") else None,
    )
    name = _instance(args)
    inst = manager.launch(name, config)
    process = getattr(inst, "process", None)
    return _json_result(
        {
            "instance": name,
            "pid": getattr(process, "pid", None),
            "port": getattr(inst, "port", None),
            "log_file": str(getattr(inst, "log_file", "") or ""),
        }
    )


def _tool_stop(manager: Any, args: dict) -> list[dict]:
    name = _instance(args)
    manager.stop(name)
    return _json_result({"instance": name, "stopped": True})


def _tool_restart(manager: Any, args: dict) -> list[dict]:
    name = _instance(args)
    restart = getattr(manager, "restart", None)
    if restart is None:
        raise RuntimeError(
            f"instance manager does not support restart; use game_launch to start {name!r} again"
        )
    inst = restart(name)
    process = getattr(inst, "process", None)
    return _json_result(
        {
            "instance": name,
            "pid": getattr(process, "pid", None),
            "port": getattr(inst, "port", None),
        }
    )


def _tool_list_instances(manager: Any, _args: dict) -> list[dict]:
    return _json_result(manager.list_instances())


def _tool_tail_logs(manager: Any, args: dict) -> list[dict]:
    name = _instance(args)
    max_lines = int(args.get("max_lines", 50))
    lines = manager.tail_logs(name, max_lines)
    return _json_result({"instance": name, "lines": list(lines)})


def _rpc_forwarder(
    method: str,
    keys: tuple[str, ...] = (),
    timeout_key: str | None = None,
    default_timeout_ms: float | None = None,
):
    def _handler(manager: Any, args: dict) -> list[dict]:
        params = _pass_params(args, keys) if keys else None
        timeout = None
        if timeout_key is not None:
            # The server blocks up to timeout_ms (or its own default when omitted);
            # give the client socket that long plus a grace margin.
            server_ms = float(args[timeout_key]) if timeout_key in args else default_timeout_ms
            if server_ms is not None:
                timeout = _blocking_timeout(server_ms)
        return _json_result(manager.call(_instance(args), method, params, timeout=timeout))

    return _handler


def _tool_send_inputs(manager: Any, args: dict) -> list[dict]:
    side = int(args.get("side", 0))
    steps = args.get("steps")
    if steps is None:
        buttons = args.get("buttons")
        if not buttons:
            raise ValueError("game_send_inputs requires 'steps' or a non-empty 'buttons' list")
        steps = [{"tokens": list(buttons), "frames": int(args.get("hold_frames", 1))}]
    params: dict[str, Any] = {
        "side": side,
        "steps": list(steps),
        "replace": bool(args.get("replace", False)),
    }
    if "facing_right" in args:
        params["facing_right"] = bool(args["facing_right"])
    return _json_result(manager.call(_instance(args), "queue_inputs", params))


def _tool_send_macro(manager: Any, args: dict) -> list[dict]:
    macro = args.get("macro")
    if not macro:
        raise ValueError("game_send_macro requires 'macro'")
    params: dict[str, Any] = {
        "side": int(args.get("side", 0)),
        "macro": str(macro),
        "button": str(args.get("button", "")),
    }
    params.update(_pass_params(args, ("charge_frames", "step_frames", "replace", "facing_right")) or {})
    return _json_result(manager.call(_instance(args), "send_macro", params))


def _tool_step_frames(manager: Any, args: dict) -> list[dict]:
    params = {"count": int(args.get("count", 1))}
    # The server waits (bounded) for the stepped frames before replying.
    timeout = _blocking_timeout(_STEP_FRAMES_BASE_MS + params["count"] * _STEP_FRAMES_PER_FRAME_MS)
    return _json_result(manager.call(_instance(args), "step_frames", params, timeout=timeout))


def _tool_save_snapshot(manager: Any, args: dict) -> list[dict]:
    name = args.get("name")
    if not name:
        raise ValueError("game_save_snapshot requires 'name'")
    params: dict[str, Any] = {"name": str(name)}
    if args.get("path"):
        params["path"] = str(args["path"])
    return _json_result(manager.call(_instance(args), "save_snapshot", params))


def _tool_load_snapshot(manager: Any, args: dict) -> list[dict]:
    params: dict[str, Any] = {}
    if args.get("name"):
        params["name"] = str(args["name"])
    if args.get("path"):
        params["path"] = str(args["path"])
    if not params:
        raise ValueError("game_load_snapshot requires 'name' or 'path'")
    return _json_result(manager.call(_instance(args), "load_snapshot", params))


def _tool_get_cvar(manager: Any, args: dict) -> list[dict]:
    name = args.get("name")
    if not name:
        raise ValueError("game_get_cvar requires 'name'")
    return _json_result(manager.call(_instance(args), "get_cvar", {"name": str(name)}))


def _tool_set_cvar(manager: Any, args: dict) -> list[dict]:
    name = args.get("name")
    if not name or "value" not in args:
        raise ValueError("game_set_cvar requires 'name' and 'value'")
    return _json_result(
        manager.call(_instance(args), "set_cvar", {"name": str(name), "value": str(args["value"])})
    )


def _tool_read_memory(manager: Any, args: dict) -> list[dict]:
    address = args.get("address")
    if address is None:
        raise ValueError("game_read_memory requires 'address'")
    params = {"address": int(address), "length": int(args.get("length", 1))}
    return _json_result(manager.call(_instance(args), "read_guest_memory", params))


def _capture_frame(manager: Any, name: str, params: dict | None = None) -> dict:
    result = manager.call(name, "capture_frame", params)
    if not isinstance(result, dict) or not result.get("png_base64"):
        raise RuntimeError(f"capture_frame returned no png_base64 for instance {name!r}")
    return result


def _tool_screenshot(manager: Any, args: dict) -> list[dict]:
    name = _instance(args)
    params: dict | None = None
    crop = args.get("crop")
    if isinstance(crop, dict):
        params = {"crop": {k: crop[k] for k in ("x", "y", "width", "height") if k in crop}}
    result = _capture_frame(manager, name, params)
    meta = {k: result[k] for k in ("width", "height", "bytes", "format") if k in result}
    meta["instance"] = name
    return [
        *_json_result(meta),
        {"type": "image", "data": result["png_base64"], "mimeType": "image/png"},
    ]


def _tool_compare_screenshot(manager: Any, args: dict) -> list[dict]:
    golden_path = args.get("golden_path")
    if not golden_path:
        raise ValueError("game_compare_screenshot requires 'golden_path'")
    name = _instance(args)
    result = _capture_frame(manager, name)
    actual_png = base64.b64decode(result["png_base64"])
    golden_png = Path(golden_path).read_bytes()
    comparison = compare_png_bytes(
        actual_png,
        golden_png,
        tolerance=int(args.get("tolerance", 0)),
        max_diff_ratio=float(args.get("max_diff_ratio", 0.0)),
    )
    comparison["instance"] = name
    comparison["golden_path"] = str(golden_path)
    return _json_result(comparison)


_HANDLERS: dict[str, Any] = {
    "game_launch": _tool_launch,
    "game_stop": _tool_stop,
    "game_restart": _tool_restart,
    "game_list_instances": _tool_list_instances,
    "game_tail_logs": _tool_tail_logs,
    "game_get_state": _rpc_forwarder("get_state"),
    "game_wait_until": _rpc_forwarder(
        "wait_until",
        ("screen", "fight_active", "modal_open", "min_frame", "side", "move_label", "min_round_wins", "timeout_ms"),
        timeout_key="timeout_ms",
        default_timeout_ms=_WAIT_UNTIL_DEFAULT_MS,
    ),
    "game_get_events": _rpc_forwarder("get_events", ("since_seq", "max_count")),
    "game_send_inputs": _tool_send_inputs,
    "game_send_macro": _tool_send_macro,
    "game_clear_inputs": _rpc_forwarder("clear_inputs", ("side",)),
    "game_pause": _rpc_forwarder("pause"),
    "game_resume": _rpc_forwarder("resume"),
    "game_step_frames": _tool_step_frames,
    "game_save_snapshot": _tool_save_snapshot,
    "game_load_snapshot": _tool_load_snapshot,
    "game_list_snapshots": _rpc_forwarder("list_snapshots"),
    "game_get_cvar": _tool_get_cvar,
    "game_set_cvar": _tool_set_cvar,
    "game_read_memory": _tool_read_memory,
    "game_screenshot": _tool_screenshot,
    "game_compare_screenshot": _tool_compare_screenshot,
}


def dispatch_tool(manager: Any, tool_name: str, arguments: dict) -> dict:
    """Execute one MCP tool against ``manager`` and return an MCP tool result.

    The result is always ``{"content": [blocks...], "isError": bool}``; tool
    failures are reported as ``isError: true`` with the message in a text
    block instead of raising.
    """
    args = dict(arguments) if isinstance(arguments, dict) else {}
    handler = _HANDLERS.get(tool_name)
    if handler is None:
        return {
            "content": [{"type": "text", "text": f"unknown tool: {tool_name!r}"}],
            "isError": True,
        }
    try:
        content = handler(manager, args)
    except Exception as exc:  # tool-level failures become isError results
        return {
            "content": [{"type": "text", "text": f"{type(exc).__name__}: {exc}"}],
            "isError": True,
        }
    return {"content": content, "isError": False}