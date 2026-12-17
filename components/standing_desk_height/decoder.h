#pragma once

#include <stdint.h>

namespace esphome {
namespace standing_desk_height {

class Decoder {
  public:
    Decoder() { }
    virtual ~Decoder() { }

    virtual bool put(uint8_t b) = 0;
    virtual float decode() = 0;
    // Human-readable view of the last frame, for diagnostics.
    virtual const char *display_text() const { return ""; }
    // Complete frames received with a good / bad checksum (0 if not counted).
    virtual uint32_t frames_ok() const { return 0; }
    virtual uint32_t frames_bad() const { return 0; }
};

}
}