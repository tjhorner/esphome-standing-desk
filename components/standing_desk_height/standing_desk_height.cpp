#include "standing_desk_height.h"
#include <cstdio>
#include <cstring>
#include <string>

namespace esphome {
namespace standing_desk_height {

static const char *const TAG = "standing_desk_height";

// Slack allowed beyond the configured travel limits before a reading is dropped.
static const float HEIGHT_LIMIT_MARGIN_IN = 1.0f;
static const float HEIGHT_LIMIT_MARGIN_CM = 2.5f;

void StandingDeskHeightSensor::set_decoder_variant(DecoderVariant decoder_variant) {
  if (this->decoder != nullptr) {
    delete this->decoder;
    this->decoder = nullptr;
  }

  this->decoder_variant = decoder_variant;
  switch (decoder_variant) {
    case DECODER_VARIANT_JARVIS:
      this->decoder = new JarvisDecoder();
      break;
    case DECODER_VARIANT_UPLIFT:
      this->decoder = new UpliftDecoder();
      break;
    case DECODER_VARIANT_OMNIDESK:
      this->decoder = new OmnideskDecoder();
      break;
    case DECODER_VARIANT_CB01:
      this->decoder = new Cb01Decoder();
      break;
    case DECODER_VARIANT_UNKNOWN:
      this->decoder = nullptr;
      return;
    default:
      ESP_LOGE(TAG, "Unknown decoder variant %d", (uint8_t) decoder_variant);
      this->decoder = nullptr;
      return;
  }
}

void StandingDeskHeightSensor::start_decoder_detection() {
  ESP_LOGI(TAG, "Starting decoder detection");

  this->decoder_variant = DECODER_VARIANT_UNKNOWN;
  this->try_next_decoder();
}

void StandingDeskHeightSensor::try_next_decoder() {
  if (this->decoder_variant == DECODER_VARIANT_COUNT - 1) {
    ESP_LOGW(TAG, "No valid decoder found. Please make sure your desk is reporting the height and you can see it on the keypad");

    delete this->decoder;
    this->decoder = nullptr;

    this->decoder_variant = DECODER_VARIANT_UNKNOWN;
    this->is_detecting = false;
    return;
  }

  this->set_decoder_variant((DecoderVariant) (this->decoder_variant + 1));

  const LogString *variant_s = decoder_variant_to_string(this->decoder_variant);
  ESP_LOGD(TAG, "Attempting next decoder variant: %s", LOG_STR_ARG(variant_s));

  this->last_read = -1;
  this->started_detecting_at = millis();
  this->is_detecting = true;
}

void StandingDeskHeightSensor::setup() {
  if (this->decoder_variant == DECODER_VARIANT_UNKNOWN) {
    ESP_LOGD(TAG, "Decoder variant was not set in config; using decoder detection");
    this->start_decoder_detection();
  } else {
    const LogString *variant_s = decoder_variant_to_string(this->decoder_variant);
    ESP_LOGD(TAG, "Using hardcoded decoder variant %s", LOG_STR_ARG(variant_s));
  }
}

void StandingDeskHeightSensor::loop() {
  while (this->available() > 0)
  {
    uint8_t byte;
    this->read_byte(&byte);
    this->rx_bytes_++;
    this->ring_[this->ring_pos_] = byte;
    this->ring_pos_ = (this->ring_pos_ + 1) % sizeof(this->ring_);

    ESP_LOGVV(TAG, "Reading byte: %d", byte);

    bool is_height = this->decoder != nullptr && this->decoder->put(byte);
    if (this->decoder != nullptr) {
      // Anything on the display that is not a height or blank (E04, 8.8.8.,
      // S-1, ASt...) is logged the moment it appears and latched for the
      // Display Text sensor, which only looks once a second.
      const char *text = this->decoder->display_text();
      if (strncmp(text, this->last_text_, sizeof(this->last_text_)) != 0) {
        strncpy(this->last_text_, text, sizeof(this->last_text_) - 1);
        bool blank = text[strspn(text, " ")] == '\0';
        if (!is_height && !blank) {
          ESP_LOGD(TAG, "Display shows '%s' (last bytes %s)", text, this->get_last_bytes_hex().c_str());
          strncpy(this->status_text_, text, sizeof(this->status_text_) - 1);
        }
      }
    }
    if (is_height) {
      float height = this->decoder->decode();
      ESP_LOGVV(TAG, "Got desk height: %f", height);
      // A checksum-valid frame can still hold something that is not the height
      // (lamp test, a half-blanked display). Drop anything the desk cannot reach.
      // The desk can be set to show inches or centimetres; the two travel
      // ranges do not overlap, so the value itself says which.
      bool have_in = !std::isnan(this->in_min_), have_cm = !std::isnan(this->cm_min_);
      if (have_in || have_cm) {
        bool is_in = have_in && height >= this->in_min_ - HEIGHT_LIMIT_MARGIN_IN &&
                     height <= this->in_max_ + HEIGHT_LIMIT_MARGIN_IN;
        bool is_cm = have_cm && height >= this->cm_min_ - HEIGHT_LIMIT_MARGIN_CM &&
                     height <= this->cm_max_ + HEIGHT_LIMIT_MARGIN_CM;
        if (!is_in && !is_cm) {
          if (height != this->last_rejected_) {
            ESP_LOGW(TAG, "Ignoring impossible height %.2f (display '%s', last bytes %s)", height,
                     this->decoder->display_text(), this->get_last_bytes_hex().c_str());
            this->last_rejected_ = height;
          }
          continue;
        }
        const char *unit = is_cm ? "cm" : "in";
        if (strcmp(unit, this->display_unit_) != 0) {
          ESP_LOGI(TAG, "Desk display is in %s (reporting in %s)", unit, this->output_cm_ ? "cm" : "in");
          this->display_unit_ = unit;
        }
        if (is_cm && !this->output_cm_)
          height /= 2.54f;
        else if (!is_cm && this->output_cm_)
          height *= 2.54f;
      }
      this->last_read = height;
    }
  }

  // Watch the display stream itself: what the keypad shows when the box stops
  // sending (or sends something that is not a valid frame) never reaches the
  // decoder, so it has to be reported from here.
  if (this->decoder != nullptr) {
    uint32_t now = millis();
    uint32_t ok = this->decoder->frames_ok();
    uint32_t bad = this->decoder->frames_bad();
    if (ok != this->seen_ok_) {
      if (this->stream_silent_) {
        ESP_LOGD(TAG, "Display stream back after %u ms (%u bytes arrived meanwhile); display '%s'",
                 (unsigned) (now - this->last_frame_ms_), (unsigned) (this->rx_bytes_ - this->silent_rx_bytes_),
                 this->decoder->display_text());
        this->stream_silent_ = false;
      }
      this->seen_ok_ = ok;
      this->last_frame_ms_ = now;
    } else if (!this->stream_silent_ && ok != 0 && now - this->last_frame_ms_ > 150) {
      this->stream_silent_ = true;
      this->silent_rx_bytes_ = this->rx_bytes_;
      ESP_LOGD(TAG, "Display stream stopped: no valid frame for 150 ms (last bytes %s)",
               this->get_last_bytes_hex().c_str());
    }
    if (bad != this->seen_bad_ && now - this->last_bad_log_ms_ >= 1000) {
      ESP_LOGD(TAG, "%u bad display frame(s) (last bytes %s)", (unsigned) (bad - this->seen_bad_),
               this->get_last_bytes_hex().c_str());
      this->seen_bad_ = bad;
      this->last_bad_log_ms_ = now;
    }
  }

  if (this->is_detecting) {
    if (this->last_read != -1) {
      this->is_detecting = false;

      const LogString *variant_s = decoder_variant_to_string(this->decoder_variant);
      ESP_LOGI(TAG, "Decoder detection complete. Correct decoder variant: %s", LOG_STR_ARG(variant_s));
      ESP_LOGI(TAG, "If you want to make this change permanent, add the following to this sensor's configuration:");
      ESP_LOGI(TAG, "  variant: %s", LOG_STR_ARG(variant_s));
    } else if (millis() - this->started_detecting_at > 1000) {
      const LogString *variant_s = decoder_variant_to_string(this->decoder_variant);
      ESP_LOGD(TAG, "Decoder %s does not appear to work; trying next decoder", LOG_STR_ARG(variant_s));
      this->try_next_decoder();
    }
  }
}

void StandingDeskHeightSensor::update() {
  if (this->last_read > 0 && this->last_read != this->last_published) {
    publish_state(this->last_read);
    this->last_published = this->last_read;
  }
}

void StandingDeskHeightSensor::dump_config() {
  ESP_LOGCONFIG(TAG, "Standing Desk Height:");
  LOG_SENSOR("  ", "Height Sensor", this);
  LOG_UPDATE_INTERVAL(this);

  const LogString *variant_s = decoder_variant_to_string(this->decoder_variant);
  ESP_LOGCONFIG(TAG, "  Decoder Variant: %s", LOG_STR_ARG(variant_s));
}

std::string StandingDeskHeightSensor::get_last_bytes_hex() const {
  char buf[3 * sizeof(this->ring_) + 1];
  size_t n = 0;
  for (size_t i = 0; i < sizeof(this->ring_); i++) {
    uint8_t b = this->ring_[(this->ring_pos_ + i) % sizeof(this->ring_)];
    n += snprintf(buf + n, sizeof(buf) - n, "%02X ", b);
  }
  return std::string(buf, n ? n - 1 : 0);
}

std::string StandingDeskHeightSensor::take_display_text() {
  if (this->status_text_[0] != '\0') {
    std::string status(this->status_text_);
    this->status_text_[0] = '\0';
    return status;
  }
  return std::string(this->get_display_text());
}

float StandingDeskHeightSensor::get_last_read() {
  return this->last_read;
}

}
}
