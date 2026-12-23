// Kliko: which split bin goes out on which day.
// Emery (Pebble Time 2) only. The phone side (src/pkjs/index.js) reads the
// schedule from Home Assistant and sends it as "yyyymmdd,types|yyyymmdd,types".

#include <pebble.h>

// ---- Layout (200 x 228) ----------------------------------------------------
#define SCREEN_W 200
#define BANNER_H 30  // 29 px plus the 1 px line below it
#define ROW_H 66
#define SETTING_H 49  // four settings fit the screen
#define VISIBLE_H (3 * ROW_H)
#define MARGIN 10
#define BIN_SIZE 54
#define BIN_BORDER 2
#define BIN_HALF_H 24
#define BIN_RADIUS 10
#define DIVIDER_W 180

// ---- Waste types (bits, same values as in index.js) ------------------------
#define TYPE_REST 1
#define TYPE_GFT 2
#define TYPE_PMD 4
#define TYPE_PAPER 8

// ---- Colours ---------------------------------------------------------------
#define COLOR_REST GColorDarkGray
#define COLOR_GFT GColorIslamicGreen
#define COLOR_PMD GColorOrange
#define COLOR_PAPER GColorCobaltBlue

// ---- Storage ---------------------------------------------------------------
#define PERSIST_SETTINGS 1
#define PERSIST_ITEMS 2
#define PERSIST_PLACE 3

#define MAX_ITEMS 24
#define PLACE_LEN 24
#define STATUS_LEN 96

// Results the phone reports for the timeline setting
#define PINS_STATE_OK 1
#define PINS_STATE_NO_PERMISSION 2
#define PINS_STATE_UNSUPPORTED 3

typedef struct {
  int32_t date;   // yyyymmdd
  int32_t types;  // TYPE_ bits
} Item;

typedef struct {
  bool dark;
  bool glance;
  bool pins;
  bool remind;  // last, so settings saved by version 1.0 still load
} Settings;

static Settings s_settings = { .dark = false, .glance = true, .pins = false, .remind = false };
static Item s_items[MAX_ITEMS];
static int s_item_count = 0;
static char s_place[PLACE_LEN] = "Tilburg";
static char s_status[STATUS_LEN] = "Loading...";
static int s_pins_state = PINS_STATE_OK;

static Window *s_main_window;
static Layer *s_banner_layer;
static ScrollLayer *s_scroll_layer;
static Layer *s_list_layer;

static Window *s_settings_window;
static Layer *s_settings_banner_layer;
static MenuLayer *s_menu_layer;

// ---- Helpers ---------------------------------------------------------------
static GColor prv_background(void) {
  return s_settings.dark ? GColorBlack : GColorWhite;
}

static GColor prv_foreground(void) {
  return s_settings.dark ? GColorWhite : GColorBlack;
}

static int32_t prv_today(void) {
  time_t now = time(NULL);
  struct tm *t = localtime(&now);
  return (t->tm_year + 1900) * 10000 + (t->tm_mon + 1) * 100 + t->tm_mday;
}

static int prv_weekday(int y, int m, int d) {  // 0 = Sunday
  static const int s_offsets[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
  if (m < 3) {
    y -= 1;
  }
  return (y + y / 4 - y / 100 + y / 400 + s_offsets[m - 1] + d) % 7;
}

// "Sat 02/01"
static void prv_format_date(int32_t date, char *out, size_t size) {
  static const char *const s_days[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
  int y = date / 10000;
  int m = (date / 100) % 100;
  int d = date % 100;
  snprintf(out, size, "%s %02d/%02d", s_days[prv_weekday(y, m, d)], d, m);
}

// "Rest + GFT"
static void prv_format_types(int32_t types, char *out, size_t size) {
  static const struct { int32_t bit; const char *name; } s_names[] = {
    { TYPE_REST, "Rest" }, { TYPE_GFT, "GFT" }, { TYPE_PAPER, "Paper" }, { TYPE_PMD, "PMD" }
  };
  size_t used = 0;
  out[0] = '\0';
  for (size_t i = 0; i < ARRAY_LENGTH(s_names); i++) {
    if ((types & s_names[i].bit) && used < size) {
      used += snprintf(out + used, size - used, "%s%s", used ? " + " : "", s_names[i].name);
    }
  }
}

// ---- Storage ---------------------------------------------------------------
static void prv_drop_past_items(void) {
  int32_t today = prv_today();
  int kept = 0;
  for (int i = 0; i < s_item_count; i++) {
    if (s_items[i].date >= today) {
      s_items[kept++] = s_items[i];
    }
  }
  s_item_count = kept;
}

static void prv_load(void) {
  if (persist_exists(PERSIST_SETTINGS)) {
    persist_read_data(PERSIST_SETTINGS, &s_settings, sizeof(s_settings));
  }
  if (persist_exists(PERSIST_PLACE)) {
    persist_read_string(PERSIST_PLACE, s_place, sizeof(s_place));
  }
  if (persist_exists(PERSIST_ITEMS)) {
    int bytes = persist_read_data(PERSIST_ITEMS, s_items, sizeof(s_items));
    s_item_count = bytes > 0 ? bytes / (int)sizeof(Item) : 0;
  }
  prv_drop_past_items();
}

static void prv_save_settings(void) {
  persist_write_data(PERSIST_SETTINGS, &s_settings, sizeof(s_settings));
}

static void prv_save_schedule(void) {
  persist_write_string(PERSIST_PLACE, s_place);
  if (s_item_count > 0) {
    persist_write_data(PERSIST_ITEMS, s_items, s_item_count * sizeof(Item));
  } else {
    persist_delete(PERSIST_ITEMS);
  }
}

// ---- App list sub-line (app glance) ----------------------------------------
// One slice per collection. Each one expires at the end of its collection day,
// so the launcher moves on to the next collection without opening the app.
static void prv_glance_callback(AppGlanceReloadSession *session, size_t limit, void *context) {
  for (int i = 0; i < s_item_count && (size_t)i < limit; i++) {
    int32_t date = s_items[i].date;
    struct tm end = {
      .tm_year = date / 10000 - 1900,
      .tm_mon = (date / 100) % 100 - 1,
      .tm_mday = date % 100,
      .tm_hour = 23,
      .tm_min = 59,
      .tm_isdst = -1
    };
    char types[32];
    char day[16];
    char text[56];
    prv_format_types(s_items[i].types, types, sizeof(types));
    prv_format_date(date, day, sizeof(day));
    snprintf(text, sizeof(text), "%s, %s", types, day);

    AppGlanceSlice slice = {
      .layout = {
        .icon = APP_GLANCE_SLICE_DEFAULT_ICON,
        .subtitle_template_string = text
      },
      .expiration_time = mktime(&end)
    };
    AppGlanceResult result = app_glance_add_slice(session, slice);
    if (result != APP_GLANCE_RESULT_SUCCESS) {
      APP_LOG(APP_LOG_LEVEL_ERROR, "Glance slice failed: %d", (int)result);
    }
  }
}

static void prv_update_glance(void) {
  // Without a callback the existing sub-line is only cleared.
  app_glance_reload(s_settings.glance ? prv_glance_callback : NULL, NULL);
}

// ---- Drawing ---------------------------------------------------------------
static void prv_draw_banner(Layer *layer, GContext *ctx, const char *text) {
  GRect bounds = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, prv_background());
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  graphics_context_set_fill_color(ctx, prv_foreground());
  graphics_fill_rect(ctx, GRect(0, bounds.size.h - 1, bounds.size.w, 1), 0, GCornerNone);
  graphics_context_set_text_color(ctx, prv_foreground());
  graphics_draw_text(ctx, text, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                     GRect(MARGIN, -3, SCREEN_W - 2 * MARGIN, 30),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void prv_banner_update(Layer *layer, GContext *ctx) {
  prv_draw_banner(layer, ctx, s_place);
}

static void prv_settings_banner_update(Layer *layer, GContext *ctx) {
  prv_draw_banner(layer, ctx, "Settings");
}

static void prv_draw_bin_half(GContext *ctx, GRect rect, GCornerMask corner,
                              bool collected, GColor color, const char *label) {
  graphics_context_set_fill_color(ctx, collected ? color : prv_background());
  graphics_fill_rect(ctx, rect, BIN_RADIUS - BIN_BORDER, corner);
  if (collected) {
    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, label, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                       GRect(rect.origin.x, rect.origin.y - 1, rect.size.w, rect.size.h),
                       GTextOverflowModeFill, GTextAlignmentCenter, NULL);
  }
}

// The split bin seen from above with its lid open.
static void prv_draw_bin(GContext *ctx, GPoint origin, int32_t types) {
  graphics_context_set_fill_color(ctx, prv_foreground());
  graphics_fill_rect(ctx, GRect(origin.x, origin.y, BIN_SIZE, BIN_SIZE),
                     BIN_RADIUS, GCornersLeft);

  bool rest_gft = (types & (TYPE_REST | TYPE_GFT)) != 0;
  int w = BIN_SIZE - 2 * BIN_BORDER;
  GRect top = GRect(origin.x + BIN_BORDER, origin.y + BIN_BORDER, w, BIN_HALF_H);
  GRect bottom = GRect(top.origin.x, top.origin.y + BIN_HALF_H + BIN_BORDER, w, BIN_HALF_H);

  if (rest_gft) {
    prv_draw_bin_half(ctx, top, GCornerTopLeft, types & TYPE_REST, COLOR_REST, "Rest");
    prv_draw_bin_half(ctx, bottom, GCornerBottomLeft, types & TYPE_GFT, COLOR_GFT, "GFT");
  } else {
    prv_draw_bin_half(ctx, top, GCornerTopLeft, types & TYPE_PAPER, COLOR_PAPER, "Paper");
    prv_draw_bin_half(ctx, bottom, GCornerBottomLeft, types & TYPE_PMD, COLOR_PMD, "PMD");
  }
}

static void prv_list_update(Layer *layer, GContext *ctx) {
  if (s_item_count == 0) {
    graphics_context_set_text_color(ctx, prv_foreground());
    graphics_draw_text(ctx, s_status, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                       GRect(MARGIN, 44, SCREEN_W - 2 * MARGIN, VISIBLE_H - 48),
                       GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
    return;
  }

  int scrolled = -scroll_layer_get_content_offset(s_scroll_layer).y;
  for (int i = 0; i < s_item_count; i++) {
    int y = i * ROW_H;
    if (y + ROW_H < scrolled || y > scrolled + VISIBLE_H) {
      continue;  // not on screen
    }

    prv_draw_bin(ctx, GPoint(MARGIN, y + (ROW_H - BIN_SIZE) / 2), s_items[i].types);

    char day[16];
    prv_format_date(s_items[i].date, day, sizeof(day));
    int text_x = MARGIN + BIN_SIZE + 4;
    graphics_context_set_text_color(ctx, prv_foreground());
    graphics_draw_text(ctx, day, fonts_get_system_font(FONT_KEY_GOTHIC_28_BOLD),
                       GRect(text_x, y + 14, SCREEN_W - MARGIN - text_x, 34),
                       GTextOverflowModeFill, GTextAlignmentRight, NULL);

    graphics_context_set_fill_color(ctx, prv_foreground());
    graphics_fill_rect(ctx, GRect((SCREEN_W - DIVIDER_W) / 2, y + ROW_H - 1, DIVIDER_W, 1),
                       0, GCornerNone);
  }
}

static void prv_refresh_list(void) {
  if (!s_scroll_layer) {
    return;
  }
  int height = s_item_count * ROW_H;
  if (height < VISIBLE_H) {
    height = VISIBLE_H;
  }
  layer_set_frame(s_list_layer, GRect(0, 0, SCREEN_W, height));
  scroll_layer_set_content_size(s_scroll_layer, GSize(SCREEN_W, height));
  layer_mark_dirty(s_list_layer);
  layer_mark_dirty(s_banner_layer);
}

static void prv_apply_theme(void) {
  window_set_background_color(s_main_window, prv_background());
  layer_mark_dirty(s_list_layer);
  layer_mark_dirty(s_banner_layer);
  if (s_settings_banner_layer) {
    layer_mark_dirty(s_settings_banner_layer);
  }
  if (s_menu_layer) {
    window_set_background_color(s_settings_window, prv_background());
    menu_layer_set_normal_colors(s_menu_layer, prv_background(), prv_foreground());
    menu_layer_set_highlight_colors(s_menu_layer, COLOR_PAPER, GColorWhite);
    layer_mark_dirty(menu_layer_get_layer(s_menu_layer));
  }
}

// ---- Messages --------------------------------------------------------------
static void prv_send_request(bool fetch) {
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) != APP_MSG_OK) {
    APP_LOG(APP_LOG_LEVEL_ERROR, "Outbox busy");
    return;
  }
  if (fetch) {
    dict_write_uint8(iter, MESSAGE_KEY_REQ_FETCH, 1);
  }
  // 0 = no pins, 1 = pins, 2 = pins with a reminder
  dict_write_uint8(iter, MESSAGE_KEY_PINS, !s_settings.pins ? 0 : (s_settings.remind ? 2 : 1));
  app_message_outbox_send();
}

// "20270102,3|20270108,12"
static void prv_parse_schedule(const char *text) {
  int count = 0;
  while (text && *text && count < MAX_ITEMS) {
    const char *comma = strchr(text, ',');
    if (!comma) {
      break;
    }
    int32_t date = atoi(text);
    int32_t types = atoi(comma + 1);
    if (date > 20000000 && types > 0) {
      s_items[count].date = date;
      s_items[count].types = types;
      count++;
    }
    text = strchr(comma, '|');
    if (text) {
      text++;
    }
  }
  s_item_count = count;
  prv_drop_past_items();
}

static void prv_inbox_received(DictionaryIterator *iter, void *context) {
  Tuple *t = dict_find(iter, MESSAGE_KEY_JS_READY);
  if (t) {
    prv_send_request(true);
  }

  t = dict_find(iter, MESSAGE_KEY_STATUS);
  if (t) {
    snprintf(s_status, sizeof(s_status), "%s", t->value->cstring);
    prv_refresh_list();
  }

  t = dict_find(iter, MESSAGE_KEY_PLACE);
  if (t) {
    snprintf(s_place, sizeof(s_place), "%s", t->value->cstring);
  }

  t = dict_find(iter, MESSAGE_KEY_SCHEDULE);
  if (t) {
    prv_parse_schedule(t->value->cstring);
    prv_save_schedule();
    prv_refresh_list();
  }

  t = dict_find(iter, MESSAGE_KEY_PINS_STATE);
  if (t) {
    s_pins_state = (int)t->value->int32;
    if (s_menu_layer) {
      layer_mark_dirty(menu_layer_get_layer(s_menu_layer));
    }
  }
}

static void prv_inbox_dropped(AppMessageResult reason, void *context) {
  APP_LOG(APP_LOG_LEVEL_ERROR, "Message dropped: %d", (int)reason);
}

static void prv_outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *context) {
  // The setting is sent again each time the app opens, so nothing is lost.
  APP_LOG(APP_LOG_LEVEL_ERROR, "Message not sent: %d", (int)reason);
}

// ---- Settings screen -------------------------------------------------------
enum { ROW_DARK, ROW_GLANCE, ROW_PINS, ROW_REMIND, ROW_COUNT };

static uint16_t prv_menu_num_rows(MenuLayer *menu, uint16_t section, void *context) {
  return ROW_COUNT;
}

static int16_t prv_menu_cell_height(MenuLayer *menu, MenuIndex *index, void *context) {
  return SETTING_H;
}

static void prv_menu_draw_row(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  const char *title = "";
  const char *subtitle = "";
  switch (index->row) {
    case ROW_DARK:
      title = "Dark mode";
      subtitle = s_settings.dark ? "On" : "Off";
      break;
    case ROW_GLANCE:
      title = "Next in app list";
      subtitle = s_settings.glance ? "Show" : "Hide";
      break;
    case ROW_PINS:
      title = "Pin to timeline";
      if (!s_settings.pins) {
        subtitle = "Off";
      } else if (s_pins_state == PINS_STATE_NO_PERMISSION) {
        subtitle = "Allow it on your phone";
      } else if (s_pins_state == PINS_STATE_UNSUPPORTED) {
        subtitle = "Update the Pebble app";
      } else {
        subtitle = "On, 18:00 the day before";
      }
      break;
    case ROW_REMIND:
      title = "Reminder";
      subtitle = s_settings.remind ? "On, vibrates at 18:00" : "Off";
      break;
  }
  // MenuLayer has already set the text colour for this row.
  graphics_draw_text(ctx, title, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
                     GRect(MARGIN, -3, DIVIDER_W, 30),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_draw_text(ctx, subtitle, fonts_get_system_font(FONT_KEY_GOTHIC_18),
                     GRect(MARGIN, 22, DIVIDER_W, 24),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void prv_menu_select(MenuLayer *menu, MenuIndex *index, void *context) {
  switch (index->row) {
    case ROW_DARK:
      s_settings.dark = !s_settings.dark;
      break;
    case ROW_GLANCE:
      s_settings.glance = !s_settings.glance;  // applied when the app closes
      break;
    case ROW_PINS:
      s_settings.pins = !s_settings.pins;
      if (!s_settings.pins) {
        s_settings.remind = false;  // a reminder is part of its pin
      }
      s_pins_state = PINS_STATE_OK;
      prv_send_request(false);
      break;
    case ROW_REMIND:
      s_settings.remind = !s_settings.remind;
      if (s_settings.remind && !s_settings.pins) {
        s_settings.pins = true;  // a reminder is part of its pin
        s_pins_state = PINS_STATE_OK;
      }
      prv_send_request(false);
      break;
  }
  prv_save_settings();
  prv_apply_theme();
}

static void prv_settings_load(Window *window) {
  Layer *root = window_get_root_layer(window);

  s_settings_banner_layer = layer_create(GRect(0, 0, SCREEN_W, BANNER_H));
  layer_set_update_proc(s_settings_banner_layer, prv_settings_banner_update);
  layer_add_child(root, s_settings_banner_layer);

  s_menu_layer = menu_layer_create(GRect(0, BANNER_H, SCREEN_W, VISIBLE_H));
  menu_layer_set_callbacks(s_menu_layer, NULL, (MenuLayerCallbacks) {
    .get_num_rows = prv_menu_num_rows,
    .get_cell_height = prv_menu_cell_height,
    .draw_row = prv_menu_draw_row,
    .select_click = prv_menu_select
  });
  menu_layer_set_click_config_onto_window(s_menu_layer, window);
  layer_add_child(root, menu_layer_get_layer(s_menu_layer));
  prv_apply_theme();
}

static void prv_settings_unload(Window *window) {
  menu_layer_destroy(s_menu_layer);
  s_menu_layer = NULL;
  layer_destroy(s_settings_banner_layer);
  s_settings_banner_layer = NULL;
  window_destroy(s_settings_window);
  s_settings_window = NULL;
}

static void prv_open_settings(ClickRecognizerRef recognizer, void *context) {
  if (s_settings_window) {
    return;
  }
  s_settings_window = window_create();
  window_set_window_handlers(s_settings_window, (WindowHandlers) {
    .load = prv_settings_load,
    .unload = prv_settings_unload
  });
  window_stack_push(s_settings_window, true);
}

// ---- Main screen -----------------------------------------------------------
static void prv_scroll_rows(int direction) {
  static int s_target = 0;
  static uint32_t s_last_ms = 0;

  time_t seconds;
  uint16_t millis;
  time_ms(&seconds, &millis);
  uint32_t now_ms = (uint32_t)seconds * 1000 + millis;

  // While the list is still moving, count on from where it is heading, so quick
  // presses are not lost. Otherwise start from where it is (touch may have moved it).
  int y = -scroll_layer_get_content_offset(s_scroll_layer).y;
  if (now_ms - s_last_ms < 400) {
    y = s_target;
  }
  s_last_ms = now_ms;

  int max = scroll_layer_get_content_size(s_scroll_layer).h - VISIBLE_H;
  // Always lands on a whole row.
  s_target = direction > 0 ? (y / ROW_H + 1) * ROW_H
                           : (y > 0 ? (y - 1) / ROW_H * ROW_H : 0);
  if (s_target > max) {
    s_target = max;
  }
  scroll_layer_set_content_offset(s_scroll_layer, GPoint(0, -s_target), true);
}

static void prv_up_click(ClickRecognizerRef recognizer, void *context) {
  prv_scroll_rows(-1);
}

static void prv_down_click(ClickRecognizerRef recognizer, void *context) {
  prv_scroll_rows(1);
}

static void prv_click_config(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 200, prv_up_click);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 200, prv_down_click);
  window_long_click_subscribe(BUTTON_ID_SELECT, 500, prv_open_settings, NULL);
}

static void prv_main_load(Window *window) {
  Layer *root = window_get_root_layer(window);

  s_scroll_layer = scroll_layer_create(GRect(0, BANNER_H, SCREEN_W, VISIBLE_H));
  scroll_layer_set_shadow_hidden(s_scroll_layer, true);
  layer_add_child(root, scroll_layer_get_layer(s_scroll_layer));

  s_list_layer = layer_create(GRect(0, 0, SCREEN_W, VISIBLE_H));
  layer_set_update_proc(s_list_layer, prv_list_update);
  scroll_layer_add_child(s_scroll_layer, s_list_layer);

  // Outside the scroll layer and on top of it, so it always stays in place.
  s_banner_layer = layer_create(GRect(0, 0, SCREEN_W, BANNER_H));
  layer_set_update_proc(s_banner_layer, prv_banner_update);
  layer_add_child(root, s_banner_layer);

  window_set_click_config_provider(window, prv_click_config);

  if (!connection_service_peek_pebble_app_connection()) {
    snprintf(s_status, sizeof(s_status), "Phone not connected");
  }
  prv_refresh_list();
  prv_apply_theme();
}

static void prv_main_unload(Window *window) {
  layer_destroy(s_list_layer);
  layer_destroy(s_banner_layer);
  scroll_layer_destroy(s_scroll_layer);
  s_scroll_layer = NULL;
}

// ---- App -------------------------------------------------------------------
static void prv_init(void) {
  prv_load();

  s_main_window = window_create();
  window_set_window_handlers(s_main_window, (WindowHandlers) {
    .load = prv_main_load,
    .unload = prv_main_unload
  });
  window_stack_push(s_main_window, true);

#if defined(PBL_TOUCH)
  app_touch_navigation_enable(true);  // the system handles touch scrolling and swipes
#endif

  app_message_register_inbox_received(prv_inbox_received);
  app_message_register_inbox_dropped(prv_inbox_dropped);
  app_message_register_outbox_failed(prv_outbox_failed);
  app_message_open(1024, 64);
}

static void prv_deinit(void) {
  prv_update_glance();
  window_destroy(s_main_window);
}

int main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}