#include <Arduino.h>
#include <cstdio>
#include <cstring>
#include <esp32-hal-psram.h>

#include "config.h"
#include "log.h"
#include "mqtt_link.h"
#include "status_led.h"
#include "wifi_link.h"

// The MQTT library stores the pointer it is given, so the client id has to
// outlive the session; a static buffer in the sketch does.
static char clientId[32] = {0};

// The link layer reports availability, not policy: this sketch decides that an
// unusable link is the orange network fault. Called from the loop task for a
// failed attempt and from the esp_event task for a dropped link.
static void onLinkUnavailable()
{
  StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
}

// Session up: the subscription and the retained `online` publish were both
// accepted by the outbox. A reconnect retries both, so a business fault from
// an earlier attempt is stale the moment this one succeeds — and is re-latched
// here when the announce did not go through.
static void onSessionUp(bool announced)
{
  StatusLed::setFault(StatusLed::FAULT_NETWORK, false);
  StatusLed::setFault(StatusLed::FAULT_BUSINESS, !announced);
  if (announced)
  {
    // AR means "sent", so it only fires once the outbox accepted the packet.
    StatusLed::signalSent();
  }
}

static void onSessionDown()
{
  StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
}

static void onCommand(const char *command, bool truncated)
{
  // Every incoming message is acknowledged with blue R before the reply.
  StatusLed::signalReceived();

  // A payload that overflowed the buffer is not a command: answering HH is the
  // honest reply, while matching its prefix could answer the wrong question.
  if (truncated)
  {
    DeviceLog::defer("[mqtt] payload over the command buffer, replying HH\n");
    StatusLed::playMorse(StatusLed::COLOUR_UNKNOWN, StatusLed::MORSE_HH);
    return;
  }

  if (strcmp(command, "sos") == 0)
  {
    StatusLed::setFault(StatusLed::FAULT_BUSINESS, false);
    StatusLed::playMorse(StatusLed::COLOUR_SOS, StatusLed::MORSE_SOS);
  }
  else if (strcmp(command, "livez") == 0)
  {
    StatusLed::setFault(StatusLed::FAULT_BUSINESS, false);
    StatusLed::playMorse(StatusLed::COLOUR_LIVEZ, StatusLed::MORSE_R);
  }
  else
  {
    // Unknown payloads get a visible acknowledgement, not a fault: the blue R
    // stays visible for every incoming message.
    DeviceLog::defer("[mqtt] unknown command, replying HH\n");
    StatusLed::playMorse(StatusLed::COLOUR_UNKNOWN, StatusLed::MORSE_HH);
  }
}

// The settle window is also the self-test's stage. The blink used to be a
// blocking loop inside StatusLed::begin(), which cost 1.5 s before the window
// even started; it is now a queued pattern that StatusLed::update() renders
// here. Pumping the loop's own work during the wait has a second benefit: the
// boot lines reach LittleFS during the settle instead of after it, so a board
// that wedges inside the window still has a log that says what it was doing.
static void settleBeforeRadio()
{
  const uint32_t start = millis();
  while (millis() - start < BOOT_SETTLE_MS)
  {
    DeviceLog::flush();
    StatusLed::update();
    delay(10);
  }
}

void setup()
{
  Serial.begin(115200);
  delay(200);
#if ARDUINO_USB_CDC_ON_BOOT && ARDUINO_USB_MODE
  // A host that opens the port and stops reading fills the TX ring, and the
  // core then blocks this task for up to 20 x 100 ms per line. Serial is the
  // best-effort copy here (the LittleFS file is authoritative), so drop bytes
  // instead of stalling: a stall delays Morse edges and both retry schedules.
  Serial.setTxTimeoutMs(0);
#endif

  const bool logOk = DeviceLog::begin();
  const bool psramOk = psramFound();
  const bool ledOk = StatusLed::begin();

  DeviceLog::write("\n[boot] ESP32-S3 MQTT Morsecho\n");
  DeviceLog::write("[boot] selfcheck log=%d psram=%d led=%d buzzer=%d\n",
                   logOk ? 1 : 0, psramOk ? 1 : 0, ledOk ? 1 : 0,
                   StatusLed::buzzerAvailable() ? 1 : 0);

  if (!logOk || !psramOk || !ledOk)
  {
    StatusLed::setFault(StatusLed::FAULT_HARDWARE, true);
    DeviceLog::write("[led] hardware fault latched (solid red)\n");
  }
  else
  {
    // Queued only on a clean self-check: a latched hardware fault suppresses
    // the pattern anyway, and logging a blink that will not play would be the
    // kind of dishonest boot log the settle window exists to prevent.
    StatusLed::selfTest();
  }

  const uint64_t chipId = ESP.getEfuseMac();
  snprintf(clientId, sizeof(clientId), "esp32s3-%06lx",
           static_cast<unsigned long>(chipId & 0xFFFFFF));
  DeviceLog::write("[boot] clientId=%s\n", clientId);
  DeviceLog::write("[boot] will %s=%s qos=1 retain=1\n", TOPIC_STATE,
                   STATE_OFFLINE);

  // Deliberate settle window: the radio starts only after LittleFS, PSRAM, the
  // LED driver and the SDK's own tasks have finished coming up. Starting it
  // from the first instructions races that bring-up, which surfaces as an
  // aborted first association and a log that reads like a network failure.
  // The self-test plays inside this window rather than in front of it.
  DeviceLog::write("[boot] settling %u ms before Wi-Fi start\n",
                   static_cast<unsigned>(BOOT_SETTLE_MS));
  settleBeforeRadio();

  WifiLink::setUnavailableHandler(onLinkUnavailable);
  WifiLink::begin();

  const MqttLink::Hooks hooks{onSessionUp, onSessionDown, onCommand};
  MqttLink::begin(clientId, hooks);
}

void loop()
{
  // Emit lines queued by the MQTT and Wi-Fi event tasks on this task, which is
  // the only one that may block on LittleFS.
  DeviceLog::flush();

  WifiLink::update();
  MqttLink::update(millis(), WifiLink::connected());

  const uint32_t dropped = StatusLed::takeDroppedJobs();
  if (dropped != 0)
  {
    DeviceLog::write("[led] Morse queue full, dropped=%u pattern(s)\n",
                     static_cast<unsigned>(dropped));
  }

  StatusLed::update();
  delay(10);
}
