// Authoritative conformance tests for src/test_rpc/event_bus.{h,cpp} (W1-events).
// Workers must NOT weaken or delete checks in this file.

#include <cstdio>
#include <string>

#include "test_rpc/contracts.h"
#include "test_rpc/event_bus.h"

namespace {

using namespace ssf2t::test_rpc;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

void TestRingBufferAndSeq() {
  EventBus bus(3);
  Check(bus.LatestSeq() == 0 && bus.Since(0).empty(), "empty bus starts at seq 0");

  const uint64_t s1 = bus.Push(10, "a", -1, "one");
  const uint64_t s2 = bus.Push(11, "b", 0, "two");
  const uint64_t s3 = bus.Push(12, "c", 1, "three");
  const uint64_t s4 = bus.Push(13, "d", -1, "four");
  Check(s1 == 1 && s2 == 2 && s3 == 3 && s4 == 4, "strictly monotonic seq");
  Check(bus.Since(0).size() == 3 && bus.LatestSeq() == 4, "bounded capacity 3 evicts oldest");

  const auto all = bus.Since(0);
  Check(all.size() == 3, "Since(0) returns 3 retained items");
  if (all.size() == 3) {
    Check(all[0].seq == 2 && all[0].type == "b", "oldest retained is seq 2");
    Check(all[1].seq == 3 && all[1].type == "c", "middle is seq 3");
    Check(all[2].seq == 4 && all[2].type == "d", "newest is seq 4");
  }

  const auto after2 = bus.Since(2);
  Check(after2.size() == 2 && after2[0].seq == 3 && after2[1].seq == 4, "Since(2) returns seq 3 and 4");

  const auto limited = bus.Since(0, 2);
  Check(limited.size() == 2 && limited[0].seq == 2 && limited[1].seq == 3, "max_count limits returned items");

  bus.Clear();
  Check(bus.Since(0).empty(), "Clear empties buffer");
  const uint64_t s5 = bus.Push(20, "e");
  Check(s5 == 5, "seq stays monotonic after Clear");
}

void TestStateDiffDetector() {
  EventBus bus(32);
  StateDiffDetector det;

  GameStateSnapshot s0;
  s0.frame = 100;
  s0.screen = ScreenKind::kMenu;
  det.Observe(s0, bus);
  Check(bus.Since(0).empty(), "baseline observation emits no transition events");

  // Transition to fight_active + P1 throws Hadoken
  GameStateSnapshot s1 = s0;
  s1.frame = 101;
  s1.screen = ScreenKind::kFightActive;
  s1.fighters[0].move_label = "Hadoken";
  det.Observe(s1, bus);

  auto ev1 = bus.Since(0);
  Check(ev1.size() == 2, "screen_changed + move_started emitted");
  bool saw_screen = false;
  bool saw_move = false;
  for (const auto& e : ev1) {
    if (e.type == "screen_changed" && e.previous == "menu" && e.detail == "fight_active") saw_screen = true;
    if (e.type == "move_started" && e.side == 0 && e.detail == "Hadoken") saw_move = true;
  }
  Check(saw_screen, "screen_changed details exact");
  Check(saw_move, "move_started details exact");

  // Holding same move on next frame must NOT re-emit
  GameStateSnapshot s2 = s1;
  s2.frame = 102;
  det.Observe(s2, bus);
  Check(bus.Since(0).size() == 2, "unchanged move does not duplicate move_started");

  // Move ends (empty) -> no move_started; P1 wins round; match_over flips true
  GameStateSnapshot s3 = s2;
  s3.frame = 200;
  s3.fighters[0].move_label.clear();
  s3.fighters[0].round_wins = 1;
  s3.match_over_flag = true;
  det.Observe(s3, bus);

  auto ev2 = bus.Since(2);
  bool saw_win = false;
  bool saw_over = false;
  for (const auto& e : ev2) {
    if (e.type == "round_won" && e.side == 0 && e.previous == "0" && e.detail == "1") saw_win = true;
    if (e.type == "match_over" && e.detail == "true") saw_over = true;
  }
  Check(saw_win, "round_won emitted on win increment");
  Check(saw_over, "match_over emitted on flag flip");
}

void TestWaitPredicates() {
  GameStateSnapshot s;
  s.frame = 50;
  s.screen = ScreenKind::kFightActive;
  s.fight_active = true;
  s.overlays.modal_open = false;
  s.fighters[0].move_label = "Shoryuken";
  s.fighters[0].round_wins = 1;
  s.fighters[1].move_label = "";

  Check(MatchesPredicate(s, WaitPredicate{}), "empty predicate matches");

  WaitPredicate p1;
  p1.screen = ScreenKind::kFightActive;
  p1.min_frame = 50;
  p1.modal_open = false;
  p1.fighter_side = 0;
  p1.move_label = "Shoryuken";
  p1.min_round_wins = 1;
  Check(MatchesPredicate(s, p1), "compound predicate matches");

  p1.min_frame = 51;
  Check(!MatchesPredicate(s, p1), "min_frame mismatch fails");

  WaitPredicate p2;
  p2.fighter_side = 1;
  p2.move_label = "Shoryuken";
  Check(!MatchesPredicate(s, p2), "wrong side fails");

  WaitPredicate p3;
  p3.fighter_side = 5;  // invalid side
  p3.move_label = "Shoryuken";
  Check(!MatchesPredicate(s, p3), "out-of-range side safely returns false");
}

}  // namespace

int main() {
  TestRingBufferAndSeq();
  TestStateDiffDetector();
  TestWaitPredicates();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_events_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
