# Desk Configs

Since not every standing desk has the same pinout, this directory includes substitutions for common desk brands that are verified to work with my [desk controller board](https://shop.horner.tj/things/desk-controller). Each file defines the correct pins and min/max height for each desk, so you don't need to.

## Usage

In your ESPHome config, you need to include the `template.yaml` from the parent directory as a package, as well as the desk-specific config. To make things easy, you can just copy and paste the snippets below into your config based on the desk you have.

The configs are assuming you're using `d1_mini` as your ESP8266 board, since that's what my desk controller board uses, i.e.:

```yaml
esphome:
  platform: ESP8266
  board: d1_mini
```

### UPLIFT v2

```yaml
packages:
  standing_desk: github://tjhorner/esphome-standing-desk/configs/template.yaml
  desk_config: github://tjhorner/esphome-standing-desk/configs/desks/uplift_v2.yaml
```

### Fully Jarvis

```yaml
packages:
  standing_desk: github://tjhorner/esphome-standing-desk/configs/template.yaml
  desk_config: github://tjhorner/esphome-standing-desk/configs/desks/fully_jarvis.yaml
```

### AOKE WP-CB01

This box (with the WP-H01 keypad) talks to its keypad over UART in both directions, so it uses `template-serial.yaml` instead of `template.yaml`, and needs an ESP32 board such as the Upsy Desky plus two custom cables. The pinout, cable plan and protocol notes are at the top of [`cb01.yaml`](cb01.yaml); a complete device config is in [`example-cb01.yaml`](../example-cb01.yaml).

```yaml
packages:
  standing_desk: github://tjhorner/esphome-standing-desk/configs/template-serial.yaml
  desk_config: github://tjhorner/esphome-standing-desk/configs/desks/cb01.yaml
```

The box raises the desk by itself if the keypad stream stops while its line idles high, so the firmware holds that line low during updates and restarts. Copy the `logger:` and `ota:` sections from the example config: they are part of that protection.

In addition to the height and target height, this exposes preset, nudge, stop and reset buttons, and diagnostic entities for the display text, standby state, keypad connection and backlight line. The height is reported in inches by default whichever unit the desk's display is set to; see `cb01.yaml` for the centimetre settings.
