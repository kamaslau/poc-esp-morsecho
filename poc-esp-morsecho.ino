#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cctype>
#include <cstring>
#include <esp32-hal-psram.h>
#include <espMqttClient.h>

#include "config.h"
#include "ca_cert.h"
#include "log.h"
#include "status_led.h"

// The library's internal task owns loop(); connect() is the only cross-task
// entry point and the library resumes the task itself. Priority 1, core 0.
espMqttClientSecure mqttClient(1, 0);

// Written by the MQTT task and the esp_event task, read by loop(). Atomics
// give lock-free, ordered access on this target; `volatile` alone would not
// prevent the compiler from hoisting a read out of the loop condition.
static std::atomic<bool> reconnectMqtt{false};
static std::atomic<uint32_t> lastReconnect{0};
static char clientId[32] = {0};

// Backoff state belongs to the retry loop only. The Wi-Fi event callback
// never reads or writes it, so there is no cross-task race around the delay.
static bool wifiRetryActive = false;
static uint16_t wifiRetryCount = 0;
static uint32_t wifiRetryDelayMs = WIFI_RETRY_BASE_MS;
static uint32_t wifiLastAttemptMs = 0;

// MQTT retry schedule, owned by the loop task for the same reason. It exists
// because a broker that is throttling or banning the client id drops every
// handshake: retrying every few seconds keeps the penalty alive, while a
// doubling delay lets the ban expire.
static uint16_t mqttRetryCount = 0;
static uint32_t mqttRetryDelayMs = MQTT_RETRY_BASE_MS;

// Shared by loop start and stop: a new outage always begins at the base delay.
static void resetWifiBackoff()
{
  wifiRetryCount = 0;
  wifiRetryDelayMs = WIFI_RETRY_BASE_MS;
}

// Called from loop() once a connection is up again, and when Wi-Fi recovers.
static void resetMqttBackoff()
{
  mqttRetryCount = 0;
  mqttRetryDelayMs = MQTT_RETRY_BASE_MS;
}

static void startWifiRetryLoop()
{
  if (wifiRetryActive)
  {
    return;
  }
  wifiRetryActive = true;
  resetWifiBackoff();
  wifiLastAttemptMs = millis();
  DeviceLog::write("[wifi] retry loop started, first wait=%lu ms\n",
                   static_cast<unsigned long>(wifiRetryDelayMs));
}

static void stopWifiRetryLoop()
{
  if (!wifiRetryActive)
  {
    return;
  }
  DeviceLog::write("[wifi] retry loop ended after %u attempt(s)\n",
                   static_cast<unsigned>(wifiRetryCount));
  wifiRetryActive = false;
  resetWifiBackoff();
}

static void runWifiRetryLoop()
{
  if (!wifiRetryActive)
  {
    return;
  }
  if (WiFi.isConnected())
  {
    stopWifiRetryLoop();
    return;
  }
  const uint32_t now = millis();
  if (now - wifiLastAttemptMs < wifiRetryDelayMs)
  {
    return;
  }
  wifiLastAttemptMs = now;
  ++wifiRetryCount;
  DeviceLog::write("[wifi] reconnect attempt=%u wait=%lu ms\n",
                   static_cast<unsigned>(wifiRetryCount),
                   static_cast<unsigned long>(wifiRetryDelayMs));
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  const uint32_t doubled = wifiRetryDelayMs * 2;
  wifiRetryDelayMs = doubled > WIFI_RETRY_MAX_MS ? WIFI_RETRY_MAX_MS : doubled;
}

static void onMqttConnect(bool sessionPresent)
{
  DeviceLog::defer("[mqtt] connected, sessionPresent=%d\n", sessionPresent ? 1 : 0);
  StatusLed::setFault(StatusLed::FAULT_NETWORK, false);
  // This connection retries the subscribe and publish below, so a business
  // fault from an earlier attempt is stale the moment this one starts. Clearing
  // it here, rather than only on a command, keeps the yellow state honest: if
  // this attempt fails too, the checks below latch it again.
  StatusLed::setFault(StatusLed::FAULT_BUSINESS, false);

  uint16_t subId = mqttClient.subscribe(TOPIC_COMMAND, 1);
  DeviceLog::defer("[mqtt] subscribe %s qos=1 packetId=%u\n", TOPIC_COMMAND, subId);
  if (subId == 0)
  {
    StatusLed::setFault(StatusLed::FAULT_BUSINESS, true);
  }

  uint16_t pubId = mqttClient.publish(TOPIC_STATE, 1, true, STATE_ONLINE);
  DeviceLog::defer("[mqtt] publish %s qos=1 retain=1 packetId=%u\n", TOPIC_STATE, pubId);
  if (pubId == 0)
  {
    StatusLed::setFault(StatusLed::FAULT_BUSINESS, true);
  }
  else
  {
    // AR means "sent", so it only fires once the outbox accepted the packet.
    StatusLed::signalSent();
  }
}

static void onMqttDisconnect(espMqttClientTypes::DisconnectReason reason)
{
  DeviceLog::defer("[mqtt] disconnected, reason=%s\n",
                   espMqttClientTypes::disconnectReasonToString(reason));
  StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
  if (WiFi.isConnected())
  {
    reconnectMqtt.store(true);
    lastReconnect.store(millis());
  }
}

static void onMqttMessage(const espMqttClientTypes::MessageProperties &properties,
                          const char *topic,
                          const uint8_t *payload,
                          size_t len,
                          size_t index,
                          size_t total)
{
  // Accumulate into a fixed buffer instead of a String: this runs on the MQTT
  // task and a heap allocation per fragment would fragment RAM over a long
  // uptime. Over-long payloads are truncated and answered with HH.
  static constexpr size_t COMMAND_MAX_LEN = 64;
  static char command[COMMAND_MAX_LEN + 1] = {0};
  static size_t commandLen = 0;

  if (index == 0)
  {
    commandLen = 0;
  }
  for (size_t i = 0; i < len && commandLen < COMMAND_MAX_LEN; ++i)
  {
    command[commandLen++] = static_cast<char>(payload[i]);
  }
  command[commandLen] = '\0';
  if (index + len < total)
  {
    return;
  }

  // Trim leading and trailing whitespace in place; publishers commonly append
  // a newline, and "sos\n" must still match.
  size_t cmdLen = strlen(command);
  while (cmdLen > 0 && isspace(static_cast<unsigned char>(command[cmdLen - 1])))
  {
    command[--cmdLen] = '\0';
  }
  size_t start = 0;
  while (command[start] != '\0' && isspace(static_cast<unsigned char>(command[start])))
  {
    ++start;
  }
  if (start != 0)
  {
    memmove(command, command + start, cmdLen - start + 1);
  }

  DeviceLog::defer("[mqtt] message %s qos=%u retain=%d payload=%s\n",
                 topic, properties.qos, properties.retain ? 1 : 0, command);
  StatusLed::signalReceived();

  if (strcmp(topic, TOPIC_COMMAND) == 0)
  {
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
      // Unknown payloads get a visible acknowledgement, not a fault: the
      // blue R signal must remain visible for every incoming message.
      DeviceLog::defer("[mqtt] unknown command, replying HH\n");
      StatusLed::playMorse(StatusLed::COLOUR_UNKNOWN, StatusLed::MORSE_HH);
    }
  }
}

static void onMqttPublish(uint16_t packetId)
{
  DeviceLog::defer("[mqtt] publish acknowledged, packetId=%u\n", packetId);
}

static void onMqttSubscribe(uint16_t packetId,
                            const espMqttClientTypes::SubscribeReturncode *codes,
                            size_t len)
{
  for (size_t i = 0; i < len; ++i)
  {
    DeviceLog::defer("[mqtt] subscribe ack packetId=%u qos=%d\n",
                   packetId, static_cast<int>(codes[i]));
  }
}

static void onWiFiEvent(WiFiEvent_t event)
{
  switch (event)
  {
  case ARDUINO_EVENT_WIFI_STA_GOT_IP:
    DeviceLog::defer("[wifi] connected, IP=%s\n", WiFi.localIP().toString().c_str());
    reconnectMqtt.store(true);
    lastReconnect.store(0);
    break;
  case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
    DeviceLog::defer("[wifi] disconnected\n");
    StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
    reconnectMqtt.store(false);
    break;
  default:
    break;
  }
}

static void connectMqtt()
{
  if (mqttClient.connected())
  {
    return;
  }
  DeviceLog::write("[mqtt] connecting (attempt %u, interval %lu ms)...\n",
                   static_cast<unsigned>(mqttRetryCount + 1),
                   static_cast<unsigned long>(mqttRetryDelayMs));
  if (!mqttClient.connect())
  {
    StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
    reconnectMqtt.store(true);
    lastReconnect.store(millis());
  }
  else
  {
    reconnectMqtt.store(false);
  }
  // Advance on every attempt rather than on every observed failure: a broker
  // that is throttling the client id completes the handshake and drops it a
  // moment later, which looks like success to connect().
  ++mqttRetryCount;
  const uint32_t doubled = mqttRetryDelayMs * 2;
  mqttRetryDelayMs = doubled > MQTT_RETRY_MAX_MS ? MQTT_RETRY_MAX_MS : doubled;
}

void setup()
{
  Serial.begin(115200);
  delay(200);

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

  uint64_t chipId = ESP.getEfuseMac();
  snprintf(clientId, sizeof(clientId), "esp32s3-%06x",
           static_cast<uint32_t>(chipId & 0xFFFFFF));
  DeviceLog::write("[boot] clientId=%s\n", clientId);
  DeviceLog::write("[boot] will %s=%s qos=1 retain=1\n", TOPIC_STATE, STATE_OFFLINE);

  WiFi.persistent(false);
  // The retry loop below owns reconnection so the backoff state stays local
  // and deterministic; the SDK auto-reconnect would bypass it.
  WiFi.setAutoReconnect(false);
  // Modem sleep would hold back inbound packets by up to ~300 ms on the
  // command path; see WIFI_POWER_SAVE in config.h. The driver stores the
  // setting now and applies it when the STA interface starts.
  WiFi.setSleep(WIFI_POWER_SAVE != 0);
  DeviceLog::write("[boot] wifi power save=%d\n", WiFi.getSleep() ? 1 : 0);
  WiFi.onEvent(onWiFiEvent);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  startWifiRetryLoop();

  mqttClient.setCACert(rootCA);
  mqttClient.setCredentials(MQTT_USER, MQTT_PASS);
  mqttClient.setClientId(clientId);
  // Last will: the broker holds this message and publishes it, retained, if the
  // connection ends any way other than a clean DISCONNECT. A power cut, a
  // watchdog reset or a lost radio therefore replaces the retained `online`
  // with `offline` instead of leaving a device that looks alive forever.
  // espMqttClient copies the pointer, not the string, so the literal must
  // outlive the connection: a string literal does.
  mqttClient.setWill(TOPIC_STATE, 1, true, STATE_OFFLINE);
  mqttClient.setCleanSession(true);
  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.onConnect(onMqttConnect);
  mqttClient.onDisconnect(onMqttDisconnect);
  mqttClient.onMessage(onMqttMessage);
  mqttClient.onPublish(onMqttPublish);
  mqttClient.onSubscribe(onMqttSubscribe);
}

void loop()
{
  // Emit lines queued by the MQTT and Wi-Fi event tasks on this task, which
  // is the only one that may block on LittleFS.
  DeviceLog::flush();

  static wl_status_t lastWifiStatus = WL_IDLE_STATUS;
  wl_status_t wifiStatus = WiFi.status();
  if (wifiStatus != lastWifiStatus)
  {
    // 1 = NO_SSID_AVAIL (AP not found), 4 = CONNECT_FAILED (auth), 3 = CONNECTED
    DeviceLog::write("[wifi] status=%d\n", static_cast<int>(wifiStatus));
    if (wifiStatus == WL_CONNECTED)
    {
      stopWifiRetryLoop();
      // A fresh link deserves a fresh MQTT schedule.
      resetMqttBackoff();
    }
    else if (lastWifiStatus == WL_CONNECTED)
    {
      startWifiRetryLoop();
    }
    lastWifiStatus = wifiStatus;
  }

  runWifiRetryLoop();

  // A live connection restores the short interval for whatever comes next.
  if (mqttRetryCount != 0 && mqttClient.connected())
  {
    resetMqttBackoff();
  }

  if (reconnectMqtt.load() && WiFi.isConnected() &&
      millis() - lastReconnect.load() >= mqttRetryDelayMs)
  {
    connectMqtt();
  }

  const uint32_t dropped = StatusLed::takeDroppedJobs();
  if (dropped != 0)
  {
    DeviceLog::write("[led] Morse queue full, dropped=%u pattern(s)\n",
                     static_cast<unsigned>(dropped));
  }

  StatusLed::update();
  delay(10);
}
