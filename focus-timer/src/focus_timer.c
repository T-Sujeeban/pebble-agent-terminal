#include <pebble.h>

// AppMessage keys (must match messageKeys in package.json)
#define KEY_DURATION 5
#define KEY_UNIQUEID 10
#define KEY_TOTAL_TIME 15

#define PERSIST_KEY_STATE 0xF0C1
#define STATE_MAGIC 0xF0C10002u
#define PIN_MIN_SECONDS (15 * 60)

#define VIBE_AUTO 0u
#define VIBE_OFF 0xFFFFFFFFu

enum { MODE_DURATION = 0, MODE_UNTIL = 1 };
enum {
  SCR_MODE = 0,  // choose Duration vs Until time
  SCR_VALUE = 1, // set the value
  SCR_VIBE = 2,  // set / test the vibration interval
  SCR_RUN = 3,   // timer display
  SCR_STOP = 4   // stop confirmation (timer keeps running here)
};

typedef struct {
  uint32_t magic;
  int32_t  pin_id;            // timeline pin id (0 = none)
  int32_t  end_time;          // absolute epoch seconds while running
  uint32_t duration;          // total seconds
  uint32_t paused_remaining;  // seconds left while paused
  uint8_t  mode;              // MODE_DURATION / MODE_UNTIL
  uint32_t vibe_sec;         // VIBE_AUTO / VIBE_OFF / interval in seconds
  uint8_t  running;
  uint8_t  finished;
  uint8_t  alerted;           // end alarm already fired
} TimerState;

static TimerState s_state;
static Window *s_window;
static StatusBarLayer *s_status;
static TextLayer *s_top, *s_main, *s_sub, *s_hint;
static char s_top_buf[40], s_main_buf[32], s_sub_buf[48], s_hint_buf[56];
static int s_screen = SCR_MODE;
static int s_setup_mode = MODE_DURATION;
static uint32_t s_val_min = 25;   // setup value in minutes (duration, or HH:MM target)
static int s_vibe_idx = 0;
static int s_vibe_from_run = 0;   // vibe screen opened from the run screen
static uint32_t s_last_vibe_mark = 0;
static AppTimer *s_alarm_timer = NULL;  // end-of-timer alarm: vibrates until a button is pressed
static AppTimer *s_test_timer = NULL;   // vibe test on the vibe screen: vibrates until a button is pressed
static uint8_t s_alarm_active = 0;   // 1 while the end alarm / interval alert should keep vibrating
static uint8_t s_test_active = 0;    // 1 while the vibe test should keep vibrating
static uint32_t s_vibe_cycle = 0;    // escalation step of the running vibration

static const uint32_t k_vibe_options[] = { VIBE_AUTO, VIBE_OFF, 30, 60, 90, 120, 150, 180, 300, 600, 900, 1800 };
#define VIBE_OPTION_COUNT ((int)(sizeof(k_vibe_options) / sizeof(k_vibe_options[0])))
#define APP_VERSION "1.15.0"

static void refresh_clicks(void);
static void test_stop(void);
static void update_display(void);

// fonts_get_system_font() returns NULL for fonts the firmware doesn't bundle;
// passing NULL to text_layer_set_font() hard-faults, so always fall back.
static GFont safe_font(const char *key) {
  GFont f = fonts_get_system_font(key);
  if (!f) f = fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD);
  if (!f) f = fonts_get_system_font(FONT_KEY_GOTHIC_14);
  return f;
}

static void state_save(void) {
  s_state.magic = STATE_MAGIC;
  persist_write_data(PERSIST_KEY_STATE, &s_state, sizeof(s_state));
}

static void state_load(void) {
  if (persist_read_data(PERSIST_KEY_STATE, &s_state, sizeof(s_state)) == (int)sizeof(s_state) &&
      s_state.magic == STATE_MAGIC) {
    return;
  }
  memset(&s_state, 0, sizeof(s_state));
  s_state.magic = STATE_MAGIC;
  s_state.vibe_sec = VIBE_AUTO;
}

// Interval between reminder vibrations, in seconds.
// Auto = min(10 min, duration / 10). Off = 0.
static uint32_t effective_interval(uint32_t duration, uint32_t vibe_sec) {
  if (vibe_sec == VIBE_OFF) return 0;
  if (vibe_sec == VIBE_AUTO) {
    uint32_t i = duration / 10;
    if (i > 600) i = 600;
    return i;
  }
  return vibe_sec;
}

static int32_t state_remaining(void) {
  if (s_state.finished) return 0;
  if (s_state.running) {
    int32_t rem = s_state.end_time - (int32_t)time(NULL);
    return rem > 0 ? rem : 0;
  }
  return (int32_t)s_state.paused_remaining;
}

static void format_remaining(int32_t rem, char *buf, size_t n) {
  if (rem >= 3600) {
    snprintf(buf, n, "%d:%02d:%02d", (int)(rem / 3600), (int)((rem / 60) % 60), (int)(rem % 60));
  } else {
    snprintf(buf, n, "%02d:%02d", (int)(rem / 60), (int)(rem % 60));
  }
}

static void format_interval(uint32_t secs, char *buf, size_t n) {
  if (secs == 0) {
    snprintf(buf, n, "off");
  } else if (secs >= 60 && secs % 60 == 0) {
    snprintf(buf, n, "%u m", (unsigned)(secs / 60));
  } else if (secs >= 60) {
    snprintf(buf, n, "%u m %u s", (unsigned)(secs / 60), (unsigned)(secs % 60));
  } else {
    snprintf(buf, n, "%u s", (unsigned)secs);
  }
}

static void send_pin(uint32_t secs) {
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) return;
  int32_t uid = (int32_t)(time(NULL) & 0x7FFFFFFF);
  dict_write_int32(iter, KEY_UNIQUEID, uid);
  dict_write_int32(iter, KEY_DURATION, (int32_t)secs);
  dict_write_int32(iter, KEY_TOTAL_TIME, (int32_t)secs);
  dict_write_end(iter);
  s_state.pin_id = uid;
  state_save();
  app_message_outbox_send();
}

static void send_delete_pin(void) {
  if (s_state.pin_id == 0) return;
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) return;
  dict_write_int32(iter, KEY_UNIQUEID, s_state.pin_id);
  dict_write_int32(iter, KEY_DURATION, 0);
  dict_write_int32(iter, KEY_TOTAL_TIME, 0);
  dict_write_end(iter);
  app_message_outbox_send();
}

// Duration the setup screens would produce right now.
static uint32_t prospective_secs(void) {
  if (s_setup_mode == MODE_DURATION) {
    uint32_t secs = s_val_min * 60;
    return secs < 60 ? 60 : secs;
  }
  time_t now = time(NULL);
  struct tm *lt = localtime(&now);
  int32_t diff = (int32_t)s_val_min - (lt->tm_hour * 60 + lt->tm_min);
  if (diff <= 0) diff += 24 * 60;
  return (uint32_t)diff * 60;
}

static void update_display(void) {
  switch (s_screen) {
    case SCR_MODE:
      text_layer_set_font(s_main, safe_font(FONT_KEY_GOTHIC_28_BOLD));
      snprintf(s_top_buf, sizeof(s_top_buf), "Focus Timer v%s", APP_VERSION);
      snprintf(s_main_buf, sizeof(s_main_buf),
               s_setup_mode == MODE_DURATION ? "Duration" : "Until time");
      s_sub_buf[0] = '\0';
      snprintf(s_hint_buf, sizeof(s_hint_buf), "UP/DN choose  SEL next");
      break;
    case SCR_VALUE: {
      text_layer_set_font(s_main, safe_font(FONT_KEY_LECO_42_NUMBERS));
      snprintf(s_top_buf, sizeof(s_top_buf),
               s_setup_mode == MODE_DURATION ? "Duration" : "Until time");
      if (s_setup_mode == MODE_UNTIL) {
        snprintf(s_main_buf, sizeof(s_main_buf), "%02d:%02d",
                 (int)(s_val_min / 60), (int)(s_val_min % 60));
      } else {
        snprintf(s_main_buf, sizeof(s_main_buf), "%d:%02d",
                 (int)(s_val_min / 60), (int)(s_val_min % 60));
      }
      if (s_setup_mode == MODE_UNTIL) {
        time_t now = time(NULL);
        struct tm *lt = localtime(&now);
        snprintf(s_sub_buf, sizeof(s_sub_buf), "now %02d:%02d", lt->tm_hour, lt->tm_min);
      } else {
        snprintf(s_sub_buf, sizeof(s_sub_buf), "hours : minutes");
      }
      snprintf(s_hint_buf, sizeof(s_hint_buf), "UP/DN 1 min  SEL next");
      break;
    }
    case SCR_VIBE: {
      text_layer_set_font(s_main, safe_font(FONT_KEY_GOTHIC_28_BOLD));
      uint32_t v = k_vibe_options[s_vibe_idx];
      uint32_t dur = s_vibe_from_run ? s_state.duration : prospective_secs();
      uint32_t interval = effective_interval(dur, v);
      char ib[32];
      format_interval(interval, ib, sizeof(ib));
      if (s_vibe_from_run) {
        int32_t rem = state_remaining();
        char rb[16];
        format_remaining(rem > 0 ? rem : 0, rb, sizeof(rb));
        snprintf(s_top_buf, sizeof(s_top_buf), "left %s", rb);
      } else {
        snprintf(s_top_buf, sizeof(s_top_buf), "Vibe interval");
      }
      if (v == VIBE_OFF) {
        snprintf(s_main_buf, sizeof(s_main_buf), "off");
        snprintf(s_sub_buf, sizeof(s_sub_buf), "no reminder vibes");
      } else if (v == VIBE_AUTO) {
        snprintf(s_main_buf, sizeof(s_main_buf), "Auto");
        snprintf(s_sub_buf, sizeof(s_sub_buf), "vibrates every %s", ib);
      } else {
        char vb[32];
        format_interval(v, vb, sizeof(vb));
        snprintf(s_main_buf, sizeof(s_main_buf), "%s", vb);
        snprintf(s_sub_buf, sizeof(s_sub_buf), "vibrates every %s", ib);
      }
      snprintf(s_hint_buf, sizeof(s_hint_buf),
               s_vibe_from_run ? "UP/DN test  SEL back" : "UP/DN set   SEL start");
      break;
    }
    case SCR_RUN: {
      int done = s_state.finished || state_remaining() <= 0;
      text_layer_set_font(s_main, safe_font(done ? FONT_KEY_BITHAM_30_BLACK : FONT_KEY_LECO_42_NUMBERS));
      time_t now = time(NULL);
      struct tm *lt = localtime(&now);
      strftime(s_top_buf, sizeof(s_top_buf), "%H:%M", lt);
      int32_t rem = state_remaining();
      if (done) {
        snprintf(s_main_buf, sizeof(s_main_buf), "DONE");
      } else {
        format_remaining(rem, s_main_buf, sizeof(s_main_buf));
      }
      char ib[32];
      format_interval(effective_interval(s_state.duration, s_state.vibe_sec), ib, sizeof(ib));
      if (s_state.finished) {
        snprintf(s_sub_buf, sizeof(s_sub_buf), "done | vib %s", ib);
      } else if (s_state.running) {
        time_t et = (time_t)s_state.end_time;
        struct tm *etm = localtime(&et);
        char end_buf[8];
        strftime(end_buf, sizeof(end_buf), "%H:%M", etm);
        snprintf(s_sub_buf, sizeof(s_sub_buf), "ends %s | vib %s", end_buf, ib);
      } else {
        snprintf(s_sub_buf, sizeof(s_sub_buf), "paused | vib %s", ib);
      }
      if (s_state.finished) {
        snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL clear");
      } else if (s_state.running) {
        snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL pause UP vibe BK stop");
      } else {
        snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL resume UP vibe BK stop");
      }
      break;
    }
    case SCR_STOP: {
      text_layer_set_font(s_main, safe_font(FONT_KEY_LECO_42_NUMBERS));
      snprintf(s_top_buf, sizeof(s_top_buf), "Stop timer?");
      int32_t rem = state_remaining();
      if (s_state.finished || rem <= 0) {
        snprintf(s_main_buf, sizeof(s_main_buf), "DONE");
      } else {
        format_remaining(rem, s_main_buf, sizeof(s_main_buf));
      }
      snprintf(s_sub_buf, sizeof(s_sub_buf),
               s_state.finished ? "already finished" : "timer still running");
      snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL stop   BACK keep");
      break;
    }
  }
  if (s_alarm_active || s_test_active) {
    snprintf(s_hint_buf, sizeof(s_hint_buf), "%s", "PRESS ANY BUTTON");
  }
  text_layer_set_text(s_top, s_top_buf);
  text_layer_set_text(s_main, s_main_buf);
  text_layer_set_text(s_sub, s_sub_buf);
  text_layer_set_text(s_hint, s_hint_buf);
}

// ----- escalating alarm/test vibration (standard pulses only) -----
// The motor is on/off with no real "level", so intensity escalates in steps:
// short taps -> double taps -> long buzz. At the top step pulses are re-fired
// faster than their own length, so they merge into one continuous buzz. The
// chain is re-asserted by the 1 Hz tick as well, so it cannot stop until a
// button is pressed.
#define VIBE_CYCLE_MS 400
static void ramp_vibe(void) {
  if (s_vibe_cycle < 2) vibes_short_pulse();
  else if (s_vibe_cycle < 4) vibes_double_pulse();
  else vibes_long_pulse();
  s_vibe_cycle++;
}

// ----- end-of-timer alarm: escalating vibration until a button is pressed -----
static void alarm_pulse(void *ctx) {
  if (!s_alarm_active) return;
  ramp_vibe();
  s_alarm_timer = app_timer_register(VIBE_CYCLE_MS, alarm_pulse, NULL);
}
static void alarm_start(void) {
  s_alarm_active = 1;
  s_vibe_cycle = 0;
  ramp_vibe();
  if (!s_alarm_timer) s_alarm_timer = app_timer_register(VIBE_CYCLE_MS, alarm_pulse, NULL);
}
static void alarm_stop(void) {
  s_alarm_active = 0;
  if (s_alarm_timer) {
    app_timer_cancel(s_alarm_timer);
    s_alarm_timer = NULL;
  }
  // no vibes_cancel() call: on current firmware it can permanently disable
  // the motor until reboot, which killed the alarm after one pulse.
}

// ----- vibe test on the vibe screen: escalating vibration until a button is pressed -----
static void test_pulse(void *ctx) {
  if (!s_test_active) return;
  ramp_vibe();
  s_test_timer = app_timer_register(VIBE_CYCLE_MS, test_pulse, NULL);
}
static void test_start(void) {
  test_stop();
  s_test_active = 1;
  s_vibe_cycle = 0;
  ramp_vibe();
  s_test_timer = app_timer_register(VIBE_CYCLE_MS, test_pulse, NULL);
}
static void test_stop(void) {
  s_test_active = 0;
  if (s_test_timer) {
    app_timer_cancel(s_test_timer);
    s_test_timer = NULL;
  }
  // no vibes_cancel() call: see alarm_stop()
}

// While an alert (end alarm, interval alert or vibe test) is vibrating, any
// button press must ONLY hush it and dismiss the "press any button" message:
// the button's normal action is swallowed.
static uint8_t hush_if_alerting(void) {
  if (!s_alarm_active && !s_test_active) return 0;
  alarm_stop();
  test_stop();
  update_display();
  return 1;
}

static void start_timer(void) {
  test_stop();
  uint32_t secs = prospective_secs();
  time_t now = time(NULL);
  s_state.mode = (uint8_t)s_setup_mode;
  s_state.duration = secs;
  s_state.end_time = (int32_t)now + (int32_t)secs;
  s_state.paused_remaining = 0;
  s_state.running = 1;
  s_state.finished = 0;
  s_state.alerted = 0;
  s_state.pin_id = 0;
  s_state.vibe_sec = k_vibe_options[s_vibe_idx];
  s_last_vibe_mark = 0;
  state_save();
  if (secs >= PIN_MIN_SECONDS) send_pin(secs);
  s_screen = SCR_RUN;
  s_vibe_from_run = 0;
  update_display();
  refresh_clicks();
}

static void stop_timer(void) {
  alarm_stop();
  test_stop();
  send_delete_pin();
  memset(&s_state, 0, sizeof(s_state));
  s_state.magic = STATE_MAGIC;
  s_state.vibe_sec = k_vibe_options[s_vibe_idx];
  state_save();
  s_screen = SCR_MODE;
  s_vibe_from_run = 0;
  update_display();
  refresh_clicks();
}

static void toggle_pause(void) {
  time_t now = time(NULL);
  if (s_state.running) {
    int32_t rem = s_state.end_time - (int32_t)now;
    s_state.paused_remaining = rem > 0 ? (uint32_t)rem : 0;
    s_state.running = 0;
  } else {
    s_state.end_time = (int32_t)now + (int32_t)s_state.paused_remaining;
    s_state.running = 1;
    uint32_t interval = effective_interval(s_state.duration, s_state.vibe_sec);
    uint32_t elapsed = s_state.duration - s_state.paused_remaining;
    s_last_vibe_mark = interval ? elapsed / interval : 0;
  }
  state_save();
  update_display();
}

static void on_timer_end(void) {
  s_state.running = 0;
  s_state.finished = 1;
  s_state.alerted = 1;
  state_save();
  test_stop();    // do not double up the vibe test with the alarm
  alarm_start();  // escalating vibration until a button is pressed
  if (s_screen != SCR_RUN) {
    s_screen = SCR_RUN;
    refresh_clicks();
  }
  update_display();
}

static void tick_handler(struct tm *tick_time, TimeUnits units_changed) {
  // The alarm / vibe test must keep vibrating until a button is pressed:
  // the 1 Hz tick re-asserts a pulse every second even if the chain was lost.
  if (s_alarm_active) {
    ramp_vibe();
    if (!s_alarm_timer) s_alarm_timer = app_timer_register(VIBE_CYCLE_MS, alarm_pulse, NULL);
  }
  if (s_test_active) {
    ramp_vibe();
    if (!s_test_timer) s_test_timer = app_timer_register(VIBE_CYCLE_MS, test_pulse, NULL);
  }
  if (s_state.running && !s_state.finished) {
    time_t now = time(NULL);
    int32_t rem = s_state.end_time - (int32_t)now;
    if (rem <= 0) {
      on_timer_end();
      return;
    }
    uint32_t elapsed = s_state.duration - (uint32_t)rem;
    uint32_t interval = effective_interval(s_state.duration, s_state.vibe_sec);
    if (interval >= 5) {
      uint32_t mark = elapsed / interval;
      if (mark > s_last_vibe_mark) {
        s_last_vibe_mark = mark;
        alarm_start();  // interval alert: escalating vibration until a button is pressed
      }
    }
  }
  update_display();
}

// ----- SCR_MODE handlers -----
static void mode_toggle(void) {
  s_setup_mode = (s_setup_mode == MODE_DURATION) ? MODE_UNTIL : MODE_DURATION;
  if (s_setup_mode == MODE_UNTIL) {
    // "Until time" starts at current time + 1 hour by default
    time_t now = time(NULL);
    struct tm *lt = localtime(&now);
    s_val_min = (uint32_t)((lt->tm_hour * 60 + lt->tm_min + 60) % 1440);
  }
  update_display();
}
static void mode_up(ClickRecognizerRef r, void *ctx) { mode_toggle(); }
static void mode_down(ClickRecognizerRef r, void *ctx) { mode_toggle(); }
static void mode_select(ClickRecognizerRef r, void *ctx) {
  s_screen = SCR_VALUE;
  update_display();
  refresh_clicks();
}
static void mode_back(ClickRecognizerRef r, void *ctx) {
  if (s_state.duration > 0) {
    s_screen = SCR_RUN;
    update_display();
    refresh_clicks();
  } else {
    window_stack_pop(s_window);
  }
}

// ----- SCR_VALUE handlers -----
static void value_adjust(int delta) {
  int32_t v = (int32_t)s_val_min + delta;
  while (v < 0) v += 1440;
  v %= 1440;
  s_val_min = (uint32_t)v;
  update_display();
}
static void value_up(ClickRecognizerRef r, void *ctx) { value_adjust(1); }
static void value_down(ClickRecognizerRef r, void *ctx) { value_adjust(-1); }
static void value_select(ClickRecognizerRef r, void *ctx) {
  s_vibe_from_run = 0;
  s_screen = SCR_VIBE;
  // no test vibration here: this screen is only for deciding the interval
  update_display();
  refresh_clicks();
}
static void value_back(ClickRecognizerRef r, void *ctx) {
  s_screen = SCR_MODE;
  update_display();
  refresh_clicks();
}

// ----- SCR_VIBE handlers -----
static void vibe_adjust(int delta) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  s_vibe_idx = (s_vibe_idx + delta + VIBE_OPTION_COUNT) % VIBE_OPTION_COUNT;
  if (s_vibe_from_run) {
    s_state.vibe_sec = k_vibe_options[s_vibe_idx];
    uint32_t interval = effective_interval(s_state.duration, s_state.vibe_sec);
    uint32_t elapsed = s_state.duration - (uint32_t)state_remaining();
    s_last_vibe_mark = interval ? elapsed / interval : 0;
    state_save();
  }
  if (s_vibe_from_run) test_start();  // re-test only when opened from the run screen
  update_display();
}
static void vibe_up(ClickRecognizerRef r, void *ctx) { vibe_adjust(1); }
static void vibe_down(ClickRecognizerRef r, void *ctx) { vibe_adjust(-1); }
static void vibe_select(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  test_stop();
  if (s_vibe_from_run) {
    s_vibe_from_run = 0;
    s_screen = SCR_RUN;
    update_display();
    refresh_clicks();
  } else {
    start_timer();
  }
}
static void vibe_back(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  test_stop();
  if (s_vibe_from_run) {
    s_vibe_from_run = 0;
    s_screen = SCR_RUN;
  } else {
    s_screen = SCR_VALUE;
  }
  update_display();
  refresh_clicks();
}

// ----- shared: long SELECT in the setup flow starts the timer -----
static void setup_start_long(ClickRecognizerRef r, void *ctx) { start_timer(); }

// ----- SCR_RUN handlers -----
static void run_select(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  if (s_state.finished) {
    stop_timer();
    return;
  }
  toggle_pause();
}
static void run_up(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  if (s_state.finished) { return; }
  s_vibe_from_run = 1;
  s_vibe_idx = 0;
  for (int i = 0; i < VIBE_OPTION_COUNT; i++) {
    if (k_vibe_options[i] == s_state.vibe_sec) s_vibe_idx = i;
  }
  s_screen = SCR_VIBE;
  test_start();  // test vibe while the timer keeps running
  update_display();
  refresh_clicks();
}
static void run_back(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  if (s_state.finished) { return; }
  s_screen = SCR_STOP;  // timer keeps running on the confirmation screen
  update_display();
  refresh_clicks();
}

// ----- SCR_STOP handlers -----
static void stop_select(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  stop_timer();
}
static void stop_back(ClickRecognizerRef r, void *ctx) {
  if (hush_if_alerting()) return;  // while vibrating, a button only hushes
  s_screen = SCR_RUN;
  update_display();
  refresh_clicks();
}

static void click_config_provider(void *context) {
  switch (s_screen) {
    case SCR_MODE:
      window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, mode_up);
      window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, mode_down);
      window_single_click_subscribe(BUTTON_ID_SELECT, mode_select);
      window_long_click_subscribe(BUTTON_ID_SELECT, 600, setup_start_long, NULL);
      window_single_click_subscribe(BUTTON_ID_BACK, mode_back);
      break;
    case SCR_VALUE:
      window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, value_up);
      window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, value_down);
      window_single_click_subscribe(BUTTON_ID_SELECT, value_select);
      window_long_click_subscribe(BUTTON_ID_SELECT, 600, setup_start_long, NULL);
      window_single_click_subscribe(BUTTON_ID_BACK, value_back);
      break;
    case SCR_VIBE:
      window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, vibe_up);
      window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, vibe_down);
      window_single_click_subscribe(BUTTON_ID_SELECT, vibe_select);
      if (!s_vibe_from_run) {
        window_long_click_subscribe(BUTTON_ID_SELECT, 600, setup_start_long, NULL);
      }
      window_single_click_subscribe(BUTTON_ID_BACK, vibe_back);
      break;
    case SCR_RUN:
      window_single_click_subscribe(BUTTON_ID_SELECT, run_select);
      window_single_click_subscribe(BUTTON_ID_UP, run_up);
      window_single_click_subscribe(BUTTON_ID_BACK, run_back);
      break;
    case SCR_STOP:
      window_single_click_subscribe(BUTTON_ID_SELECT, stop_select);
      window_single_click_subscribe(BUTTON_ID_BACK, stop_back);
      break;
  }
}

static void refresh_clicks(void) {
  window_set_click_config_provider(s_window, click_config_provider);
}

static void window_load(Window *window) {
  // Window background defaults to GColorWhite: without this, white text is
  // invisible (blank screen).
  window_set_background_color(window, GColorBlack);

  Layer *root = window_get_root_layer(window);
  GRect b = layer_get_bounds(root);
  int16_t w = b.size.w;
  int16_t h = b.size.h;

  s_status = status_bar_layer_create();
  layer_add_child(root, status_bar_layer_get_layer(s_status));

  s_top = text_layer_create(GRect(0, 18, w, 30));
  s_main = text_layer_create(GRect(0, 52, w, 56));
  s_sub = text_layer_create(GRect(0, 112, w, 24));
  s_hint = text_layer_create(GRect(0, h - 24, w, 22));

  TextLayer *all[4] = { s_top, s_main, s_sub, s_hint };
  for (int i = 0; i < 4; i++) {
    text_layer_set_text_alignment(all[i], GTextAlignmentCenter);
    text_layer_set_text_color(all[i], GColorWhite);
    text_layer_set_background_color(all[i], GColorClear);
    text_layer_set_overflow_mode(all[i], GTextOverflowModeTrailingEllipsis);
    layer_add_child(root, text_layer_get_layer(all[i]));
  }
  text_layer_set_font(s_top, safe_font(FONT_KEY_GOTHIC_28_BOLD));
  text_layer_set_font(s_main, safe_font(FONT_KEY_LECO_42_NUMBERS));
  text_layer_set_font(s_sub, safe_font(FONT_KEY_ROBOTO_CONDENSED_21));
  text_layer_set_font(s_hint, safe_font(FONT_KEY_ROBOTO_CONDENSED_21));

  window_set_click_config_provider(window, click_config_provider);
}

static void window_unload(Window *window) {
  status_bar_layer_destroy(s_status);
  text_layer_destroy(s_top);
  text_layer_destroy(s_main);
  text_layer_destroy(s_sub);
  text_layer_destroy(s_hint);
}

static void outbox_sent_cb(DictionaryIterator *it, void *ctx) {}
static void outbox_failed_cb(DictionaryIterator *it, AppMessageResult reason, void *ctx) {}

static void init(void) {
  state_load();
  time_t now = time(NULL);
  if (s_state.running && s_state.end_time <= (int32_t)now) {
    s_state.running = 0;
    s_state.finished = 1;
    state_save();
  }
  s_vibe_idx = 0;
  for (int i = 0; i < VIBE_OPTION_COUNT; i++) {
    if (k_vibe_options[i] == s_state.vibe_sec) s_vibe_idx = i;
  }
  s_screen = (s_state.duration > 0) ? SCR_RUN : SCR_MODE;

  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers) {
    .load = window_load,
    .unload = window_unload,
  });
  window_stack_push(s_window, true);

  app_message_register_outbox_sent(outbox_sent_cb);
  app_message_register_outbox_failed(outbox_failed_cb);
  app_message_open(APP_MESSAGE_INBOX_SIZE_MINIMUM, APP_MESSAGE_OUTBOX_SIZE_MINIMUM);

  tick_timer_service_subscribe(SECOND_UNIT, tick_handler);
  update_display();

  if (s_state.finished && !s_state.alerted) {
    s_state.alerted = 1;
    state_save();
    alarm_start();  // vibrates until a button is pressed
  }
}

static void deinit(void) {
  state_save();
  tick_timer_service_unsubscribe();
  alarm_stop();
  test_stop();
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
