#include "cb01_decoder.h"

#include <cctype>
#include <cstdlib>
#include <cstring>

#include "esphome/core/log.h"

namespace esphome {
namespace standing_desk_height {

static const char *const TAG = "standing_desk_height.cb01";

static const uint8_t CB01_SYNC = 0x5A;
static const uint8_t CB01_DP = 0x80;

struct SegmentGlyph {
  uint8_t segment;
  char character;
};

static const SegmentGlyph SEG7_GLYPHS[] = {
    {0x3F, '0'}, {0x06, '1'}, {0x5B, '2'}, {0x4F, '3'}, {0x66, '4'},
    {0x6D, '5'}, {0x7D, '6'}, {0x07, '7'}, {0x7F, '8'}, {0x6F, '9'},
    {0x77, 'A'}, {0x39, 'C'}, {0x79, 'E'}, {0x40, '-'}, {0x00, ' '},
};

char cb01_segment_to_char(uint8_t segment) {
  segment &= 0x7F;
  for (const auto &g : SEG7_GLYPHS) {
    if (g.segment == segment)
      return g.character;
  }
  return '?';
}

bool Cb01Decoder::put(uint8_t b) {
  switch (this->state_) {
    case SYNC:
      if (b == CB01_SYNC)
        this->state_ = D1;
      return false;

    case D1:
    case D2:
    case D3: {
      // Any byte is taken as a digit; the checksum decides whether the frame
      // is real. Segment patterns we have no character for show up as '?' in
      // the display text instead of the whole frame being dropped unseen.
      this->digits_[this->state_ - D1] = b;
      this->state_ = static_cast<state_t>(this->state_ + 1);
      return false;
    }

    case CHK: {
      this->state_ = SYNC;
      uint8_t sum = static_cast<uint8_t>(this->digits_[0] + this->digits_[1] + this->digits_[2]);
      if (b != sum) {
        ESP_LOGV(TAG, "Checksum mismatch: got %02X expected %02X", b, sum);
        this->valid_ = false;
        this->frames_bad_++;
        return false;
      }
      this->frames_ok_++;
      break;
    }
  }

  // Frame complete and checksum OK. Build the display text and decide whether it is a height.
  // A height is a right-aligned number: optional leading blanks, then digits
  // through the last position. Anything else ("S-1", "S 1", "E01", "-- ") is
  // status text and must not be reported as a height. Note 'S' and '5' share
  // the same segments, so "S 1" would otherwise parse as 5.
  // A height also has at most one decimal point, and never after the last
  // digit. The all-segments frame FF FF FF ("8.8.8.", the display's lamp test)
  // would otherwise be a valid number (8.88) and be reported as the height
  // until the display next woke and sent the real one.
  size_t n = 0;
  bool seen_digit = false;
  bool numeric = true;
  uint8_t points = 0;
  for (uint8_t d : this->digits_) {
    char c = cb01_segment_to_char(d);
    this->text_[n++] = c;
    if (d & CB01_DP) {
      this->text_[n++] = '.';
      points++;
    }
    if (isdigit(static_cast<unsigned char>(c))) {
      seen_digit = true;
    } else if (c == ' ' && !seen_digit) {
      // leading blank: fine
    } else {
      numeric = false;
    }
  }
  this->text_[n] = '\0';

  if (points > 1 || (this->digits_[2] & CB01_DP))
    numeric = false;

  this->valid_ = seen_digit && numeric;
  ESP_LOGVV(TAG, "Display: '%s' (%02X %02X %02X)%s", this->text_, this->digits_[0], this->digits_[1],
            this->digits_[2], this->valid_ ? "" : " [ignored]");
  return this->valid_;
}

float Cb01Decoder::decode() {
  if (!this->valid_)
    return 0.0f;

  char digits[4];
  for (size_t i = 0; i < 3; i++)
    digits[i] = cb01_segment_to_char(this->digits_[i]);
  digits[3] = '\0';

  float value = static_cast<float>(atoi(digits));
  if (this->digits_[0] & CB01_DP) {
    value /= 100.0f;  // "2.94"
  } else if (this->digits_[1] & CB01_DP) {
    value /= 10.0f;   // "29.4"
  }
  return value;
}

std::vector<uint8_t> parse_hex_bytes(const char *s) {
  std::vector<uint8_t> out;
  if (s == nullptr || *s == '\0') {
    ESP_LOGW(TAG, "Serial command not configured (empty); nothing sent");
    return out;
  }
  int nibble = -1;
  for (const char *p = s; *p != '\0'; p++) {
    char c = *p;
    if (c == ' ' || c == ':' || c == ',' || c == '-' || c == '\t') {
      if (nibble >= 0) {  // single hex digit before a separator, e.g. "A 0"
        out.push_back(static_cast<uint8_t>(nibble));
        nibble = -1;
      }
      continue;
    }
    if (c == 'x' || c == 'X') {  // allow 0x prefixes
      nibble = -1;
      continue;
    }
    int v;
    if (c >= '0' && c <= '9')
      v = c - '0';
    else if (c >= 'a' && c <= 'f')
      v = c - 'a' + 10;
    else if (c >= 'A' && c <= 'F')
      v = c - 'A' + 10;
    else {
      ESP_LOGW(TAG, "Malformed serial command '%s' at '%c'; nothing sent", s, c);
      return {};
    }
    if (nibble < 0) {
      nibble = v;
    } else {
      out.push_back(static_cast<uint8_t>((nibble << 4) | v));
      nibble = -1;
    }
  }
  if (nibble >= 0)
    out.push_back(static_cast<uint8_t>(nibble));
  return out;
}

}  // namespace standing_desk_height
}  // namespace esphome
