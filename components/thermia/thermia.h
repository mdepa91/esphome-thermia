#pragma once

#include <vector>

#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/core/preferences.h"
#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/number/number.h"
#include "esphome/components/select/select.h"
#include "esphome/components/sensor/sensor.h"
#ifdef USE_TIME
#include "esphome/components/time/real_time_clock.h"
#endif

#include "start_counter.h"

#include "thermia_bus_gate.h"
#include "thermia_slave.h"
#include "write_verifier.h"

namespace esphome {
namespace thermia {

class ThermiaComponent : public PollingComponent {
 public:
  void set_sda_pin(InternalGPIOPin *pin) { this->sda_pin_ = pin; }
  void set_scl_pin(InternalGPIOPin *pin) { this->scl_pin_ = pin; }
  void set_stale_timeout(uint32_t ms) { this->stale_timeout_ms_ = ms; }
  void set_debug_frames(bool enabled) { this->debug_frames_ = enabled; }
  void set_request_tries(uint8_t tries) { this->slave_.set_request_tries(tries); }
  void set_sniff(bool enabled) { this->sniff_ = enabled; }
  void set_selftest(bool enabled) { this->selftest_ = enabled; }
  void set_link_sensor(binary_sensor::BinarySensor *sensor) { this->link_ = sensor; }

  // Compressor starts today / this month, counted from the compressor bit - see start_counter.h.
  static constexpr uint8_t COMPRESSOR_REG = 0x10;
  static constexpr uint16_t COMPRESSOR_MASK = 0x0002;
  void set_starts_today_sensor(sensor::Sensor *sensor) {
    this->starts_today_ = sensor;
    this->note_register_(COMPRESSOR_REG);
  }
  void set_starts_month_sensor(sensor::Sensor *sensor) {
    this->starts_month_ = sensor;
    this->note_register_(COMPRESSOR_REG);
  }
#ifdef USE_TIME
  void set_time(time::RealTimeClock *clock) { this->time_ = clock; }
#endif

  // decimal_reg: register holding this value's tenths (0-9), or NO_DECIMAL_REG - see __init__.py _temp().
  static constexpr uint8_t NO_DECIMAL_REG = 0xFF;
  void add_sensor(uint8_t reg, sensor::Sensor *sensor, float scale, bool is_signed, float min, float max,
                  uint8_t decimal_reg = NO_DECIMAL_REG) {
    this->sensors_.push_back({reg, sensor, scale, is_signed, min, max, decimal_reg});
    this->note_register_(reg);
    if (decimal_reg != NO_DECIMAL_REG)
      this->note_register_(decimal_reg);
  }
  void add_binary_sensor(uint8_t reg, uint16_t mask, binary_sensor::BinarySensor *sensor) {
    this->binary_sensors_.push_back({reg, mask, sensor});
    this->note_register_(reg);
  }
  // Also polls the register for reading, so the entity's displayed state is corrected by what the pump actually
  // reports, not just what we last asked it to write - see thermia_number.h / thermia_select.h.
  void add_number(uint8_t reg, number::Number *num, float scale, bool is_signed, float min, float max) {
    this->numbers_.push_back({reg, num, scale, is_signed, min, max});
    this->note_register_(reg);
  }
  void add_select(uint8_t reg, select::Select *sel) {
    this->selects_.push_back({reg, sel});
    this->note_register_(reg);
  }
  // Forwarded from ThermiaNumber::control() / ThermiaSelect::control(). The write is sent, checked against the
  // pump's next reading and repeated if ignored - see write_verifier.h.
  bool queue_write(uint8_t reg, uint16_t raw_value) { return this->writes_.write(this->slave_, reg, raw_value); }

  void setup() override;
  void loop() override;
  void update() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::LATE; }

  // Wait this long after the network comes up before touching the pump's wires (and go quiet again the moment it
  // drops) - see thermia_bus_gate.h for why.
  static constexpr uint32_t BUS_GATE_GRACE_MS = 5000;

 protected:
  struct SensorBinding {
    uint8_t reg;
    sensor::Sensor *sensor;
    float scale;
    bool is_signed;
    float min;
    float max;
    uint8_t decimal_reg;
  };
  struct BinaryBinding {
    uint8_t reg;
    uint16_t mask;
    binary_sensor::BinarySensor *sensor;
  };
  struct NumberBinding {
    uint8_t reg;
    number::Number *number;
    float scale;
    bool is_signed;
    float min;
    float max;
  };
  struct SelectBinding {
    uint8_t reg;
    select::Select *select;
  };

  static void isr_(ThermiaComponent *self);

  void note_register_(uint8_t reg) {
    for (uint8_t r : this->registers_)
      if (r == reg)
        return;
    this->registers_.push_back(reg);
  }

  // Latest value of a register, if it was received recently enough.
  bool fresh_value_(uint8_t reg, uint16_t &raw) const;
  void refresh_timestamps_(uint32_t now);
  void drain_frame_log_();
  void dump_trace_();
  void watch_pins_(uint32_t now);
  void update_link_(uint32_t now);
  void process_writes_(uint32_t now);
  void update_bus_gate_(uint32_t now);
  bool counts_starts_() const { return this->starts_today_ != nullptr || this->starts_month_ != nullptr; }
  void update_starts_();

  InternalGPIOPin *sda_pin_{nullptr};
  InternalGPIOPin *scl_pin_{nullptr};
  uint32_t stale_timeout_ms_{120000};
  bool debug_frames_{false};
  bool sniff_{false};
  bool selftest_{false};
  ThermiaSlave::ProbeResult probe_{};
  int watch_last_sda_{-1};
  uint32_t watch_changes_{0};
  uint32_t watch_last_log_ms_{0};
  uint32_t watch_status_ms_{0};
  uint32_t last_trace_ms_{0};
  uint32_t trace_count_{0};
  uint32_t last_log_drain_ms_{0};

  BusGate bus_gate_{BUS_GATE_GRACE_MS};
  bool bus_attached_{false};

  ThermiaSlave slave_;
  WriteVerifier writes_;
  std::vector<SensorBinding> sensors_;
  std::vector<BinaryBinding> binary_sensors_;
  std::vector<NumberBinding> numbers_;
  std::vector<SelectBinding> selects_;
  std::vector<uint8_t> registers_;
  binary_sensor::BinarySensor *link_{nullptr};

  sensor::Sensor *starts_today_{nullptr};
  sensor::Sensor *starts_month_{nullptr};
  StartCounter starts_;
  ESPPreferenceObject starts_pref_;
#ifdef USE_TIME
  time::RealTimeClock *time_{nullptr};
#endif

  uint16_t seen_seq_[ThermiaSlave::MAX_REG + 1]{};
  uint32_t rx_ms_[ThermiaSlave::MAX_REG + 1]{};
  uint32_t last_scan_ms_{0};
  uint32_t last_pings_{0};
  uint32_t last_ping_ms_{0};
  bool link_up_{false};
  bool link_published_{false};
  uint32_t guard_since_ms_{0};
};

}  // namespace thermia
}  // namespace esphome
