#include "mqtt_link.h"

#include <atomic>
#include <cctype>
#include <cstring>

#include "backoff.h"
#include "ca_cert.h"
#include "config.h"
#include "log.h"

namespace MqttLink
{
  namespace
  {
    Hooks hooks{};

    // The library owns the network loop in its own task, so this is the only
    // client in the sketch and no pump is needed.
    espMqttClientSecure client(1, 0);

    // Schedule and attempt count belong to the loop task. The disconnect
    // callback runs on the MQTT task, so it only raises a flag and stamps the
    // time; update() decides when the next attempt may run.
    Backoff backoff;
    uint16_t attemptCount = 0;
    std::atomic<bool> retryPending{false};
    std::atomic<uint32_t> pendingSince{0};
    bool wifiWasUp = false;

    // Command accumulator. Fixed storage rather than a String: this runs on
    // the MQTT task and a heap allocation per fragment would fragment RAM over
    // a long uptime. A payload that overflows is flagged, not silently cut.
    constexpr size_t PAYLOAD_MAX = 64;
    char payload[PAYLOAD_MAX + 1] = {0};
    size_t payloadLen = 0;
    bool payloadTruncated = false;

    void onConnect(bool sessionPresent)
    {
      DeviceLog::defer("[mqtt] connected, sessionPresent=%d\n",
                       sessionPresent ? 1 : 0);

      const uint16_t subId = client.subscribe(TOPIC_COMMAND, 1);
      DeviceLog::defer("[mqtt] subscribe %s qos=1 packetId=%u\n", TOPIC_COMMAND,
                       static_cast<unsigned>(subId));

      const uint16_t pubId = client.publish(TOPIC_STATE, 1, true, STATE_ONLINE);
      DeviceLog::defer("[mqtt] publish %s qos=1 retain=1 packetId=%u\n",
                       TOPIC_STATE, static_cast<unsigned>(pubId));

      if (hooks.onUp != nullptr)
      {
        hooks.onUp(subId != 0 && pubId != 0);
      }
    }

    void onDisconnect(espMqttClientTypes::DisconnectReason reason)
    {
      DeviceLog::defer("[mqtt] disconnected, reason=%s\n",
                       espMqttClientTypes::disconnectReasonToString(reason));
      retryPending.store(true);
      pendingSince.store(millis());
      if (hooks.onDown != nullptr)
      {
        hooks.onDown();
      }
    }

    void onMessage(const espMqttClientTypes::MessageProperties &properties,
                   const char *topic,
                   const uint8_t *data,
                   size_t len,
                   size_t index,
                   size_t total)
    {
      if (index == 0)
      {
        payloadLen = 0;
        payloadTruncated = false;
      }
      for (size_t i = 0; i < len; ++i)
      {
        if (payloadLen < PAYLOAD_MAX)
        {
          payload[payloadLen++] = static_cast<char>(data[i]);
        }
        else
        {
          payloadTruncated = true;
        }
      }
      payload[payloadLen] = '\0';

      if (index + len < total)
      {
        return; // more fragments to come
      }

      // Trim leading and trailing whitespace in place; publishers commonly
      // append a newline, and "sos\n" must still match. Length is tracked
      // rather than recomputed so an embedded NUL cannot shorten the match.
      size_t begin = 0;
      while (begin < payloadLen &&
             isspace(static_cast<unsigned char>(payload[begin])))
      {
        ++begin;
      }
      size_t end = payloadLen;
      while (end > begin &&
             isspace(static_cast<unsigned char>(payload[end - 1])))
      {
        --end;
      }
      if (begin != 0)
      {
        memmove(payload, payload + begin, end - begin);
      }
      payloadLen = end - begin;
      payload[payloadLen] = '\0';

      DeviceLog::defer("[mqtt] message %s qos=%u retain=%d payload=%s\n", topic,
                       properties.qos, properties.retain ? 1 : 0, payload);

      if (hooks.onCommand != nullptr)
      {
        hooks.onCommand(payload, payloadTruncated);
      }
    }

    void onPublish(uint16_t packetId)
    {
      DeviceLog::defer("[mqtt] publish acknowledged, packetId=%u\n",
                       static_cast<unsigned>(packetId));
    }

    void onSubscribe(uint16_t packetId,
                     const espMqttClientTypes::SubscribeReturncode *codes,
                     size_t len)
    {
      for (size_t i = 0; i < len; ++i)
      {
        DeviceLog::defer("[mqtt] subscribe ack packetId=%u qos=%d\n",
                         static_cast<unsigned>(packetId),
                         static_cast<int>(codes[i]));
      }
    }

    void connectAttempt(uint32_t now)
    {
      DeviceLog::write("[mqtt] connecting (attempt %u, interval %lu ms)...\n",
                       static_cast<unsigned>(attemptCount + 1),
                       static_cast<unsigned long>(backoff.current()));
      if (client.connect())
      {
        retryPending.store(false);
      }
      else
      {
        retryPending.store(true);
        pendingSince.store(now);
        if (hooks.onDown != nullptr)
        {
          hooks.onDown();
        }
      }
      // Advance on every attempt rather than on every observed failure: a
      // broker that is throttling the client id completes the handshake and
      // drops it a moment later, which looks like success to connect().
      ++attemptCount;
      backoff.advance(MQTT_RETRY_MAX_MS);
    }
  }

  void begin(const char *clientId, const Hooks &h)
  {
    hooks = h;
    backoff.begin(MQTT_RETRY_BASE_MS);

    client.setCACert(rootCA);
    client.setCredentials(MQTT_USER, MQTT_PASS);
    client.setClientId(clientId);
    // Last will: the broker holds this message and publishes it, retained, if
    // the connection ends any way other than a clean DISCONNECT. A power cut, a
    // watchdog reset or a lost radio therefore replaces the retained `online`
    // with `offline` instead of leaving a device that looks alive forever.
    // espMqttClient stores the pointer, not the string, so the literal must
    // outlive the connection: a string literal does.
    client.setWill(TOPIC_STATE, 1, true, STATE_OFFLINE);
    client.setCleanSession(true);
    client.setServer(MQTT_HOST, MQTT_PORT);
    client.onConnect(onConnect);
    client.onDisconnect(onDisconnect);
    client.onMessage(onMessage);
    client.onPublish(onPublish);
    client.onSubscribe(onSubscribe);
  }

  void update(uint32_t now, bool wifiUp)
  {
    if (client.connected())
    {
      if (attemptCount != 0)
      {
        // A live session restores the short interval for whatever comes next.
        attemptCount = 0;
        backoff.reset();
      }
      wifiWasUp = wifiUp;
      return;
    }

    if (!wifiUp)
    {
      wifiWasUp = false;
      return;
    }

    if (!wifiWasUp)
    {
      // A fresh link deserves a fresh schedule: connect at once (a pending
      // stamp of 0 makes the wait already elapsed), then climb from the base
      // again if the broker is still unreachable.
      wifiWasUp = true;
      attemptCount = 0;
      backoff.reset();
      retryPending.store(true);
      pendingSince.store(0);
    }

    if (!retryPending.load(std::memory_order_relaxed))
    {
      return;
    }
    if (now - pendingSince.load(std::memory_order_relaxed) < backoff.current())
    {
      return;
    }
    connectAttempt(now);
  }
}
