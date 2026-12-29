#pragma once

// Queues register writes and checks that the pump really applied them.
//
// The bus only tells us the pump *received* a write (see ThermiaSlave::queue_write). In practice it now and then
// receives one and does nothing with it, so after every delivered write we wait for the pump to report that
// register again and, if it still shows the old value, send the write again - up to MAX_RETRIES times.
//
// We retry only while the pump reports the value from before the write. Any third value means the pump clamped ours
// or somebody changed the setting on the pump's display; that must not be overwritten.
//
// Main context only. No ESPHome dependencies, so it is covered by the host tests.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "thermia_slave.h"

namespace esphome {
namespace thermia {

class WriteVerifier {
 public:
  static constexpr uint8_t MAX_RETRIES = 3;
  // Readings this soon after a write may still be answers to a request made before it.
  static constexpr uint32_t SETTLE_MS = 5000;
  // Some registers are reported only every few minutes. Past this, stop: a much later retry could undo a change made
  // on the pump in the meantime.
  static constexpr uint32_t VERIFY_TIMEOUT_MS = 600000;

  enum class Result : uint8_t {
    NONE,         // nothing happened
    CONFIRMED,    // the pump reports the value we wrote
    RETRYING,     // still the old value, writing again
    REJECTED,     // still the old value after all retries
    CHANGED,      // the pump reports neither the old value nor ours
    UNDELIVERED,  // bus errors, the pump never received the write
    TIMEOUT,      // the pump did not report the register in time
  };
  struct Event {
    Result result;
    uint8_t reg;
    uint16_t wanted;
    uint16_t actual;  // valid for CONFIRMED, RETRYING, REJECTED and CHANGED
    uint8_t retries;  // how many times the write has been repeated, including the one just announced by RETRYING
  };

  // Factory reset and counter reset are commands, not settings: they read back as 0 once executed, which looks just
  // like an ignored write. Repeating them would be harmful, so they are sent once and not verified.
  static bool is_command(uint8_t reg) { return reg == 0x59 || reg == 0x5A; }

  // A newer value for a register replaces the one still in progress; other registers wait for their turn.
  bool write(ThermiaSlave &slave, uint8_t reg, uint16_t value) {
    if (reg > ThermiaSlave::MAX_REG)
      return false;
    Entry e{};
    e.reg = reg;
    e.wanted = value;
    const uint32_t slot = slave.slot(reg);
    e.has_old = (slot >> 16) != 0;
    e.old = slot & 0xFFFF;
    for (auto &cur : this->entries_) {
      if (cur.reg == reg) {
        // The pump may or may not have applied the replaced write, so both values count as "before".
        e.has_previous = true;
        e.previous = cur.wanted;
        cur = e;
        return true;
      }
    }
    this->entries_.push_back(e);
    return true;
  }

  // True while a write to `reg` is queued or being verified: its cached reading must not be published.
  bool busy(uint8_t reg) const {
    for (auto &e : this->entries_)
      if (e.reg == reg)
        return true;
    return false;
  }

  // Call often. Reports at most one event per call.
  Event tick(ThermiaSlave &slave, uint32_t now) {
    if (this->entries_.empty())
      return {};
    const bool slave_free = !slave.write_pending();
    bool sent = false;
    for (size_t i = 0; i < this->entries_.size(); i++) {
      Entry &e = this->entries_[i];
      switch (e.state) {
        case State::QUEUED:
          if (slave_free && !sent) {
            e.delivered_before = slave.writes_delivered();
            slave.queue_write(e.reg, e.wanted);
            e.state = State::SENDING;
            sent = true;
          }
          break;
        case State::SENDING:
          if (sent || !slave_free)
            break;
          if (slave.writes_delivered() == e.delivered_before)
            return this->finish_(i, Result::UNDELIVERED, 0);
          if (is_command(e.reg)) {
            this->entries_.erase(this->entries_.begin() + i);
            return {};
          }
          e.state = State::SETTLING;
          e.since = now;
          break;
        case State::SETTLING:
          if (now - e.since >= SETTLE_MS) {
            e.seq = slave.slot(e.reg) >> 16;
            e.state = State::VERIFYING;
          }
          break;
        case State::VERIFYING: {
          const uint32_t slot = slave.slot(e.reg);
          if ((slot >> 16) == e.seq) {
            if (now - e.since >= VERIFY_TIMEOUT_MS)
              return this->finish_(i, Result::TIMEOUT, 0);
            break;
          }
          const uint16_t actual = slot & 0xFFFF;
          if (actual == e.wanted)
            return this->finish_(i, Result::CONFIRMED, actual);
          const bool unchanged = (e.has_old && actual == e.old) || (e.has_previous && actual == e.previous);
          if (!unchanged)
            return this->finish_(i, Result::CHANGED, actual);
          if (e.retries >= MAX_RETRIES)
            return this->finish_(i, Result::REJECTED, actual);
          e.retries++;
          e.state = State::QUEUED;
          return {Result::RETRYING, e.reg, e.wanted, actual, e.retries};
        }
      }
    }
    return {};
  }

 protected:
  enum class State : uint8_t { QUEUED, SENDING, SETTLING, VERIFYING };
  struct Entry {
    uint8_t reg;
    State state;
    uint8_t retries;
    bool has_old, has_previous;
    uint16_t wanted, old, previous;
    uint16_t seq;               // sequence number of the last reading that is too early to trust
    uint32_t delivered_before;  // slave.writes_delivered() when the write was handed over
    uint32_t since;             // when the write was delivered
  };

  Event finish_(size_t i, Result result, uint16_t actual) {
    const Entry e = this->entries_[i];
    this->entries_.erase(this->entries_.begin() + i);
    return {result, e.reg, e.wanted, actual, e.retries};
  }

  std::vector<Entry> entries_;
};

}  // namespace thermia
}  // namespace esphome
