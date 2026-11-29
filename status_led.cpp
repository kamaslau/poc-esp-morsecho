#include "status_led.h"

#include <FastLED.h>

#include "config.h"
#include "log.h"

namespace StatusLed
{
  // Single definitions for the constants declared in status_led.h.
  const char MORSE_AR[]  = ".-.-.";
  const char MORSE_R[]   = ".-.";
  const char MORSE_SOS[] = "...  ---  ...";
  const char MORSE_HH[]  = "....  ....";

  const CRGB COLOUR_SOS     = CRGB(255, 0, 0);   // red, blinking reply
  const CRGB COLOUR_LIVEZ   = CRGB(0, 255, 0);   // green, blinking reply
  const CRGB COLOUR_UNKNOWN = CRGB::White;       // white, blinking reply

  static const CRGB COLOUR_TRAFFIC = CRGB(0, 0, 255);     // blue, sent/received
  static const CRGB COLOUR_NETWORK  = CRGB(255, 165, 0);   // orange, solid
  static const CRGB COLOUR_BUSINESS = CRGB(255, 255, 0);   // yellow, solid
  static const CRGB COLOUR_HARDWARE = CRGB(255, 0, 0);     // red, solid

#if BUZZER_ENABLED
#if BUZZER_ACTIVE_HIGH
  static const int BUZZER_ON_LEVEL = HIGH;
  static const int BUZZER_OFF_LEVEL = LOW;
#else
  static const int BUZZER_ON_LEVEL = LOW;
  static const int BUZZER_OFF_LEVEL = HIGH;
#endif
#endif

  static CRGB leds[LED_COUNT];
  static CRGB lastColour = CRGB::Black;
  static SemaphoreHandle_t stateMutex = nullptr;

  // Both are touched only by the main loop: update() sets the mute flag from
  // the fault state, show() derives the buzzer level from the LED colour.
  static bool buzzerMuted = false;
#if BUZZER_ENABLED
  static bool lastBuzzerOn = false;
#endif

  // Bounded queue shared with the MQTT task. Codes must have static lifetime.
  static const size_t QUEUE_SIZE = 8;
  struct FlashJob
  {
    CRGB colour;
    const char *code;
  };
  static FlashJob queue[QUEUE_SIZE];
  static size_t queueHead = 0;
  static size_t queueTail = 0;
  // Written by MQTT callbacks under stateMutex, drained by loop() so the log
  // line is emitted on the task that owns LittleFS.
  static uint32_t droppedJobs = 0;

  static uint8_t activeFaults = FAULT_NONE;

  // Playback cursor is touched only by update() running on the main loop.
  static const char *cursor = nullptr;
  static CRGB jobColour = CRGB::Black;
  static uint16_t onMs = 0;
  static uint16_t offMs = 0;
  static uint32_t phaseStart = 0;
  // Set when the current element is the last of its group: the following off
  // period is the group gap, after which playback returns to Idle.
  static bool finalElement = false;
  static enum class Phase : uint8_t { Idle, On, Off } phase = Phase::Idle;

  // Sound follows the LED edges on the same call, so the buzzer and the
  // WS2812 switch within microseconds of each other. Latched faults are
  // solid colours and must stay silent, hence buzzerMuted.
  static void setBuzzer(bool on)
  {
#if BUZZER_ENABLED
    if (on == lastBuzzerOn)
    {
      return;
    }
    lastBuzzerOn = on;
    digitalWrite(BUZZER_PIN, on ? BUZZER_ON_LEVEL : BUZZER_OFF_LEVEL);
#else
    // No buzzer fitted: LED-only operation. Keep the signature so show()
    // needs no conditional and the audio path can be compiled out entirely.
    (void)on;
#endif
  }

  static void show(CRGB colour)
  {
    // Update the buzzer before the early return: a fault can be cleared while
    // the LED colour is unchanged, and the sound state still needs to follow.
    setBuzzer(!buzzerMuted && colour != CRGB::Black);
    if (colour == lastColour)
    {
      return;
    }
    lastColour = colour;
    leds[0] = colour;
    FastLED.show();
  }

  // Advance the cursor to the next element and switch the LED on. A space in
  // the code extends the preceding element gap to three units (letter gap).
  static void startNextElement()
  {
    while (*cursor == ' ')
    {
      ++cursor;
    }
    if (*cursor == '\0')
    {
      phase = Phase::Idle;
      return;
    }

    onMs = (*cursor == '-') ? 3 * MORSE_UNIT_MS : MORSE_UNIT_MS;
    ++cursor;
    offMs = MORSE_UNIT_MS;
    if (*cursor == ' ')
    {
      // One space = element gap (1 unit); two spaces = letter gap (3 units).
      size_t spaces = 0;
      while (*cursor == ' ')
      {
        ++cursor;
        ++spaces;
      }
      if (spaces >= 2)
      {
        offMs = 3 * MORSE_UNIT_MS;
      }
    }

    // The dark time after the final element is the inter-group gap, not the
    // usual 1-unit element gap. This keeps blue R -> command reply at 1 s.
    finalElement = (*cursor == '\0');
    if (finalElement)
    {
      offMs = MORSE_GROUP_GAP_MS;
    }

    phase = Phase::On;
    phaseStart = millis();
    show(jobColour);
  }

  bool buzzerAvailable()
  {
    return BUZZER_ENABLED != 0;
  }

  bool begin()
  {
#if BUZZER_ENABLED
    pinMode(BUZZER_PIN, OUTPUT);
    digitalWrite(BUZZER_PIN, BUZZER_OFF_LEVEL);
    lastBuzzerOn = false;
#else
    // Report once and carry on: LED-only signalling is a supported mode, not
    // a hardware fault, so setup() never latches FAULT_HARDWARE or stops.
    DeviceLog::write("[buzzer] unavailable (BUZZER_ENABLED=0); LED-only, continuing\n");
#endif

    FastLED.addLeds<WS2812, LED_PIN, GRB>(leds, LED_COUNT);
    FastLED.setBrightness(LED_BRIGHTNESS);
    stateMutex = xSemaphoreCreateMutex();
    const bool ok = stateMutex != nullptr;

    show(CRGB::Black);
    // Boot self-test: three white blinks (and matching short beeps when a
    // buzzer is fitted) prove the output paths without MQTT. The buzzer is
    // not muted during this test.
    for (uint8_t i = 0; i < 3; ++i)
    {
      show(CRGB::White);
      delay(250);
      show(CRGB::Black);
      delay(250);
    }
    return ok;
  }

  static void enqueue(CRGB colour, const char *code)
  {
    if (stateMutex == nullptr || code == nullptr)
    {
      return;
    }
    xSemaphoreTake(stateMutex, portMAX_DELAY);
    const size_t next = (queueTail + 1) % QUEUE_SIZE;
    if (next != queueHead)
    {
      queue[queueTail] = FlashJob{colour, code};
      queueTail = next;
    }
    else
    {
      ++droppedJobs;
    }
    xSemaphoreGive(stateMutex);
  }

  static const char *faultName(uint8_t fault)
  {
    if (fault & FAULT_HARDWARE) return "hardware";
    if (fault & FAULT_BUSINESS) return "business";
    if (fault & FAULT_NETWORK) return "network";
    return "none";
  }

  void signalSent()
  {
    DeviceLog::defer("[led] queued blue AR (sent)\n");
    enqueue(COLOUR_TRAFFIC, MORSE_AR);
  }

  void signalReceived()
  {
    DeviceLog::defer("[led] queued blue R (received)\n");
    enqueue(COLOUR_TRAFFIC, MORSE_R);
  }

  void playMorse(CRGB colour, const char *code)
  {
    DeviceLog::defer("[led] queued command Morse: %s\n", code);
    enqueue(colour, code);
  }

  void setFault(Fault fault, bool active)
  {
    if (stateMutex == nullptr)
    {
      return;
    }
    xSemaphoreTake(stateMutex, portMAX_DELAY);
    const bool wasActive = (activeFaults & fault) != 0;
    if (active)
    {
      activeFaults |= fault;
    }
    else
    {
      activeFaults &= ~fault;
    }
    // Only latching a fault clears pending patterns. Clearing a fault must
    // not drop traffic signals queued by the recovery path (e.g. the state
    // publish in onMqttConnect).
    if (active)
    {
      queueHead = queueTail = 0;
      phase = Phase::Idle;
    }
    const bool changed = active != wasActive;
    xSemaphoreGive(stateMutex);

    if (changed)
    {
      DeviceLog::defer("[led] fault %s %s\n", faultName(fault),
                       active ? "latched" : "cleared");
    }
  }

  void update()
  {
    uint8_t fault = FAULT_NONE;
    if (stateMutex != nullptr)
    {
      xSemaphoreTake(stateMutex, 0);
      fault = activeFaults;
      xSemaphoreGive(stateMutex);
    }

    // Solid fault colours are silent. Set this before any show() call so the
    // latch silences the buzzer on the very next loop tick (<= 10 ms).
    buzzerMuted = fault != FAULT_NONE;

    if (fault != FAULT_NONE)
    {
      if (fault & FAULT_HARDWARE)
      {
        show(COLOUR_HARDWARE);
      }
      else if (fault & FAULT_BUSINESS)
      {
        show(COLOUR_BUSINESS);
      }
      else
      {
        show(COLOUR_NETWORK);
      }
      return;
    }

    if (phase == Phase::Idle)
    {
      FlashJob job{CRGB::Black, nullptr};
      if (stateMutex != nullptr)
      {
        xSemaphoreTake(stateMutex, 0);
        if (queueHead != queueTail)
        {
          job = queue[queueHead];
          queueHead = (queueHead + 1) % QUEUE_SIZE;
        }
        xSemaphoreGive(stateMutex);
      }
      if (job.code == nullptr)
      {
        show(CRGB::Black);
        return;
      }
      jobColour = job.colour;
      cursor = job.code;
      startNextElement();
      return;
    }

    const uint32_t now = millis();
    if (phase == Phase::On && now - phaseStart >= onMs)
    {
      show(CRGB::Black);
      phase = Phase::Off;
      phaseStart = now;
    }
    else if (phase == Phase::Off && now - phaseStart >= offMs)
    {
      if (finalElement)
      {
        phase = Phase::Idle;
      }
      else
      {
        startNextElement();
      }
    }
  }

  uint32_t takeDroppedJobs()
  {
    if (stateMutex == nullptr)
    {
      return 0;
    }
    xSemaphoreTake(stateMutex, portMAX_DELAY);
    const uint32_t dropped = droppedJobs;
    droppedJobs = 0;
    xSemaphoreGive(stateMutex);
    return dropped;
  }
}
