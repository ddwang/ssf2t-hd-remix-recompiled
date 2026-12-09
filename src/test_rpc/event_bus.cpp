#include "test_rpc/event_bus.h"

#include <string>
#include <utility>

namespace ssf2t::test_rpc {

// ---------------------------------------------------------------------------
// MatchesPredicate
// ---------------------------------------------------------------------------
bool MatchesPredicate(const GameStateSnapshot& state, const WaitPredicate& predicate) {
  if (predicate.screen && *predicate.screen != state.screen) {
    return false;
  }
  if (predicate.fight_active && *predicate.fight_active != state.fight_active) {
    return false;
  }
  if (predicate.modal_open && *predicate.modal_open != state.overlays.modal_open) {
    return false;
  }
  if (predicate.min_frame && state.frame < *predicate.min_frame) {
    return false;
  }

  // Resolve the fighter side: default to side 0; reject out-of-range sides.
  int side = 0;
  if (predicate.fighter_side) {
    const int requested = *predicate.fighter_side;
    if (requested < 0 || requested > 1) {
      return false;
    }
    side = requested;
  }

  if (predicate.move_label && state.fighters[static_cast<size_t>(side)].move_label != *predicate.move_label) {
    return false;
  }
  if (predicate.min_round_wins &&
      state.fighters[static_cast<size_t>(side)].round_wins < *predicate.min_round_wins) {
    return false;
  }

  return true;
}

// ---------------------------------------------------------------------------
// EventBus
// ---------------------------------------------------------------------------
EventBus::EventBus(size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

uint64_t EventBus::Push(uint32_t frame, std::string type, int side, std::string detail, std::string previous) {
  std::lock_guard<std::mutex> lock(mutex_);
  const uint64_t seq = next_seq_++;
  EventRecord record;
  record.seq = seq;
  record.frame = frame;
  record.type = std::move(type);
  record.side = side;
  record.detail = std::move(detail);
  record.previous = std::move(previous);

  buffer_.push_back(std::move(record));
  if (buffer_.size() > capacity_) {
    buffer_.pop_front();  // evict the oldest
  }
  return seq;
}

std::vector<EventRecord> EventBus::Since(uint64_t since_seq, size_t max_count, uint64_t* latest_seq) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (latest_seq != nullptr) *latest_seq = next_seq_ - 1;
  std::vector<EventRecord> out;
  for (const EventRecord& record : buffer_) {
    if (record.seq <= since_seq) continue;
    out.push_back(record);
    if (max_count > 0 && out.size() >= max_count) break;
  }
  return out;
}

uint64_t EventBus::LatestSeq() const {
  std::lock_guard<std::mutex> lock(mutex_);
  // next_seq_ starts at 1, so one less than the next assignment is the latest
  // assigned sequence (0 when nothing has been pushed yet).
  return next_seq_ - 1;
}

void EventBus::Clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  buffer_.clear();
  // next_seq_ is intentionally NOT reset: sequence numbers stay monotonic.
}

// ---------------------------------------------------------------------------
// StateDiffDetector
// ---------------------------------------------------------------------------
void StateDiffDetector::Observe(const GameStateSnapshot& current, EventBus& bus) {
  if (!has_last_) {
    has_last_ = true;
    last_screen_ = current.screen;
    for (size_t side = 0; side < 2; ++side) {
      last_move_label_[side] = current.fighters[side].move_label;
      last_round_wins_[side] = current.fighters[side].round_wins;
    }
    last_match_over_flag_ = current.match_over_flag;
    return;
  }

  const uint32_t frame = current.frame;

  if (current.screen != last_screen_) {
    bus.Push(frame, "screen_changed", -1, ScreenKindName(current.screen), ScreenKindName(last_screen_));
    last_screen_ = current.screen;
  }

  for (size_t side = 0; side < 2; ++side) {
    const std::string& current_label = current.fighters[side].move_label;
    if (current_label != last_move_label_[side]) {
      if (!current_label.empty()) {
        bus.Push(frame, "move_started", static_cast<int>(side), current_label, last_move_label_[side]);
      }
      last_move_label_[side] = current_label;
    }

    const int current_wins = current.fighters[side].round_wins;
    if (current_wins != last_round_wins_[side]) {
      if (current_wins > last_round_wins_[side]) {
        bus.Push(frame, "round_won", static_cast<int>(side), std::to_string(current_wins),
                 std::to_string(last_round_wins_[side]));
      }
      last_round_wins_[side] = current_wins;
    }
  }

  if (current.match_over_flag != last_match_over_flag_) {
    if (current.match_over_flag) {
      bus.Push(frame, "match_over", -1, "true", "false");
    }
    last_match_over_flag_ = current.match_over_flag;
  }
}

}  // namespace ssf2t::test_rpc