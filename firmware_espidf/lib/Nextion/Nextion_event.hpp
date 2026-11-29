#pragma once
#include <esp_event.h>

ESP_EVENT_DECLARE_BASE(NEXTION_EVENT);

// Posted to the default event loop by NextionUpdater while a GUI update runs.
enum nextion_event_t {
  UPDATE_READY_FOR_NEXT_CHUNK, // 0x05: the display wrote the last chunk, send the next one
  UPDATE_JUMP_TO_OFFSET,       // 0x08: continue from this offset (size_t) in the TFT file. 0: as 0x05
};
