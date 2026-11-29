#include <WeatherIcon.hpp>

namespace {
// Each part's colour, when the icons are in colour. Clouds stay white.
lv_color_t part_color(WeatherIconPart part) {
  switch (part) {
  case WeatherIconPart::SUN:
    return lv_color_hex(0xFFC83D);
  case WeatherIconPart::MOON:
    return lv_color_hex(0xF0E4B4);
  case WeatherIconPart::STAR:
    return lv_color_hex(0xFFE08A);
  case WeatherIconPart::RAIN:
    return lv_color_hex(0x5AB4FF);
  case WeatherIconPart::SNOW:
    return lv_color_hex(0xDCF0FF);
  case WeatherIconPart::HAIL:
    return lv_color_hex(0xB8E2FF);
  case WeatherIconPart::BOLT:
    return lv_color_hex(0xFFD23F);
  case WeatherIconPart::FOG:
    return lv_color_hex(0xB4BCC8);
  case WeatherIconPart::CLOUD:
  default:
    return lv_color_hex(0xFFFFFF);
  }
}

constexpr uint32_t TIMER_PERIOD_MS = 100; // The animations are slow: ten steps a second is plenty

// Where in its cycle an animation is, in thousandths (0-999).
int32_t phase(uint32_t now, uint32_t period_ms) {
  return (int32_t)((now % period_ms) * 1000 / period_ms);
}

// 0 at the start and end of a cycle, 1000 halfway: up and back down.
int32_t triangle(int32_t phase) {
  return phase < 500 ? phase * 2 : (1000 - phase) * 2;
}

// value rounded down to a multiple of step, so it changes in a few steps.
int32_t quantize(int32_t value, int32_t step) {
  return value / step * step;
}

// Something falling over a cycle: down by distance, fading out over the last quarter, then back up.
void falling(int32_t p, int32_t distance, int32_t *y, lv_opa_t *opa) {
  *y = p * distance / 1000;
  *opa = p < 750 ? LV_OPA_COVER : (lv_opa_t)quantize(LV_OPA_COVER * (1000 - p) / 250, 64);
}
} // namespace

void WeatherIcon::create(lv_obj_t *parent, const lv_font_t *font, int32_t x, int32_t y, int32_t width, lv_text_align_t align) {
  this->_size = font->line_height;
  for (Layer &layer : this->_layers) {
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(label, "");
    // Every part keeps its icon's advance width, so labels at the same place line up to the pixel.
    if (width > 0) {
      lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_CLIP);
      lv_obj_set_width(label, width);
      lv_obj_set_style_text_align(label, align, 0);
    }
    lv_obj_set_pos(label, x, y);
    lv_obj_set_hidden(label, true);
    layer.label = label;
  }
  WeatherIcon::_icons.push_back(this);
  if (WeatherIcon::_timer == nullptr) {
    WeatherIcon::_timer = lv_timer_create(&WeatherIcon::_timer_cb, TIMER_PERIOD_MS, nullptr);
  }
}

void WeatherIcon::set_icon(const char *icon) {
  char letter = (icon != nullptr && icon[0] != '\0' && icon[1] == '\0') ? icon[0] : 0;
  if (letter == this->_icon && this->_layers[0].label != nullptr) {
    return;
  }
  this->_icon = letter;

  const WeatherIconLayers *icon_layers = nullptr;
  for (const WeatherIconLayers &candidate : WEATHER_ICONS) {
    if (candidate.icon == letter) {
      icon_layers = &candidate;
      break;
    }
  }
  for (uint8_t i = 0; i < WEATHER_ICON_MAX_LAYERS; i++) {
    Layer &layer = this->_layers[i];
    layer.used = icon_layers != nullptr && i < icon_layers->count;
    if (layer.used) {
      layer.part = icon_layers->layers[i].part;
      lv_label_set_text_static(layer.label, icon_layers->layers[i].glyph);
    } else {
      lv_label_set_text_static(layer.label, "");
    }
    lv_obj_set_hidden(layer.label, !layer.used || !this->_visible);
  }
  this->_reset_motion();
  this->_apply_colors();
}

void WeatherIcon::set_style(bool colored, bool animated) {
  if (this->_colored != colored) {
    this->_colored = colored;
    this->_apply_colors();
  }
  if (this->_animated != animated) {
    this->_animated = animated;
    if (!animated) {
      this->_reset_motion();
    }
  }
}

void WeatherIcon::set_visible(bool visible) {
  this->_visible = visible;
  for (Layer &layer : this->_layers) {
    lv_obj_set_hidden(layer.label, !layer.used || !visible);
  }
}

void WeatherIcon::_apply_colors() {
  for (Layer &layer : this->_layers) {
    if (layer.used) {
      lv_obj_set_style_text_color(layer.label, this->_colored ? part_color(layer.part) : lv_color_hex(0xFFFFFF), 0);
    }
  }
}

void WeatherIcon::_reset_motion() {
  for (Layer &layer : this->_layers) {
    if (layer.translate_x != 0 || layer.translate_y != 0 || layer.opa != LV_OPA_COVER) {
      layer.translate_x = layer.translate_y = 0;
      layer.opa = LV_OPA_COVER;
      lv_obj_set_style_translate_x(layer.label, 0, 0);
      lv_obj_set_style_translate_y(layer.label, 0, 0);
      lv_obj_set_style_text_opa(layer.label, LV_OPA_COVER, 0);
    }
  }
}

void WeatherIcon::_animate(uint32_t now) {
  const int32_t size = this->_size;
  for (Layer &layer : this->_layers) {
    if (!layer.used) {
      continue;
    }
    int32_t x = 0, y = 0;
    lv_opa_t opa = LV_OPA_COVER;
    switch (layer.part) {
    case WeatherIconPart::SUN: // Glows: a little dimmer and back over 8 seconds
      opa = (lv_opa_t)(LV_OPA_COVER - quantize(triangle(phase(now, 8000)) * 80 / 1000, 16));
      break;
    case WeatherIconPart::MOON:
      opa = (lv_opa_t)(LV_OPA_COVER - quantize(triangle(phase(now, 10000)) * 64 / 1000, 16));
      break;
    case WeatherIconPart::STAR: // Twinkles
      opa = (lv_opa_t)(LV_OPA_COVER - quantize(triangle(phase(now, 4000)) * 160 / 1000, 32));
      break;
    case WeatherIconPart::RAIN:
      falling(phase(now, 2400), size / 10, &y, &opa);
      break;
    case WeatherIconPart::HAIL:
      falling(phase(now, 2000), size / 10, &y, &opa);
      break;
    case WeatherIconPart::SNOW: // Falls slower than rain, drifting a little to the side
      falling(phase(now, 4800), size / 12, &y, &opa);
      x = (triangle(phase(now, 4800)) - 500) * (size / 24) / 500;
      break;
    case WeatherIconPart::BOLT: { // Flickers twice every 6 seconds
      int32_t p = phase(now, 6000);
      opa = ((p >= 700 && p < 735) || (p >= 770 && p < 790)) ? LV_OPA_30 : LV_OPA_COVER;
      break;
    }
    case WeatherIconPart::FOG: // Drifts slowly from side to side
      x = (triangle(phase(now, 9000)) - 500) * (size / 12) / 500;
      break;
    case WeatherIconPart::CLOUD:
    default:
      break;
    }

    if (x != layer.translate_x) {
      layer.translate_x = x;
      lv_obj_set_style_translate_x(layer.label, x, 0);
    }
    if (y != layer.translate_y) {
      layer.translate_y = y;
      lv_obj_set_style_translate_y(layer.label, y, 0);
    }
    if (opa != layer.opa) {
      layer.opa = opa;
      lv_obj_set_style_text_opa(layer.label, opa, 0);
    }
  }
}

void WeatherIcon::_timer_cb(lv_timer_t *timer) {
  // Runs on the LVGL task. One clock for all icons, so they move in step.
  uint32_t now = lv_tick_get();
  lv_obj_t *active = lv_screen_active();
  for (WeatherIcon *icon : WeatherIcon::_icons) {
    if (!icon->_animated || !icon->_visible || icon->_icon == 0) {
      continue;
    }
    if (lv_obj_get_screen(icon->_layers[0].label) != active) {
      continue; // Not shown: nothing to redraw
    }
    icon->_animate(now);
  }
}
