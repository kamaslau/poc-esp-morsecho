#include "log.h"

#include <LittleFS.h>

#include <atomic>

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
  // The active log file stays open between lines: open/close per line costs a
  // directory lookup, a create-or-open and a close for every line written.
  static File current;
  static uint32_t lastSyncMs = 0;
  // Set under logMutex by write(), polled without it by syncIfDue(); atomic so
  // the poll never reads a torn value and the loop can skip the lock entirely.
  static std::atomic<bool> unsynced{false};
  // MQTT callbacks and the Arduino loop run on different cores; serialise
  // access to the rotation state and to LittleFS.
  static SemaphoreHandle_t logMutex = nullptr;

  // Headroom above the cap so rotation can still see an over-full directory
  // (for example after an unexpected reset) before pruning it.
  static constexpr size_t LOG_LIST_CAPACITY = LOG_MAX_FILES + 4;

  // Fixed buffer instead of a String: this runs on the loop task while the
  // log mutex is held, and rotation must not allocate.
  static void fileName(uint32_t id, char *out, size_t len)
  {
    snprintf(out, len, "/log_%06lu.txt", static_cast<unsigned long>(id));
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
        const char *digits = base + 4;
        char *end = nullptr;
        // strtoul returns 0 with end == digits when there is no digit, and it
        // also skips leading whitespace. Require a leading digit and at most
        // the six digits fileName() writes, so a stray file cannot enter the
        // rotation order as id 0.
        if (digits[0] >= '0' && digits[0] <= '9')
        {
          const uint32_t id = strtoul(digits, &end, 10);
          if (end != digits && strcmp(end, ".txt") == 0 &&
              static_cast<size_t>(end - digits) <= 6)
          {
            out[n].id = id;
            out[n].size = entry.size();
            ++n;
          }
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
    char name[32];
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
        fileName(files[i].id, name, sizeof(name));
        removed |= LittleFS.remove(name);
      }
      // Avoid spinning forever if the filesystem refuses to delete.
      if (!removed)
      {
        return;
      }
    }
  }

  // Commit and release the open handle. Called before a rotation so the
  // directory entry is complete before the next file is created.
  static void closeCurrent()
  {
    if (current)
    {
      current.flush();
      current.close();
    }
    unsynced.store(false, std::memory_order_relaxed);
  }

  // Lazy open: a failed open is retried on the next line rather than disabling
  // file logging for the rest of the uptime.
  static bool ensureOpen()
  {
    if (current)
    {
      return true;
    }
    char name[32];
    fileName(currentId, name, sizeof(name));
    current = LittleFS.open(name, "a");
    if (!current)
    {
      Serial.printf("[log] open %s failed; retrying on next line\n", name);
      return false;
    }
    return true;
  }

  // LittleFS buffers writes in a cache page; without a sync the newest lines
  // can vanish when power is cut. Syncing per line would commit a flash page
  // per line, so commit at most once per LOG_SYNC_INTERVAL_MS: exposure is
  // bounded by one interval of log traffic, and an idle device syncs its last
  // line within that interval because flush() runs on every loop tick.
  static void syncIfDue()
  {
    if (!ready || !unsynced.load(std::memory_order_relaxed))
    {
      return;
    }
    if (millis() - lastSyncMs < LOG_SYNC_INTERVAL_MS)
    {
      return;
    }
    // Non-blocking: a write is always short, and the next tick retries.
    if (xSemaphoreTake(logMutex, 0) != pdTRUE)
    {
      return;
    }
    if (current)
    {
      current.flush();
    }
    lastSyncMs = millis();
    unsynced.store(false, std::memory_order_relaxed);
    xSemaphoreGive(logMutex);
  }

  static void rotate()
  {
    closeCurrent();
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
  // Counters polled by flush() before it takes the ring lock. flush() runs on
  // every loop tick (10 ms), so an idle device should not pay for a mutex
  // round trip 100 times a second to discover that nothing is queued.
  static std::atomic<uint32_t> pendingLines{0};
  static std::atomic<uint32_t> droppedLines{0};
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
    lastSyncMs = millis();
    const bool opened = ensureOpen();
    Serial.printf("[log] ready, files=%u cap=%u fileMax=%u open=%d\n",
                  static_cast<unsigned>(n), LOG_MAX_FILES, LOG_FILE_MAX_BYTES,
                  opened ? 1 : 0);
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

    if (ensureOpen())
    {
      const size_t written =
          current.write(reinterpret_cast<const uint8_t *>(buffer), len);
      currentSize += written;
      if (written == static_cast<size_t>(len))
      {
        // The commit is owned by syncIfDue() and happens nowhere else, so a
        // burst of lines pays one flash page rewrite instead of one per line.
        unsynced.store(true, std::memory_order_relaxed);
      }
      else
      {
        // A short write means the handle or the filesystem is unhappy. Drop it
        // so the next line reopens from scratch instead of appending to a
        // broken stream.
        Serial.println("[log] short write; reopening log file");
        closeCurrent();
      }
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
      pendingLines.fetch_add(1, std::memory_order_relaxed);
    }
    else
    {
      // Reported by flush() on the loop task, so a callback never formats a
      // second line just to say the first one was dropped.
      droppedLines.fetch_add(1, std::memory_order_relaxed);
    }
    xSemaphoreGive(deferMutex);
  }

  void flush()
  {
    // Nothing queued and nothing dropped: the ring lock is not worth taking.
    if (deferMutex != nullptr &&
        (pendingLines.load(std::memory_order_relaxed) != 0 ||
         droppedLines.load(std::memory_order_relaxed) != 0))
    {
      for (;;)
      {
        char line[256];
        xSemaphoreTake(deferMutex, portMAX_DELAY);
        if (deferHead == deferTail)
        {
          xSemaphoreGive(deferMutex);
          break;
        }
        strncpy(line, deferSlots[deferHead], sizeof(line) - 1);
        line[sizeof(line) - 1] = '\0';
        deferHead = (deferHead + 1) % DEFER_CAPACITY;
        pendingLines.fetch_sub(1, std::memory_order_relaxed);
        xSemaphoreGive(deferMutex);
        write("%s", line);
      }

      const uint32_t dropped = droppedLines.exchange(0, std::memory_order_relaxed);
      if (dropped != 0)
      {
        write("[log] deferred queue full, dropped=%u line(s)\n",
              static_cast<unsigned>(dropped));
      }
    }

    // The file handle is committed from here rather than from a timer task, so
    // the last line survives a power cut even when nothing else is logged.
    syncIfDue();
  }
}
