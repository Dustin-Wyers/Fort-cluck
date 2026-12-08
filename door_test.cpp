// door_test.cpp - Test T1: "doorway stop < 50 ms, 50 tries, all tasks busy".
//
// Wiring: D7 -> 1 kOhm -> D2. D7 is normally high-impedance (the safety-edge
// button and pull-up work as usual). To fake a hen the test drives D7 LOW,
// which pulls D2 LOW exactly like the button.
//
// Run by CommsTask ('t'), which raises itself to the high band for the test.
// Each trial: open fully, start closing, then HOG the CPU (busy loop, never
// blocking) for a varying time while the door moves. At a different point
// each trial the "hen" steps in. The stop time is measured from the instant
// D7 goes low to the instant DoorTask stops the door, so it includes
// interrupt latency, the context switch and anything else in the way.
//
// While the test runs gStress is set, and on the Nucleo every stub task burns
// half its period too. Pass = every trial under 50 ms.
#include "coop.h"

TestResult gTestResult;

// The test may block on the log queue (it is not the door). Door lines can
// still be dropped under load; the test result lines are not.
static const TickType_t MUST_LOG = FC_MS(2000);

static bool waitForDoor(DoorState want, TickType_t timeout) {
  TickType_t start = xTaskGetTickCount();
  while (doorState() != want) {
    if (ticksSince(start) >= timeout) return false;
    heartbeat(HB_COMMS);              // the test runs inside CommsTask
    vTaskDelay(FC_MS(20));
  }
  return true;
}

void runStopTest(uint8_t trials) {
  TestResult r;
  r.trials = 0; r.ok = 0; r.missed = 0;
  r.minUs = 0xFFFFFFFFUL; r.maxUs = 0; r.sumUs = 0;
  logEvent(LOG_TEST_START, 0, trials, MUST_LOG);
  gStress = true;

  for (uint8_t i = 1; i <= trials; i++) {
    doorCommand(CMD_OPEN, SRC_TEST);                 // also cancels the auto-retry
    if (!waitForDoor(DOOR_OPEN, FC_MS(5000))) { logEvent(LOG_TEST_ABORT, i, 0, MUST_LOG); break; }
    doorCommand(CMD_CLOSE, SRC_TEST);
    if (!waitForDoor(DOOR_CLOSING, FC_MS(500))) { logEvent(LOG_TEST_ABORT, i, 0, MUST_LOG); break; }

    // Hog the CPU while the door is moving: 100..499 ms, a different point each trial.
    burnCpuUs(100000UL + (uint32_t)((i * 53U) % 400U) * 1000UL);
    if (doorState() != DOOR_CLOSING) { logEvent(LOG_TEST_ABORT, i, 0, MUST_LOG); break; }

    DoorStats before, now;
    doorGetStats(before);
    uint32_t t0 = micros();
    pinMode(PIN_TEST_HEN, OUTPUT);                   // the hen steps in
    digitalWrite(PIN_TEST_HEN, LOW);

    // Keep hogging (no blocking) until DoorTask reports the stop, max 200 ms.
    bool stopped = false;
    uint32_t us = 0xFFFFFFFFUL;
    while ((uint32_t)(micros() - t0) < 200000UL) {
      doorGetStats(now);
      if (now.henStops != before.henStops) {
        stopped = true;
        us = now.lastStopUs - t0;
        break;
      }
    }
    pinMode(PIN_TEST_HEN, INPUT);                    // the hen steps out

    r.trials++;
    if (!stopped) {
      r.missed++;
    } else {
      if (us < DOOR_STOP_DEADLINE_US) r.ok++;
      if (us < r.minUs) r.minUs = us;
      if (us > r.maxUs) r.maxUs = us;
      r.sumUs += us;
    }
    logEvent(LOG_TEST_TRIAL, i, us, MUST_LOG);   // after the measurement, so blocking is fine
  }

  gStress = false;
  doorCommand(CMD_OPEN, SRC_TEST);                   // leave the door open, no retry pending
  taskENTER_CRITICAL();
  gTestResult = r;
  taskEXIT_CRITICAL();
  logEvent(LOG_TEST_DONE, 0, 0, MUST_LOG);
}
