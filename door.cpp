// door.cpp - DoorTask: the safety-critical core of Fort Cluck.
//
// Requirement: if a hen is in the doorway while the door closes, the door
// must stop within 50 ms. Then it reopens and tries again later.
//
// How the pieces fit:
//   safety-edge ISR --notification (NB_EDGE)--> DoorTask   (wakes it at once)
//   jam timer       --notification (NB_JAM)---> DoorTask   (5 s close limit)
//   doorCommand()   --qDoorCmd + NB_CMD-------> DoorTask   (open/close/reset)
//   DoorTask        --qLog / alert queues-----> Logger, AlertTask (never blocks)
//
// Only DoorTask touches the servo, so the motor needs no mutex: every request
// arrives through the queue and is checked against the current state.
#include <Servo.h>
#include "coop.h"

// Notification bits. One 32-bit notification value is the door's "doorbell";
// each bit says who rang. Lighter than a semaphore, and the ISR-safe call
// wakes the task directly.
static const uint32_t NB_EDGE = 1UL << 0;   // safety edge hit (from the ISR)
static const uint32_t NB_JAM  = 1UL << 1;   // jam timer expired (from the timer daemon)
static const uint32_t NB_CMD  = 1UL << 2;   // a command is waiting in qDoorCmd
static const uint32_t NB_ALL  = 0xFFFFFFFFUL;

TaskHandle_t hDoor = NULL;

static Servo         sServo;
static TimerHandle_t sJamTimer = NULL;

// Written only by DoorTask; other tasks read them via doorState()/doorAngle()
// (single bytes, so reads are atomic on both CPUs).
static volatile uint8_t sState = DOOR_OPEN;
static volatile uint8_t sAngle = DOOR_ANGLE_OPEN;
static DoorStats        sStats;   // multi-byte: read under a critical section

// Shared with the ISR.
static volatile uint32_t sEdgeUs    = 0;     // micros() of the first edge since re-armed
static volatile bool     sEdgeArmed = true;  // ignore switch bounce after the first edge

// DoorTask-private.
static bool       sCloseWanted = false;  // someone asked for "closed" and we haven't got there
static uint8_t    sHenStops    = 0;      // hen stops in a row since the last good close
static TickType_t sPhaseStart  = 0;      // when CLOSING / STOPPED began, or when retry wait began
static TickType_t sLastStep    = 0;
static uint8_t    sClosedReads = 0;
static bool       sEdgeSuspect = false;  // an edge fired but the line already read released
static TickType_t sSuspectStart = 0;
static bool       sGlitchLogged = false; // one log line per close, not one per glitch

// ---------------------------------------------------------------------------
// Hardware helpers
// ---------------------------------------------------------------------------
static inline bool edgePressed()  { return digitalRead(PIN_SAFETY_EDGE) == LOW; }
static inline bool closedSwitch() { return digitalRead(PIN_DOOR_CLOSED) == LOW; }

// Attach the servo already at 'deg' so it never jumps to 90 degrees first.
static void servoAttachAt(uint8_t deg) {
#if defined(ARDUINO_ARCH_STM32)
  sServo.attach(PIN_SERVO, deg);      // STM32 core: attach() takes the starting position
#else
  sServo.write(deg);                  // AVR Servo keeps a value written before attach()
  sServo.attach(PIN_SERVO);
#endif
}

static void servoMove(uint8_t deg) {
  sAngle = deg;
  sServo.write(deg);
}

// One step toward 'target'. Returns true once the servo is commanded to it.
static bool stepToward(uint8_t target) {
  uint8_t a = sAngle;
  if (a < target)      a = (target - a > DOOR_STEP_DEG) ? a + DOOR_STEP_DEG : target;
  else if (a > target) a = (a - target > DOOR_STEP_DEG) ? a - DOOR_STEP_DEG : target;
  if (a != sAngle) servoMove(a);
  return a == target;
}

// ---------------------------------------------------------------------------
// Interrupt and timer callbacks: record, ring the doorbell, get out.
// ---------------------------------------------------------------------------
static void safetyEdgeIsr() {
  if (sEdgeArmed) {
    sEdgeUs = micros();
    sEdgeArmed = false;
  }
  digitalWrite(PIN_PROBE, HIGH);
  BaseType_t woken = pdFALSE;
  xTaskNotifyFromISR(hDoor, NB_EDGE, eSetBits, &woken);
  FC_YIELD_FROM_ISR(woken);   // DoorTask outranks everyone: switch to it now, not at the next tick
}

static void jamTimerCallback(TimerHandle_t) {
  xTaskNotify(hDoor, NB_JAM, eSetBits);
}

// ---------------------------------------------------------------------------
// State changes
// ---------------------------------------------------------------------------
static void setState(uint8_t s) {
  sState = s;
  if (s == DOOR_CLOSED) xEventGroupSetBits(egSystem, EV_DOOR_LOCKED);
  else                  xEventGroupClearBits(egSystem, EV_DOOR_LOCKED);
  digitalWrite(PIN_STATUS_LED, s == DOOR_CLOSED ? HIGH : LOW);
  logEvent(LOG_DOOR_STATE, s, sAngle);
}

static void henStop(bool fromInterrupt);

static void beginClose() {
  // A hen already standing under the door makes no new falling edge, so
  // check the level before moving at all.
  if (edgePressed() && !closedSwitch()) {
    henStop(false);
    return;
  }
  taskENTER_CRITICAL();
  sEdgeArmed = true;
  taskEXIT_CRITICAL();
  sEdgeSuspect = false;
  sGlitchLogged = false;
  sClosedReads = 0;
  sPhaseStart = xTaskGetTickCount();
  sLastStep = sPhaseStart - FC_MS(DOOR_STEP_MS);   // first step right away
  if (xTimerReset(sJamTimer, 0) != pdPASS) logEvent(LOG_TIMER_FAIL);
  setState(DOOR_CLOSING);
}

static void closeDone() {
  xTimerStop(sJamTimer, 0);
  sCloseWanted = false;
  sHenStops = 0;
  xEventGroupClearBits(egSystem, EV_DOOR_FAULT);
  taskENTER_CRITICAL();
  sStats.closes++;
  taskEXIT_CRITICAL();
  setState(DOOR_CLOSED);
}

// THE deadline path. Called the moment DoorTask sees the edge while closing.
// "Stopped" = no further steps are written; the servo finishes the step it
// already has (at most DOOR_STEP_DEG of travel) and holds there.
static void henStop(bool fromInterrupt) {
  uint32_t now = micros();
  uint32_t latency = 0xFFFFFFFFUL;           // unknown: found by the level check
  taskENTER_CRITICAL();
  if (fromInterrupt) latency = now - sEdgeUs;
  sStats.henStops++;
  sStats.lastStopUs = now;
  sStats.lastLatencyUs = latency;
  if (fromInterrupt && latency > sStats.maxLatencyUs) sStats.maxLatencyUs = latency;
  taskEXIT_CRITICAL();

  xTimerStop(sJamTimer, 0);                  // a hen is not a jam
  if (sHenStops < 255) sHenStops++;
  sPhaseStart = xTaskGetTickCount();
  setState(DOOR_STOPPED);
  logEvent(LOG_HEN_STOP, sHenStops, latency);
  alertPost(ALERT_HEN_STOP, false, sHenStops);
}

static void jam() {
  xTimerStop(sJamTimer, 0);
  sServo.detach();                           // motor off: no more pulses, no stall current
  sCloseWanted = false;
  xEventGroupSetBits(egSystem, EV_DOOR_FAULT);
  uint32_t ms = (uint32_t)ticksSince(sPhaseStart) * portTICK_PERIOD_MS;
  taskENTER_CRITICAL();
  sStats.jams++;
  taskEXIT_CRITICAL();
  setState(DOOR_JAMMED);
  logEvent(LOG_DOOR_JAM, 0, ms);
  alertPost(ALERT_DOOR_JAM, true, (uint16_t)ms);
}

// Open (also how a jam is cleared: moving up is away from any hen).
static void openDoor() {
  sCloseWanted = false;
  if (sState == DOOR_JAMMED) {
    servoAttachAt(sAngle);                   // motor back on where it stopped
    xEventGroupClearBits(egSystem, EV_DOOR_FAULT);
  }
  if (sState == DOOR_CLOSING) xTimerStop(sJamTimer, 0);
  if (sState != DOOR_OPEN && sState != DOOR_OPENING) {
    sLastStep = xTaskGetTickCount() - FC_MS(DOOR_STEP_MS);
    setState(DOOR_OPENING);
  }
}

static void handleCommand(const DoorCmd& c) {
  logEvent(LOG_DOOR_CMD, c.type, c.source);
  switch (c.type) {
    case CMD_CLOSE:
      if (sState == DOOR_JAMMED) {           // never drive a jammed door
        logEvent(LOG_DOOR_REFUSED, c.type);
        return;
      }
      sCloseWanted = true;
      sHenStops = 0;                         // a fresh request gets fresh retries
      xEventGroupClearBits(egSystem, EV_DOOR_FAULT);
      if (sState == DOOR_OPEN || sState == DOOR_OPENING) beginClose();
      // CLOSING/CLOSED: nothing to do. STOPPED: it reopens, then retries.
      return;

    case CMD_RESET:
      if (sState == DOOR_JAMMED) {
        openDoor();
      } else {                               // nothing latched: just forget old hen stops
        sHenStops = 0;
        xEventGroupClearBits(egSystem, EV_DOOR_FAULT);
      }
      return;

    case CMD_OPEN:
      openDoor();
      return;
  }
}

// Time-driven work: one motion step per DOOR_STEP_MS, plus the timed waits.
static void runStateMachine() {
  switch (sState) {
    case DOOR_CLOSING:
      // Limit switch first: once the door is down, the sill pressing the
      // safety edge is not a hen.
      if (closedSwitch()) {
        if (++sClosedReads >= DOOR_CLOSED_DEBOUNCE) { closeDone(); return; }
      } else {
        sClosedReads = 0;
      }
      // Backstop: the jam timer lives in the timer daemon. If that task were
      // ever starved, DoorTask still enforces the limit itself.
      if (ticksSince(sPhaseStart) >= FC_MS(DOOR_JAM_MS) + FC_MS(DOOR_JAM_BACKSTOP_MS)) {
        jam();
        return;
      }
      if (ticksSince(sLastStep) >= FC_MS(DOOR_STEP_MS)) {
        sLastStep = xTaskGetTickCount();
        stepToward(DOOR_ANGLE_CLOSED);   // at the bottom it keeps holding while the switch settles
      }
      return;

    case DOOR_STOPPED:
      if (ticksSince(sPhaseStart) < FC_MS(DOOR_REVERSE_PAUSE_MS)) return;
      if (sHenStops >= DOOR_MAX_HEN_STOPS) {      // give up, keep the door open, tell a human
        sCloseWanted = false;
        xEventGroupSetBits(egSystem, EV_DOOR_FAULT);
        logEvent(LOG_DOOR_GAVE_UP, sHenStops);
        alertPost(ALERT_DOOR_BLOCKED, true, sHenStops);
      }
      sLastStep = xTaskGetTickCount() - FC_MS(DOOR_STEP_MS);
      setState(DOOR_OPENING);
      return;

    case DOOR_OPENING:
      if (ticksSince(sLastStep) >= FC_MS(DOOR_STEP_MS)) {
        sLastStep = xTaskGetTickCount();
        if (stepToward(DOOR_ANGLE_OPEN)) {
          sPhaseStart = xTaskGetTickCount();     // retry countdown starts when fully open
          setState(DOOR_OPEN);
        }
      }
      return;

    case DOOR_OPEN:
      if (sCloseWanted && ticksSince(sPhaseStart) >= FC_MS(DOOR_RETRY_MS)) beginClose();
      return;

    default:   // CLOSED, JAMMED: hold (or stay off) until a command arrives
      return;
  }
}

// How long DoorTask may sleep before its next timed job. It must never be 0
// for long: a spinning top-priority task starves every other task.
static TickType_t remaining(TickType_t start, TickType_t period) {
  TickType_t since = ticksSince(start);
  return since >= period ? 0 : period - since;
}

static TickType_t nextWait() {
  switch (sState) {
    case DOOR_CLOSING: {
      TickType_t w = remaining(sLastStep, FC_MS(DOOR_STEP_MS));
      if (sEdgeSuspect) {
        TickType_t c = remaining(sSuspectStart, FC_MS(DOOR_EDGE_CONFIRM_MS));
        if (c < w) w = c;
      }
      return w;
    }
    case DOOR_OPENING: return remaining(sLastStep, FC_MS(DOOR_STEP_MS));
    case DOOR_STOPPED: return remaining(sPhaseStart, FC_MS(DOOR_REVERSE_PAUSE_MS));
    default:           return FC_MS(HEARTBEAT_MS);     // OPEN retry check, CLOSED, JAMMED
  }
}

// An edge that was released again before we could confirm it: noise.
static void edgeGlitch() {
  sEdgeSuspect = false;
  uint16_t n;
  taskENTER_CRITICAL();
  n = ++sStats.glitches;
  taskEXIT_CRITICAL();
  if (!sGlitchLogged) {
    sGlitchLogged = true;
    logEvent(LOG_EDGE_GLITCH, 0, n);
  }
}

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
static void doorTask(void*) {
  // The timer daemon was created by vTaskStartScheduler(); give it a priority
  // just under ours so the jam timer is never stuck behind a busy task.
  vTaskPrioritySet(xTimerGetTimerDaemonTaskHandle(), PRIO_TIMERS);

  // Attach the interrupt only now that the scheduler runs: an ISR that asks
  // for a context switch before the scheduler starts corrupts the AVR port.
  attachInterrupt(digitalPinToInterrupt(PIN_SAFETY_EDGE), safetyEdgeIsr, FALLING);

  for (;;) {
    // Sleep until the next timed job, unless the doorbell rings first.
    uint32_t bits = 0;
    xTaskNotifyWait(0, NB_ALL, &bits, nextWait());

    // 1) Safety first. An edge stops the door if the edge still reads pressed
    //    when we look (microseconds after the interrupt). If it already reads
    //    released, it was contact bounce or electrical noise - a servo motor
    //    makes sub-microsecond spikes, a hen can't press that briefly - so look
    //    again after DOOR_EDGE_CONFIRM_MS and ignore it if still released.
    //    The level check also catches a press the interrupt never saw.
    if (bits & NB_EDGE) digitalWrite(PIN_PROBE, LOW);
    if (sState == DOOR_CLOSING && !closedSwitch()) {
      if (edgePressed()) {
        henStop((bits & NB_EDGE) != 0 || sEdgeSuspect);   // latency counts from the first edge
      } else if (sEdgeSuspect) {
        if (ticksSince(sSuspectStart) >= FC_MS(DOOR_EDGE_CONFIRM_MS)) edgeGlitch();
      } else if (bits & NB_EDGE) {
        sEdgeSuspect = true;
        sSuspectStart = xTaskGetTickCount();
      }
    }
    if (sState != DOOR_CLOSING) sEdgeSuspect = false;
    if (!sEdgeSuspect) {                     // keep the first edge's time while confirming
      taskENTER_CRITICAL();
      sEdgeArmed = true;
      taskEXIT_CRITICAL();
    }

    // 2) Jam timer. Check the elapsed time too, so a stale bit can't fake a jam.
    if ((bits & NB_JAM) && sState == DOOR_CLOSING &&
        ticksSince(sPhaseStart) + 1 >= FC_MS(DOOR_JAM_MS)) {
      jam();
    }

    // 3) Commands
    if (bits & NB_CMD) {
      DoorCmd c;
      while (xQueueReceive(qDoorCmd, &c, 0) == pdTRUE) handleCommand(c);
    }

    // 4) Motion and timed waits
    runStateMachine();
    heartbeat(HB_DOOR);
  }
}

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
bool doorStart() {
  pinMode(PIN_SAFETY_EDGE, INPUT_PULLUP);
  pinMode(PIN_DOOR_CLOSED, INPUT_PULLUP);
  pinMode(PIN_STATUS_LED, OUTPUT);
  pinMode(PIN_PROBE, OUTPUT);
  digitalWrite(PIN_PROBE, LOW);
  digitalWrite(PIN_TEST_HEN, LOW);
  pinMode(PIN_TEST_HEN, INPUT);           // released = high impedance (see door_test.cpp)

  // Safe boot (also after a watchdog reset): if the closed switch says the
  // door is down, hold it there. Otherwise we can't know where it is, so send
  // it UP: the only direction that can't pinch a hen. ScheduleTask decides
  // what happens next.
  bool closed = closedSwitch();
  sAngle = closed ? DOOR_ANGLE_CLOSED : DOOR_ANGLE_OPEN;
  servoAttachAt(sAngle);
  setState(closed ? DOOR_CLOSED : DOOR_OPEN);
  logEvent(LOG_DOOR_BOOT, sState);

  // Jam timeout: a one-shot software timer, restarted at every close.
  sJamTimer = xTimerCreate("jam", FC_MS(DOOR_JAM_MS), pdFALSE, NULL, jamTimerCallback);
  if (sJamTimer == NULL) return false;

  return startTask(doorTask, "Door", STACK_DOOR, PRIO_DOOR, NULL, &hDoor, HB_DOOR);
}

bool doorCommand(DoorCmdType type, CmdSource src) {
  DoorCmd c;
  c.type = type;
  c.source = src;
  if (xQueueSend(qDoorCmd, &c, 0) != pdTRUE) return false;   // the queue carries the data,
  xTaskNotify(hDoor, NB_CMD, eSetBits);                        // the notification rings the bell
  return true;
}

DoorState doorState() { return (DoorState)sState; }
uint8_t   doorAngle() { return sAngle; }

void doorGetStats(DoorStats& out) {
  taskENTER_CRITICAL();
  out = sStats;
  taskEXIT_CRITICAL();
}
