#include <ManagerFile.hpp>
#include <NSPM_ConfigManager.hpp>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_littlefs.h>
#include <esp_log.h>
#include <strings.h>

namespace {
esp_err_t http_event_handler(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(event->header_key, "ETag") == 0) {
    *static_cast<std::string *>(event->user_data) = event->header_value;
  }
  return ESP_OK;
}
} // namespace

ManagerFile::ManagerFile(const char *name, const char *url_path) {
  this->_path = std::string("/littlefs/") + name + ".bin";
  this->_etag_path = std::string("/littlefs/") + name + ".etag";
  this->_url_path = url_path;
}

long ManagerFile::file_size(const char *path) {
  FILE *file = fopen(path, "rb");
  if (file == NULL) {
    return -1;
  }
  long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
  fclose(file);
  return size;
}

void ManagerFile::discard(const char *path) {
  if (ManagerFile::file_size(path) > 0) {
    FILE *file = fopen(path, "wb"); // Truncates
    if (file != NULL) {
      fclose(file);
    }
  }
}

bool ManagerFile::_stored_file_exists(size_t expected_size) {
  long size = ManagerFile::file_size(this->_path.c_str());
  return ManagerFile::file_size(this->_etag_path.c_str()) > 0 && size > 0 && (expected_size == 0 || (size_t)size == expected_size);
}

ManagerFile::Result ManagerFile::download(uint8_t **data, size_t *size, size_t expected_size, size_t max_size) {
  *data = nullptr;
  *size = 0;
  std::shared_ptr<NSPanelConfig> config;
  std::string manager_address = NSPM_ConfigManager::get_manager_address();
  if (manager_address.empty() || NSPM_ConfigManager::get_config(&config) != ESP_OK) {
    ESP_LOGW("ManagerFile", "No manager or config yet, can not check for %s.", this->_path.c_str());
    return Result::UNCHANGED;
  }

  std::string url = "http://" + manager_address + ":" + std::to_string(NSPM_ConfigManager::get_manager_port()) + this->_url_path +
                    std::to_string(config->nspanel_id) + this->_url_query;

  // The copy in use, else the stored one: whichever the manager can compare with.
  std::string stored_etag = this->_in_use_etag;
  if (stored_etag.empty() && this->_stored_file_exists(expected_size)) {
    stored_etag = this->_read_stored_etag();
  }
  this->_downloaded_etag.clear();

  esp_http_client_config_t http_config = {};
  http_config.url = url.c_str();
  http_config.event_handler = http_event_handler;
  http_config.user_data = &this->_downloaded_etag;
  http_config.timeout_ms = 10000;
  esp_http_client_handle_t client = esp_http_client_init(&http_config);
  if (client == NULL) {
    ESP_LOGE("ManagerFile", "Failed to create HTTP client.");
    return Result::FAILED;
  }
  if (!stored_etag.empty()) {
    esp_http_client_set_header(client, "If-None-Match", stored_etag.c_str());
  }

  esp_err_t err = esp_http_client_open(client, 0);
  if (err != ESP_OK) {
    ESP_LOGE("ManagerFile", "Failed to connect to %s: %s", url.c_str(), esp_err_to_name(err));
    esp_http_client_cleanup(client);
    return Result::FAILED;
  }
  int64_t content_length = esp_http_client_fetch_headers(client);
  int status = esp_http_client_get_status_code(client);

  Result result = Result::FAILED;
  if (status == 304) {
    result = Result::UNCHANGED;
  } else if (status == 404) {
    bool had_file = this->_stored_file_exists(0) || !this->_in_use_etag.empty();
    this->remove();
    result = had_file ? Result::REMOVED : Result::UNCHANGED;
  } else if (status == 200) {
    if (content_length <= 0 || (size_t)content_length > max_size || (expected_size != 0 && (size_t)content_length != expected_size)) {
      ESP_LOGE("ManagerFile", "%s has %lld bytes, expected %u (at most %u). Ignoring it.", url.c_str(), content_length, (unsigned)expected_size,
               (unsigned)max_size);
    } else if (uint8_t *buffer = static_cast<uint8_t *>(heap_caps_malloc(content_length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)); buffer == nullptr) {
      ESP_LOGE("ManagerFile", "Not enough PSRAM for %s (%lld bytes).", url.c_str(), content_length);
    } else {
      size_t received = 0;
      while (received < (size_t)content_length) {
        int read = esp_http_client_read(client, (char *)buffer + received, content_length - received);
        if (read <= 0) {
          break;
        }
        received += read;
      }
      if (received == (size_t)content_length) {
        *data = buffer;
        *size = received;
        result = Result::DOWNLOADED;
      } else {
        ESP_LOGE("ManagerFile", "Download of %s ended after %u of %lld bytes.", url.c_str(), (unsigned)received, content_length);
        heap_caps_free(buffer);
      }
    }
  } else {
    ESP_LOGE("ManagerFile", "Unexpected HTTP status %d from %s.", status, url.c_str());
  }

  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  return result;
}

void ManagerFile::store(const uint8_t *data, size_t size) {
  // The old file goes first: LittleFS on the Sonoff may not have room for two. The ETag file is
  // written after the file and marks it complete, see _stored_file_exists().
  this->remove();
  // In use from now on, whether or not it can be stored: an unchanged file is not downloaded again before a restart.
  this->_in_use_etag = this->_downloaded_etag;
  if (this->_downloaded_etag.empty()) {
    ESP_LOGW("ManagerFile", "The manager sent no ETag for %s, so it is not stored. It will be downloaded again after a restart.", this->_path.c_str());
    return;
  }
  FILE *file = fopen(this->_path.c_str(), "wb");
  if (file == NULL) {
    this->_log_store_failure("create the file", size);
    return;
  }
  size_t written = fwrite(data, 1, size, file);
  bool closed = fclose(file) == 0; // fclose() writes out what fwrite() buffered, so it can fail too
  if (written != size || !closed) {
    this->_log_store_failure(written != size ? "write the file" : "finish writing the file", size);
    this->remove();
    this->_in_use_etag = this->_downloaded_etag; // Still in use, from memory
    return;
  }
  file = fopen(this->_etag_path.c_str(), "w");
  written = file != NULL ? fwrite(this->_downloaded_etag.data(), 1, this->_downloaded_etag.size(), file) : 0;
  closed = file != NULL && fclose(file) == 0;
  if (written != this->_downloaded_etag.size() || !closed) {
    this->_log_store_failure("write the ETag", size);
    this->remove();
    this->_in_use_etag = this->_downloaded_etag; // Still in use, from memory
    return;
  }
  ESP_LOGI("ManagerFile", "Stored %s.", this->_path.c_str());
}

uint8_t *ManagerFile::load(size_t *size, size_t expected_size) {
  *size = 0;
  if (!this->_stored_file_exists(expected_size)) {
    return nullptr;
  }
  long file_size = ManagerFile::file_size(this->_path.c_str());
  uint8_t *data = static_cast<uint8_t *>(heap_caps_malloc(file_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (data == nullptr) {
    ESP_LOGE("ManagerFile", "Not enough PSRAM for the stored %s.", this->_path.c_str());
    return nullptr;
  }
  FILE *file = fopen(this->_path.c_str(), "rb");
  size_t read = file != NULL ? fread(data, 1, file_size, file) : 0;
  if (file != NULL) {
    fclose(file);
  }
  if (read != (size_t)file_size) {
    ESP_LOGE("ManagerFile", "Failed to read the stored %s.", this->_path.c_str());
    heap_caps_free(data);
    return nullptr;
  }
  *size = read;
  this->_in_use_etag = this->_read_stored_etag();
  return data;
}

void ManagerFile::remove() {
  // The ETag first: without it the file counts as incomplete.
  ManagerFile::discard(this->_etag_path.c_str());
  ManagerFile::discard(this->_path.c_str());
  this->_in_use_etag.clear();
}

std::string ManagerFile::_read_stored_etag() {
  std::string etag;
  FILE *file = fopen(this->_etag_path.c_str(), "r");
  if (file != NULL) {
    char buffer[128] = {};
    size_t length = fread(buffer, 1, sizeof(buffer) - 1, file);
    fclose(file);
    etag.assign(buffer, length);
  }
  return etag;
}

void ManagerFile::_log_store_failure(const char *step, size_t size) {
  int error = errno; // Before anything else can change it
  size_t total = 0, used = 0;
  esp_littlefs_info("spiffs", &total, &used);
  ESP_LOGW("ManagerFile", "Failed to store %s in LittleFS: could not %s (%s). LittleFS uses %u of %u bytes, the file needs %u. "
           "It will be downloaded again after a restart.",
           this->_path.c_str(), step, strerror(error), (unsigned)used, (unsigned)total, (unsigned)size);
}

void ManagerFile::register_updater(void (*update)()) {
  ManagerFile::_updaters.push_back(update);
  if (ManagerFile::_task_handle == NULL &&
      xTaskCreatePinnedToCore(ManagerFile::_task, "manager_files", 6144, NULL, 1, &ManagerFile::_task_handle, 1) != pdPASS) {
    ESP_LOGE("ManagerFile", "Failed to start the task that downloads files from the manager.");
    ManagerFile::_task_handle = NULL;
  }
}

void ManagerFile::request_updates() {
  if (ManagerFile::_task_handle != NULL) {
    xTaskNotifyGive(ManagerFile::_task_handle);
  }
}

void ManagerFile::_task(void *param) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (auto update : ManagerFile::_updaters) {
      update();
    }
  }
}
