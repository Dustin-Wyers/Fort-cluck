// Fort Cluck - smart, low-power chicken coop controller (CDA 3631 final project)
//
// This sketch: the FreeRTOS skeleton + DoorTask. It builds unchanged for
//   * Arduino Uno R3     (bring-up: Door, Alert, Comms, Logger tasks)
//   * Nucleo-L476RG      (target: all twelve tasks; Health + 7 placeholder stubs for now)
//
// Files
//   rtos_port.h      FreeRTOS include + helpers that differ between the boards
//   coop_config.h    pins, door tuning, priorities, stack sizes
//   coop.h / .cpp    message types, queues, event groups, mutexes, helpers
//   door.cpp         DoorTask, safety-edge interrupt, jam timer
//   logger.cpp       LoggerTask (the only task that prints)
//   comms.cpp        CommsTask (serial commands + ESP32 alert gateway)
//   alert.cpp        AlertTask (buzzer now, phone/Alexa later)
//   door_test.cpp    automatic 50-trial safety-stop test (run from CommsTask)
//   system_stubs.cpp Nucleo: HealthTask + placeholders for the other tasks
//
// Serial Monitor: 115200 baud. Type h for the command list.
#include "coop.h"

// Boot trace: setup() prints each step straight to Serial (no tasks run yet)
// and waits for each line to finish sending, so if the board ever stops at
// start-up, the last line says where.
static void bootStep(const __FlashStringHelper* what, bool ok) {
  Serial.print(F("boot: "));
  Serial.print(what);
  Serial.println(ok ? F(" ok") : F(" FAILED (out of RAM?)"));
  Serial.flush();
  if (!ok) {
    for (;;) {}
  }
}

void setup() {
  // LED on = setup() reached. doorStart() turns it off again (door open).
  pinMode(PIN_STATUS_LED, OUTPUT);
  digitalWrite(PIN_STATUS_LED, HIGH);

  Serial.begin(115200);
  // Let the Serial Monitor reconnect after an upload, so no reset is needed.
  // Not delay(): the Uno's FreeRTOS library turns delay() into vTaskDelay(),
  // which crashes before the scheduler is running.
  uint32_t t0 = millis();
  while (millis() - t0 < 1500) {}
  Serial.println(F("\nboot: Fort Cluck starting, built " __DATE__ " " __TIME__));
  Serial.flush();

  bootStep(F("queues, event groups, mutexes"), coopCreateObjects());  // tasks use them at once
  bootStep(F("door (servo, pins, jam timer)"), doorStart());          // safe door position first
  bootStep(F("alert task"), alertStart());
  bootStep(F("comms task"), commsStart());
  bootStep(F("logger task"), loggerStart());
#if FC_FULL_SYSTEM
  bootStep(F("health + placeholder tasks"), systemStubsStart());
#endif

  Serial.println(F("boot: starting scheduler (the Logger prints the banner next)"));
  Serial.flush();
  vTaskStartScheduler();   // only returns if there is no RAM for the idle/timer tasks
  Serial.println(F("boot: scheduler did not start (out of RAM for idle/timer task)"));
  for (;;) {}
}

void loop() {
  // Both FreeRTOS libraries call loop() from the idle task, so it must never
  // block. Fort Cluck does nothing here.
}
