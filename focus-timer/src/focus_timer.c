#include <pebble.h>

// AppMessage keys (must match messageKeys in package.json)
#define KEY_DURATION 5
#define KEY_UNIQUEID 10
#define KEY_TOTAL_TIME 15

#define PERSIST_KEY_STATE 0xF0C1
#define STATE_MAGIC 0xF0C10001u
#define PIN_MIN_SECONDS (15 * 60)

#define VIBE_AUTO 0
#define VIBE_OFF 255

enum { MODE_DURATION = 0, MODE_UNTIL = 1 };
enum { ROW_MODE = 0, ROW_VALUE = 1, ROW_VIBE = 2, ROW_START = 3, ROW_COUNT = 4 };
enum { SCREEN_SETUP = 0, SCREEN_RUN = 1 };

typedef struct {
  uint32_t magic;
  int32_t  pin_id;            // timeline pin id (0 = none)
  int32_t  end_time;          // absolute epoch seconds while running
  uint32_t duration;          // total seconds
  uint32_t paused_remaining;  // seconds left while paused
  uint8_t  mode;              // MODE_DURATION / MODE_UNTIL
  uint8_t  vibe_min;          // VIBE_AUTO / VIBE_OFF / minutes
  uint8_t  running;
  uint8_t  finished;
  uint8_t  alerted;           // end vibration already fired
} TimerState;

static TimerState s_state;
static Window *s_window;
static StatusBarLayer *s_status;
static TextLayer *s_top, *s_main, *s_sub, *s_hint;
static char s_top_buf[40], s_main_buf[16], s_sub_buf[48], s_hint_buf[56];
static int s_screen = SCREEN_SETUP;
static int s_row = ROW_MODE;
static uint32_t s_val_min = 25;   // setup value in minutes (duration, or HH:MM target)
static int s_setup_mode = MODE_DURATION;
static int s_setup_vibe_idx = 0;
static uint32_t s_last_vibe_mark = 0;
static AppTimer *s_pulse_timer = NULL;

static const uint8_t k_vibe_options[] = { VIBE_AUTO, VIBE_OFF, 1, 2, 5, 10, 15, 30 };
#define VIBE_OPTION_COUNT ((int)(sizeof(k_vibe_options) / sizeof(k_vibe_options[0])))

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
  s_state.vibe_min = VIBE_AUTO;
}

// Interval between reminder vibrations, in seconds.
// Auto = min(10 min, duration / 10). Off = 0.
static uint32_t effective_interval(uint32_t duration, uint8_t vibe_min) {
  if (vibe_min == VIBE_OFF) return 0;
  if (vibe_min == VIBE_AUTO) {
    uint32_t i = duration / 10;
    if (i > 600) i = 600;
    return i;
  }
  return (uint32_t)vibe_min * 60;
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

static void apply_row_highlight(int row) {
  TextLayer *rows[ROW_COUNT] = { s_top, s_main, s_sub, s_hint };
  for (int i = 0; i < ROW_COUNT; i++) {
    if (i == row) {
      text_layer_set_background_color(rows[i], GColorWhite);
      text_layer_set_text_color(rows[i], GColorBlack);
    } else {
      text_layer_set_background_color(rows[i], GColorClear);
      text_layer_set_text_color(rows[i], GColorWhite);
    }
  }
}

static void update_display(void) {
  if (s_screen == SCREEN_RUN) {
    time_t now = time(NULL);
    struct tm *lt = localtime(&now);
    strftime(s_top_buf, sizeof(s_top_buf), "%H:%M", lt);

    int32_t rem = state_remaining();
    if (s_state.finished || rem <= 0) {
      snprintf(s_main_buf, sizeof(s_main_buf), "DONE");
      text_layer_set_font(s_main, safe_font(FONT_KEY_BITHAM_30_BLACK));
    } else {
      format_remaining(rem, s_main_buf, sizeof(s_main_buf));
      text_layer_set_font(s_main, safe_font(FONT_KEY_LECO_42_NUMBERS));
    }

    time_t et = (time_t)s_state.end_time;
    struct tm *etm = localtime(&et);
    char end_buf[8];
    strftime(end_buf, sizeof(end_buf), "%H:%M", etm);
    uint32_t interval = effective_interval(s_state.duration, s_state.vibe_min);
    char vib_buf[24];
    if (interval == 0) {
      snprintf(vib_buf, sizeof(vib_buf), "vib off");
    } else if (interval % 60 == 0) {
      snprintf(vib_buf, sizeof(vib_buf), "vib %lu m", (unsigned long)(interval / 60));
    } else {
      snprintf(vib_buf, sizeof(vib_buf), "vib %lu s", (unsigned long)interval);
    }
    snprintf(s_sub_buf, sizeof(s_sub_buf), "ends %s | %s", end_buf, vib_buf);

    if (s_state.finished) {
      snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL restart  DN clear");
    } else if (s_state.running) {
      snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL pause  UP rst  DN +1m");
    } else {
      snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL resume  UP rst  DN +1m");
    }
    apply_row_highlight(-1);
  } else {
    snprintf(s_top_buf, sizeof(s_top_buf), "Mode: %s",
             s_setup_mode == MODE_DURATION ? "Duration" : "Until time");
    if (s_setup_mode == MODE_UNTIL) {
      snprintf(s_main_buf, sizeof(s_main_buf), "%02lu:%02lu",
               (unsigned long)(s_val_min / 60), (unsigned long)(s_val_min % 60));
    } else {
      snprintf(s_main_buf, sizeof(s_main_buf), "%lu:%02lu",
               (unsigned long)(s_val_min / 60), (unsigned long)(s_val_min % 60));
    }
    text_layer_set_font(s_main, safe_font(FONT_KEY_LECO_42_NUMBERS));
    uint8_t v = k_vibe_options[s_setup_vibe_idx];
    uint32_t interval = effective_interval(s_val_min * 60, v);
    if (v == VIBE_OFF) {
      snprintf(s_sub_buf, sizeof(s_sub_buf), "Vibe: off");
    } else if (v == VIBE_AUTO) {
      if (interval >= 60) snprintf(s_sub_buf, sizeof(s_sub_buf), "Vibe: auto %lu m", (unsigned long)(interval / 60));
      else snprintf(s_sub_buf, sizeof(s_sub_buf), "Vibe: auto %lu s", (unsigned long)interval);
    } else {
      snprintf(s_sub_buf, sizeof(s_sub_buf), "Vibe: %lu m", (unsigned long)v);
    }
    if (s_row == ROW_START) {
      snprintf(s_hint_buf, sizeof(s_hint_buf), "SEL start timer");
    } else {
      snprintf(s_hint_buf, sizeof(s_hint_buf), "UP/DN edit  SEL next");
    }
    apply_row_highlight(s_row);
  }
  text_layer_set_text(s_top, s_top_buf);
  text_layer_set_text(s_main, s_main_buf);
  text_layer_set_text(s_sub, s_sub_buf);
  text_layer_set_text(s_hint, s_hint_buf);
}

static void refresh_clicks(void);

static void start_timer(void) {
  time_t now = time(NULL);
  uint32_t secs;
  if (s_setup_mode == MODE_DURATION) {
    secs = s_val_min * 60;
    if (secs < 60) secs = 60;
  } else {
    struct tm *lt = localtime(&now);
    int32_t target = (int32_t)s_val_min;
    int32_t cur = lt->tm_hour * 60 + lt->tm_min;
    int32_t diff = target - cur;
    if (diff <= 0) diff += 24 * 60;
    secs = (uint32_t)diff * 60;
  }
  s_state.mode = (uint8_t)s_setup_mode;
  s_state.duration = secs;
  s_state.end_time = (int32_t)now + (int32_t)secs;
  s_state.paused_remaining = 0;
  s_state.running = 1;
  s_state.finished = 0;
  s_state.alerted = 0;
  s_state.pin_id = 0;
  s_state.vibe_min = k_vibe_options[s_setup_vibe_idx];
  s_last_vibe_mark = 0;
  state_save();
  if (secs >= PIN_MIN_SECONDS) send_pin(secs);
  s_screen = SCREEN_RUN;
  s_row = ROW_VALUE;
  update_display();
  refresh_clicks();
}

static void restart_timer(void) {
  time_t now = time(NULL);
  s_state.end_time = (int32_t)now + (int32_t)s_state.duration;
  s_state.running = 1;
  s_state.finished = 0;
  s_state.alerted = 0;
  s_last_vibe_mark = 0;
  state_save();
  if (s_state.duration >= PIN_MIN_SECONDS) send_pin(s_state.duration);
  update_display();
}

static void toggle_pause(void) {
  if (s_state.finished) { restart_timer(); return; }
  time_t now = time(NULL);
  if (s_state.running) {
    int32_t rem = s_state.end_time - (int32_t)now;
    s_state.paused_remaining = rem > 0 ? (uint32_t)rem : 0;
    s_state.running = 0;
  } else {
    s_state.end_time = (int32_t)now + (int32_t)s_state.paused_remaining;
    s_state.running = 1;
    uint32_t interval = effective_interval(s_state.duration, s_state.vibe_min);
    uint32_t elapsed = s_state.duration - s_state.paused_remaining;
    s_last_vibe_mark = interval ? elapsed / interval : 0;
  }
  state_save();
  update_display();
}

static void add_minute(void) {
  if (s_state.finished) {
    memset(&s_state, 0, sizeof(s_state));
    s_state.magic = STATE_MAGIC;
    s_state.vibe_min = k_vibe_options[s_setup_vibe_idx];
    state_save();
    send_delete_pin();
    s_screen = SCREEN_SETUP;
    update_display();
    refresh_clicks();
    return;
  }
  if (s_state.running) s_state.end_time += 60;
  else s_state.paused_remaining += 60;
  state_save();
  update_display();
}

static void pulse_again(void *ctx) {
  vibes_long_pulse();
  s_pulse_timer = NULL;
}

static void pulse_first(void *ctx) {
  vibes_double_pulse();
  s_pulse_timer = app_timer_register(1500, pulse_again, NULL);
}

static void on_timer_end(void) {
  s_state.running = 0;
  s_state.finished = 1;
  s_state.alerted = 1;
  state_save();
  vibes_long_pulse();
  s_pulse_timer = app_timer_register(1200, pulse_first, NULL);
  update_display();
}

static void tick_handler(struct tm *tick_time, TimeUnits units_changed) {
  if (s_screen == SCREEN_RUN && s_state.running && !s_state.finished) {
    time_t now = time(NULL);
    int32_t rem = s_state.end_time - (int32_t)now;
    if (rem <= 0) {
      on_timer_end();
      return;
    }
    uint32_t elapsed = s_state.duration - (uint32_t)rem;
    uint32_t interval = effective_interval(s_state.duration, s_state.vibe_min);
    if (interval >= 5) {
      uint32_t mark = elapsed / interval;
      if (mark > s_last_vibe_mark) {
        s_last_vibe_mark = mark;
        vibes_short_pulse();
      }
    }
  }
  update_display();
}

// ----- run screen buttons -----
static void run_select_click(ClickRecognizerRef r, void *ctx) { toggle_pause(); }
static void run_up_click(ClickRecognizerRef r, void *ctx) { restart_timer(); }
static void run_down_click(ClickRecognizerRef r, void *ctx) { add_minute(); }
static void run_back_click(ClickRecognizerRef r, void *ctx) {
  s_screen = SCREEN_SETUP;
  s_row = ROW_MODE;
  update_display();
  refresh_clicks();
}

// ----- setup screen buttons -----
static void setup_adjust(int delta) {
  if (s_row == ROW_MODE) {
    s_setup_mode = (s_setup_mode == MODE_DURATION) ? MODE_UNTIL : MODE_DURATION;
  } else if (s_row == ROW_VALUE) {
    int32_t v = (int32_t)s_val_min + delta * 5;
    while (v < 0) v += 1440;
    v %= 1440;
    s_val_min = (uint32_t)v;
  } else if (s_row == ROW_VIBE) {
    s_setup_vibe_idx = (s_setup_vibe_idx + delta + VIBE_OPTION_COUNT) % VIBE_OPTION_COUNT;
  }
  // ROW_START: nothing to adjust
  update_display();
}
static void setup_up_click(ClickRecognizerRef r, void *ctx) { setup_adjust(+1); }
static void setup_down_click(ClickRecognizerRef r, void *ctx) { setup_adjust(-1); }
static void setup_select_click(ClickRecognizerRef r, void *ctx) {
  if (s_row < ROW_COUNT - 1) {
    s_row++;
    update_display();
  } else {
    start_timer();
  }
}
static void setup_select_long_click(ClickRecognizerRef r, void *ctx) { start_timer(); }
static void setup_back_click(ClickRecognizerRef r, void *ctx) {
  if (s_state.duration > 0) {
    s_screen = SCREEN_RUN;
    update_display();
    refresh_clicks();
  } else {
    window_stack_pop(s_window);
  }
}

static void click_config_provider(void *context) {
  if (s_screen == SCREEN_RUN) {
    window_single_click_subscribe(BUTTON_ID_SELECT, run_select_click);
    window_single_click_subscribe(BUTTON_ID_UP, run_up_click);
    window_single_click_subscribe(BUTTON_ID_DOWN, run_down_click);
    window_single_click_subscribe(BUTTON_ID_BACK, run_back_click);
  } else {
    window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, setup_up_click);
    window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, setup_down_click);
    window_single_click_subscribe(BUTTON_ID_SELECT, setup_select_click);
    window_long_click_subscribe(BUTTON_ID_SELECT, 600, setup_select_long_click, NULL);
    window_single_click_subscribe(BUTTON_ID_BACK, setup_back_click);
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
  s_setup_vibe_idx = 0;
  for (int i = 0; i < VIBE_OPTION_COUNT; i++) {
    if (k_vibe_options[i] == s_state.vibe_min) s_setup_vibe_idx = i;
  }
  s_screen = (s_state.duration > 0) ? SCREEN_RUN : SCREEN_SETUP;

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
    vibes_long_pulse();
    vibes_short_pulse();
  }
}

static void deinit(void) {
  state_save();
  tick_timer_service_unsubscribe();
  if (s_pulse_timer) app_timer_cancel(s_pulse_timer);
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
