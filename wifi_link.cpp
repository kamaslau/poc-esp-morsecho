#include "wifi_link.h"

#include <cstdio>

#include "backoff.h"
#include "config.h"
#include "log.h"

namespace WifiLink
{
  namespace
  {
    // Why the previous attempt ended. It picks the backoff ceiling: an absent
    // AP is cheap and urgent to re-check, anything else is a counterpart to
    // back away from slowly.
    enum FailKind : uint8_t
    {
      FAIL_NO_AP,
      FAIL_OTHER
    };

    Backoff backoff;
    uint16_t attemptCount = 0;
    uint32_t lastAttemptMs = 0;
    // True between begin() and the moment the driver reports a link or a
    // terminal failure. No retry is issued while it is set: a second begin()
    // aborts the attempt in progress, and that abort then looks like a
    // connection failure.
    bool attemptOpen = false;
    bool retryActive = false;
    // Monotonic on purpose. Once a link has existed, every later drop is worth
    // reporting; the disconnect the driver emits while merely starting up is
    // not.
    bool linkEstablished = false;
    wl_status_t lastStatus = WL_IDLE_STATUS;
    void (*unavailableHandler)() = nullptr;

    // The driver holds one credential at a time. A round walks the candidate
    // list by descending priority; the mask makes that order independent of
    // the order in secrets.h and prevents an entry from being tried twice in
    // one round. Equal priorities keep their declaration order.
    uint8_t candidateTried = 0;
    size_t candidate = 0;
    FailKind roundFailKind = FAIL_NO_AP;

    // Statuses that end an attempt in failure. Everything else — idle, idle
    // while connecting, plain disconnected — means the driver is still working
    // on it.
    bool isTerminal(wl_status_t status)
    {
      return status == WL_NO_SSID_AVAIL || status == WL_CONNECT_FAILED ||
             status == WL_CONNECTION_LOST;
    }

    // The driver reports integers; a bare "status=6" in the log reads like a
    // failure even when it is a normal step of the boot sequence.
    const char *statusName(wl_status_t status)
    {
      switch (status)
      {
      case WL_IDLE_STATUS:
        return "idle/connecting";
      case WL_NO_SSID_AVAIL:
        return "no ssid";
      case WL_SCAN_COMPLETED:
        return "scan done";
      case WL_CONNECTED:
        return "connected";
      case WL_CONNECT_FAILED:
        return "connect failed";
      case WL_CONNECTION_LOST:
        return "connection lost";
      case WL_DISCONNECTED:
        return "disconnected";
      default:
        return "unknown";
      }
    }

    void reportUnavailable()
    {
      if (unavailableHandler != nullptr)
      {
        unavailableHandler();
      }
    }

    // Select the highest-priority candidate this round has not tried. Returns
    // false once the list is exhausted. The list is capped at eight entries in
    // wifi_credentials.cpp, so one byte is enough for the mask.
    bool pickCandidate()
    {
      size_t best = WIFI_AP_COUNT;
      uint16_t bestPriority = 0;
      for (size_t i = 0; i < WIFI_AP_COUNT; ++i)
      {
        const uint8_t bit = static_cast<uint8_t>(1u << i);
        if ((candidateTried & bit) != 0)
        {
          continue;
        }
        if (best == WIFI_AP_COUNT ||
            WIFI_APS[i].priority > bestPriority)
        {
          best = i;
          bestPriority = WIFI_APS[i].priority;
        }
      }
      if (best == WIFI_AP_COUNT)
      {
        return false;
      }
      candidate = best;
      candidateTried |= static_cast<uint8_t>(1u << candidate);
      return true;
    }

    void startCandidateRound()
    {
      candidateTried = 0;
      roundFailKind = FAIL_NO_AP;
      // WIFI_AP_COUNT is at least one: an empty initializer does not compile,
      // and the list is capped at eight in wifi_credentials.cpp.
      pickCandidate();
    }

    // Advance the schedule after a failed attempt. The wait is anchored at the
    // failure, not at the begin(): a scan can easily take longer than the next
    // wait, and measuring from begin() would then fire the retry immediately.
    void advance(FailKind kind, const char *why)
    {
      const uint32_t ceiling =
          kind == FAIL_NO_AP ? WIFI_NO_AP_RETRY_MAX_MS : WIFI_RETRY_MAX_MS;
      lastAttemptMs = millis();
      const uint32_t wait = backoff.advance(ceiling);
      DeviceLog::write("[wifi] attempt failed: %s, next in %lu ms\n", why,
                       static_cast<unsigned long>(wait));
    }

    void beginAttempt();

    // End one candidate attempt. A missing or rejecting candidate is not a
    // reason to wait while another configured network may be usable, so the
    // next candidate starts immediately. The backoff is charged only when the
    // whole round has failed; its ceiling then reflects whether any candidate
    // was actually present during the round.
    void failAttempt(FailKind kind, const char *why)
    {
      attemptOpen = false;
      if (kind == FAIL_OTHER)
      {
        roundFailKind = FAIL_OTHER;
      }
      reportUnavailable();

      if (pickCandidate())
      {
        DeviceLog::write("[wifi] %s; next candidate priority=%u\n", why,
                         static_cast<unsigned>(WIFI_APS[candidate].priority));
        beginAttempt();
        return;
      }

      const FailKind roundKind = roundFailKind;
      candidateTried = 0;
      roundFailKind = FAIL_NO_AP;
      advance(roundKind, why);
    }

    // Single entry point for starting an association, so the attempt window and
    // the "open" flag cannot drift apart. The driver rejects the call when it is
    // already connecting; nothing was started then, so the attempt stays closed
    // and the refusal is charged to the backoff instead of retried immediately.
    void beginAttempt()
    {
      lastAttemptMs = millis();
      const WifiCredential &ap = WIFI_APS[candidate];
      DeviceLog::write("[wifi] trying %s priority=%u\n", ap.ssid,
                       static_cast<unsigned>(ap.priority));
      const bool started = WiFi.begin(ap.ssid, ap.password);
      attemptOpen = started;
      if (!started)
      {
        DeviceLog::write("[wifi] begin() refused (driver still connecting)\n");
        // A refusal is driver state, not a verdict on this candidate. Reset the
        // round and wait instead of walking every credential against a driver
        // that is still busy with the previous attempt.
        candidateTried = 0;
        roundFailKind = FAIL_NO_AP;
        advance(FAIL_OTHER, "begin refused");
      }
    }

    // The event task must not allocate: a String per connect would fragment the
    // heap over a long uptime for a value that fits in sixteen bytes.
    void formatIp(IPAddress ip, char *out, size_t len)
    {
      snprintf(out, len, "%u.%u.%u.%u", static_cast<unsigned>(ip[0]),
               static_cast<unsigned>(ip[1]), static_cast<unsigned>(ip[2]),
               static_cast<unsigned>(ip[3]));
    }

    void onEvent(WiFiEvent_t event)
    {
      switch (event)
      {
      case ARDUINO_EVENT_WIFI_STA_CONNECTED:
        DeviceLog::defer("[wifi] associated\n");
        break;
      case ARDUINO_EVENT_WIFI_STA_GOT_IP:
      {
        linkEstablished = true;
        char ip[16];
        formatIp(WiFi.localIP(), ip, sizeof(ip));
        DeviceLog::defer("[wifi] connected, IP=%s\n", ip);
        break;
      }
      case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
        // Also emitted while the driver is merely starting up, before the first
        // association. Reporting it then would paint a fault colour on a
        // healthy boot; a real failure to connect is reported by the attempt
        // state machine once the status turns terminal.
        if (linkEstablished)
        {
          DeviceLog::defer("[wifi] disconnected\n");
          reportUnavailable();
        }
        break;
      default:
        break;
      }
    }

    // Fold the link state into the attempt flag. An attempt that hangs without
    // any status change is closed when the window expires, so retries cannot be
    // withheld for the rest of the uptime.
    void updateAttempt(wl_status_t status, uint32_t now)
    {
      if (!attemptOpen)
      {
        return;
      }
      if (status == WL_CONNECTED)
      {
        attemptOpen = false;
        return;
      }

      const uint32_t age = now - lastAttemptMs;
      // Only believe a terminal status once the driver has had time to scan.
      // Straight after begin() the field still holds the previous attempt's
      // verdict, which would close this attempt before it ran and make every
      // retry blind.
      if (age >= WIFI_SCAN_GRACE_MS && isTerminal(status))
      {
        failAttempt(status == WL_NO_SSID_AVAIL ? FAIL_NO_AP : FAIL_OTHER,
                    statusName(status));
        return;
      }

      if (age >= WIFI_ATTEMPT_TIMEOUT_MS)
      {
        // A retry is the recovery, not a fault: the LED stays out of it and the
        // next attempt is issued by the retry loop.
        failAttempt(FAIL_OTHER, "no link within the window");
      }
    }

    void startRetryLoop(uint32_t now)
    {
      if (retryActive)
      {
        return;
      }
      retryActive = true;
      // No reset here: the schedule may already have been advanced by the
      // failure that started this loop (the boot attempt), and rewinding it
      // would make its "next in ..." line a lie. stopRetryLoop() resets after a
      // real link, so the next outage still begins at the base delay.
      if (lastAttemptMs == 0)
      {
        lastAttemptMs = now;
      }
      DeviceLog::write("[wifi] retry loop started, first wait=%lu ms\n",
                       static_cast<unsigned long>(backoff.current()));
    }

    void stopRetryLoop()
    {
      if (!retryActive)
      {
        return;
      }
      DeviceLog::write("[wifi] retry loop ended after %u attempt(s)\n",
                       static_cast<unsigned>(attemptCount));
      retryActive = false;
      attemptCount = 0;
      backoff.reset();
    }

    void runRetryLoop(wl_status_t status, uint32_t now)
    {
      if (status == WL_CONNECTED)
      {
        stopRetryLoop();
        return;
      }
      // Retries begin only when no attempt is still running. At boot that is
      // once the first association has resolved one way or the other, instead
      // of two seconds into it — which used to abort the attempt and look like
      // a connection failure.
      if (!retryActive && !attemptOpen)
      {
        startRetryLoop(now);
      }
      if (!retryActive || attemptOpen)
      {
        return;
      }
      if (now - lastAttemptMs < backoff.current())
      {
        return;
      }
      ++attemptCount;
      DeviceLog::write("[wifi] reconnect attempt=%u wait=%lu ms\n",
                       static_cast<unsigned>(attemptCount),
                       static_cast<unsigned long>(backoff.current()));
      // The schedule advances when this attempt fails, in advance().
      startCandidateRound();
      beginAttempt();
    }
  }

  void begin()
  {
    backoff.begin(WIFI_RETRY_BASE_MS);
    WiFi.persistent(false);
    // This module owns reconnection so the backoff stays local and
    // deterministic; the SDK auto-reconnect would bypass it.
    WiFi.setAutoReconnect(false);
    // Modem sleep would hold back inbound packets by up to ~300 ms on the
    // command path; see WIFI_POWER_SAVE in config.h. The driver stores the
    // setting now and applies it when the STA interface starts.
    WiFi.setSleep(WIFI_POWER_SAVE != 0);
    DeviceLog::write("[boot] wifi power save=%d\n", WiFi.getSleep() ? 1 : 0);
    WiFi.onEvent(onEvent);
    WiFi.mode(WIFI_STA);
    // Credentials left in NVS make the driver start its own connection the
    // moment the interface comes up. The begin() below is then treated as
    // "already connecting", does nothing, and the boot stalls until a retry.
    // The sketch owns the credentials (secrets.h), so drop the stored copy.
    WiFi.disconnect(true, true);
    // The first association owns its own window; update() starts the retry loop
    // only once the driver has reported an outcome for it.
    startCandidateRound();
    beginAttempt();
  }

  void setUnavailableHandler(void (*handler)())
  {
    unavailableHandler = handler;
  }

  void update()
  {
    const uint32_t now = millis();
    const wl_status_t status = WiFi.status();

    if (status != lastStatus)
    {
      // The name matters as much as the number: "status=6" alone reads like a
      // failure even when it is one normal step of the boot sequence.
      DeviceLog::write("[wifi] status=%d (%s)\n", static_cast<int>(status),
                       statusName(status));
      lastStatus = status;
    }

    updateAttempt(status, now);
    runRetryLoop(status, now);
  }

  bool connected()
  {
    return lastStatus == WL_CONNECTED;
  }
}
