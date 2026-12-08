// coop_config.h - board choice, pins, door tuning, priorities, stack sizes.
#pragma once
#include "rtos_port.h"

// ---------------------------------------------------------------------------
// Board
// ---------------------------------------------------------------------------
#if defined(ARDUINO_ARCH_AVR)
  #define FC_BOARD_NAME  "Uno R3"
  #define FC_FULL_SYSTEM 0   // 2 KB RAM: Door, Alert, Comms, Logger and the test task only
#else
  #define FC_BOARD_NAME  "Nucleo-L476RG"
  #define FC_FULL_SYSTEM 1   // all twelve tasks (Health + 7 placeholder stubs for now)
#endif

// ---------------------------------------------------------------------------
// Pins - Arduino header names, so the wires go in the same holes on both boards.
// Every input below is "pressed = LOW" with the internal pull-up.
// ---------------------------------------------------------------------------
const uint8_t PIN_SAFETY_EDGE = 2;   // safety-edge button on the door's bottom edge -> GND
                                     // (Uno: must be D2 or D3, the only external-interrupt pins)
const uint8_t PIN_DOOR_CLOSED = 4;   // door-closed switch (button or tilt switch) -> GND
const uint8_t PIN_BUZZER      = 6;   // active buzzer + (use the PN2222 on the Nucleo: 3.3 V, weak pins)
const uint8_t PIN_TEST_HEN    = 7;   // TEST ONLY: D7 -> 1 kOhm -> D2 lets the board "press" the edge itself
const uint8_t PIN_PROBE       = 8;   // optional scope/logic probe: HIGH from edge ISR until DoorTask handles it
const uint8_t PIN_SERVO       = 9;   // SG90 signal (servo power from the power module's 5 V rail, common GND)
const uint8_t PIN_STATUS_LED  = LED_BUILTIN;  // D13 on both boards: ON = door closed and locked

// ---------------------------------------------------------------------------
// Door mechanics - calibrate these on the coop model
// ---------------------------------------------------------------------------
#define DOOR_ANGLE_OPEN        150   // servo degrees with the door fully up
#define DOOR_ANGLE_CLOSED       30   // servo degrees with the door on the sill
#define DOOR_STEP_DEG            2   // degrees per step; after a stop the door overruns at most one step
#define DOOR_STEP_MS            25   // ms per step (the Uno rounds this to one 16 ms tick)
#define DOOR_CLOSED_DEBOUNCE     3   // consecutive "closed" reads needed (tilt switches chatter)
#define DOOR_JAM_MS           5000   // closed switch must be reached within this, or motor off + urgent alert
#define DOOR_JAM_BACKSTOP_MS   500   // DoorTask's own check if the jam timer is late (see door.cpp)
#define DOOR_REVERSE_PAUSE_MS  300   // after a hen stop: hold this long, then reopen fully
#define DOOR_RETRY_MS        10000   // after a hen stop: try closing again (use 60000 on the real coop)
#define DOOR_MAX_HEN_STOPS       3   // hen stops in a row before giving up with an urgent alert
#define DOOR_STOP_DEADLINE_US 50000UL  // THE deadline: safety edge -> door stopped in under 50 ms
#define DOOR_EDGE_CONFIRM_MS     2   // an edge that already reads released is re-checked after this;
                                     // still released = electrical noise (servo motor), ignored

// ---------------------------------------------------------------------------
// Alert gateway (Nucleo only): UART4 to the ESP32 on the left morpho header
// ---------------------------------------------------------------------------
#if FC_FULL_SYSTEM
  #define GW_TX_PIN          PC10    // CN7 pin 1 -> ESP32 RX (GPIO16)
  #define GW_RX_PIN          PC11    // CN7 pin 2 <- ESP32 TX (GPIO17)
  #define GW_BAUD            115200
  #define GW_ACK_TIMEOUT_MS  8000    // resend the oldest alert if the ESP32 hasn't confirmed it
  #define GW_HELLO_MS        3000    // after boot, ask the ESP32 where it is this often
  #define DIGEST_PERIOD_MS   120000  // routine alerts are batched into one message this often
  // Hardware watchdog (IWDG). HealthTask reloads it after every healthy
  // HEALTH_WINDOW_MS; one window with a silent task and it stops, so the IWDG
  // restarts the board WDT_TIMEOUT_MS after the last reload (max 8190).
  #define WDT_TIMEOUT_MS      6000
                                     // (2 min for the demo; 30 min would suit a real coop)
#endif

// ---------------------------------------------------------------------------
// Health
// ---------------------------------------------------------------------------
#define HEARTBEAT_MS           500   // tasks that block wake at least this often to check in
#define HEALTH_WINDOW_MS      3000   // every watched task must check in once per window

// ---------------------------------------------------------------------------
// Priorities. Bigger number = more urgent. Idle is 0.
//   Door above everything: a hen under the door beats every other job.
//   Comms deliberately LOW: a slow or dead gateway link can never delay the door.
//   Timer daemon just under Door: jam timeout, dusk delay and fan timers fire on time
//   even when a medium or high task is busy (STM32 library default is 2).
// ---------------------------------------------------------------------------
#if configMAX_PRIORITIES >= 7        // Nucleo: priorities 0..6
  #define PRIO_LOGGER  1
  #define PRIO_LOW     2   // Comms, Display
  #define PRIO_MED     3   // Climate, Light, Level, Ui, Alert
  #define PRIO_HIGH    4   // Health, Power, Schedule (and the test's CPU hog)
  #define PRIO_TIMERS  5   // timer daemon, raised by DoorTask at start-up
  #define PRIO_DOOR    6
#else                                // Uno: only 0..3, so bands share levels
  #define PRIO_LOGGER  1
  #define PRIO_LOW     1
  #define PRIO_MED     2
  #define PRIO_HIGH    2
  #define PRIO_TIMERS  3   // the AVR library's default already
  #define PRIO_DOOR    3
#endif

// ---------------------------------------------------------------------------
// Stack sizes. AVR counts BYTES, STM32 counts WORDS (4 bytes).
// On the AVR every interrupt also runs on the current task's stack,
// so each one needs ~40 bytes of headroom on top of its own use.
// Check real use with the 's' command (stack high-water marks).
// ---------------------------------------------------------------------------
#if defined(ARDUINO_ARCH_AVR)
  #define STACK_DOOR    120   // measured peak ~70 B in simulation
  #define STACK_LOGGER  170   // ~130 B (printing a 32-bit number is the deep part)
  #define STACK_COMMS   185   // ~140 B while running the stop test
  #define STACK_ALERT   110   // ~60 B
  #define LOG_QUEUE_LEN   6
  #define MAX_TASKS       4
#else
  #define STACK_DOOR    256
  #define STACK_LOGGER  384
  #define STACK_COMMS   512   // words: gateway link + snprintf + stop test
  #define STACK_ALERT   384   // words: digest snprintf
  #define STACK_HEALTH  256
  #define STACK_STUB    192
  #define LOG_QUEUE_LEN  32
  #define MAX_TASKS      14
#endif
