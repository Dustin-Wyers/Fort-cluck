// comms.cpp - CommsTask: the serial links.
//
//   Serial (USB)        one-key commands typed in the Serial Monitor
//   UART4 (Nucleo only) the ESP32 gateway: alerts out, ACKs back (gw_proto.h)
//
// LOW priority on purpose: a slow or dead gateway can delay alerts, but never
// the door. Alerts wait in the outbox (store-and-forward) until the ESP32
// confirms each one, so unplugging the ESP32 loses nothing and, thanks to the
// sequence numbers, plugging it back in doubles nothing.
#include "coop.h"
#if FC_FULL_SYSTEM
#include "gw_proto.h"
#endif

TaskHandle_t hComms = NULL;

// ---------------------------------------------------------------------------
// Gateway link (Nucleo)
// ---------------------------------------------------------------------------
#if FC_FULL_SYSTEM
static HardwareSerial sLink(GW_RX_PIN, GW_TX_PIN);   // UART4 on CN7
static gw::Sender     sGw;
static char           sRx[gw::kLineMax];
static uint8_t        sRxLen = 0;
static bool           sWaitLogged = false;

static void gatewayBegin() {
  sLink.begin(GW_BAUD);
  sGw.begin(GW_ACK_TIMEOUT_MS, GW_HELLO_MS);
}

static void gatewayPoll() {
  GwMsg m;
  while (xQueueReceive(qGateway, &m, 0) == pdTRUE) {          // new alerts into the outbox
    if (!sGw.submit(m.urgent != 0, m.text)) logEvent(LOG_GW_DROPPED, 0, sGw.dropped);
  }
  while (sLink.available() > 0) {                              // replies from the ESP32
    char c = (char)sLink.read();
    if (c == '\n') {
      sRx[sRxLen] = 0;
      char r = sGw.onLine(sRx);
      if (r == 'K') logEvent(LOG_GW_DELIVERED, 0, sGw.lastAcked);
      if (r == 'S') logEvent(LOG_GW_SYNC, sGw.pending());
      sRxLen = 0;
    } else if (c != '\r') {
      if (sRxLen < sizeof(sRx) - 1) sRx[sRxLen++] = c;
      else sRxLen = 0;                                         // garbage: start over
    }
  }
  char out[gw::kLineMax];
  if (sGw.poll(millis(), out, sizeof(out))) {                  // send / resend / hello
    sLink.print(out);
    sLink.print('\n');
  }
  if (sGw.waiting() && !sWaitLogged) {                         // say it once per outage
    sWaitLogged = true;
    logEvent(LOG_GW_WAITING, sGw.pending(), sGw.headSeq());
  }
  if (!sGw.waiting()) sWaitLogged = false;
}

void gatewayGetStatus(GatewayStatus& s) {
  taskENTER_CRITICAL();
  s.synced = sGw.synced();
  s.waiting = sGw.pending();
  s.delivered = sGw.delivered;
  s.resends = sGw.resends;
  s.dropped = sGw.dropped;
  s.badLines = sGw.badLines;
  taskEXIT_CRITICAL();
}
#endif

// ---------------------------------------------------------------------------
// Serial Monitor commands
// ---------------------------------------------------------------------------
static void fakeHen() {
  // Pull the safety-edge line low through D7 for 150 ms (needs D7 -> 1k -> D2).
  pinMode(PIN_TEST_HEN, OUTPUT);
  digitalWrite(PIN_TEST_HEN, LOW);
  vTaskDelay(FC_MS(150));
  pinMode(PIN_TEST_HEN, INPUT);
}

static void handleKey(char k) {
  switch (k) {
    case 'o': doorCommand(CMD_OPEN,  SRC_CLI); break;
    case 'c': doorCommand(CMD_CLOSE, SRC_CLI); break;
    case 'r': doorCommand(CMD_RESET, SRC_CLI); break;
    case 'e': fakeHen(); break;
    case 'a': alertPost(ALERT_TEST, true, 0); break;   // buzzer + phone + Alexa
#if FC_FULL_SYSTEM
    case 'f': gFreezeRequest = true; break;            // break it: ClimateTask hangs, watchdog restarts
#endif
    case 't':
      // Raise ourselves to the high band for the test: while it hogs the CPU
      // only DoorTask, the timer daemon and interrupts can run. That is the
      // worst case the door must survive. Drop back afterwards.
      vTaskPrioritySet(NULL, PRIO_HIGH);
      runStopTest(50);
      vTaskPrioritySet(NULL, PRIO_LOW);
      break;
    case 's': logEvent(LOG_STATUS); break;
    case 'h': case '?': logEvent(LOG_HELP); break;
    default: break;   // ignore newlines and anything else
  }
}

static void commsTask(void*) {
#if FC_FULL_SYSTEM
  gatewayBegin();
#endif
  for (;;) {
    while (Serial.available() > 0) handleKey((char)Serial.read());
#if FC_FULL_SYSTEM
    gatewayPoll();
#endif
    heartbeat(HB_COMMS);
    vTaskDelay(FC_MS(50));
  }
}

bool commsStart() {
  return startTask(commsTask, "Comms", STACK_COMMS, PRIO_LOW, NULL, &hComms, HB_COMMS);
}
