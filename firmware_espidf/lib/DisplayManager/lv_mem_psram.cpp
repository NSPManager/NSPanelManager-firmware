/**
 * LVGL's memory allocator (LV_USE_CUSTOM_MALLOC): PSRAM first, internal RAM only when PSRAM is full.
 *
 * With the C library's malloc(), every allocation under CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL (16 KB)
 * goes to internal RAM, and LVGL's allocations are nearly all small: every object, style and label
 * text of every page, as the pages are built once and kept. Internal RAM is also all that Wi-Fi,
 * lwIP and FreeRTOS objects can use, and when LVGL had taken it, a task's first socket call crashed
 * (lwIP could not create the task's semaphore). LVGL's draw buffer is a static array in internal
 * RAM (see DisplayManager), so drawing does not get slower; only walking the objects does, a little.
 */
#include <esp_heap_caps.h>
#include <lvgl.h>

namespace {
constexpr uint32_t PSRAM_CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
constexpr uint32_t ANY_CAPS = MALLOC_CAP_8BIT;
} // namespace

extern "C" {

void lv_mem_init(void) {
}

void lv_mem_deinit(void) {
}

lv_mem_pool_t lv_mem_add_pool(void *mem, size_t bytes) {
  LV_UNUSED(mem);
  LV_UNUSED(bytes);
  return NULL; // Not supported
}

void lv_mem_remove_pool(lv_mem_pool_t pool) {
  LV_UNUSED(pool);
}

void *lv_malloc_core(size_t size) {
  void *p = heap_caps_malloc(size, PSRAM_CAPS);
  return p != NULL ? p : heap_caps_malloc(size, ANY_CAPS);
}

void *lv_realloc_core(void *p, size_t new_size) {
  void *moved = heap_caps_realloc(p, new_size, PSRAM_CAPS);
  return moved != NULL ? moved : heap_caps_realloc(p, new_size, ANY_CAPS);
}

void lv_free_core(void *p) {
  heap_caps_free(p);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon_p) {
  LV_UNUSED(mon_p); // Not supported
}

lv_result_t lv_mem_test_core(void) {
  return LV_RESULT_OK;
}

} // extern "C"
