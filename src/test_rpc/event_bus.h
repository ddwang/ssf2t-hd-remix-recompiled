#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include "test_rpc/contracts.h"

namespace ssf2t::test_rpc {

// Evaluates whether `state` satisfies all populated fields in `predicate`.
// An empty predicate (no optional fields set) returns true.
bool MatchesPredicate(const GameStateSnapshot& state, const WaitPredicate& predicate);

// Thread-safe bounded FIFO of game events with strictly monotonic sequence numbers (starting at 1).
class EventBus {
 public:
  explicit EventBus(size_t capacity = 256);

  // Appends an event, assigns the next monotonic `seq`, and evicts the oldest if full.
  // Returns the assigned sequence number.
  uint64_t Push(uint32_t frame, std::string type, int side = -1, std::string detail = {}, std::string previous = {});

  // Returns all retained events with `seq > since_seq` in ascending sequence order (up to `max_count`, 0 = unlimited).
  // `latest_seq`, when given, receives LatestSeq() read under the same lock, so it never names an unreturned event
  // pushed after the scan.
  std::vector<EventRecord> Since(uint64_t since_seq, size_t max_count = 0, uint64_t* latest_seq = nullptr) const;

  // Returns the latest assigned sequence number (0 if none pushed yet).
  uint64_t LatestSeq() const;

  void Clear();

 private:
  mutable std::mutex mutex_;
  size_t capacity_;
  std::deque<EventRecord> buffer_;
  uint64_t next_seq_ = 1;
};

// Compares consecutive GameStateSnapshots and emits state-transition events onto an EventBus:
//   - "screen_changed": detail = new screen name, previous = old screen name
//   - "move_started":   side = 0|1, detail = non-empty move_label whenever move_label transitions from empty or another label
//   - "round_won":      side = 0|1, detail = std::to_string(new_wins), previous = std::to_string(old_wins) when round_wins increases
//   - "match_over":     detail = "true" when match_over_flag transitions false -> true
class StateDiffDetector {
 public:
  // First call records baseline without emitting transition events.
  void Observe(const GameStateSnapshot& current, EventBus& bus);

 private:
  bool has_last_ = false;
  ScreenKind last_screen_ = ScreenKind::kUnknown;
  std::array<std::string, 2> last_move_label_{};
  std::array<int, 2> last_round_wins_{0, 0};
  bool last_match_over_flag_ = false;
};

}  // namespace ssf2t::test_rpc
