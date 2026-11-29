#include <ConfigManager.hpp>
#include <DisplayManager.hpp>
#include <NextionUpdater.hpp>
#include <Nextion_constans.hpp>
#include <Nextion_event.hpp>
#include <atomic>
#include <driver/uart.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <string.h>
#include <string>

ESP_EVENT_DEFINE_BASE(NEXTION_EVENT);

namespace {
SemaphoreHandle_t uart_write_mutex = NULL;
TaskHandle_t reply_task = NULL;
// Replies are only read once the upload command was sent: before that the display is booting and
// may send anything.
std::atomic<bool> updating = false;
} // namespace

esp_err_t NextionUpdater::start_update(uint32_t upload_baudrate, bool use_new_upload_protocol, uint64_t upload_file_size) {
  if (uart_write_mutex == NULL) {
    uart_write_mutex = xSemaphoreCreateMutex();
    if (uart_write_mutex == NULL) {
      ESP_LOGE("Nextion", "Failed to create the UART write mutex for the GUI update.");
      return ESP_ERR_NOT_FINISHED;
    }
  }
  // The LVGL display driver must not touch the UART from here on.
  DisplayManager::release_for_gui_update();
  const uart_port_t port = DisplayManager::uart_port();

  if (xSemaphoreTake(uart_write_mutex, pdMS_TO_TICKS(10000)) == pdTRUE) {
    updating = false;
    if (reply_task == NULL && xTaskCreatePinnedToCore(&NextionUpdater::_task_read_replies, "nextion_update_rx", 3072, NULL, 12, &reply_task, 1) != pdPASS) {
      ESP_LOGE("Nextion", "Failed to start the task that reads the display's replies during the GUI update.");
      reply_task = NULL;
      xSemaphoreGive(uart_write_mutex);
      return ESP_ERR_NOT_FINISHED;
    }

    DisplayManager::power_cycle_display();

    // Wait for panel to start
    vTaskDelay(pdMS_TO_TICKS(10000));

    // Send command sequence to clear NSPanel buffer
    uint8_t command_end_sequence[3] = {0xFF, 0xFF, 0xFF};
    uart_write_bytes(port, "DRAKJHSUYDGBNCJHGJKSHBDN", strlen("DRAKJHSUYDGBNCJHGJKSHBDN"));
    uart_write_bytes(port, command_end_sequence, sizeof(command_end_sequence));
    vTaskDelay(pdMS_TO_TICKS(50));

    uart_write_bytes(port, "connect", strlen("connect"));
    uart_write_bytes(port, command_end_sequence, sizeof(command_end_sequence));
    vTaskDelay(pdMS_TO_TICKS(50));

    // Wake sleeping displays before whmi-wri — a sleeping display silently ignores whmi-wri.
    // This is a no-op if the display is already awake.
    uart_write_bytes(port, "sleep=0", strlen("sleep=0"));
    uart_write_bytes(port, command_end_sequence, sizeof(command_end_sequence));
    vTaskDelay(pdMS_TO_TICKS(50));

    ESP_LOGI("Nextion", "Will try to init Nextion update process. New TFT file size: %llu", upload_file_size);
    std::string init_upload_command = use_new_upload_protocol ? "whmi-wris " : "whmi-wri ";
    init_upload_command.append(std::to_string(upload_file_size));
    init_upload_command.append(",");
    init_upload_command.append(std::to_string(upload_baudrate));
    init_upload_command.append(",1");

    uart_wait_tx_done(port, pdMS_TO_TICKS(1000));
    uart_flush_input(port); // Drop the replies to the commands above and anything sent while booting
    updating = true;
    uart_write_bytes(port, init_upload_command.c_str(), init_upload_command.length());

    ESP_LOGD("Nextion", "Sending update init command to Nextion display: %s", init_upload_command.c_str());

    uart_write_bytes(port, command_end_sequence, sizeof(command_end_sequence));

    uart_wait_tx_done(port, pdMS_TO_TICKS(5000)); // Wait up to 5 second for TX buffer to clear.

    // Switch uart to desired baud
    if (uart_set_baudrate(port, upload_baudrate) != ESP_OK) {
      ESP_LOGE("Nextion", "Failed to set UART baudrate %lu when initializing Nextion update!", upload_baudrate);
    }

    xSemaphoreGive(uart_write_mutex);
    return ESP_OK;
  } else {
    ESP_LOGE("Nextion", "Failed to take _uart_write_mutex while trying to start update to panel.");
  }
  return ESP_ERR_NOT_FINISHED;
}

esp_err_t NextionUpdater::write_update_bytes(uint8_t *data, uint16_t size) {
  if (uart_write_mutex != NULL && xSemaphoreTake(uart_write_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
    const uart_port_t port = DisplayManager::uart_port();
    bool write_success = uart_write_bytes(port, data, size) >= 0;
    uart_wait_tx_done(port, pdMS_TO_TICKS(1000)); // Wait up to 1 second for TX buffer to clear.

    xSemaphoreGive(uart_write_mutex);
    return write_success ? ESP_OK : ESP_ERR_NOT_FINISHED;
  } else {
    ESP_LOGE("Nextion", "Failed to take _uart_write_mutex while trying to start update to panel.");
  }
  return ESP_ERR_NOT_FINISHED;
}

void NextionUpdater::_task_read_replies(void *param) {
  const uart_port_t port = DisplayManager::uart_port();
  for (;;) {
    uint8_t reply;
    if (uart_read_bytes(port, &reply, 1, pdMS_TO_TICKS(100)) != 1 || !updating) {
      continue;
    }

    if (reply == NEX_RET_UPDATE_READY_FOR_NEXT_CHUNK) {
      esp_event_post(NEXTION_EVENT, nextion_event_t::UPDATE_READY_FOR_NEXT_CHUNK, NULL, 0, pdMS_TO_TICKS(1000));
    } else if (reply == NEX_RET_UPDATE_JUMP_TO_OFFSET) {
      // Followed by the offset to continue from, 4 bytes little endian.
      uint8_t offset_bytes[4];
      int read = uart_read_bytes(port, offset_bytes, sizeof(offset_bytes), pdMS_TO_TICKS(1000));
      if (read == sizeof(offset_bytes)) [[likely]] {
        size_t byte_offset = offset_bytes[0];
        byte_offset += offset_bytes[1] << 8;
        byte_offset += offset_bytes[2] << 16;
        byte_offset += (size_t)offset_bytes[3] << 24;
        esp_event_post(NEXTION_EVENT, nextion_event_t::UPDATE_JUMP_TO_OFFSET, &byte_offset, sizeof(byte_offset), pdMS_TO_TICKS(1000));
      } else {
        ESP_LOGE("Nextion", "Not enough bytes sent for NEX_RET_UPDATE_JUMP_TO_OFFSET (0x08)! Only read %d bytes.", read);
      }
    } else {
      ESP_LOGD("Nextion", "Ignoring byte 0x%02X from the display during the GUI update.", reply);
    }
  }
}
