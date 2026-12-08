// logger.cpp - LoggerTask: the only task that prints text to Serial.
//
// Lowest priority on purpose: printing is slow and nothing depends on it.
// Tasks hand it small binary events through qLog (never blocking), so a full
// Serial buffer can stall the logger but never the door. Later (Dec 5-6) it
// also prints the crash report saved before a watchdog reset.
#include "coop.h"

TaskHandle_t hLogger = NULL;

// These print instead of returning a string: a switch that returns pointers
// becomes a lookup table in RAM on the AVR, and the Uno has none to spare.
static void printState(uint8_t s) {
  switch (s) {
    case DOOR_OPEN:    Serial.print(F("OPEN")); break;
    case DOOR_CLOSING: Serial.print(F("CLOSING")); break;
    case DOOR_CLOSED:  Serial.print(F("CLOSED (locked)")); break;
    case DOOR_STOPPED: Serial.print(F("STOPPED (hen)")); break;
    case DOOR_OPENING: Serial.print(F("OPENING")); break;
    case DOOR_JAMMED:  Serial.print(F("JAMMED (motor off)")); break;
    default:           Serial.print('?'); break;
  }
}

static void printCmd(uint8_t c) {
  switch (c) {
    case CMD_OPEN:  Serial.print(F("OPEN")); break;
    case CMD_CLOSE: Serial.print(F("CLOSE")); break;
    case CMD_RESET: Serial.print(F("RESET")); break;
    default:        Serial.print('?'); break;
  }
}

static void printSource(uint8_t s) {
  switch (s) {
    case SRC_CLI:      Serial.print(F("serial")); break;
    case SRC_BUTTON:   Serial.print(F("button")); break;
    case SRC_SCHEDULE: Serial.print(F("schedule")); break;
    case SRC_POWER:    Serial.print(F("power")); break;
    case SRC_TEST:     Serial.print(F("test")); break;
    default:           Serial.print('?'); break;
  }
}

static void printAlert(uint8_t a) {
  switch (a) {
    case ALERT_DOOR_JAM:     Serial.print(F("door jammed - motor off")); break;
    case ALERT_DOOR_BLOCKED: Serial.print(F("door blocked by a hen, left open")); break;
    case ALERT_HEN_STOP:     Serial.print(F("hen stop")); break;
    case ALERT_TEST:         Serial.print(F("test alert")); break;
    case ALERT_WATCHDOG:     Serial.print(F("restarted by the watchdog")); break;
    default:                 Serial.print('?'); break;
  }
}

static void printTime(TickType_t t) {
  uint32_t ms = (uint32_t)t * portTICK_PERIOD_MS;
  Serial.print('[');
  Serial.print(ms / 1000);
  Serial.print('.');
  uint16_t frac = ms % 1000;
  if (frac < 100) Serial.print('0');
  if (frac < 10)  Serial.print('0');
  Serial.print(frac);
  Serial.print(F("] "));
}

static void printUs(uint32_t us) {
  Serial.print(us);
  Serial.print(F(" us"));
}

#if FC_FULL_SYSTEM
// "Climate" or "Climate, Light" from heartbeat bits.
static void printTaskNames(uint32_t bits) {
  bool first = true;
  for (uint8_t b = 0; b < 16; b++) {
    if (!(bits & (1UL << b))) continue;
    if (!first) Serial.print(F(", "));
    Serial.print(heartbeatName(b));
    first = false;
  }
  if (first) Serial.print(F("a task"));
}
#endif

static void printStatus() {
  DoorStats s;
  doorGetStats(s);
  Serial.println(F("---- status ----"));
  Serial.print(F("door      : ")); printState(doorState());
  Serial.print(F(", servo "));     Serial.print(doorAngle()); Serial.println(F(" deg"));
  Serial.print(F("events    : ")); Serial.print((uint32_t)xEventGroupGetBits(egSystem), BIN);
  Serial.println(F(" (bit5 locked, bit6 fault)"));
  Serial.print(F("closes "));      Serial.print(s.closes);
  Serial.print(F(", hen stops ")); Serial.print(s.henStops);
  Serial.print(F(", jams "));      Serial.print(s.jams);
  Serial.print(F(", edge glitches ignored ")); Serial.println(s.glitches);
  Serial.print(F("stop time : last ")); printUs(s.lastLatencyUs);
  Serial.print(F(", worst "));     printUs(s.maxLatencyUs);
  Serial.println(F(" (deadline 50000 us)"));
  Serial.print(F("free heap : ")); Serial.print((uint32_t)freeHeapBytes()); Serial.println(F(" bytes"));
#if FC_FULL_SYSTEM
  GatewayStatus g;
  gatewayGetStatus(g);
  Serial.print(F("gateway   : ")); Serial.print(g.synced ? F("synced") : F("not synced (ESP32 not heard yet)"));
  Serial.print(F(", ")); Serial.print(g.waiting); Serial.print(F(" waiting, "));
  Serial.print(g.delivered); Serial.print(F(" delivered, "));
  Serial.print(g.resends); Serial.print(F(" resends, "));
  Serial.print(g.dropped); Serial.print(F(" dropped, "));
  Serial.print(g.badLines); Serial.println(F(" bad lines"));
#endif
#if FC_FULL_SYSTEM
  Serial.print(F("watchdog  : on, ")); Serial.print(WDT_TIMEOUT_MS);
  Serial.print(F(" ms; health window ")); Serial.print(HEALTH_WINDOW_MS); Serial.println(F(" ms"));
#endif
  Serial.print(F("dropped   : ")); Serial.print(gLogDrops); Serial.print(F(" log, "));
  Serial.print(gAlertDrops);       Serial.println(F(" alert"));
#if defined(ARDUINO_ARCH_AVR)
  Serial.println(F("stack left (bytes):"));
#else
  Serial.println(F("stack left (words):"));
#endif
  for (uint8_t i = 0; i < taskCount(); i++) {
    TaskHandle_t h = taskAt(i);
    Serial.print(F("  "));
    Serial.print(pcTaskGetName(h));
    Serial.print(F(": "));
    Serial.println((uint32_t)uxTaskGetStackHighWaterMark(h));
  }
  Serial.print(F("  timers: "));
  Serial.println((uint32_t)uxTaskGetStackHighWaterMark(xTimerGetTimerDaemonTaskHandle()));
}

static void printHelp() {
  Serial.println(F("commands: o=open  c=close  r=reset jam  e=fake hen (needs D7-1k-D2)"));
  Serial.println(F("          a=test alert  t=50-trial stop test  s=status  h=help"));
#if FC_FULL_SYSTEM
  Serial.println(F("          f=freeze a task (the watchdog restarts the board)"));
#endif
}

static void printTestDone() {
  const TestResult& r = gTestResult;
  Serial.print(F("STOP TEST: ")); Serial.print(r.ok);
  Serial.print('/');              Serial.print(r.trials);
  Serial.print(F(" stopped within 50 ms, ")); Serial.print(r.missed);
  Serial.println(F(" missed"));
  uint8_t measured = r.trials - r.missed;
  if (measured > 0) {
    Serial.print(F("  min "));  printUs(r.minUs);
    Serial.print(F(", avg "));  printUs(r.sumUs / measured);
    Serial.print(F(", max "));  printUs(r.maxUs);
    Serial.println();
  }
  bool pass = r.trials > 0 && r.ok == r.trials;
  Serial.println(pass ? F("  RESULT: PASS") : F("  RESULT: FAIL"));
}

static void printEvent(const LogMsg& m) {
  if (m.code == LOG_STATUS)    { printStatus(); return; }
  if (m.code == LOG_HELP)      { printHelp(); return; }
  if (m.code == LOG_TEST_DONE) { printTestDone(); return; }

  printTime(m.t);
  switch (m.code) {
    case LOG_DOOR_BOOT:
      Serial.print(F("boot: door ")); printState(m.arg);
      Serial.println(m.arg == DOOR_CLOSED ? F(" (closed switch on)")
                                          : F(" (closed switch off: drove door up)"));
      break;
    case LOG_DOOR_STATE:
      Serial.print(F("door: ")); printState(m.arg);
      Serial.print(F("  servo ")); Serial.println(m.value);
      break;
    case LOG_DOOR_CMD:
      Serial.print(F("door cmd: ")); printCmd(m.arg);
      Serial.print(F(" from ")); printSource((uint8_t)m.value); Serial.println();
      break;
    case LOG_DOOR_REFUSED:
      Serial.print(F("door cmd REFUSED: ")); printCmd(m.arg);
      Serial.println(F(" (door jammed: send o or r first)"));
      break;
    case LOG_HEN_STOP:
      Serial.print(F("door: HEN STOP #")); Serial.print(m.arg);
      if (m.value == 0xFFFFFFFFUL) {
        Serial.println(F(" (edge already pressed)"));
      } else {
        Serial.print(F(", edge -> stopped in ")); printUs(m.value);
        Serial.println(m.value < DOOR_STOP_DEADLINE_US ? F("  OK") : F("  DEADLINE MISSED"));
      }
      break;
    case LOG_DOOR_JAM:
      Serial.print(F("door: JAM - no closed switch after ")); Serial.print(m.value);
      Serial.println(F(" ms, motor off"));
      break;
    case LOG_DOOR_GAVE_UP:
      Serial.print(F("door: ")); Serial.print(m.arg);
      Serial.println(F(" hen stops in a row, giving up (door stays open)"));
      break;
    case LOG_GW_DELIVERED:
      Serial.print(F("gateway: alert #")); Serial.print(m.value);
      Serial.println(F(" delivered (ESP32 confirmed)"));
      break;
    case LOG_GW_WAITING:
      Serial.print(F("gateway: no reply from the ESP32 for alert #")); Serial.print(m.value);
      Serial.print(F(", ")); Serial.print(m.arg);
      Serial.println(F(" alert(s) held in the outbox, still retrying"));
      break;
    case LOG_GW_SYNC:
      Serial.print(F("gateway: ESP32 connected, "));  Serial.print(m.arg);
      Serial.println(F(" alert(s) waiting to send"));
      break;
    case LOG_GW_DROPPED:
      Serial.print(F("gateway: outbox full, oldest routine alert dropped (total "));
      Serial.print(m.value); Serial.println(')');
      break;
    case LOG_EDGE_GLITCH:
      Serial.print(F("door: safety-edge pulse ignored (released again within "));
      Serial.print(DOOR_EDGE_CONFIRM_MS);
      Serial.print(F(" ms: noise, not a hen). Total so far: "));
      Serial.println(m.value);
      break;
    case LOG_TIMER_FAIL:
      Serial.println(F("door: jam timer queue full (DoorTask backstop still active)"));
      break;
    case LOG_ALERT:
      Serial.print((m.arg & 0x80) ? F("ALERT (urgent): ") : F("alert: "));
      printAlert(m.arg & 0x7F);
      Serial.print(F(" [")); Serial.print(m.value); Serial.println(']');
      break;
    case LOG_HEALTH:
#if FC_FULL_SYSTEM
      Serial.print(F("health: "));
      printTaskNames(m.value);
      Serial.println(F(" stopped responding. No more watchdog reloads: restart in a few seconds"));
#else
      Serial.print(F("health: no heartbeat this window, bits 0b"));
      Serial.println(m.value, BIN);
#endif
      break;
#if FC_FULL_SYSTEM
    case LOG_WATCHDOG:
      if (m.arg == 0) {
        Serial.print(F("watchdog: on. A task silent for a whole health window restarts the board ("));
        Serial.print(m.value); Serial.println(F(" ms). f = test it"));
      } else if (m.arg == 1) {
        Serial.print(F("watchdog: RESTARTED THE BOARD after "));
        printTaskNames(m.value & 0xFFFF);
        Serial.print(F(" froze, after ")); Serial.print(m.value >> 16);
        Serial.println(F(" s of running. The door started up in its safe position"));
      } else {
        Serial.println(F("watchdog: RESTARTED THE BOARD (cause not recorded)"));
      }
      break;
    case LOG_FREEZE:
      Serial.println(F("test: Climate task frozen (waits forever for a sensor that never answers)"));
      break;
#endif
    case LOG_TEST_START:
      Serial.print(F("stop test: ")); Serial.print(m.value);
      Serial.println(F(" trials, CPU hogged at high priority while the door moves"));
      break;
    case LOG_TEST_TRIAL:
      Serial.print(F("  trial ")); Serial.print(m.arg); Serial.print(F(": "));
      if (m.value == 0xFFFFFFFFUL) { Serial.println(F("NO STOP within 200 ms")); break; }
      printUs(m.value);
      Serial.println(m.value < DOOR_STOP_DEADLINE_US ? F("  ok") : F("  LATE"));
      break;
    case LOG_TEST_ABORT:
      Serial.print(F("stop test aborted at trial ")); Serial.print(m.arg);
      Serial.println(F(": door did not reach the expected state (jammed? closed switch held?)"));
      break;
    default:
      Serial.print(F("log code ")); Serial.println(m.code);
      break;
  }
}

static void loggerTask(void*) {
  serialLock();
  Serial.println();
  Serial.print(F("Fort Cluck on "));
  Serial.print(F(FC_BOARD_NAME));
  Serial.print(F(", FreeRTOS tick "));
  Serial.print((uint32_t)portTICK_PERIOD_MS);
  Serial.println(F(" ms"));
  printHelp();
  serialUnlock();

  for (;;) {
    LogMsg m;
    if (xQueueReceive(qLog, &m, portMAX_DELAY) == pdTRUE) {
      serialLock();   // Nucleo: CommsTask frames share this UART (Dec 7)
      printEvent(m);
      serialUnlock();
    }
  }
}

bool loggerStart() {
  // No heartbeat bit: the lowest-priority task is the first to be starved
  // under load, and that is acceptable. Its starvation must not reset the board.
  return startTask(loggerTask, "Logger", STACK_LOGGER, PRIO_LOGGER, NULL, &hLogger, 0);
}
