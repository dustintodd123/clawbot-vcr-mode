# ClawBot VCR Mode

Record your ClawBot's moves, save them, and play them back in a loop, like a VCR for your robot arm.

VCR Mode is replacement firmware for the [HackMakeMod ClawBot robotic arm kit](https://hackmakemod.com/products/clawbot-robotic-arm-kit). It keeps the stock knob controls and adds a D-pad recorder with animated screens.

![Boot animation and Ready screen](docs/images/boot-and-ready.png)

[![Open in Axie Studio](https://img.shields.io/badge/Open_in-Axie_Studio-2ea44f?style=for-the-badge)](https://studio.axiometa.io/dashboard?tab=community&project=31ac54c3-1c92-4bab-a469-2f0075c8f1a7)

**The fastest way to install VCR Mode is the [Axie Studio community edition](https://studio.axiometa.io/dashboard?tab=community&project=31ac54c3-1c92-4bab-a469-2f0075c8f1a7).** It's the same firmware as this repo, published as a ready-to-flash project in Axie Studio, the tool HackMakeMod uses for the stock ClawBot firmware. Open it, make your own copy, and flash it to your ClawBot. You don't need to install anything or copy any code.

Use this GitHub repo if you want to read the code, use the Arduino IDE instead of Studio, or report a problem.

> This is a community mod. It isn't made or supported by HackMakeMod or Axiometa.

## Features

- **Record** every move you make with the knob, including the pauses between moves.
- **Save** the recording to the board's flash memory, so it survives power-off.
- **Play** the recording in an endless loop at the speed you recorded it.
- **Animated screens**: a cursive "hello" at boot, a flashing ON AIR light while recording, a spinning disc on save, arrows and an opening or closing claw during playback, a STOP sign, and a trash can on erase.

## Controls

| Control | Action |
|---|---|
| Turn the knob | Move the selected joint (2° per click) |
| Click the knob | Select the next joint: Shoulder, Elbow, Gripper |
| **D-pad Up** | Erase the current recording and start a new one (ON AIR) |
| **D-pad Down** | Save the recording |
| **D-pad Right** | Play the recording in a loop |
| **D-pad Center** | Stop playback. While recording, it stops without saving |
| **D-pad Left** | Erase the recording from memory and flash |

To record a routine:

1. Press **Up**. The screen shows a flashing **ON AIR** light.
2. Move the arm with the knob. Click the knob to switch joints. Pauses are recorded too.
3. Press **Down** to save. The screen shows how many moves were saved.
4. Press **Right** to play it back. Press **Center** to stop.

If the memory fills while you're recording, VCR Mode saves automatically.

## Screens

| Recording and saving | Playback |
|---|---|
| ![ON AIR and save screens](docs/images/record-and-save.png) | ![Playback screens](docs/images/playback.png) |

![Stop and erase screens](docs/images/stop-erase.png)

These images come from a desktop simulation of the firmware's drawing code. They're shown at 3× size.

## Install

VCR Mode uses the same hardware and ports as the stock ClawBot firmware, so you don't need to rewire anything:

| Port | Module |
|---|---|
| P1 | Rotary encoder |
| P2 | Servo adapter |
| P3 | 0.96" display |
| P4 | Button D-pad |

### Option 1: Axie Studio (easiest)

1. Open the [ClawBot VCR Mode community edition](https://studio.axiometa.io/dashboard?tab=community&project=31ac54c3-1c92-4bab-a469-2f0075c8f1a7) in Axie Studio. Sign in if Studio asks you to.
2. Make your own copy of the project.
3. Connect your Genesis Mini with a USB-C cable and flash the project.

This is the same way you installed the stock firmware when you built your ClawBot. To go back to the stock firmware, flash the [original ClawBot project](https://studio.axiometa.io/community/ae26a31c-1778-4246-9b72-738fa8aa1a36) again.

### Option 2: Copy the code into Studio yourself

Use this option if you want a newer version from this repo than the one in the community edition.

1. Open the [stock ClawBot project](https://studio.axiometa.io/community/ae26a31c-1778-4246-9b72-738fa8aa1a36) in Axie Studio and make your own copy.
2. Replace its code with the contents of [`clawbot_vcr_mode/clawbot_vcr_mode.ino`](clawbot_vcr_mode/clawbot_vcr_mode.ino).
3. Flash the project to your board.

### Option 3: Arduino IDE

1. Install the Axiometa board support for the Genesis Mini (see [axiometa.io](https://axiometa.io)).
2. Install these libraries from the Library Manager: **RotaryEncoder** (by Matthias Hertel), **Adafruit GFX Library**, and **Adafruit ST7735 and ST7789 Library**. `Preferences` comes with the ESP32 core.
3. Open `clawbot_vcr_mode/clawbot_vcr_mode.ino`, select your board and port, and upload.

### Servo centering still works

At power-up, VCR Mode moves every joint to 90°, just like the stock firmware. The servo-centering step in the [ClawBot build guide](https://hackmakemod.com/blogs/projects/clawbot) works the same way with VCR Mode installed. A saved recording doesn't play until you press **Right**, so the arm never moves on its own at boot.

## How recording works

- While you're recording, the arm's position is checked every 50 ms. A memory slot is used only when the position changes.
- When the arm sits still, no slots are used. The pause is stored as a single "wait" slot when you move again.
- There are 1,200 slots, about 60 seconds of continuous movement. Pauses add almost nothing.
- During playback, the arm moves smoothly from its current position to the start of the recording, then follows it at the original timing. At the end of each loop, it glides back to the start.

## Customize

These settings are near the top of the sketch:

| Setting | Default | What it does |
|---|---|---|
| `MAX_FRAMES` | `1200` | Number of memory slots (6 bytes each) |
| `SAMPLE_MS` | `50` | How often the position is sampled while recording |
| `RETURN_MS` | `800` | Time to glide back to the start of the recording |
| `SHOULDER_INC_MOTION` | `MOT_RIGHT` | Arrow shown when the shoulder angle goes up |
| `ELBOW_INC_MOTION` | `MOT_UP` | Arrow shown when the elbow angle goes up |
| `GRIPPER_INC_MOTION` | `MOT_OPEN` | Claw animation shown when the gripper angle goes up |

If a playback arrow points the wrong way on your arm, swap it for its opposite (for example `MOT_RIGHT` for `MOT_LEFT`).

If `MAX_FRAMES` is raised much past 1,200, saves can fail because the board's settings storage (NVS) is small. The screen shows **SAVE FAILED** if that happens.

## Troubleshooting

| Problem | Fix |
|---|---|
| A D-pad button does the wrong action | Adjust the voltage ranges in `readDPadRaw()` |
| The screen shows **NOTHING RECORDED** | Press **Up**, record some moves, then press **Down** |
| A recording disappeared after a restart | It wasn't saved. Press **Down** after recording |

## Credits

Based on the stock ClawBot firmware from [HackMakeMod](https://hackmakemod.com). The ClawBot kit, its build guide, and the original sketch belong to HackMakeMod.
