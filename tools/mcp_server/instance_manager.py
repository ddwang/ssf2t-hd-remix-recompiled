"""Multi-instance process manager for SSF2T HD Remix test RPC servers.

Each :class:`ManagedInstance` owns an isolated directory, a game process launched
with ``--test_rpc_port=0`` (ephemeral) plus a port file it publishes once its RPC
server is up, and an :class:`~tools.mcp_server.rpc_client.RpcClient` used to talk to
it. :class:`InstanceManager` launches, looks up, calls, tails logs of, and stops many
instances by name.

Standard library only.
"""
from __future__ import annotations

import math
import os
import re
import subprocess
import threading
import time
from collections import deque
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any

from .rpc_client import RpcClient, discover_port_file

__all__ = ["LaunchConfig", "ManagedInstance", "InstanceManager"]

# Windows: create the child without a console window (no-op elsewhere).
_CREATE_NO_WINDOW = 0x08000000 if os.name == "nt" else 0

# Instance names become a directory under work_dir, so keep them to one plain path segment. Windows drops a
# trailing dot (aliasing "a." with "a") and opens a device for a name like NUL or com1.txt.
_INSTANCE_NAME_RE = re.compile(r"[A-Za-z0-9._-]{1,64}")
_WINDOWS_DEVICE_NAMES = frozenset(
    ["CON", "PRN", "AUX", "NUL"] + [f"{kind}{n}" for kind in ("COM", "LPT") for n in range(1, 10)]
)


def _validate_instance_name(name: str) -> None:
    if (
        not isinstance(name, str)
        or not _INSTANCE_NAME_RE.fullmatch(name)
        or name.endswith(".")
        or name.split(".")[0].upper() in _WINDOWS_DEVICE_NAMES
    ):
        raise ValueError(
            f"invalid instance name {name!r}: use 1-64 characters from A-Z, a-z, 0-9, '.', '_', '-', "
            "not ending in '.' and not a Windows device name such as NUL or COM1"
        )


def _absolute(path: Path | str) -> Path:
    """An absolute path, also for a file that does not exist yet (Path.resolve keeps such a
    path relative on Windows before Python 3.10)."""
    return Path(os.path.abspath(path))


def _resolve_executable(executable: str) -> str:
    """Make a path-like executable absolute (the child runs with cwd=inst_dir); leave a
    bare program name alone so it is still looked up on PATH."""
    has_sep = os.sep in executable or (os.altsep is not None and os.altsep in executable)
    if has_sep or Path(executable).exists():
        return str(_absolute(executable))
    return executable


@dataclass
class LaunchConfig:
    """Everything needed to launch one game instance."""

    executable: str
    extra_args: list[str] = field(default_factory=list)
    user_data_root: Path | None = None
    game_data_root: Path | None = None
    token: str = ""
    skip_launcher: bool = True
    startup_timeout: float = 15.0
    cwd: Path | None = None


@dataclass
class ManagedInstance:
    """Handles plus lifecycle state for a single launched instance."""

    name: str
    port: int
    process: subprocess.Popen[bytes] | None
    log_file: Path
    client: RpcClient | None = None
    config: LaunchConfig | None = None

    def is_running(self) -> bool:
        return self.process is not None and self.process.poll() is None

    def exit_code(self) -> int | None:
        """Return the process exit code, or ``None`` while still running / not started."""
        if self.process is None:
            return None
        return self.process.poll()


class InstanceManager:
    """Launch and control many named game instances under a shared work directory."""

    def __init__(self, work_dir: Path | str | None = None) -> None:
        # Resolve now: the child runs with cwd=inst_dir, so relative paths would re-anchor there.
        self._work_dir = _absolute(work_dir if work_dir is not None else Path.cwd() / "instances")
        self._instances: dict[str, ManagedInstance] = {}
        self._lock = threading.RLock()

    # -- launching ----------------------------------------------------------

    def launch(self, name: str, config: LaunchConfig) -> ManagedInstance:
        _validate_instance_name(name)
        if not (math.isfinite(config.startup_timeout) and config.startup_timeout > 0):
            raise ValueError(f"startup_timeout must be a positive number of seconds, not {config.startup_timeout!r}")
        with self._lock:
            # Windows directory names ignore case, so "P1" and "p1" would share one instance directory.
            for other in self._instances:
                if other != name and other.casefold() == name.casefold():
                    raise ValueError(f"instance name {name!r} differs only in case from instance {other!r}")
            if name in self._instances:
                # Also covers a dead instance: _stop_locked closes its stale client.
                self._stop_locked(name)

            inst_dir = self._work_dir / name
            inst_dir.mkdir(parents=True, exist_ok=True)

            port_file = inst_dir / "rpc_port.txt"
            log_file = inst_dir / "game.log"
            process_log = inst_dir / "process.log"
            self._remove_if_exists(port_file)

            # Every instance gets its own user-data directory so saves/settings never
            # leak between instances or into the user's real profile.
            if config.user_data_root is not None:
                user_data_dir = _absolute(config.user_data_root) / name
            else:
                user_data_dir = inst_dir / "user_data"
            user_data_dir.mkdir(parents=True, exist_ok=True)

            argv: list[str] = [_resolve_executable(config.executable)]
            argv.extend(config.extra_args)
            argv.append("--test_rpc_port=0")
            argv.append(f"--test_rpc_port_file={port_file}")
            argv.append(f"--log_file={log_file}")
            if config.token:
                argv.append(f"--test_rpc_token={config.token}")
            if config.skip_launcher:
                argv.append("--ssf2t_skip_launcher=true")
            argv.append(f"--user_data_root={user_data_dir}")
            if config.game_data_root is not None:
                argv.append(f"--game_data_root={_absolute(config.game_data_root)}")

            cwd = Path(config.cwd) if config.cwd is not None else inst_dir
            cwd.mkdir(parents=True, exist_ok=True)

            popen_kwargs: dict[str, Any] = {"cwd": str(cwd)}
            if _CREATE_NO_WINDOW:
                popen_kwargs["creationflags"] = _CREATE_NO_WINDOW
            # Capture the child's console output separately from its own log_file so
            # the two never contend on the same handle.
            with open(process_log, "ab") as proc_out:
                popen_kwargs["stdout"] = proc_out
                popen_kwargs["stderr"] = subprocess.STDOUT
                process = subprocess.Popen(argv, **popen_kwargs)

            client: RpcClient | None = None
            try:
                port = self._wait_for_port(port_file, process, config.startup_timeout)
                # Per-call socket timeout uses the client default (DEFAULT_TIMEOUT);
                # blocking RPCs pass their own longer timeout per call.
                client = RpcClient("127.0.0.1", port, token=config.token)
                self._verify_ping(client, process, config.startup_timeout)
            except Exception:
                # Clean up a half-started instance so it never lingers in the registry.
                if client is not None:
                    client.close()
                self._terminate(process)
                raise

            instance = ManagedInstance(
                name=name,
                port=port,
                process=process,
                log_file=log_file,
                client=client,
                config=config,
            )
            self._instances[name] = instance
            return instance

    def _wait_for_port(
        self, port_file: Path, process: subprocess.Popen[bytes], timeout: float
    ) -> int:
        """Wait for the RPC port file via :func:`discover_port_file`, but re-check the
        child process between short polls so a premature exit fails fast instead of
        burning the whole startup timeout."""
        deadline = time.monotonic() + timeout
        while True:
            if process.poll() is not None:
                raise RuntimeError(
                    f"process exited prematurely (code {process.returncode}) "
                    "before publishing its RPC port"
                )
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError(
                    f"timed out after {timeout}s waiting for RPC port file {port_file}"
                )
            try:
                return discover_port_file(
                    port_file, timeout=min(remaining, 0.2)
                )
            except TimeoutError:
                continue

    def _verify_ping(
        self, client: RpcClient, process: subprocess.Popen[bytes], timeout: float
    ) -> Any:
        deadline = time.monotonic() + timeout
        last: Exception | None = None
        while time.monotonic() < deadline:
            if process.poll() is not None:
                raise RuntimeError(
                    f"process exited prematurely (code {process.returncode}) "
                    "before answering ping"
                )
            try:
                return client.call("ping", timeout=2.0)
            except Exception as exc:  # server not accepting yet; keep probing
                last = exc
                time.sleep(0.1)
        raise RuntimeError(f"ping verification failed: {last}")

    @staticmethod
    def _remove_if_exists(path: Path) -> None:
        try:
            path.unlink(missing_ok=True)
        except OSError:
            pass

    # -- lookup / call ------------------------------------------------------

    def get(self, name: str = "default") -> ManagedInstance:
        with self._lock:
            if name not in self._instances:
                raise KeyError(name)
            return self._instances[name]

    def call(
        self,
        name: str,
        method: str,
        params: dict | list | None = None,
        timeout: float | None = None,
    ) -> Any:
        instance = self.get(name)
        client = instance.client
        if client is None:
            raise RuntimeError(
                f"instance {name!r} is stopped (no RPC connection); launch or restart it first"
            )
        return client.call(method, params=params, timeout=timeout)

    def list_instances(self) -> list[dict[str, Any]]:
        with self._lock:
            return [
                {
                    "name": name,
                    "pid": inst.process.pid if inst.process is not None else None,
                    "port": inst.port,
                    "running": inst.is_running(),
                    "exit_code": inst.exit_code(),
                    "log_file": str(inst.log_file) if inst.log_file else None,
                }
                for name, inst in self._instances.items()
            ]

    def tail_logs(self, name: str = "default", max_lines: int = 50) -> list[str]:
        instance = self.get(name)
        log_file = instance.log_file
        if log_file is None or not log_file.exists():
            return []
        try:
            if max_lines <= 0:
                return log_file.read_text(encoding="utf-8", errors="replace").splitlines()
            with open(log_file, encoding="utf-8", errors="replace") as fh:
                lines = deque(fh, maxlen=max_lines)
            return [line.rstrip("\r\n") for line in lines]
        except OSError:
            return []

    # -- stopping -----------------------------------------------------------

    def stop(self, name: str = "default") -> None:
        with self._lock:
            self._stop_locked(name)

    def restart(self, name: str = "default") -> ManagedInstance:
        with self._lock:
            inst = self.get(name)
            if inst.config is None:
                raise RuntimeError(f"instance {name!r} has no saved LaunchConfig")
            cfg = inst.config
            self._stop_locked(name)
            return self.launch(name, cfg)

    def stop_all(self) -> None:
        with self._lock:
            for name in list(self._instances.keys()):
                self._stop_locked(name)

    def _stop_locked(self, name: str) -> None:
        instance = self._instances.get(name)
        if instance is None:
            return
        # Prefer a graceful in-band quit so the game can flush/save.
        if instance.client is not None and instance.is_running():
            try:
                instance.client.call("request_quit", timeout=2.0)
            except Exception:
                pass
        self._terminate(instance.process)
        if instance.client is not None:
            try:
                instance.client.close()
            except Exception:
                pass
            # Drop the client so a later call() fails clearly instead of reconnecting
            # to a port that is dead or reused by another process.
            instance.client = None
        # The record stays in the registry so get()/list_instances() still report it
        # (now not running) until it is relaunched or explicitly removed.

    @staticmethod
    def _terminate(process: subprocess.Popen[bytes] | None) -> None:
        if process is None:
            return
        if process.poll() is not None:
            return
        try:
            process.wait(timeout=3.0)
            return
        except subprocess.TimeoutExpired:
            pass
        process.terminate()
        try:
            process.wait(timeout=2.0)
            return
        except subprocess.TimeoutExpired:
            pass
        process.kill()
        try:
            process.wait(timeout=2.0)
        except subprocess.TimeoutExpired:
            pass