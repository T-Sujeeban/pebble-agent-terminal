# Focus Timer

A countdown timer watch app for PebbleOS (Pebble Time 2 / emery, Round 2 / gabbro).

## Flow

Setup is three screens in a row (BACK goes to the previous screen):

1. **Mode**: `Duration` (count down a length of time) or `Until time` (count down to a clock time today/tomorrow). UP/DN to choose, SELECT next. Long-press SELECT starts immediately.
2. **Value**: the duration as H:MM, or the target clock time as HH:MM (shows the current time underneath). UP/DN step 5 min (hold to repeat), SELECT next.
3. **Vibe**: reminder vibration interval - `Auto`, `off`, 1, 2, 5, 10, 15, 30 min. UP/DN changes it and the watch starts test-vibrating; SELECT starts the timer (long-press SELECT also works).

Then the **run screen** starts: current time on top, time remaining huge in the middle, `ends HH:MM | vib …` below.

## Vibration ("Vibe")

- While the timer runs, the watch vibrates once every interval. Auto (default) = every min(10 min, duration/10), e.g. a 25 min timer vibrates every 2 m 30 s.
- On the vibe screen the watch **test-vibrates until you press a button** (UP/DN re-tests the newly selected interval).
- When the timer reaches zero, the watch **alarms (repeating vibration) until any button is pressed**; SELECT then clears back to the mode screen.

## Run screen buttons

- **SELECT**: pause / resume (when finished: clear and go back to the mode screen)
- **UP**: open the vibe screen to change/test the interval (the timer keeps running, it does not pause; SELECT or BACK returns to the timer)
- **BACK**: stop confirmation screen - the timer keeps running there too; SELECT stops the timer (deletes the timeline pin, back to the mode screen), BACK returns to the timer

Note: a Pebble app only runs while open, so interval vibes happen while the app is on screen. Timers of 15 min or more also push a timeline pin that fires at the end time even if the app is closed, and reopening the app after the end time starts the alarm (vibrates until a button is pressed) and shows DONE.

## Build (fully on GitHub)

Every push to main that touches focus-timer/ runs .github/workflows/build-focus-timer.yml: it installs pebble-tool + the Pebble SDK, runs pebble build, uploads the .pbw as an Actions artifact and creates a prerelease GitHub release (tag focus-timer-v<run_number>).

Install: download focus-timer.pbw from the release/artifact and sideload it (open the .pbw with the Pebble app on your phone), or with developer connection enabled run:

    pebble install --phone 127.0.0.1 focus-timer/build/focus-timer.pbw

## Dev

    cd focus-timer
    pebble sdk install latest
    pebble build
    pebble install --emulator emery   # if QEMU available
