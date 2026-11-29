#pragma once
#include <WeatherIconParts.hpp>
#include <cstdint>
#include <lvgl.h>
#include <vector>

/**
 * A weather icon on the screensaver, drawn as its parts (sun, cloud, rain, ...) stacked on top of
 * each other, see tools/gen_weather_icon_fonts.py. Each part can have its own colour and moves on
 * its own, slowly: the sun and moon glow, stars twinkle, rain, snow and hail fall, lightning
 * flickers and fog drifts. Clouds stay where they are.
 *
 * All icons move in step: one LVGL timer moves every animated icon from the same clock. A part is
 * only redrawn when it has moved by a whole step (a pixel, or a step of opacity), so the slow
 * animations redraw the screen rarely.
 *
 * All calls with the LVGL lock held.
 */
class WeatherIcon {
public:
  /**
   * Create the icon's layers in parent, where a label with the icon's text would be: at x, y, and
   * width wide with its text aligned by align (width 0: as wide as the icon, at x).
   */
  void create(lv_obj_t *parent, const lv_font_t *font, int32_t x, int32_t y, int32_t width = 0, lv_text_align_t align = LV_TEXT_ALIGN_LEFT);

  /**
   * Show this icon: the letter the manager sends ("A" sunny, "J" rainy, ...). Empty or unknown: nothing.
   */
  void set_icon(const char *icon);

  /**
   * Draw the parts in their colours (else white), and move them (else still).
   */
  void set_style(bool colored, bool animated);

  void set_visible(bool visible);

private:
  struct Layer {
    lv_obj_t *label = nullptr;
    WeatherIconPart part = WeatherIconPart::CLOUD;
    bool used = false;
    // What the animation last set, to change it only when it has moved by a step.
    int32_t translate_x = 0;
    int32_t translate_y = 0;
    lv_opa_t opa = LV_OPA_COVER;
  };

  void _apply_colors();
  void _animate(uint32_t now);
  void _reset_motion();

  static void _timer_cb(lv_timer_t *timer);

  Layer _layers[WEATHER_ICON_MAX_LAYERS];
  int32_t _size = 0; // Font size in pixels, which the distances parts move are a share of
  char _icon = 0;
  bool _colored = false;
  bool _animated = false;
  bool _visible = true;

  static inline std::vector<WeatherIcon *> _icons;
  static inline lv_timer_t *_timer = nullptr;
};
