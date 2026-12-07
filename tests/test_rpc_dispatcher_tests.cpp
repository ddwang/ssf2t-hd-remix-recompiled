// Authoritative conformance & loopback integration tests for src/test_rpc/rpc_dispatcher.{h,cpp} (W2-dispatch).
// Spins up a real 127.0.0.1 LoopbackServer + RpcDispatcher + FakeRuntimeBridge and tests every RPC method.
// Workers must NOT weaken or delete checks in this file.

#include <cstdio>
#include <string>

#include "../tests/test_rpc_fake_bridge.h"
#include "../tests/test_rpc_socket_client.h"
#include "test_rpc/contracts.h"
#include "test_rpc/loopback_server.h"
#include "test_rpc/rpc_dispatcher.h"
#include "updater/json.h"

namespace {

using namespace ssf2t::test_rpc;
using ssf2t::test_rpc::testing::CloseSock;
using ssf2t::test_rpc::testing::ConnectLoopback;
using ssf2t::test_rpc::testing::FakeBridgeOptions;
using ssf2t::test_rpc::testing::FakeRuntimeBridge;
using ssf2t::test_rpc::testing::kBadSock;
using ssf2t::test_rpc::testing::SendLineAndReadReply;
using ssf2t::test_rpc::testing::Sock;
namespace json = trg::update::json;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

std::optional<json::Value> RpcCall(Sock s, const std::string& req_json) {
  return json::Parse(SendLineAndReadReply(s, req_json));
}

void TestFullDispatcherOverTcp() {
  FakeBridgeOptions opts;
  opts.build_info.version = "0.4.0-test";
  opts.build_info.build_config = "Debug";
  opts.build_info.guest = GuestImageKind::kBase013;
  opts.build_info.pid = 4242;
  opts.build_info.uptime_ms = 9001;
  FakeRuntimeBridge bridge(std::move(opts));
  RpcDispatcherConfig dcfg;
  dcfg.auth_token = "secret123";
  RpcDispatcher dispatcher(bridge, dcfg);
  bridge.SetDispatcher(&dispatcher);
  dispatcher.OnFrameTick(bridge.ReadState());  // baseline

  LoopbackServer server;
  LoopbackServerConfig scfg;
  scfg.port = 0;
  scfg.io_timeout_ms = 500;
  std::string err;
  Check(server.Start(scfg, [&](std::string_view line) { return dispatcher.HandleLine(line); }, &err),
        "loopback server starts");
  if (!server.IsRunning()) return;

  Sock c = ConnectLoopback(server.BoundPort());
  Check(c != kBadSock, "connected to loopback server");
  if (c == kBadSock) {
    server.Stop();
    return;
  }

  // 1. Auth rejection when token missing/wrong
  {
    auto r = RpcCall(c, R"({"jsonrpc":"2.0","id":1,"method":"ping"})");
    Check(r && r->Find("error") && r->Find("error")->Find("code")->AsInt64() == ErrorCode::kUnauthorized,
          "missing token returns kUnauthorized");
  }

  // 2. Ping & get_build_info & get_capabilities
  {
    auto r = RpcCall(c, R"({"jsonrpc":"2.0","id":2,"method":"ping","token":"secret123"})");
    Check(r && r->Find("result") && r->Find("result")->Find("pong")->AsBool() == true, "ping succeeds");

    auto b = RpcCall(c, R"({"jsonrpc":"2.0","id":3,"method":"get_build_info","token":"secret123"})");
    Check(b && b->Find("result") && b->Find("result")->Find("guest")->AsString() == "base013", "get_build_info");

    auto cap = RpcCall(c, R"({"jsonrpc":"2.0","id":4,"method":"get_capabilities","token":"secret123"})");
    Check(cap && cap->Find("result") && cap->Find("result")->Find("methods")->IsArray(), "get_capabilities");
  }

  // 3. Pause + send_macro(qcf, HP) + step_frames -> Hadoken + move_started event
  {
    auto p = RpcCall(c, R"({"jsonrpc":"2.0","id":5,"method":"pause","token":"secret123"})");
    Check(p && p->Find("result") && p->Find("result")->Find("paused")->AsBool() == true, "pause");

    auto m = RpcCall(
        c, R"({"jsonrpc":"2.0","id":6,"method":"send_macro","params":{"side":0,"macro":"qcf","button":"HP","step_frames":2},"token":"secret123"})");
    Check(m && m->Find("result") && m->Find("result")->Find("queued_frames")->AsInt64() == 6,
          "send_macro qcf queues 6 frames");

    auto st = RpcCall(c, R"({"jsonrpc":"2.0","id":7,"method":"step_frames","params":{"count":6},"token":"secret123"})");
    Check(st && st->Find("result") && st->Find("result")->Find("state")->Find("frame")->AsInt64() == 106,
          "step_frames advances to 106");
    Check(st && st->Find("result")->Find("state")->Find("fighters")->At(0)->Find("move_label")->AsString() == "Hadoken",
          "step_frames triggers Hadoken");

    auto ev = RpcCall(c, R"({"jsonrpc":"2.0","id":8,"method":"get_events","params":{"since_seq":0},"token":"secret123"})");
    Check(ev && ev->Find("result") && ev->Find("result")->Find("events")->AsArray().size() >= 1,
          "get_events recorded move_started");
  }

  // 4. wait_until already satisfied returns immediately
  {
    auto w = RpcCall(
        c, R"({"jsonrpc":"2.0","id":9,"method":"wait_until","params":{"screen":"fight_active","side":0,"move_label":"Hadoken","timeout_ms":500},"token":"secret123"})");
    Check(w && w->Find("result") && w->Find("result")->Find("matched")->AsBool() == true,
          "wait_until matches immediately");
  }

  // 5. Snapshots save/list/load
  {
    auto sv = RpcCall(c, R"({"jsonrpc":"2.0","id":10,"method":"save_snapshot","params":{"name":"mid_round"},"token":"secret123"})");
    Check(sv && sv->Find("result") && sv->Find("result")->Find("name")->AsString() == "mid_round", "save_snapshot");

    auto ls = RpcCall(c, R"({"jsonrpc":"2.0","id":11,"method":"list_snapshots","token":"secret123"})");
    Check(ls && ls->Find("result") && ls->Find("result")->Find("snapshots")->AsArray().size() == 1, "list_snapshots");

    RpcCall(c, R"({"jsonrpc":"2.0","id":12,"method":"step_frames","params":{"count":5},"token":"secret123"})");
    auto ld = RpcCall(c, R"({"jsonrpc":"2.0","id":13,"method":"load_snapshot","params":{"name":"mid_round"},"token":"secret123"})");
    Check(ld && ld->Find("result") && ld->Find("result")->Find("loaded")->AsBool() == true, "load_snapshot");
    auto gs = RpcCall(c, R"({"jsonrpc":"2.0","id":14,"method":"get_state","token":"secret123"})");
    Check(gs && gs->Find("result") && gs->Find("result")->Find("frame")->AsInt64() == 106,
          "load_snapshot restored frame 106");
  }

  // 6. CVars & memory read & UI key
  {
    auto sc = RpcCall(
        c, R"({"jsonrpc":"2.0","id":15,"method":"set_cvar","params":{"name":"ssf2t_show_move_overlay","value":"true"},"token":"secret123"})");
    Check(sc && sc->Find("result") && sc->Find("result")->Find("value")->AsString() == "true", "set_cvar");

    auto gc = RpcCall(
        c, R"({"jsonrpc":"2.0","id":16,"method":"get_cvar","params":{"name":"ssf2t_show_move_overlay"},"token":"secret123"})");
    Check(gc && gc->Find("result") && gc->Find("result")->Find("value")->AsString() == "true", "get_cvar");

    auto mem = RpcCall(
        c, R"({"jsonrpc":"2.0","id":17,"method":"read_guest_memory","params":{"address":2197815296,"length":2},"token":"secret123"})");
    Check(mem && mem->Find("result") && mem->Find("result")->Find("hex")->AsString() == "1234", "read_guest_memory hex");

    auto uk = RpcCall(c, R"({"jsonrpc":"2.0","id":18,"method":"send_ui_key","params":{"key":"F5","hold_frames":2},"token":"secret123"})");
    Check(uk && uk->Find("result") && bridge.last_ui_key_ == "F5" && bridge.last_ui_hold_ == 2, "send_ui_key");
  }

  // 7. capture_frame (cropped PNG base64) + logs + launcher_play + unknown method
  {
    auto cf = RpcCall(
        c, R"({"jsonrpc":"2.0","id":19,"method":"capture_frame","params":{"crop":{"x":1,"y":1,"width":2,"height":2}},"token":"secret123"})");
    Check(cf && cf->Find("result") && cf->Find("result")->Find("width")->AsInt64() == 2 &&
              cf->Find("result")->Find("height")->AsInt64() == 2 &&
              !cf->Find("result")->Find("png_base64")->AsString().empty(),
          "capture_frame returns 2x2 base64 PNG");

    auto lg = RpcCall(c, R"({"jsonrpc":"2.0","id":20,"method":"get_recent_logs","params":{"max_lines":2},"token":"secret123"})");
    Check(lg && lg->Find("result") && lg->Find("result")->Find("lines")->AsArray().size() == 2, "get_recent_logs");

    auto lp = RpcCall(c, R"({"jsonrpc":"2.0","id":21,"method":"launcher_play","token":"secret123"})");
    Check(lp && lp->Find("result") && bridge.launcher_play_called_, "launcher_play");

    auto nf = RpcCall(c, R"({"jsonrpc":"2.0","id":22,"method":"no_such_method","token":"secret123"})");
    Check(nf && nf->Find("error") && nf->Find("error")->Find("code")->AsInt64() == ErrorCode::kMethodNotFound,
          "unknown method -> kMethodNotFound");
  }

  CloseSock(c);
  dispatcher.CancelWaiters();
  server.Stop();
}

}  // namespace

int main() {
  ssf2t::test_rpc::testing::InitSocketsForTest();
  TestFullDispatcherOverTcp();
#if defined(_WIN32)
  WSACleanup();
#endif
  if (g_failures == 0) {
    std::printf("PASS test_rpc_dispatcher_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
