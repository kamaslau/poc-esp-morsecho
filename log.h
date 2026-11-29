#pragma once

#include <Arduino.h>

// On-device structured logging with bounded disk usage.
// Log lines go to both Serial and LittleFS. Files are rotated when full;
// when the file count exceeds the configured cap, the oldest file is removed
// first (first-in, first-out).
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

  // Drain all queued lines. Call once per loop iteration.
  void flush();
}
