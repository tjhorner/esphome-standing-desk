#pragma once

#include "esphome/core/component.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/uart/uart.h"

#include <cmath>
#include <string>

#include "decoder.h"
#include "jarvis_decoder.h"
#include "uplift_decoder.h"
#include "omnidesk_decoder.h"
#include "cb01_decoder.h"
#include "cb01_box_stream.h"

#include "decoder_variant.h"

namespace esphome {
namespace standing_desk_height {

class StandingDeskHeightSensor : public PollingComponent, public uart::UARTDevice, public sensor::Sensor
{
public:
  void set_decoder_variant(DecoderVariant decoder_variant);
  void set_inch_range(float min, float max) { this->in_min_ = min; this->in_max_ = max; }
  void set_cm_range(float min, float max) { this->cm_min_ = min; this->cm_max_ = max; }
  void set_output_cm(bool output_cm) { this->output_cm_ = output_cm; }
  // Unit the desk's display is set to, detected from the readings: "cm", "in" or "" (not seen yet).
  const char *get_display_unit() const { return this->display_unit_; }
  void start_decoder_detection();

  void setup() override;
  void loop() override;
  void update() override;
  void dump_config() override;
  float get_last_read();
  uint32_t get_rx_bytes() const { return this->rx_bytes_; }
  const char *get_display_text() const { return this->decoder ? this->decoder->display_text() : ""; }
  // Like get_display_text(), but a status text (anything that is not a height
  // or blank) seen since the last call is returned once first, however briefly
  // it was on the display.
  std::string take_display_text();
  // True while valid display frames are arriving.
  bool display_stream_active() const { return this->seen_ok_ != 0 && !this->stream_silent_; }
  // Display frames received with a bad checksum since boot.
  uint32_t get_bad_frames() const { return this->decoder ? this->decoder->frames_bad() : 0; }
  // Last 10 received bytes as hex, oldest first.
  std::string get_last_bytes_hex() const;

protected:
  Decoder* decoder;
  DecoderVariant decoder_variant = DECODER_VARIANT_UNKNOWN;

  float last_read = -1;
  uint32_t rx_bytes_ = 0;
  uint8_t ring_[10] = {0};
  uint8_t ring_pos_ = 0;
  float last_published = -1;
  char last_text_[8] = {0};
  char status_text_[8] = {0};
  uint32_t seen_ok_ = 0;
  uint32_t seen_bad_ = 0;
  uint32_t last_frame_ms_ = 0;
  uint32_t last_bad_log_ms_ = 0;
  uint32_t silent_rx_bytes_ = 0;
  bool stream_silent_ = false;
  // Travel limits per display unit (NAN = not configured) and the last reading
  // dropped for falling outside them, so each bad value is logged once.
  float in_min_ = NAN, in_max_ = NAN;
  float cm_min_ = NAN, cm_max_ = NAN;
  bool output_cm_ = false;
  const char *display_unit_ = "";
  float last_rejected_ = -1;

  bool is_detecting = false;
  uint32_t started_detecting_at = 0;

  void try_next_decoder();
};

}
}
