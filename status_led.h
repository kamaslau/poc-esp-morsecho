#pragma once

#include <Arduino.h>
#include <FastLED.h>

// Status signalling on the single onboard WS2812.
//
// Fault states are latched and rendered as a solid colour; they take priority
// over every transient Morse pattern. Priority: hardware > business >
// network. Traffic patterns are queued from MQTT callbacks and played by
// update(), which must be called from loop(). Each pattern ends with a dark
// gap so consecutive groups are separated.
namespace StatusLed
{
  enum Fault : uint8_t
  {
    FAULT_NONE     = 0,
    FAULT_NETWORK  = 1 << 0,  // Wi-Fi / MQTT link down -> solid orange
    FAULT_BUSINESS = 1 << 1,  // application logic error -> solid yellow
    FAULT_HARDWARE = 1 << 2,  // PSRAM / filesystem / LED failure -> solid red
  };

  // Morse sequences and command-reply colours are declared here and defined
  // exactly once in status_led.cpp, so every translation unit shares one copy.
  // A red SOS is a blinking pattern, distinct from the solid red hardware
  // fault; FastLED maps CRGB values to the WS2812 byte order.
  extern const char MORSE_AR[];    // "AR": outgoing message
  extern const char MORSE_R[];     // "R": incoming message
  extern const char MORSE_SOS[];   // "SOS": command
  extern const char MORSE_HH[];    // "HH": unknown command

  extern const CRGB COLOUR_SOS;     // red
  extern const CRGB COLOUR_LIVEZ;   // green
  extern const CRGB COLOUR_UNKNOWN; // white

  // Initialise FastLED, create the mutex and latch a known-off frame. Returns
  // false when the mutex could not be allocated.
  //
  // Non-blocking on purpose: the boot self-test is queued separately and played
  // by update(), so setup() does not pay 1.5 s of delay() before the radio
  // starts. The mutex still exists before any callback can latch a fault.
  bool begin();

  // Queue the boot self-test: three white blinks played through the ordinary
  // queue, so the mutex, the queue, update() and the buzzer path are all
  // exercised before the radio starts. Nothing plays until update() runs.
  void selfTest();

  // True when BUZZER_ENABLED is set. A one-wire active buzzer has no feedback
  // path, so availability comes from configuration, not a runtime probe.
  // When false the LED still signals and the device keeps running.
  bool buzzerAvailable();

  // Set or clear a latched fault. Setting a fault drops queued patterns.
  void setFault(Fault fault, bool active);

  // Queue patterns from either core. update() plays them on the main loop.
  void signalSent();      // blue AR
  void signalReceived();  // blue R
  void playMorse(CRGB colour, const char *code);

  // Drive the state machine. Call on every loop iteration.
  void update();

  // Return and reset the count of patterns dropped because the queue was
  // full. Lock-free, so loop() can poll it every tick without taking the
  // state mutex; logging is left to the caller.
  uint32_t takeDroppedJobs();
}
