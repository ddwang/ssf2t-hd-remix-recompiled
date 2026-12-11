#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ssf2t {

struct RelaunchCommand {
  std::string executable;
  std::vector<std::string> argv;
};

inline constexpr char kMacRelaunchDirectoryEnv[] = "SSF2T_RELAUNCH_CWD";

// LaunchServices starts the app with its own environment, not this process's, so whatever the next process must
// inherit goes through --env: the working directory and the `environment` entries (NAME=VALUE).
inline RelaunchCommand MakeMacBundleRelaunchCommand(std::string_view bundle,
                                                   const std::vector<std::string>& args,
                                                   std::string_view working_directory,
                                                   const std::vector<std::string>& environment = {}) {
  RelaunchCommand command{"/usr/bin/open", {"/usr/bin/open", "-n", "-a", std::string(bundle)}};
  if (!working_directory.empty()) {
    command.argv.emplace_back("--env");
    command.argv.emplace_back(std::string(kMacRelaunchDirectoryEnv) + "=" + std::string(working_directory));
  }
  for (const std::string& entry : environment) {
    command.argv.emplace_back("--env");
    command.argv.emplace_back(entry);
  }
  command.argv.emplace_back("--args");
  command.argv.insert(command.argv.end(), args.begin(), args.end());
  return command;
}

// Inside an AppImage the AppImage file is started again: this process runs from a mount that closes when it exits.
// `args` is this process's own command line.
inline std::optional<RelaunchCommand> MakeRelaunchCommand(std::vector<std::string> args, const char* appimage,
                                                          std::string_view self_executable,
                                                          std::string_view extra_arg) {
  const std::string executable = appimage && *appimage ? std::string(appimage) : std::string(self_executable);
  if (executable.empty() || args.empty()) {
    return std::nullopt;
  }
  args.front() = executable;
  args.emplace_back(extra_arg);
  return RelaunchCommand{executable, std::move(args)};
}

}  // namespace ssf2t
