#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace ssf2t {

// Registers the clean-exit finalizer once. With Detailed logging off, a normal process exit then
// discards this session's log; with it on, the log is kept. Call after logging is initialized.
void InstallSessionLogCleanup();

// Discards this session's log when Detailed logging is off. Idempotent and never deletes a log that
// already contains a CRASH REPORT. Call only on the normal exit through atexit, when no thread can still log.
void FinalizeSessionLog();

// The same policy for the window close, where guest threads still log: logging stays up, and on Windows, where the
// open log cannot be deleted, the next start removes it.
void DiscardSessionLogBeforeHardExit();
void RemoveDiscardedSessionLogs();

// Flushes before a hard exit. Loggers stay alive: a thread still running may log until the process ends.
void PrepareHardExit();

// The launcher and the game share one normal log. A relaunch hands the active log to the next
// process: Begin sets the inherited path, Cancel clears it when the relaunch fails, and the child
// takes it once the previous process has exited.
void BeginSessionLogHandoff();
void CancelSessionLogHandoff();

// The handoff as NAME=VALUE entries, for a relaunch that does not pass this process's environment on (open -a on
// macOS). Empty without a handoff, and on Windows, where the child inherits the environment.
std::vector<std::string> SessionLogHandoffEnvironment();

// Takes the inherited path only when it is a session log inside one of `allowed_folders`; anything
// else, including a path supplied by an unrelated process, is ignored.
std::optional<std::filesystem::path> TakeInheritedSessionLog(
    const std::vector<std::filesystem::path>& allowed_folders);

}  // namespace ssf2t
