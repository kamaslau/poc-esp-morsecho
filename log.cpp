#include "log.h"

#include <LittleFS.h>

#include "config.h"

namespace DeviceLog
{
  struct LogFile
  {
    uint32_t id;
    size_t size;
  };

  static uint32_t currentId = 0;
  static size_t currentSize = 0;
  static bool ready = false;
  // MQTT callbacks and the Arduino loop run on different cores; serialise
  // access to the rotation state and to LittleFS.
  static SemaphoreHandle_t logMutex = nullptr;

  static String fileName(uint32_t id)
  {
    char name[32];
    snprintf(name, sizeof(name), "/log_%06u.txt", id);
    return String(name);
  }

  // Collect existing log files in ascending id order.
  static size_t listFiles(LogFile *out, size_t max)
  {
    size_t n = 0;
    File dir = LittleFS.open("/");
    if (!dir)
    {
      return 0;
    }
    File entry = dir.openNextFile();
    while (entry && n < max)
    {
      const char *name = entry.name();
      const char *base = strrchr(name, '/');
      base = base ? base + 1 : name;
      if (strncmp(base, "log_", 4) == 0)
      {
        char *end = nullptr;
        uint32_t id = strtoul(base + 4, &end, 10);
        if (end && strcmp(end, ".txt") == 0)
        {
          out[n].id = id;
          out[n].size = entry.size();
          ++n;
        }
      }
      entry = dir.openNextFile();
    }
    dir.close();

    // Insertion sort by id; log files are always few (<= LOG_MAX_FILES + 1).
    for (size_t i = 1; i < n; ++i)
    {
      LogFile key = out[i];
      size_t j = i;
      while (j > 0 && out[j - 1].id > key.id)
      {
        out[j] = out[j - 1];
        --j;
      }
      out[j] = key;
    }
    return n;
  }

  // Keep at most maxFiles files. Oldest files have the smallest id, so
  // deletion from the front is FIFO. Repeat in case more than one batch of
  // files accumulated (for example after an unexpected reset).
  static void prune(size_t maxFiles)
  {
    for (;;)
    {
      LogFile files[LOG_MAX_FILES + 4];
      size_t n = listFiles(files, LOG_MAX_FILES + 4);
      if (n <= maxFiles)
      {
        return;
      }
      size_t removeCount = n - maxFiles;
      if (removeCount > n)
      {
        removeCount = n;
      }
      for (size_t i = 0; i < removeCount; ++i)
      {
        LittleFS.remove(fileName(files[i].id));
      }
    }
  }

  static void rotate()
  {
    ++currentId;
    currentSize = 0;
    // A new file is about to be created, so leave room for it.
    prune(LOG_MAX_FILES - 1);
  }

  bool begin()
  {
    logMutex = xSemaphoreCreateMutex();

    if (!LittleFS.begin(false))
    {
      if (!LittleFS.format() || !LittleFS.begin(false))
      {
        Serial.println("[log] LittleFS mount failed; file logging disabled");
        return false;
      }
      Serial.println("[log] LittleFS formatted");
    }

    xSemaphoreTake(logMutex, portMAX_DELAY);

    LogFile files[LOG_MAX_FILES + 4];
    size_t n = listFiles(files, LOG_MAX_FILES + 4);
    if (n > LOG_MAX_FILES)
    {
      prune(LOG_MAX_FILES);
      n = listFiles(files, LOG_MAX_FILES + 4);
    }

    if (n > 0)
    {
      currentId = files[n - 1].id;
      currentSize = files[n - 1].size;
      if (currentSize >= LOG_FILE_MAX_BYTES)
      {
        rotate();
      }
    }
    else
    {
      currentId = 1;
      currentSize = 0;
    }

    ready = true;
    Serial.printf("[log] ready, files=%u cap=%u fileMax=%u bytes\n",
                  static_cast<unsigned>(n), LOG_MAX_FILES, LOG_FILE_MAX_BYTES);
    xSemaphoreGive(logMutex);
    return true;
  }

  void write(const char *fmt, ...)
  {
    char buffer[256];
    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (len <= 0)
    {
      return;
    }
    if (len > static_cast<int>(sizeof(buffer) - 1))
    {
      len = sizeof(buffer) - 1;
    }

    Serial.write(buffer, len);
    if (!ready || logMutex == nullptr)
    {
      return;
    }

    xSemaphoreTake(logMutex, portMAX_DELAY);
    if (currentSize + static_cast<size_t>(len) > LOG_FILE_MAX_BYTES)
    {
      rotate();
    }

    File file = LittleFS.open(fileName(currentId), "a");
    if (file)
    {
      file.write(reinterpret_cast<const uint8_t *>(buffer), len);
      file.close();
      currentSize += static_cast<size_t>(len);
    }
    xSemaphoreGive(logMutex);
  }

  size_t fileCount()
  {
    if (!ready || logMutex == nullptr)
    {
      return 0;
    }
    xSemaphoreTake(logMutex, portMAX_DELAY);
    LogFile files[LOG_MAX_FILES + 4];
    size_t n = listFiles(files, LOG_MAX_FILES + 4);
    xSemaphoreGive(logMutex);
    return n;
  }

  size_t totalBytes()
  {
    if (!ready || logMutex == nullptr)
    {
      return 0;
    }
    xSemaphoreTake(logMutex, portMAX_DELAY);
    LogFile files[LOG_MAX_FILES + 4];
    size_t n = listFiles(files, LOG_MAX_FILES + 4);
    size_t total = 0;
    for (size_t i = 0; i < n; ++i)
    {
      total += files[i].size;
    }
    xSemaphoreGive(logMutex);
    return total;
  }
}
