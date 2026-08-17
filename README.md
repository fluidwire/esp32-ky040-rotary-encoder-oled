# esp32-ky040-rotary-encoder-oled — drive a scrollable OLED menu with a KY-040 rotary encoder

IoT example by [Fluidwire](https://fluidwire.com/).

Sample sketch for an ESP32 dev board that turns a **KY-040 rotary encoder** and an **SSD1306 128x64 I2C OLED** into a proper on-device settings menu: turn to scroll, press to select, turn again to change a value, hold to go back.

No WiFi, no broker, no cloud. This is the local-UI building block — the part you bolt onto a data logger, a bench instrument or a control box so it can be configured without dragging a laptop out to the site. If your thesis defence involves handing the panel to someone and asking them to change a setting, this is the sketch you start from.

## What it does

Boots, draws a six-item menu in a five-row scrolling viewport with a scrollbar, and reacts to the encoder:

- **Turn** — moves the highlight up and down the list.
- **Press** on a value item (`Contrast`, `Interval`, `Node ID`) — enters edit mode; the value is bracketed as `[10s]` and turning now changes it. Press again to commit.
- **Press** on a toggle (`Invert`) — flips it immediately.
- **Press** on an info item (`Encoder`, `About`) — opens a detail screen.
- **Hold** (~0.6 s) — backs out of edit or info mode without waiting for a press.

Two of the settings do something visible so you can tell the menu is really wired to the hardware: `Contrast` writes the SSD1306 contrast register live as you turn, and `Invert` flips the panel. `Interval` and `Node ID` are stand-ins for whatever your own project needs. Every change is also echoed to the serial monitor.

## How the encoder is decoded

Most KY-040 examples read `DT` on the falling edge of `CLK`. That works when you turn the knob slowly and gives you garbage when you don't — a fast spin outruns the polling and the mechanical contacts bounce, so counts get missed in one direction and doubled in the other.

This sketch instead interrupts on **both** `CLK` and `DT` (`CHANGE` on each) and feeds the two-bit state into a 16-entry quadrature table indexed by `(previous << 2) | current`. Only legal transitions advance the count; a bounce produces an illegal transition that scores zero and is tallied separately as a `bounce` so you can see it happening on the `Encoder` screen. A KY-040 emits four state changes per mechanical detent, so the ISR counts quarter-steps and the main loop divides by four — keeping the remainder, so a partially-turned detent isn't lost.

## Required hardware

- 1x ESP32 dev board
- 1x KY-040 rotary encoder module (the one on a small PCB with `+`, `GND`, `CLK`, `DT`, `SW`)
- 1x SSD1306 128x64 I2C OLED
- Jumper wires

## Required libraries

Install via Library Manager:

- **Adafruit SSD1306** by Adafruit
- **Adafruit GFX Library** by Adafruit (dependency, offered automatically)
- **Adafruit BusIO** by Adafruit (dependency, offered automatically)

The encoder needs no library — the decoder is about thirty lines in the sketch.

## Wiring

| KY-040 pin | ESP32 pin |
|------------|-----------|
| +          | 3V3       |
| GND        | GND       |
| CLK        | GPIO32    |
| DT         | GPIO33    |
| SW         | GPIO25    |

| SSD1306 pin | ESP32 pin |
|-------------|-----------|
| VCC         | 3V3       |
| GND         | GND       |
| SCL         | GPIO22    |
| SDA         | GPIO21    |

Power the KY-040 from **3V3**, not 5V. The module's on-board 10k resistors pull `CLK` and `DT` up to whatever you feed the `+` pin, and an ESP32 GPIO is not 5V tolerant. The sketch also enables the internal pull-ups, so a bare encoder with no breakout PCB works on the same pins.

GPIO32/33/25 were chosen because they have usable internal pull-ups and stay clear of the strapping pins. Avoid GPIO34-39 for the encoder — those are input-only *and* have no internal pull-ups.

## Setup

1. Wire it up as above.
2. Flash. Open the Serial Monitor at **115200 baud**.
3. Turn the knob. The highlight should move one row per detent, in the direction you turned. If it moves two rows or jumps backwards, see troubleshooting.

## Expected serial output

```
[boot] fluidwire ky-040 oled menu
[oled] ok
[menu] turn = move, press = select, hold = back
[menu] cursor -> Invert
[menu] cursor -> Interval
[menu] edit Interval
[menu] Interval = 11s
[menu] Interval = 12s
[menu] commit Interval
[menu] cursor -> Encoder
[menu] open Encoder
[menu] back
```

## Making it yours

The menu is a plain array — add a row and it appears, scrollbar and all:

```c
MenuItem menu[] = {
  { "Contrast",  ITEM_VALUE,  200,   0, 255, 15, ""  },
  { "Invert",    ITEM_TOGGLE,   0,   0,   1,  1, ""  },
  { "Interval",  ITEM_VALUE,   10,   1,  60,  1, "s" },
  ...
};
```

`ITEM_VALUE` gives you min/max/step clamping for free. To make settings survive a reboot, write them to NVS with the `Preferences` library on commit — see [esp32-mqtt-offline-buffer-nvs](https://github.com/fluidwire/esp32-mqtt-offline-buffer-nvs) for the NVS pattern.

## Troubleshooting

- **`[oled] NOT FOUND`** — the display is on 0x3D rather than 0x3C, or SDA/SCL are swapped. Run an I2C scanner and change `OLED_ADDR`.
- **The highlight moves two rows per detent** — your encoder emits a full quadrature cycle per *half* detent. Change `DETENT_QUARTER_STEPS` from `4` to `2`.
- **It moves the wrong way** — swap `PIN_ENC_CLK` and `PIN_ENC_DT`, or negate `detents` in `loop()`.
- **The highlight jitters back and forth when you stop turning** — the encoder is parking between detents, or it is a worn unit. The `bounces` counter on the `Encoder` screen tells you which: a handful is normal, thousands means the contacts are shot. Adding 100nF from `CLK` to `GND` and `DT` to `GND` helps a tired encoder.
- **The button fires twice per press** — raise `DEBOUNCE_MS` from 25 to 50.
- **Nothing happens at all, but the screen drew** — you powered the KY-040 from 5V and it is not pulling the lines down far enough, or `+` isn't connected. Check for 3.3V on the module.
- **The screen is blank after playing with Contrast** — you turned it to 0. Press and turn back up; the sketch never disables the panel, so it is still listening.

## License

MIT — see [LICENSE](LICENSE).

## Got stuck?

Drop by [fluidwire.com](https://fluidwire.com/) — happy to help.
