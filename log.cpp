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

  // Headroom above the cap so rotation can still see an over-full directory
  // (for example after an unexpected reset) before pruning it.
  static constexpr size_t LOG_LIST_CAPACITY = LOG_MAX_FILES + 4;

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
      LogFile files[LOG_LIST_CAPACITY];
      size_t n = listFiles(files, LOG_LIST_CAPACITY);
      if (n <= maxFiles)
      {
        return;
      }
      bool removed = false;
      for (size_t i = 0; i < n - maxFiles; ++i)
      {
        removed |= LittleFS.remove(fileName(files[i].id));
      }
      // Avoid spinning forever if the filesystem refuses to delete.
      if (!removed)
      {
        return;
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

  // Callbacks run on the MQTT and esp_event tasks and must never block on
  // file IO. They format into a bounded ring; flush() on the loop task emits
  // the lines through write(). A separate mutex keeps the ring independent
  // of the LittleFS mutex so a slow file write cannot hold up a callback.
  static constexpr size_t DEFER_CAPACITY = 16;
  static char deferSlots[DEFER_CAPACITY][256];
  static size_t deferHead = 0;
  static size_t deferTail = 0;
  static uint32_t deferredDropped = 0;
  static SemaphoreHandle_t deferMutex = nullptr;

  bool begin()
  {
    deferMutex = xSemaphoreCreateMutex();
    logMutex = xSemaphoreCreateMutex();
    if (deferMutex == nullptr || logMutex == nullptr)
    {
      Serial.println("[log] mutex allocation failed; logging disabled");
      return false;
    }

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

    LogFile files[LOG_LIST_CAPACITY];
    size_t n = listFiles(files, LOG_LIST_CAPACITY);
    if (n > LOG_MAX_FILES)
    {
      prune(LOG_MAX_FILES);
      n = listFiles(files, LOG_LIST_CAPACITY);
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

  void defer(const char *fmt, ...)
  {
    if (deferMutex == nullptr)
    {
      return;
    }
    xSemaphoreTake(deferMutex, portMAX_DELAY);
    const size_t next = (deferTail + 1) % DEFER_CAPACITY;
    if (next != deferHead)
    {
      va_list args;
      va_start(args, fmt);
      vsnprintf(deferSlots[deferTail], sizeof(deferSlots[deferTail]), fmt, args);
      va_end(args);
      deferTail = next;
    }
    else
    {
      ++deferredDropped;
    }
    xSemaphoreGive(deferMutex);
  }

  void flush()
  {
    if (deferMutex == nullptr)
    {
      return;
    }
    for (;;)
    {
      char line[256];
      xSemaphoreTake(deferMutex, portMAX_DELAY);
      if (deferHead == deferTail)
      {
        const uint32_t dropped = deferredDropped;
        deferredDropped = 0;
        xSemaphoreGive(deferMutex);
        if (dropped != 0)
        {
          write("[log] deferred queue full, dropped=%u line(s)\n",
                static_cast<unsigned>(dropped));
        }
        return;
      }
      strncpy(line, deferSlots[deferHead], sizeof(line) - 1);
      line[sizeof(line) - 1] = '\0';
      deferHead = (deferHead + 1) % DEFER_CAPACITY;
      xSemaphoreGive(deferMutex);
      write("%s", line);
    }
  }
}
