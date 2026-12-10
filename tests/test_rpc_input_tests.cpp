// Authoritative conformance tests for src/test_rpc/input_script.{h,cpp} (W1-input).
// Workers must NOT weaken or delete checks in this file.

#include <cstdio>
#include <string>
#include <vector>

#include "character/evil_ryu_moves.h"
#include "test_rpc/contracts.h"
#include "test_rpc/input_script.h"

namespace {

using namespace ssf2t::test_rpc;

int g_failures = 0;

void Check(bool cond, const char* what) {
  if (cond) return;
  std::printf("FAIL: %s\n", what);
  ++g_failures;
}

// The symbolic checks below pass for any bit layout, so pin the layout to the game's own pad code.
void TestDirectionBitsMatchGuestPad() {
  Check(ssf2t::character::MirrorDirections(kDirLeft) == kDirRight, "left/right are the bits the guest mirrors");
  Check(ssf2t::character::MirrorDirections(kDirRight) == kDirLeft, "right mirrors to left");
  Check(ssf2t::character::MirrorDirections(kDirUp | kDirDown) == (kDirUp | kDirDown), "up/down never mirror");
  Check(kDirRight == 0x1 && kDirLeft == 0x2 && kDirDown == 0x4 && kDirUp == 0x8, "CPS pad order R/L/D/U");
}

void TestParseInputTokens() {
  std::string err;
  auto w1 = ParseInputTokens({"F", "HP"}, true, &err);
  Check(w1.has_value() && *w1 == (kDirRight | kBtnHP), "facing right: F+HP -> Right|HP");

  auto w2 = ParseInputTokens({"f", "hp"}, false, &err);
  Check(w2.has_value() && *w2 == (kDirLeft | kBtnHP), "facing left: F+HP -> Left|HP");

  auto w3 = ParseInputTokens({"DB", "lk"}, true, &err);
  Check(w3.has_value() && *w3 == (kDirDown | kDirLeft | kBtnLK), "facing right: DB+LK -> Down|Left|LK");

  auto w4 = ParseInputTokens({"db", "LK"}, false, &err);
  Check(w4.has_value() && *w4 == (kDirDown | kDirRight | kBtnLK), "facing left: DB+LK -> Down|Right|LK");

  auto w5 = ParseInputTokens({"3P"}, true, &err);
  Check(w5.has_value() && *w5 == (kBtnLP | kBtnMP | kBtnHP), "3P expands to LP|MP|HP");

  auto w6 = ParseInputTokens({"3k", "start"}, true, &err);
  Check(w6.has_value() && *w6 == (kBtnLK | kBtnMK | kBtnHK | kBtnStart), "3K+START");
  // The guest's own values, so a wrong constant fails here.
  Check(kBtnLP == 0x10 && kBtnMP == 0x20 && kBtnHP == 0x40, "punch bits");
  Check(kBtnLK == 0x80 && kBtnMK == 0x100 && kBtnHK == 0x200, "kick bits");
  Check(kBtnStart == 0x8000, "START bit");

  auto w7 = ParseInputTokens({"N"}, true, &err);
  Check(w7.has_value() && *w7 == 0, "N -> 0");

  auto w8 = ParseInputTokens({}, true, &err);
  Check(w8.has_value() && *w8 == 0, "empty token list -> 0");

  auto bad = ParseInputTokens({"F", "NOT_A_BUTTON"}, true, &err);
  Check(!bad.has_value() && !err.empty(), "unknown token fails with error");
}

void TestCompileMotionMacros() {
  std::string err;

  // QCF facing right: D, D|R, R|HP
  {
    auto steps = CompileMotionMacro("qcf", "HP", true, 45, 2, &err);
    Check(steps.has_value() && steps->size() == 3, "qcf has 3 steps");
    if (steps && steps->size() == 3) {
      Check((*steps)[0].word == kDirDown && (*steps)[0].frames == 2, "qcf step 0 D");
      Check((*steps)[1].word == (kDirDown | kDirRight) && (*steps)[1].frames == 2, "qcf step 1 DF");
      Check((*steps)[2].word == (kDirRight | kBtnHP) && (*steps)[2].frames == 2, "qcf step 2 F+HP");
    }
  }

  // QCF facing left: D, D|L, L|LP
  {
    auto steps = CompileMotionMacro("QCF", "lp", false, 45, 3, &err);
    Check(steps.has_value() && steps->size() == 3, "qcf left has 3 steps");
    if (steps && steps->size() == 3) {
      Check((*steps)[0].word == kDirDown && (*steps)[0].frames == 3, "qcf left step 0");
      Check((*steps)[1].word == (kDirDown | kDirLeft) && (*steps)[1].frames == 3, "qcf left step 1");
      Check((*steps)[2].word == (kDirLeft | kBtnLP) && (*steps)[2].frames == 3, "qcf left step 2");
    }
  }

  // DP facing right: R, D, D|R|HP
  {
    auto steps = CompileMotionMacro("dp", "HP", true, 45, 2, &err);
    Check(steps.has_value() && steps->size() == 3, "dp has 3 steps");
    if (steps && steps->size() == 3) {
      Check((*steps)[0].word == kDirRight, "dp step 0 F");
      Check((*steps)[1].word == kDirDown, "dp step 1 D");
      Check((*steps)[2].word == (kDirDown | kDirRight | kBtnHP), "dp step 2 DF+HP");
    }
  }

  // Charge BF facing right: hold L for 50 frames, then R|HP
  {
    auto steps = CompileMotionMacro("charge_bf", "HP", true, 50, 2, &err);
    Check(steps.has_value() && steps->size() == 2, "charge_bf has 2 steps");
    if (steps && steps->size() == 2) {
      Check((*steps)[0].word == kDirLeft && (*steps)[0].frames == 50, "charge_bf hold B 50f");
      Check((*steps)[1].word == (kDirRight | kBtnHP) && (*steps)[1].frames == 2, "charge_bf F+HP");
    }
  }

  // Charge DU: hold D for default 45 when 0 passed, then U|HK
  {
    auto steps = CompileMotionMacro("charge_du", "HK", true, 0, 2, &err);
    Check(steps.has_value() && steps->size() == 2, "charge_du has 2 steps");
    if (steps && steps->size() == 2) {
      Check((*steps)[0].word == kDirDown && (*steps)[0].frames == 45, "charge_du default 45f");
      Check((*steps)[1].word == (kDirUp | kBtnHK), "charge_du U+HK");
    }
  }

  // Super QCFx2: D, DF, F, N, D, DF, F+btn
  {
    auto steps = CompileMotionMacro("super_qcf2", "HP", true, 45, 2, &err);
    Check(steps.has_value() && steps->size() == 7, "super_qcf2 has 7 steps");
    if (steps && steps->size() == 7) {
      Check((*steps)[3].word == 0, "super_qcf2 middle neutral");
      Check((*steps)[6].word == (kDirRight | kBtnHP), "super_qcf2 final F+HP");
    }
  }

  // Raging Demon: LP, N, LP, N, F, LK, HP
  {
    auto steps = CompileMotionMacro("raging_demon", "", true, 45, 2, &err);
    Check(steps.has_value() && steps->size() == 7, "raging_demon has 7 steps");
    if (steps && steps->size() == 7) {
      Check((*steps)[0].word == kBtnLP && (*steps)[1].word == 0 && (*steps)[2].word == kBtnLP &&
                (*steps)[3].word == 0 && (*steps)[4].word == kDirRight && (*steps)[5].word == kBtnLK &&
                (*steps)[6].word == kBtnHP,
            "raging_demon exact sequence");
    }
  }

  // Ashura Senku back_3K facing right: B(L), D, DB(D|L)+3K
  {
    auto steps = CompileMotionMacro("ashura_senku", "back_3K", true, 45, 2, &err);
    Check(steps.has_value() && steps->size() == 3, "ashura_senku has 3 steps");
    if (steps && steps->size() == 3) {
      Check((*steps)[0].word == kDirLeft, "ashura back step 0 B");
      Check((*steps)[1].word == kDirDown, "ashura back step 1 D");
      Check((*steps)[2].word == (kDirDown | kDirLeft | kBtnLK | kBtnMK | kBtnHK), "ashura back step 2 DB+3K");
    }
  }

  // Invalid macro name
  {
    auto bad = CompileMotionMacro("not_a_macro", "HP", true, 45, 2, &err);
    Check(!bad.has_value() && !err.empty(), "unknown macro returns nullopt");
  }
}

void TestInputScriptQueue() {
  InputScriptQueue q;
  Check(!q.Enqueue(-1, {{kBtnLP, 2}}), "negative side rejected");
  Check(!q.Enqueue(2, {{kBtnLP, 2}}), "side >= 2 rejected");
  Check(q.Enqueue(0, {{kDirDown, 2}, {0, 0}, {kBtnHP, 1}}), "enqueue side 0 skips 0-frame steps");
  Check(q.RemainingFrames(0) == 3 && q.RemainingFrames(1) == 0, "remaining frames accurate");

  Check(q.PopFrame(0) == kDirDown, "pop 1");
  Check(q.PopFrame(0) == kDirDown, "pop 2");
  Check(q.PopFrame(0) == kBtnHP, "pop 3");
  Check(!q.PopFrame(0).has_value(), "pop empty returns nullopt");
  Check(q.RemainingFrames(0) == 0, "queue empty after drain");

  // Append vs replace
  q.Enqueue(1, {{kBtnLK, 2}}, false);
  q.Enqueue(1, {{kBtnHK, 2}}, false);
  Check(q.RemainingFrames(1) == 4, "append accumulates");
  q.Enqueue(1, {{kBtnMP, 1}}, true);
  Check(q.RemainingFrames(1) == 1 && q.PopFrame(1) == kBtnMP, "replace clears previous");

  // Clear all
  q.Enqueue(0, {{kBtnLP, 5}});
  q.Enqueue(1, {{kBtnLK, 5}});
  q.Clear(-1);
  Check(q.RemainingFrames(0) == 0 && q.RemainingFrames(1) == 0, "Clear(-1) clears both sides");
}

}  // namespace

int main() {
  TestDirectionBitsMatchGuestPad();
  TestParseInputTokens();
  TestCompileMotionMacros();
  TestInputScriptQueue();
  if (g_failures == 0) {
    std::printf("PASS test_rpc_input_tests\n");
    return 0;
  }
  std::printf("FAILED %d checks\n", g_failures);
  return 1;
}
