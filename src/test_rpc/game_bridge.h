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

// What the sim-step hook does with an offline fight frame.
enum class FightStepAction {
  kRun,   // run the normal step (any queued P1/P2 inputs are already set)
  kHold,  // paused: skip the step, and the frame tail's simulation work with it (the frame is already uncounted)
};

// Starts the loopback Test RPC server if `--test_rpc_port` >= 0 or `--test_rpc_port_file` is non-empty.
// Idempotent: calling again updates callbacks (e.g. launcher -> post-setup transition) without restarting the socket.
void StartGameTestRpc(AppBridgeCallbacks callbacks);

// Stops the loopback Test RPC server cleanly and cancels any blocked wait_until calls.
void StopGameTestRpc();

// Called once per presented frame from window_host.cpp's VdSwap hook (every screen: menu, select, VS, fight).
// Feeds StateDiffDetector for event recording and wakes any active wait_until waiters via OnFrameTick.
void OnGamePresentedFrame();

// Called from netplay_hook.cpp FightStep<G> for each offline fight frame, after the rollback and Player Match paths.
// Services snapshot commands, applies the pause/step gate and sets queued P1/P2 inputs.
template <typename G>
FightStepAction OnGameFightStep(PPCContext& ctx, uint8_t* base, const netplay::GuestCalls& calls);

// Called from netplay_hook.cpp after each fight frame's step, offline or online, before its frame is presented. `held`
// says the step was skipped (kHold).
template <typename G>
void OnGameFightStepped(const uint8_t* base, bool held);

extern template FightStepAction OnGameFightStep<netplay::Base013Netplay>(PPCContext&, uint8_t*,
                                                                         const netplay::GuestCalls&);
extern template void OnGameFightStepped<netplay::Base013Netplay>(const uint8_t*, bool);
#if SSF2T_TITLE_UPDATE_IMAGE
extern template void OnGameFightStepped<netplay::TitleUpdate023Netplay>(const uint8_t*, bool);
extern template FightStepAction OnGameFightStep<netplay::TitleUpdate023Netplay>(PPCContext&, uint8_t*,
                                                                                const netplay::GuestCalls&);
#endif

}  // namespace ssf2t::test_rpc
