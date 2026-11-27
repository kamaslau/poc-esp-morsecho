#include <Arduino.h>
#include <WiFi.h>
#include <esp32-hal-psram.h>
#include <espMqttClient.h>

#include "config.h"
#include "ca_cert.h"
#include "log.h"
#include "status_led.h"

// espMqttClient runs its own network loop on a dedicated task.
espMqttClientSecure mqttClient(espMqttClientTypes::UseInternalTask::NO);
static TaskHandle_t mqttTaskHandle = nullptr;

static bool reconnectMqtt = false;
static uint32_t lastReconnect = 0;
static char clientId[32] = {0};

static void onMqttConnect(bool sessionPresent)
{
  DeviceLog::write("[mqtt] connected, sessionPresent=%d\n", sessionPresent ? 1 : 0);
  StatusLed::setFault(StatusLed::FAULT_NETWORK, false);

  uint16_t subId = mqttClient.subscribe(TOPIC_COMMAND, 1);
  DeviceLog::write("[mqtt] subscribe %s qos=1 packetId=%u\n", TOPIC_COMMAND, subId);
  if (subId == 0)
  {
    StatusLed::setFault(StatusLed::FAULT_BUSINESS, true);
  }

  uint16_t pubId = mqttClient.publish(TOPIC_STATE, 1, true, "online");
  StatusLed::signalSent();
  DeviceLog::write("[mqtt] publish %s qos=1 retain=1 packetId=%u\n", TOPIC_STATE, pubId);
  if (pubId == 0)
  {
    StatusLed::setFault(StatusLed::FAULT_BUSINESS, true);
  }
}

static void onMqttDisconnect(espMqttClientTypes::DisconnectReason reason)
{
  DeviceLog::write("[mqtt] disconnected, reason=%u\n", static_cast<uint8_t>(reason));
  StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
  if (WiFi.isConnected())
  {
    reconnectMqtt = true;
    lastReconnect = millis();
  }
}

static void onMqttMessage(const espMqttClientTypes::MessageProperties &properties,
                          const char *topic,
                          const uint8_t *payload,
                          size_t len,
                          size_t index,
                          size_t total)
{
  static String command;

  if (index == 0)
  {
    command = "";
  }
  for (size_t i = 0; i < len; ++i)
  {
    command += static_cast<char>(payload[i]);
  }
  if (index + len < total)
  {
    return;
  }

  command.trim();
  DeviceLog::write("[mqtt] message %s qos=%u retain=%d payload=%s\n",
                topic, properties.qos, properties.retain ? 1 : 0, command.c_str());
  StatusLed::signalReceived();

  if (strcmp(topic, TOPIC_COMMAND) == 0)
  {
    if (command == "sos")
    {
      StatusLed::setFault(StatusLed::FAULT_BUSINESS, false);
      StatusLed::playMorse(CRGB::White, StatusLed::MORSE_SOS);
    }
    else if (command == "livez")
    {
      StatusLed::setFault(StatusLed::FAULT_BUSINESS, false);
      StatusLed::playMorse(CRGB::White, StatusLed::MORSE_R);
    }
    else
    {
      // Unknown payloads get a visible acknowledgement, not a fault: the
      // blue R signal must remain visible for every incoming message.
      DeviceLog::write("[mqtt] unknown command, replying HH\n");
      StatusLed::playMorse(CRGB::White, StatusLed::MORSE_HH);
    }
  }
}

static void onMqttPublish(uint16_t packetId)
{
  DeviceLog::write("[mqtt] publish acknowledged, packetId=%u\n", packetId);
}

static void onMqttSubscribe(uint16_t packetId,
                            const espMqttClientTypes::SubscribeReturncode *codes,
                            size_t len)
{
  for (size_t i = 0; i < len; ++i)
  {
    DeviceLog::write("[mqtt] subscribe ack packetId=%u qos=%d\n",
                  packetId, static_cast<int>(codes[i]));
  }
}

static void onWiFiEvent(WiFiEvent_t event)
{
  switch (event)
  {
  case ARDUINO_EVENT_WIFI_STA_GOT_IP:
    DeviceLog::write("[wifi] connected, IP=%s\n", WiFi.localIP().toString().c_str());
    reconnectMqtt = true;
    lastReconnect = 0;
    break;
  case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
    DeviceLog::write("[wifi] disconnected\n");
    StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
    reconnectMqtt = false;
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
  DeviceLog::write("[mqtt] connecting...\n");
  if (!mqttClient.connect())
  {
    StatusLed::setFault(StatusLed::FAULT_NETWORK, true);
    reconnectMqtt = true;
    lastReconnect = millis();
  }
  else
  {
    reconnectMqtt = false;
  }
}

static void mqttLoopTask(void *)
{
  for (;;)
  {
    mqttClient.loop();
    vTaskDelay(1);
  }
}

void setup()
{
  Serial.begin(115200);
  delay(200);

  const bool logOk = DeviceLog::begin();
  const bool psramOk = psramFound();
  const bool ledOk = StatusLed::begin();

  DeviceLog::write("\n[boot] ESP32-S3 MQTT Morsecho\n");
  DeviceLog::write("[boot] selfcheck log=%d psram=%d led=%d\n",
                   logOk ? 1 : 0, psramOk ? 1 : 0, ledOk ? 1 : 0);

  if (!logOk || !psramOk || !ledOk)
  {
    StatusLed::setFault(StatusLed::FAULT_HARDWARE, true);
    DeviceLog::write("[led] hardware fault latched (solid red)\n");
  }

  uint64_t chipId = ESP.getEfuseMac();
  snprintf(clientId, sizeof(clientId), "esp32s3-%06x",
           static_cast<uint32_t>(chipId & 0xFFFFFF));
  DeviceLog::write("[boot] clientId=%s\n", clientId);

  WiFi.persistent(false);
  WiFi.setAutoReconnect(true);
  WiFi.onEvent(onWiFiEvent);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  mqttClient.setCACert(rootCA);
  mqttClient.setCredentials(MQTT_USER, MQTT_PASS);
  mqttClient.setClientId(clientId);
  mqttClient.setCleanSession(true);
  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.onConnect(onMqttConnect);
  mqttClient.onDisconnect(onMqttDisconnect);
  mqttClient.onMessage(onMqttMessage);
  mqttClient.onPublish(onMqttPublish);
  mqttClient.onSubscribe(onMqttSubscribe);

  xTaskCreatePinnedToCore(mqttLoopTask, "mqtt-loop", 8192, nullptr, 1, &mqttTaskHandle, 0);
}

void loop()
{
  static wl_status_t lastWifiStatus = WL_IDLE_STATUS;
  wl_status_t wifiStatus = WiFi.status();
  if (wifiStatus != lastWifiStatus)
  {
    // 1 = NO_SSID_AVAIL (AP not found), 4 = CONNECT_FAILED (auth), 3 = CONNECTED
    DeviceLog::write("[wifi] status=%d\n", static_cast<int>(wifiStatus));
    lastWifiStatus = wifiStatus;
  }

  if (reconnectMqtt && WiFi.isConnected() && millis() - lastReconnect > 5000)
  {
    connectMqtt();
  }

  StatusLed::update();
  delay(10);
}
