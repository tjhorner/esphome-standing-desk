#pragma once

#include <stdint.h>
#include <vector>
#include "decoder.h"

namespace esphome {
namespace standing_desk_height {

// Decoder for the CB01 control box.
//
// The box streams the handset's 7-segment display contents at 9600 8N1
// (normal polarity, idle high), one frame every 10 ms:
//
//   0x5A  d1  d2  d3  sum
//
// Each d byte is a 7-segment bitmap (bit0=a ... bit6=g); bit7 is the decimal
// point to the RIGHT of that digit, so "29.4" arrives as '2' '9'+DP '4'.
// sum = (d1 + d2 + d3) & 0xFF. Verified with a logic analyzer.
class Cb01Decoder : public Decoder {
 protected:
  enum state_t : uint8_t {
    SYNC,  // waiting for 0x5A
    D1,
    D2,
    D3,
    CHK,
  } state_ = SYNC;
  uint8_t digits_[3] = {0, 0, 0};
  bool valid_ = false;

 public:
  Cb01Decoder() {}
  ~Cb01Decoder() {}

  bool put(uint8_t b) override;
  float decode() override;

  // Last complete display contents as text (e.g. "29.5"), for debugging.
  const char *display_text() const override { return this->text_; }
  uint32_t frames_ok() const override { return this->frames_ok_; }
  uint32_t frames_bad() const override { return this->frames_bad_; }

 protected:
  char text_[8] = {0};
  uint32_t frames_ok_ = 0;
  uint32_t frames_bad_ = 0;
};

// Map a 7-segment bitmap (DP bit ignored) to a character; '?' if unknown.
char cb01_segment_to_char(uint8_t segment);

// Parse a hex byte string such as "A5 00 20 DF FF" (separators: space, ':',
// ',', '-' or none) into bytes. Intended for uart.write lambdas driven by
// substitutions holding handset command frames. Logs a warning and returns an
// empty vector if the string is empty or malformed.
std::vector<uint8_t> parse_hex_bytes(const char *s);

}  // namespace standing_desk_height
}  // namespace esphome
