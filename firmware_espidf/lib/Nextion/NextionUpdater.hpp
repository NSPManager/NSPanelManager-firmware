#pragma once
#include <esp_err.h>
#include <stdint.h>

/**
 * Upload a GUI (TFT file) to the Nextion display, as the Nextion firmware did before the LVGL
 * display driver: UpdateManager::update_gui() downloads the file and calls these.
 *
 * start_update() takes the display over from the LVGL display driver, power cycles it, connects at
 * ConfigManager::communication_baud_rate (the display's stored default, which may not be 115200 when
 * it comes from another project), and starts the upload at the chosen upload baud rate with
 * whmi-wri, or whmi-wris for the newer protocol. The display then asks for each chunk: its replies
 * are posted as NEXTION_EVENT events, see Nextion_event.hpp. The panel restarts after the update.
 */
class NextionUpdater {
public:
  /**
   * @brief Start uploading a TFT file of upload_file_size bytes. Can be called again to start over.
   * @return ESP_OK, or ESP_ERR_NOT_FINISHED if the UART could not be taken.
   */
  static esp_err_t start_update(uint32_t upload_baudrate, bool use_new_upload_protocol, uint64_t upload_file_size);

  /**
   * @brief Write the next chunk of the TFT file, after the display asked for it.
   * @return ESP_OK, or ESP_ERR_NOT_FINISHED if it could not be written.
   */
  static esp_err_t write_update_bytes(uint8_t *data, uint16_t size);

private:
  /**
   * Reads the display's replies while an update runs and posts them as NEXTION_EVENTs.
   */
  static void _task_read_replies(void *param);
};
