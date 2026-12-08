// coop.cpp - creates the shared RTOS objects and the small helpers around them.
#include "coop.h"

QueueHandle_t      qDoorCmd     = NULL;
QueueHandle_t      qLog         = NULL;
QueueHandle_t      qAlertUrgent = NULL;
QueueHandle_t      qAlertDigest = NULL;
QueueHandle_t      qGateway     = NULL;
EventGroupHandle_t egSystem     = NULL;
EventGroupHandle_t egHeartbeat  = NULL;
SemaphoreHandle_t  mtxSerial    = NULL;
SemaphoreHandle_t  mtxLcd       = NULL;
SemaphoreHandle_t  semWakeLocks = NULL;

EventBits_t        gHeartbeatExpected = 0;
#if FC_FULL_SYSTEM
volatile bool      gFreezeRequest = false;

const char* heartbeatName(uint8_t bit) {
  static const char* const kNames[] = { "Door", "Alert", "Comms", "Power", "Schedule",
                                        "Climate", "Light", "Level", "Ui", "Display" };
  return bit < sizeof(kNames) / sizeof(kNames[0]) ? kNames[bit] : "?";
}
#endif
volatile bool      gStress = false;
volatile uint16_t  gLogDrops = 0;
volatile uint16_t  gAlertDrops = 0;

bool coopCreateObjects() {
  // Door commands: a queue, because commands carry data (what + who asked) and
  // several tasks send them (CLI, buttons, ScheduleTask, PowerTask). Only
  // DoorTask receives, so only DoorTask ever moves the motor.
  qDoorCmd = xQueueCreate(4, sizeof(DoorCmd));

  // Log events: a queue so DoorTask can hand off text without ever blocking.
  qLog = xQueueCreate(LOG_QUEUE_LEN, sizeof(LogMsg));

  // Urgent alerts get their own queue so a burst of routine messages can
  // never sit in front of "door jammed".
  qAlertUrgent = xQueueCreate(4, sizeof(Alert));

  // System facts (day phase, power mode, door locked): an event group, because
  // a task can sleep until a COMBINATION is true, e.g. ScheduleTask waits for
  // EV_DUSK and later checks EV_DOOR_LOCKED.
  egSystem = xEventGroupCreate();

  bool ok = qDoorCmd && qLog && qAlertUrgent && egSystem;

#if FC_FULL_SYSTEM
  qAlertDigest = xQueueCreate(8, sizeof(Alert));
  // Finished messages for the ESP32. CommsTask keeps them in its outbox until
  // the ESP32 confirms each one, so this queue only has to absorb a burst.
  qGateway     = xQueueCreate(8, sizeof(GwMsg));
  // Heartbeats: one bit per task. HealthTask kicks the IWDG only if every bit
  // was set during the window, so one frozen task resets the board.
  egHeartbeat  = xEventGroupCreate();
  // Mutexes (not binary semaphores) for shared hardware: priority inheritance
  // stops a low-priority holder from being starved while a higher task waits.
  mtxSerial    = xSemaphoreCreateMutex();
  mtxLcd       = xSemaphoreCreateMutex();
  // Wake locks: a counting semaphore. Each task that needs the CPU awake
  // gives one; PowerTask may enter deep sleep only when the count is 0.
  semWakeLocks = xSemaphoreCreateCounting(8, 0);
  ok = ok && qAlertDigest && qGateway && egHeartbeat && mtxSerial && mtxLcd && semWakeLocks;
#endif
  return ok;
}

// ---------------------------------------------------------------------------
// Task registry (for the stack report in the 's' command)
// ---------------------------------------------------------------------------
static TaskHandle_t sTasks[MAX_TASKS];
static uint8_t      sTaskCount = 0;

bool startTask(TaskFunction_t fn, const char* name, uint16_t stack,
               UBaseType_t prio, void* arg, TaskHandle_t* out, EventBits_t hbBit) {
  TaskHandle_t h = NULL;
  if (xTaskCreate(fn, name, stack, arg, prio, &h) != pdPASS) return false;
  if (sTaskCount < sizeof(sTasks) / sizeof(sTasks[0])) sTasks[sTaskCount++] = h;
  if (out) *out = h;
  if (egHeartbeat) gHeartbeatExpected |= hbBit;
  return true;
}

uint8_t      taskCount()        { return sTaskCount; }
TaskHandle_t taskAt(uint8_t i)  { return i < sTaskCount ? sTasks[i] : NULL; }

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
bool logEvent(LogCode code, uint8_t arg, uint32_t value, TickType_t wait) {
  LogMsg m;
  m.t = xTaskGetTickCount();
  m.code = code;
  m.arg = arg;
  m.value = value;
  if (xQueueSend(qLog, &m, wait) == pdTRUE) return true;
  taskENTER_CRITICAL();
  gLogDrops++;
  taskEXIT_CRITICAL();
  return false;
}

bool alertPost(AlertCode code, bool urgent, uint16_t value) {
  Alert a;
  a.code = code;
  a.urgent = urgent ? 1 : 0;
  a.value = value;
  QueueHandle_t q = urgent ? qAlertUrgent : qAlertDigest;
  if (q == NULL) {                       // Uno has no digest queue: routine alerts just get logged
    return logEvent(LOG_ALERT, code, value);
  }
  if (xQueueSend(q, &a, 0) == pdTRUE) return true;
  taskENTER_CRITICAL();
  gAlertDrops++;
  taskEXIT_CRITICAL();
  return false;
}

void heartbeat(EventBits_t bit) {
  if (egHeartbeat) xEventGroupSetBits(egHeartbeat, bit);
}

void serialLock()   { if (mtxSerial) xSemaphoreTake(mtxSerial, portMAX_DELAY); }
void serialUnlock() { if (mtxSerial) xSemaphoreGive(mtxSerial); }

void burnCpuUs(uint32_t us) {
  uint32_t t0 = micros();
  while ((uint32_t)(micros() - t0) < us) {
    // spin: this is the "everything is busy" load
  }
}

#if defined(ARDUINO_ARCH_AVR)
extern char* __brkval;   // avr-libc: top of the malloc heap
size_t freeHeapBytes() {
  char* top = __brkval ? __brkval : __malloc_heap_start;
  return (size_t)(__malloc_heap_end - top);
}

// The AVR library's default hooks only blink the LED. On a 2 KB board these
// two are the most likely crashes, so say which one it was.
extern "C" void vApplicationMallocFailedHook(void) {
  Serial.println(F("\nFATAL: out of RAM (malloc failed). Shrink a stack or queue."));
  Serial.flush();
  for (;;) {}
}
extern "C" void vApplicationStackOverflowHook(TaskHandle_t, char* name) {
  Serial.print(F("\nFATAL: stack overflow in "));
  Serial.println(name);
  Serial.flush();
  for (;;) {}
}
#else
size_t freeHeapBytes() { return xPortGetFreeHeapSize(); }
#endif
