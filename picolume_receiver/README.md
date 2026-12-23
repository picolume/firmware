# PicoLume Receiver

Wireless LED prop receiver for synchronized light shows. Receives timecode from the PicoLume Remote and plays back scheduled LED effects.

## Hardware Requirements

- Raspberry Pi Pico (RP2040)
- RFM69HCW radio module (915 MHz)
- SSD1306 OLED display (128x32, I2C)
- Addressable LED strip (WS2812B, SK6812, WS2811, WS2813, WS2815, or SK6812 RGBW)
- Momentary push button

## Pin Configuration

| Function      | Pin |
| ------------- | --- |
| LED Data      | 22  |
| Config Button | 28  |
| OLED SDA      | 10  |
| OLED SCL      | 11  |
| RF69 CS       | 17  |
| RF69 INT      | 21  |
| RF69 RST      | 20  |

## Features

- Receives encrypted RF timecode at 915 MHz
- Supports up to 224 unique prop IDs
- Per-prop configuration: LED count, type, color order, brightness cap (V5 format)
- Supports 6 LED chipsets and 6 color orders
- USB mass storage mode for show file upload
- 17 built-in LED effects
- OLED status display with RSSI monitoring
- Automatic strip timeout after 30 minutes of inactivity

## Configuration

### Debug Mode

Enable verbose serial output for troubleshooting:

```cpp
#define DEBUG_MODE 1  // Set to 0 for production (faster boot)
```

When enabled:
- Waits up to 3 seconds for serial monitor connection
- Prints detailed show.bin parsing info
- Displays strip configuration details

### RF Configuration

```cpp
#define RF_BITRATE 19                    // Options: 2, 19, 57, 125, 250
#define ENCRYPT_KEY "GoMarchingBand!!"   // Must match remote (16 chars)
```

### Setting Prop ID

1. Power on the device
2. Press and hold the config button for 3+ seconds to enter Setup Mode
3. Short press to increment the ID (1-224)
4. Long press (3 sec) to save and reboot

## Usage

### Normal Operation

1. Power on - device loads show.bin and waits for RF signal
2. Short press button to toggle Test Mode (rainbow chase animation)
3. Display shows: Prop ID, event count, RSSI, timecode, and play state

### USB Mass Storage Mode

1. Hold config button while powering on
2. Device appears as USB drive on computer
3. Copy `show.bin` to the drive
4. Eject the drive (device reboots automatically)

**Note:** When using PicoLume Studio to upload, the app automatically ejects the USB drive on Windows for maximum reliability. The receiver performs proper filesystem cleanup before rebooting to ensure the new show file is read correctly.

## USB receiver management

Studio can bundle this sketch for a Pico RP2040 with 2 MB flash and 1 MB filesystem using its build-receiver.ps1 script. Update a single receiver in BOOTSEL mode. Confirm the physical board first. BOOTSEL alone cannot distinguish another Pico or remote. Reconnect holding CONFIG and check for firmware 0.3.0 and format 5.

Before exposing the drive, the receiver writes PICOLUME.TXT with its EEPROM prop ID, board serial, firmware and format. In CONFIG mode Studio can match the USB serial number and address a temporary test to one board and prop. Test patterns include endpoints, a chase and evenly spaced pixels. Tests expire after five seconds and leave show.bin unchanged. Build tests/light_test.cpp with a C++17 compiler for the host protocol checks.

## Show file format V5

Studio writes this format for shows that use only built-in effects. The remote reads the optional 32-byte CUE1 trailer. The total limit is 512 event records.

### Header (16 bytes)

| Offset | Size | Field                         |
| ------ | ---- | ----------------------------- |
| 0      | 4    | Magic (`0x5049434F` = "PICO") |
| 4      | 2    | Version (5)              |
| 6      | 2    | Event count                   |
| 8      | 2    | Keyframe count |
| 10     | 6    | Reserved                      |

### PropConfig LUT (1792 bytes)

224 entries x 8 bytes each, immediately after header:

| Offset | Size | Field         | Values                                    |
| ------ | ---- | ------------- | ----------------------------------------- |
| 0      | 2    | LED count     | 1-4096                                    |
| 2      | 1    | LED type      | 0=WS2812B, 1=SK6812, 2=SK6812_RGBW, 3=WS2811, 4=WS2813, 5=WS2815 |
| 3      | 1    | Color order   | 0=GRB, 1=RGB, 2=BRG, 3=RBG, 4=GBR, 5=BGR  |
| 4      | 1    | Brightness    | 0-255                                     |
| 5      | 3    | Reserved      |                                           |

### Event Structure (52 bytes)

| Offset | Size | Field                  |
| ------ | ---- | ---------------------- |
| 0      | 4    | Start time (ms)        |
| 4      | 4    | Duration (ms)          |
| 8      | 1    | Effect type            |
| 9      | 1    | Speed × 50             |
| 10     | 1    | Width × 255            |
| 11     | 1    | Flags (bit 0 reverses direction) |
| 12     | 4    | Color (0xRRGGBB)       |
| 16     | 4    | Color2 (0xRRGGBB)      |
| 20     | 28   | Target mask (224 bits) |
| 48     | 2    | zero-based LED offset |
| 50     | 2    | LED count |

All integers use little-endian encoding. A zero offset and count mean whole strip. A segmented step forms a contiguous group with identical start, duration and target mask. The first offset is zero. Each part starts immediately after the previous part and the group covers exactly the configured strip length. Receivers reject incomplete or overlapping ranges for their prop. The first active group wins, each effect uses local LED coordinates, and the strip refreshes once after the complete group.

### V5 keyframe table

After the last event, before any CUE1 trailer, read up to 1,024 ten-byte records. Each contains a little-endian 16-bit event index followed by eight bytes for time percent, brightness percent, red, green, blue, speed × 50, width percent and outgoing curve. Curves 0 through 4 are linear, smooth, ease in, ease out and hold.

Records are sorted by zero-based event index and increasing time. An animated event needs 2 to 16 keys from 0% to 100%. Speed is integrated over the elapsed portion of the event so seeking and continuous playback use the same phase. Keyframe brightness scales RGBW before the prop brightness cap. The route drawing and names remain in the Studio project.

To run the host checks from the firmware repository, compile `g++ -std=c++17 tests/keyframes.cpp -o keyframes-test` and run the resulting program. The tests exercise keyframe loading and interpolation without connected hardware.

## Show file format V7

Shows with custom effects, layers, blends, dark lights or parts with their own clocks use this format. Studio picks it when a show needs it. The header, prop table and CUE1 trailer are the same as in V5. `LayeredShow.h` checks and plays the rest, and [Studio's compatibility notes](https://github.com/picolume/studio/blob/main/docs/RECEIVER-COMPATIBILITY.md#format-v7) describe every list in it. The player depends on nothing from Arduino. Studio's `npm run check:receiver` compares it with the preview on a computer.

With USB connected, a serial monitor at 115200 prints one FRAMES line a second while a show plays.

## LED Effects

| ID  | Effect        | Description                    |
| --- | ------------- | ------------------------------ |
| 0   | Off           | All LEDs off                   |
| 1   | Solid Color   | Static color fill              |
| 2   | Camera Flash  | Brief white flash every 500ms  |
| 3   | Strobe        | Fast on/off at ~30Hz           |
| 4   | Rainbow Chase | Moving rainbow pattern         |
| 5   | Rainbow Hold  | Static rainbow gradient        |
| 6   | Chase         | Moving color band              |
| 9   | Wipe          | Progressive fill               |
| 10  | Scanner       | Larson scanner (Knight Rider)  |
| 11  | Meteor        | Falling streak with tail       |
| 12  | Fire          | Flickering fire simulation     |
| 13  | Heartbeat     | Pulsing heartbeat pattern      |
| 14  | Glitch        | Random flicker/dropout         |
| 15  | Energy        | Dual sine wave pattern         |
| 16  | Sparkle       | Random white sparkles on color |
| 17  | Breathe       | Smooth fade in/out             |
| 18  | Alternate     | Even/odd pixel pattern         |

## Supported LED Types

| Type | Chipset      | Timing  | Notes                    |
| ---- | ------------ | ------- | ------------------------ |
| 0    | WS2812B      | 800 KHz | Most common, default     |
| 1    | SK6812       | 800 KHz | WS2812B compatible       |
| 2    | SK6812 RGBW  | 800 KHz | 4-channel with white LED |
| 3    | WS2811       | 400 KHz | Often 12V, 3 LEDs per IC |
| 4    | WS2813       | 800 KHz | Backup data line         |
| 5    | WS2815       | 800 KHz | 12V version of WS2813    |

## Upload Reliability

The receiver includes several features to ensure reliable show file uploads:

- **Filesystem cleanup on eject/reset:** When USB is ejected or a serial reset is received, the firmware properly unmounts FatFS before rebooting to ensure all writes are complete.
- **Non-destructive show load recovery:** On boot, the receiver remounts FatFS and retries `show.bin` loading without formatting flash. If the initial boot still misses the file, it keeps retrying in the background.
- **Radio auto-recovery:** If the RFM69 does not initialize on the first boot attempt, the firmware automatically retries instead of staying stuck in a failed state.
- **Safer USB entry:** The config button must stay held briefly during boot before the receiver enters USB upload mode, which reduces accidental entry from button bounce or noisy resets.
- **Visual feedback:** The display shows "SYNCING..." during filesystem cleanup and "EJECTED!" or "REBOOTING" before restart.

## Dependencies

- [RadioHead](http://www.airspayce.com/mikem/arduino/RadioHead/) - RH_RF69
- [Adafruit NeoPixel](https://github.com/adafruit/Adafruit_NeoPixel)
- [Adafruit SSD1306](https://github.com/adafruit/Adafruit_SSD1306)
- [Adafruit GFX](https://github.com/adafruit/Adafruit-GFX-Library)
- Arduino-Pico core (for FatFS, FatFSUSB, EEPROM)

## Version

Receiver 0.4.0 · v5 and v7 shows.
