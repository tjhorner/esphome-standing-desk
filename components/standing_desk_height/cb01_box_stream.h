#pragma once

#ifdef USE_ESP32

#include <cstdint>
#include <cstring>
#include <vector>

#include <driver/gpio.h>
#include <driver/uart.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace esphome {
namespace standing_desk_height {

// Owns the handset -> box line of a CB01 desk.
//
// Box behaviour, measured by injecting faults into the frame stream:
//   * awake, no frames for 100-300 ms (line idle high): E04, no movement;
//   * awake, no frames for more than roughly 0.4 s: the box drives the desk UP
//     until frames come back (to the top stop if they never do);
//   * a gap of 30 ms, or a frame cut short: nothing;
//   * line held LOW: the box stops its display stream for exactly that long
//     and neither errors nor moves (it looks like "handset unplugged"). With
//     the display lit it shows E04 for a few seconds afterwards.
//   * standby: ~18 min after the last activity the box sends "8.8.8." and the
//     keypad stops transmitting until a key is pressed.
//
// This class runs the line from its own FreeRTOS task, straight on the ESP-IDF
// UART driver, because the ESPHome main loop cannot keep any cadence (WiFi,
// API, OTA) and a restart leaves the line unattended for a second or more:
//
//   * every period (10 ms) it sends exactly one frame to the box, whatever the
//     keypad is doing: awake, asleep or unplugged;
//   * that frame is the idle frame unless a key is down: a key physically held
//     on the keypad (taken from the keypad's own frames) wins, then a key held
//     by the firmware (hold()). The main loop must keep calling hold() to keep
//     a key down, so a stalled main loop releases it by itself;
//   * the line must never sit at its idle level without frames. Through the
//     level shifter "idle" is a firm 5 V, and the box answers a steady high
//     by raising the desk (also right after it announces standby: with
//     frames switched off the desk ran to the top);
//   * PARKED: for OTA and restarts, when frames cannot be kept up, the line is
//     held low. For a restart the pin is also left as a plain low output (and
//     latched), so it stays low through the reset and the bootloader; start()
//     takes it back. NOTE: a firmware that never calls start() leaves it low
//     until a power cycle.
//
// The task is the ONLY reader of the keypad UART and the ONLY writer of the
// box UART. Do not use uart.write or read on them from the main loop. (Reading
// the box UART from the main loop is fine: the driver locks RX and TX apart.)
class Cb01BoxStream {
 public:
  void start(uint8_t box_uart, uint8_t keypad_uart, int box_tx_pin, const std::vector<uint8_t> &idle_frame,
             uint32_t period_ms, uint32_t keypad_timeout_ms) {
    if (this->task_ != nullptr || idle_frame.empty() || idle_frame.size() > MAX_FRAME)
      return;
    this->box_uart_ = static_cast<uart_port_t>(box_uart);
    this->keypad_uart_ = static_cast<uart_port_t>(keypad_uart);
    this->box_tx_pin_ = box_tx_pin;
    this->idle_len_ = idle_frame.size();
    memcpy(this->idle_, idle_frame.data(), this->idle_len_);
    this->period_ms_ = period_ms;
    this->keypad_timeout_us_ = static_cast<int64_t>(keypad_timeout_ms) * 1000;
    // Left on hold (low) by park_for_reset() before the restart: back to the UART's idle-high level.
    gpio_hold_dis(static_cast<gpio_num_t>(box_tx_pin));
    xTaskCreate(&Cb01BoxStream::task_trampoline, "cb01_stream", 3072, this, 10, &this->task_);
  }

  bool running() const { return this->task_ != nullptr; }

  // Send `frame` instead of the idle frame for the next ttl_ms.
  void hold(const std::vector<uint8_t> &frame, uint32_t ttl_ms) {
    if (frame.empty() || frame.size() > MAX_FRAME)
      return;
    int64_t until = esp_timer_get_time() + static_cast<int64_t>(ttl_ms) * 1000;
    portENTER_CRITICAL(&this->lock_);
    memcpy(this->held_, frame.data(), frame.size());
    this->held_len_ = frame.size();
    this->held_until_us_ = until;
    portEXIT_CRITICAL(&this->lock_);
  }

  // Back to idle frames from the next period on.
  void release() {
    portENTER_CRITICAL(&this->lock_);
    this->held_len_ = 0;
    portEXIT_CRITICAL(&this->lock_);
  }

  // Stop sending frames and hold the box line low (OTA: flash writes stall
  // every task for long enough to cause E04). unpark() resumes the stream.
  void park() { this->parked_ = true; }
  void unpark() { this->parked_ = false; }

  // Call from on_shutdown BEFORE the UART components shut down (ESPHome deletes
  // the drivers there, then needs up to a second to tear down the API and WiFi
  // before the reset). Parks the line low for good and latches the pad, so it
  // stays low until start() runs again after the restart.
  void park_for_reset() {
    if (this->task_ == nullptr)
      return;
    this->final_ = true;
    for (int i = 0; i < 20 && !this->final_ack_; i++)
      vTaskDelay(pdMS_TO_TICKS(5));
    gpio_hold_en(static_cast<gpio_num_t>(this->box_tx_pin_));
  }

  // Call from on_shutdown AFTER the UART components shut down (the driver
  // delete switches the pin's output off). Makes the pin a plain GPIO output
  // driving low. An ESP32 restart only resets the CPUs, so this configuration
  // survives it; the latch alone does not, because the application's startup
  // code force-releases all pad holds ~130 ms before start() runs, which was
  // enough idle-high silence for E04.
  void drive_low_for_reset() {
    if (this->task_ == nullptr)
      return;
    gpio_num_t pin = static_cast<gpio_num_t>(this->box_tx_pin_);
    gpio_set_level(pin, 0);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
  }

  bool keypad_alive() const { return esp_timer_get_time() - this->keypad_last_rx_us_ < this->keypad_timeout_us_; }
  uint8_t keypad_key() const { return this->keypad_alive() ? this->keypad_key_ : 0; }

  // Longest time between two frames sent to the box since the last call, in ms.
  float take_max_gap_ms() {
    uint32_t us = this->max_gap_us_;
    this->max_gap_us_ = 0;
    return us / 1000.0f;
  }

 protected:
  static const size_t MAX_FRAME = 8;
  static const size_t KEYPAD_FRAME = 5;

  static void task_trampoline(void *arg) { static_cast<Cb01BoxStream *>(arg)->run(); }

  // Track keypad frames for the key they carry and the "awake" flag. Corrupt
  // frames, and junk on the line, are ignored.
  void parse_keypad(const uint8_t *rx, int got) {
    for (int i = 0; i < got; i++) {
      uint8_t b = rx[i];
      if (this->kp_n_ == 0 && b != 0xA5)
        continue;  // wait for a header
      this->kp_[this->kp_n_++] = b;
      if (this->kp_n_ < KEYPAD_FRAME)
        continue;
      this->kp_n_ = 0;
      if (this->kp_[1] != 0x00 || static_cast<uint8_t>(this->kp_[2] ^ this->kp_[3]) != 0xFF || this->kp_[4] != 0xFF)
        continue;
      this->keypad_key_ = this->kp_[2];
      this->keypad_last_rx_us_ = esp_timer_get_time();
    }
  }

  void run() {
    TickType_t wake = xTaskGetTickCount();
    int64_t last_tx = 0;  // last frame sent, 0 = after deliberate silence
    for (;;) {
      vTaskDelayUntil(&wake, pdMS_TO_TICKS(this->period_ms_));
      if (this->final_ack_) {  // parked for a restart: the drivers are no longer ours to touch
        vTaskDelay(pdMS_TO_TICKS(100));
        continue;
      }

      // Keypad frames are only read for the key they carry; see parse_keypad().
      uint8_t rx[64];
      int got;
      while (!this->final_ && (got = uart_read_bytes(this->keypad_uart_, rx, sizeof(rx), 0)) > 0)
        this->parse_keypad(rx, got);

      // Line level: low for updates and restarts.
      int64_t now = esp_timer_get_time();
      bool want_low = this->final_ || this->parked_;
      if (want_low != this->line_low_) {
        uart_wait_tx_done(this->box_uart_, pdMS_TO_TICKS(20));
        uart_set_line_inverse(this->box_uart_, want_low ? UART_SIGNAL_TXD_INV : UART_SIGNAL_INV_DISABLE);
        this->line_low_ = want_low;
        if (!want_low) {
          vTaskDelay(pdMS_TO_TICKS(2));  // a clean idle-high stretch before the next start bit
          wake = xTaskGetTickCount();
        }
      }
      if (this->final_) {
        this->final_ack_ = true;
        continue;
      }

      now = esp_timer_get_time();
      if (this->line_low_ || !uart_is_driver_installed(this->box_uart_)) {
        // Nothing is carried over to the moment the line comes back: a key the
        // firmware was holding is dropped, and frames are generated fresh each
        // period, never buffered.
        this->release();
        last_tx = 0;  // deliberate silence: keep it out of the max-gap figure
        continue;
      }

      // Exactly one frame per period: a key physically held on the keypad, else
      // a key held by the firmware, else the idle frame.
      uint8_t frame[MAX_FRAME];
      size_t len = 0;
      uint8_t key = (now - this->keypad_last_rx_us_ < this->keypad_timeout_us_) ? this->keypad_key_ : 0;
      if (key != 0) {
        frame[0] = 0xA5;
        frame[1] = 0x00;
        frame[2] = key;
        frame[3] = static_cast<uint8_t>(~key);
        frame[4] = 0xFF;
        len = KEYPAD_FRAME;
      } else {
        portENTER_CRITICAL(&this->lock_);
        if (this->held_len_ != 0 && now < this->held_until_us_) {
          len = this->held_len_;
          memcpy(frame, this->held_, len);
        } else {
          this->held_len_ = 0;
        }
        portEXIT_CRITICAL(&this->lock_);
      }
      if (len == 0) {
        len = this->idle_len_;
        memcpy(frame, this->idle_, len);
      }
      uart_write_bytes(this->box_uart_, frame, len);
      now = esp_timer_get_time();
      if (last_tx != 0 && now - last_tx > this->max_gap_us_)
        this->max_gap_us_ = static_cast<uint32_t>(now - last_tx);
      last_tx = now;
    }
  }

  TaskHandle_t task_ = nullptr;
  uart_port_t box_uart_ = UART_NUM_1;
  uart_port_t keypad_uart_ = UART_NUM_2;
  uint32_t period_ms_ = 10;
  int64_t keypad_timeout_us_ = 50000;

  uint8_t idle_[MAX_FRAME] = {0};
  size_t idle_len_ = 0;

  portMUX_TYPE lock_ = portMUX_INITIALIZER_UNLOCKED;
  uint8_t held_[MAX_FRAME] = {0};
  size_t held_len_ = 0;
  int64_t held_until_us_ = 0;

  // Written by the task, read by the main loop. Single aligned words/bytes;
  // keypad_last_rx_us_ is 64-bit, a torn read can only misreport "alive" once.
  uint8_t kp_[KEYPAD_FRAME] = {0};
  uint8_t kp_n_ = 0;
  volatile uint8_t keypad_key_ = 0;
  volatile int64_t keypad_last_rx_us_ = -1000000000LL;
  volatile uint32_t max_gap_us_ = 0;
  volatile bool parked_ = false;
  volatile bool final_ = false;
  volatile bool final_ack_ = false;
  int box_tx_pin_ = -1;
  bool line_low_ = false;
};

inline Cb01BoxStream &cb01_box_stream() {
  static Cb01BoxStream instance;
  return instance;
}

}  // namespace standing_desk_height
}  // namespace esphome

#endif  // USE_ESP32
