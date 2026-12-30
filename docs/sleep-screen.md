# Sleep screen

When nobody has touched, pressed or moved the board for five minutes, the
meters fade to black and Clawd falls asleep under a large dim clock. He
breathes slowly and "z z Z" climbs from beside his head. The screen shows no
usage. AMOLED-2.16 (S3) only, and the simulator.

![The sleep screen on an AMOLED-2.16: the clock, the date, and Clawd with his eyes closed](images/sleep-screen-amoled-216.png)

## What wakes it

- **A touch or a button.** The press only wakes the screen: it doesn't also
  press what is behind it. Holding PWR to pair (or for the Wi-Fi setup) still
  works, and the screen lights up while you hold.
- **Motion**: picking the board up or tilting it by about 3 degrees.
- **A prompt or an alert** from the desktop app.

The meters come back as they were, with Clawd in his seat. Usage keeps being
read all along. An alert that is up holds the sleep screen off, and so does
the firmware-update screen. The Wi-Fi setup screen can be covered by it, and
comes back when a phone joins, or opens or sends the page.

The app's Screensaver setting is separate. After 10 or 30 minutes (10 is the
default) his face never gets its turn on this board, as the sleep screen comes
first; at 2 minutes it does. Off doesn't turn the sleep screen off.

On battery the panel still goes fully dark after 30 minutes
(`IDLE_TIMEOUT_MS`), and so does display sleep (`ds`). From there a touch or a
button lights it, not motion, so a board in a bag stays dark.

## The clock

`wall_clock.cpp` keeps local time from the first of these that has it:

1. the desktop app's time, which also sets 12 or 24 hours (24 without it,
   and after a restart until the app writes). The app sends it (`t`, or `lt`)
   only while its Clock or a reset time is on, which is not the default;
2. network time over Wi-Fi, once `CLAWD_TIMEZONE` in `secrets.h` names the
   time zone ([wifi-source.md](wifi-source.md));
3. the board's PCF85063, read at boot. The other two set it when it is 2 s or
   more off, checked when they first come and every hour.

With no time from any of them, the screen shows Clawd alone. With the board's
own clock as the only source, nothing corrects its drift or a change to
daylight saving time. The PCF85063
reports when its oscillator has stopped, and such a time is not used.

## Settings

In `firmware/src/idle_cfg.h`:

| Constant | Default | Meaning |
| --- | --- | --- |
| `SLEEP_SCREEN_AFTER_MS` | 5 minutes | Quiet time before it; 0 = never |
| `SLEEP_SCREEN_BRIGHTNESS` | 48 of 255 | Brightness at most, below the button's lowest level |

`MOTION_THRESHOLD_G` in `sleep_model.h` is how much motion wakes it. A board at
rest on a desk reads under 0.003 g; the threshold is 0.05 g.

The serial command `sleep_screen <seconds>` changes the quiet time until the
next restart (0 = never), and `sleep_screen` alone prints the state:

```
{"sleep_screen":true,"after_s":6,"undisturbed_s":19,"clock":1798501058,"brightness":48}
```

## How it is built

- `sleep_screen.cpp` is an LVGL screen of its own (`lv_screen_load`), so the
  meters' widgets aren't touched. It is compiled in with
  `-DBOARD_HAS_SLEEP_SCREEN=1` and needs a panel of 400 px or more.
- Clawd is frame 12 of the official `pointing` animation, crouched with his
  eyes shut, drawn as rectangles from the frame data. There is no official
  sleeping animation. The breath stretches his body by 6 px; the frame itself
  is unchanged.
- `director_sleep()` sends him home before the fade and keeps him in his seat
  until the screen is off, so there is only ever one Clawd.
- `sleep_model.cpp` holds the pure rules (breath, z's, clock text, motion),
  tested in `test_sleep_screen`.
- About 11 % of the pixels are lit, and everything moves by a few pixels each
  minute against burn-in.

In the simulator it is off until asked for:

```bash
cd firmware && SIM_CMDS="8000:sleep_screen 5" .pio/build/sim/program
```
