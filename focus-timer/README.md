# Focus Timer

A countdown timer watch app for PebbleOS (Pebble Time 2 / emery, Round 2 / gabbro).

## Display

Run screen:

- Top line: current time (HH:MM), medium size
- Center: time remaining, huge LCD digits (MM:SS, or H:MM:SS above 1 h)
- Bottom: end time and reminder-vibe interval, plus button hints

Setup screen (when no timer exists): four rows you edit with UP/DOWN, move through with SELECT:

1. Mode: Duration (count down a length) or Until time (count down to a clock time today/tomorrow)
2. Value: H:MM in Duration mode, HH:MM in Until mode (UP/DOWN step 5 min, hold to repeat)
3. Vibe: reminder vibration interval - Auto, off, 1, 2, 5, 10, 15 or 30 min
4. Start: SELECT (or long-press SELECT anywhere) starts the timer

## Reminder vibration ("Vibe")

While the timer runs, the watch vibrates once every interval so you do not have to look at it.

- Auto (default): every min(10 min, duration / 10). E.g. a 25 min timer vibrates every 2 min 30 s; a 2 h timer every 10 min.
- Off or a fixed interval (1/2/5/10/15/30 min) can be chosen instead.

The final alarm is a long + double-pulse vibration when the timer reaches zero.

Note: a Pebble app only runs while open, so interval vibes happen while the app is on screen. Timers of 15 min or more also push a timeline pin that fires at the end time even if the app is closed, and reopening the app after the end time vibrates once and shows DONE.

## Run screen buttons

- SELECT: pause / resume (restart when finished)
- UP: restart
- DOWN: +1 minute (or clear the finished timer)
- BACK: back to setup (timer keeps its persisted end time)

## Build (fully on GitHub)

Every push to main that touches focus-timer/ runs .github/workflows/build-focus-timer.yml: it installs pebble-tool + the Pebble SDK, runs pebble build, uploads the .pbw as an Actions artifact and creates a prerelease GitHub release (tag focus-timer-v<run_number>).

Install: download focus-timer.pbw from the release/artifact and sideload it (open the .pbw with the Pebble app on your phone), or with developer connection enabled run:

    pebble install --phone 127.0.0.1 focus-timer/build/focus-timer.pbw

## Dev

    cd focus-timer
    pebble sdk install latest
    pebble build
    pebble install --emulator emery   # if QEMU available
