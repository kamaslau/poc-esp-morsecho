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

  // Morse sequences, kept here so callers and the module share one definition.
  static const char MORSE_AR[]  = ".-.-.";       // "AR": outgoing message
  static const char MORSE_R[]   = ".-.";         // "R": incoming message
  static const char MORSE_SOS[] = "...  ---  ..."; // "SOS": command
  static const char MORSE_HH[]  = "....  ....";    // "HH": unknown command

  // Command-reply colours. A red SOS is a blinking pattern, distinct from the
  // solid red hardware fault; FastLED maps CRGB values to the WS2812 byte order.
  static const CRGB COLOUR_SOS     = CRGB(255, 0, 0); // red
  static const CRGB COLOUR_LIVEZ   = CRGB(0, 255, 0); // green
  static const CRGB COLOUR_UNKNOWN = CRGB::White;     // white

  // Initialise FastLED, create the mutex and run the boot self-test (white).
  // Returns false when the mutex could not be allocated.
  bool begin();

  // Set or clear a latched fault. Setting a fault drops queued patterns.
  void setFault(Fault fault, bool active);
  uint8_t faults();

  // Queue patterns from either core. update() plays them on the main loop.
  void signalSent();      // blue AR
  void signalReceived();  // blue R
  void playMorse(CRGB colour, const char *code);

  // Drive the state machine. Call on every loop iteration.
  void update();
}
