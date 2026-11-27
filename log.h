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
  void write(const char *fmt, ...);

  // Diagnostics used by tests and the status report.
  size_t fileCount();
  size_t totalBytes();
}
