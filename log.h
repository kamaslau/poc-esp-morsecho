#pragma once

#include <Arduino.h>

// On-device structured logging with bounded disk usage.
// Log lines go to both Serial and LittleFS. Files are rotated when full;
// when the file count exceeds the configured cap, the oldest file is removed
// first (first-in, first-out). The active file stays open between lines and is
// synced at most once per LOG_SYNC_INTERVAL_MS, so a power cut costs at most
// the lines written since the last sync.
namespace DeviceLog
{
  // Mount LittleFS, create the log directory, and restore rotation state.
  // Returns true when file logging is available.
  bool begin();

  // Write one formatted line to Serial and to the current log file.
  // Only call from the Arduino loop task: this performs LittleFS IO.
  void write(const char *fmt, ...);

  // Queue a formatted line from a callback task without touching LittleFS.
  // The line is emitted by a later flush() call on the loop task.
  void defer(const char *fmt, ...);

  // Drain all queued lines and commit the log file when a sync is due.
  // Call once per loop iteration.
  void flush();
}
