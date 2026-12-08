// coop.h - message types, shared RTOS objects and helpers used by every task.
#pragma once
#include "coop_config.h"

// ===========================================================================
// Door
// ===========================================================================
enum DoorCmdType : uint8_t { CMD_OPEN, CMD_CLOSE, CMD_RESET };
enum CmdSource   : uint8_t { SRC_CLI, SRC_BUTTON, SRC_SCHEDULE, SRC_POWER, SRC_TEST };
struct DoorCmd { uint8_t type; uint8_t source; };

enum DoorState : uint8_t {
  DOOR_OPEN,      // up, holding
  DOOR_CLOSING,   // moving down: the only state where a hen can be hurt
  DOOR_CLOSED,    // down on the closed switch, servo holding = locked
  DOOR_STOPPED,   // stopped for a hen, about to reopen
  DOOR_OPENING,   // moving up
  DOOR_JAMMED     // motor off after a jam; needs 'open' or 'reset'
};

struct DoorStats {
  uint16_t henStops;       // total safety stops since boot
  uint16_t closes;         // successful closes
  uint16_t jams;
  uint16_t glitches;       // safety-edge pulses too short to be a hen (noise), ignored
  uint32_t lastStopUs;     // micros() when the last safety stop happened
  uint32_t lastLatencyUs;  // edge interrupt -> door stopped, last stop
  uint32_t maxLatencyUs;   // worst seen since boot
};

bool      doorStart();                                   // from setup(), before the scheduler
bool      doorCommand(DoorCmdType type, CmdSource src);  // any task; never blocks
DoorState doorState();
uint8_t   doorAngle();
void      doorGetStats(DoorStats& out);

// ===========================================================================
// Alerts: AlertTask turns these into a buzzer now, phone/Alexa via the gateway later
// ===========================================================================
enum AlertCode : uint8_t { ALERT_DOOR_JAM, ALERT_DOOR_BLOCKED, ALERT_HEN_STOP, ALERT_TEST,
                           ALERT_WATCHDOG,   // value = heartbeat bits of the task(s) that froze
                           ALERT_COUNT };
struct Alert { uint8_t code; uint8_t urgent; uint16_t value; };
bool alertPost(AlertCode code, bool urgent, uint16_t value);  // never blocks

#if FC_FULL_SYSTEM
// AlertTask -> CommsTask: a finished message for the phone (and Alexa if urgent)
struct GwMsg { uint8_t urgent; char text[64]; };   // 63 chars = gw::kTextMax
struct GatewayStatus { bool synced; uint8_t waiting; uint32_t delivered, resends, dropped, badLines; };
void gatewayGetStatus(GatewayStatus& out);   // comms.cpp
#endif

// ===========================================================================
// Log events. Tasks queue small binary events; only LoggerTask formats and
// prints. Serial.print() can block for milliseconds when the TX buffer is
// full, so DoorTask must never call it directly.
// ===========================================================================
enum LogCode : uint8_t {
  LOG_DOOR_STATE,     // arg = DoorState, value = servo angle
  LOG_DOOR_CMD,       // arg = DoorCmdType, value = CmdSource
  LOG_DOOR_REFUSED,   // arg = DoorCmdType
  LOG_HEN_STOP,       // arg = stops in a row, value = edge->stop microseconds (~0 = seen by level check)
  LOG_DOOR_JAM,       // value = ms since the close started
  LOG_DOOR_GAVE_UP,   // arg = stops in a row
  LOG_DOOR_BOOT,      // arg = DoorState chosen at boot
  LOG_TIMER_FAIL,     // jam timer command could not be queued
  LOG_EDGE_GLITCH,    // value = glitches ignored so far (logged once per close)
  LOG_GW_DELIVERED,   // value = alert seq confirmed by the ESP32
  LOG_GW_WAITING,     // arg = alerts waiting, value = seq overdue for an ACK
  LOG_GW_SYNC,        // arg = alerts waiting after the sync
  LOG_GW_DROPPED,     // value = total alerts dropped because the outbox was full
  LOG_ALERT,          // arg = AlertCode, value = Alert.value; arg bit 7 = urgent
  LOG_HEALTH,         // value = heartbeat bits that were missing
  LOG_WATCHDOG,       // arg 0: armed (value = timeout ms); 1: restarted after a freeze
                      //   (value = missing bits | uptime s << 16); 2: restarted, cause unknown
  LOG_FREEZE,         // test: a task was told to hang
  LOG_TEST_START,     // value = trials
  LOG_TEST_TRIAL,     // arg = trial number, value = microseconds (~0 = missed)
  LOG_TEST_ABORT,     // arg = trial number
  LOG_TEST_DONE,      // results in gTestResult
  LOG_STATUS,         // print the status block
  LOG_HELP            // print the command list
};
struct LogMsg { TickType_t t; uint8_t code; uint8_t arg; uint32_t value; };
// Never blocks by default (drops and counts if the queue is full). Tasks other
// than DoorTask may pass a wait time for lines that must not be lost.
bool logEvent(LogCode code, uint8_t arg = 0, uint32_t value = 0, TickType_t wait = 0);

// ===========================================================================
// Event groups
// ===========================================================================
// egSystem: system-wide facts any task can wait on. The Uno's event groups
// hold only 8 bits (16-bit ticks), so keep this to 8.
const EventBits_t EV_DAY          = 1 << 0;  // ScheduleTask (Dec 5-6)
const EventBits_t EV_DUSK         = 1 << 1;
const EventBits_t EV_NIGHT        = 1 << 2;
const EventBits_t EV_PWR_ECO      = 1 << 3;  // PowerTask (Dec 8); neither bit = Normal
const EventBits_t EV_PWR_SURVIVAL = 1 << 4;
const EventBits_t EV_DOOR_LOCKED  = 1 << 5;  // DoorTask: closed and holding
const EventBits_t EV_DOOR_FAULT   = 1 << 6;  // DoorTask: jammed, or gave up after hen stops

// egHeartbeat: one bit per watched task; HealthTask checks them every window.
const EventBits_t HB_DOOR     = 1 << 0;
const EventBits_t HB_ALERT    = 1 << 1;
const EventBits_t HB_COMMS    = 1 << 2;
const EventBits_t HB_POWER    = 1 << 3;
const EventBits_t HB_SCHEDULE = 1 << 4;
const EventBits_t HB_CLIMATE  = 1 << 5;
const EventBits_t HB_LIGHT    = 1 << 6;
const EventBits_t HB_LEVEL    = 1 << 7;
#if FC_FULL_SYSTEM
const EventBits_t HB_UI       = 1 << 8;    // bits 8+ exist on the Nucleo only
const EventBits_t HB_DISPLAY  = 1 << 9;
#endif

// ===========================================================================
// Shared objects (created in coop.cpp before any task starts)
// ===========================================================================
extern QueueHandle_t      qDoorCmd;      // anyone -> DoorTask
extern QueueHandle_t      qLog;          // anyone -> LoggerTask
extern QueueHandle_t      qAlertUrgent;  // anyone -> AlertTask, handled first
extern QueueHandle_t      qAlertDigest;  // anyone -> AlertTask, batched (Nucleo)
extern QueueHandle_t      qGateway;      // AlertTask -> CommsTask -> ESP32 (Nucleo)
extern EventGroupHandle_t egSystem;
extern EventGroupHandle_t egHeartbeat;   // Nucleo
extern SemaphoreHandle_t  mtxSerial;     // Nucleo: Logger text vs Comms frames on one UART
extern SemaphoreHandle_t  mtxLcd;        // Nucleo: UiTask and DisplayTask share the LCD1602
extern SemaphoreHandle_t  semWakeLocks;  // Nucleo: count of tasks that need the CPU awake

extern TaskHandle_t hDoor, hLogger, hComms, hAlert;
extern EventBits_t  gHeartbeatExpected;  // OR of the HB_ bits of tasks that exist
#if FC_FULL_SYSTEM
extern volatile bool gFreezeRequest;     // test 'f': ClimateTask hangs on purpose
const char* heartbeatName(uint8_t bit);  // HB_ bit number -> task name
#endif
extern volatile bool gStress;            // test: stubs burn CPU while set
extern volatile uint16_t gLogDrops, gAlertDrops;

struct TestResult { uint8_t trials, ok, missed; uint32_t minUs, maxUs, sumUs; };
extern TestResult gTestResult;
void runStopTest(uint8_t trials);        // door_test.cpp, run from CommsTask

bool coopCreateObjects();
bool startTask(TaskFunction_t fn, const char* name, uint16_t stack,
               UBaseType_t prio, void* arg, TaskHandle_t* out, EventBits_t hbBit);
uint8_t     taskCount();
TaskHandle_t taskAt(uint8_t i);
size_t      freeHeapBytes();
void        heartbeat(EventBits_t bit);
void        serialLock();
void        serialUnlock();
void        burnCpuUs(uint32_t us);      // busy-wait (test load), never blocks

// Task start functions (one per file)
bool loggerStart();
bool commsStart();
bool alertStart();
#if FC_FULL_SYSTEM
bool systemStubsStart();
#endif
