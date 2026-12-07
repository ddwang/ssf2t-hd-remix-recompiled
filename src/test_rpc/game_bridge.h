#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "game_files.h"
#include "netplay/guest_simulation.h"
#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

// Callbacks supplied by SuperStreetFighterApp so game_bridge stays decoupled from ReXApp internals.
struct AppBridgeCallbacks {
  GuestVersion guest = GuestVersion::kBase013;
  std::function<void*()> native_window_handle;
  std::function<OverlayState()> read_overlays;
  std::function<std::filesystem::path()> active_log_file;
  std::function<void()> request_quit;
};

// Starts the loopback Test RPC server if `--test_rpc_port` >= 0 or `--test_rpc_port_file` is non-empty.
// Idempotent: calling again updates callbacks (e.g. launcher -> post-setup transition) without restarting the socket.
void StartGameTestRpc(AppBridgeCallbacks callbacks);

// Stops the loopback Test RPC server cleanly and cancels any blocked wait_until calls.
void StopGameTestRpc();

// Called once per frame from netplay_hook.cpp FramePump (all screens: menu, char select, VS, fight).
// Feeds StateDiffDetector for event recording and wakes any active wait_until waiters via OnFrameTick.
void OnGameFramePump();

// Called inside netplay_hook.cpp FightStep<G> when inside a fight simulation step.
// Returns true if Test RPC handled advancing the step itself (e.g., paused or step_frames/snapshot replay),
// or false to let the normal FightStep proceed (with any injected P1/P2 inputs already written).
template <typename G>
bool OnGameFightStep(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls);

extern template bool OnGameFightStep<netplay::Base013Netplay>(PPCContext&, uint8_t*, const netplay::GuestCalls&);
#if SSF2T_TITLE_UPDATE_IMAGE
extern template bool OnGameFightStep<netplay::TitleUpdate023Netplay>(PPCContext&, uint8_t*,
                                                                     const netplay::GuestCalls&);
#endif

}  // namespace ssf2t::test_rpc
