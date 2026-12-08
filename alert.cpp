// alert.cpp - AlertTask: turns alerts into a buzzer pattern, a log line and
// (on the Nucleo) a message for the ESP32 gateway: phone via ntfy, and Alexa
// via Voice Monkey for urgent ones.
//
// Urgent alerts are always taken before routine ("digest") ones. Routine
// alerts such as hen stops are counted and sent as ONE summary every
// DIGEST_PERIOD_MS, so a busy evening doesn't flood the phone.
#include "coop.h"

TaskHandle_t hAlert = NULL;

static void beep(uint8_t times) {
  for (uint8_t i = 0; i < times; i++) {
    digitalWrite(PIN_BUZZER, HIGH);
    vTaskDelay(FC_MS(120));
    digitalWrite(PIN_BUZZER, LOW);
    vTaskDelay(FC_MS(120));
  }
}

#if FC_FULL_SYSTEM
// Text the phone shows and Alexa reads out. No commas: the link format uses
// them as separators, so they would arrive as spaces.
static const char* alertText(uint8_t code) {
  switch (code) {
    case ALERT_DOOR_JAM:     return "Coop door jammed. Motor is off. Please check the door.";
    case ALERT_DOOR_BLOCKED: return "Coop door blocked three times. It was left open.";
    case ALERT_HEN_STOP:     return "A hen stopped the coop door.";
    case ALERT_TEST:         return "Fort Cluck test alert.";
    case ALERT_WATCHDOG:     return "Fort Cluck restarted after a freeze.";
    default:                 return "Fort Cluck alert.";
  }
}

static void toGateway(bool urgent, const char* text) {
  GwMsg m;
  m.urgent = urgent ? 1 : 0;
  strncpy(m.text, text, sizeof(m.text) - 1);
  m.text[sizeof(m.text) - 1] = 0;
  if (xQueueSend(qGateway, &m, 0) != pdTRUE) {
    taskENTER_CRITICAL();
    gAlertDrops++;
    taskEXIT_CRITICAL();
  }
}

static uint16_t   sDigestCount[ALERT_COUNT];
static TickType_t sDigestStart = 0;

static void digestAdd(uint8_t code) {
  if (gStress || code >= ALERT_COUNT) return;   // the stop test makes 50 hen stops: not news
  if (sDigestCount[code] == 0 && sDigestStart == 0) sDigestStart = xTaskGetTickCount();
  sDigestCount[code]++;
}

static void digestFlushIfDue() {
  uint16_t henStops = sDigestCount[ALERT_HEN_STOP];
  if (henStops == 0 || ticksSince(sDigestStart) < FC_MS(DIGEST_PERIOD_MS)) return;
  char text[sizeof(GwMsg::text)];
  snprintf(text, sizeof(text), "Fort Cluck: %u hen stop%s at the door.",
           (unsigned)henStops, henStops == 1 ? "" : "s");
  toGateway(false, text);
  for (uint8_t i = 0; i < ALERT_COUNT; i++) sDigestCount[i] = 0;
  sDigestStart = 0;
}
#endif

static void alertTask(void*) {
  for (;;) {
    Alert a;
    if (xQueueReceive(qAlertUrgent, &a, FC_MS(HEARTBEAT_MS)) == pdTRUE) {
      logEvent(LOG_ALERT, a.code | 0x80, a.value);
#if FC_FULL_SYSTEM
      if (a.code == ALERT_WATCHDOG && a.value != 0) {
        uint8_t bit = 0;
        while (!(a.value & (1u << bit))) bit++;          // name the first task that froze
        char text[sizeof(GwMsg::text)];
        snprintf(text, sizeof(text), "Fort Cluck restarted after the %s task%s froze.",
                 heartbeatName(bit), (a.value & ~(1u << bit)) ? " and others" : "");
        toGateway(true, text);
      } else {
        toGateway(true, alertText(a.code));   // send first, then beep (beeping takes ~0.7 s)
      }
#endif
      beep(3);
    } else if (qAlertDigest && xQueueReceive(qAlertDigest, &a, 0) == pdTRUE) {
      logEvent(LOG_ALERT, a.code, a.value);
#if FC_FULL_SYSTEM
      digestAdd(a.code);
#endif
    }
#if FC_FULL_SYSTEM
    digestFlushIfDue();
#endif
    heartbeat(HB_ALERT);
  }
}

bool alertStart() {
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
  return startTask(alertTask, "Alert", STACK_ALERT, PRIO_MED, NULL, &hAlert, HB_ALERT);
}
