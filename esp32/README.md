# ESP32 LED over USB serial

Press Space on the Mac and the ESP32's onboard LED toggles. This tests
the link that will later carry DOOM's keys, since the board has no
buttons to play with.

- `main/main.c` is the firmware. Each space (`' '`) it receives over
  USB serial toggles the LED, and it answers `LED ON` or `LED OFF`.
  It ignores every other byte.
- `tools/space_led.py` runs on the Mac. It reads keys in the terminal
  and sends Space to the board. Ctrl+C quits.

## Pick your board

Edit `main/board_config.h` if your LED is on a different pin:

| Chip | Default LED | Notes |
|---|---|---|
| ESP32-S3 | RGB on GPIO 48 | DevKitC-1 v1.1 uses GPIO 38 |
| ESP32-C3 | RGB on GPIO 8 | |
| ESP32 | plain LED on GPIO 2 | set `LED_ACTIVE_HIGH 0` if it lights when the pin is low |

The firmware listens on both USB ports of S3 and C3 boards
("USB" and "UART"), so either one works.

## Build and flash (ESP-IDF 5.x)

One-time ESP-IDF setup on macOS:

```sh
brew install cmake ninja dfu-util
git clone -b v5.4 --recursive https://github.com/espressif/esp-idf.git ~/esp/esp-idf
~/esp/esp-idf/install.sh esp32s3        # or esp32, esp32c3
```

Then in each new terminal:

```sh
. ~/esp/esp-idf/export.sh
cd esp32
idf.py set-target esp32s3               # once; or esp32, esp32c3
idf.py build flash monitor              # Ctrl+] leaves the monitor
```

The first build downloads the `led_strip` component. The log should
end with `ready, LED on GPIO 48: send a space to toggle it`.

## Flash and run in one step

After the one-time setup above and `idf.py set-target`:

```sh
cd esp32
./flash_and_run.sh                      # or: ./flash_and_run.sh -p /dev/cu.usbmodem1101
```

The script loads ESP-IDF if your shell hasn't already, then builds and
flashes, then starts `space_led.py` using ESP-IDF's Python, so no venv
is needed.

The firmware stays in flash and starts on every power-up. After you've
flashed it once, you only need the Mac side below.

## Run the Mac side

The monitor holds the serial port, so quit it first. Then:

```sh
cd esp32/tools
python3 -m venv .venv
.venv/bin/pip install -r requirements.txt
.venv/bin/python space_led.py           # finds the board by its USB IDs
.venv/bin/python space_led.py -p /dev/cu.usbmodem1101   # or name the port
```

Press Space. The LED toggles and the terminal prints `LED ON` or
`LED OFF`.

## If it doesn't work

- **"No ESP32 board found":** run `ls /dev/cu.*` and pass the port
  with `-p`.
- **Replies come back but the LED stays dark:** the LED is on a
  different pin, or is a different type. Fix `main/board_config.h`.
- **No reply at all:** check that `idf.py monitor` isn't still running,
  and that the board isn't sitting in download mode (press RST).
