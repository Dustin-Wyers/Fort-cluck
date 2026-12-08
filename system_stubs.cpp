// system_stubs.cpp - Nucleo only: HealthTask with the hardware watchdog, plus
// placeholder tasks for the features still to come, each at its planned
// priority and rate. They check in with HealthTask, so the watchdog works
// before the features exist. Replace a stub's body with the real feature.
#include "coop.h"

#if FC_FULL_SYSTEM

struct StubInfo {
  const char*  name;
  EventBits_t  hb;
  uint16_t     periodMs;
  UBaseType_t  prio;
};

static const StubInfo kStubs[] = {
  // name        heartbeat     period  priority    future job
  { "Power",    HB_POWER,     1000,   PRIO_HIGH }, // battery knob -> Normal/Eco/Survival, load shedding
  { "Schedule", HB_SCHEDULE,  1000,   PRIO_HIGH }, // light sensor -> day phase, dusk delay -> door CLOSE
  { "Climate",  HB_CLIMATE,   2000,   PRIO_MED  }, // DHT11 (short critical section) -> fan
  { "Light",    HB_LIGHT,     1000,   PRIO_MED  }, // laying light PWM sunrise, ~14 h of light
  { "Level",    HB_LEVEL,     1000,   PRIO_MED  }, // water probe + HC-SR04 feed level
  { "Ui",       HB_UI,          50,   PRIO_MED  }, // buttons, LCD menu (mtxLcd)
  { "Display",  HB_DISPLAY,    250,   PRIO_LOW  }, // LCD status pages (mtxLcd)
};

static void stubTask(void* p) {
  const StubInfo* s = (const StubInfo*)p;
  TickType_t last = xTaskGetTickCount();
  for (;;) {
    if (gFreezeRequest && s->hb == HB_CLIMATE) {
      // Break-it test 'f': behave like a task stuck waiting for a sensor that
      // never answers. It blocks (so it doesn't hog the CPU) and never checks in.
      logEvent(LOG_FREEZE, 0, 0, FC_MS(100));
      for (;;) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    }
    if (gStress) burnCpuUs((uint32_t)s->periodMs * 500UL);   // test T1: half the period busy
    heartbeat(s->hb);
    vTaskDelayUntil(&last, pdMS_TO_TICKS(s->periodMs));
  }
}

// ---------------------------------------------------------------------------
// Hardware watchdog (IWDG). It runs from its own 32 kHz clock, so it still
// fires if the scheduler, the tick or HealthTask itself dies.
// ---------------------------------------------------------------------------
static void watchdogStart() {
  DBGMCU->APB1FZR1 |= DBGMCU_APB1FZR1_DBG_IWDG_STOP;   // pause it while the programmer halts the CPU
  IWDG->KR  = 0xCCCC;                     // start (this also starts its clock)
  IWDG->KR  = 0x5555;                     // unlock the settings
  IWDG->PR  = 4;                          // 32 kHz / 64 = 500 Hz: 2 ms per count
  IWDG->RLR = WDT_TIMEOUT_MS / 2;         // 6000 ms -> 3000 (max 4095)
  while (IWDG->SR != 0) { }               // wait until the settings are loaded
  IWDG->KR  = 0xAAAA;                     // reload
}

static inline void watchdogReload() { IWDG->KR = 0xAAAA; }

// Crash record in SRAM2. Nothing else uses SRAM2, the startup code doesn't
// clear it, and a reset keeps its contents, so the record survives the
// watchdog restart. The magic and check words reject power-on garbage.
struct CrashRecord { uint32_t magic, missing, uptimeS, check; };
static volatile CrashRecord* const sCrash = (volatile CrashRecord*)SRAM2_BASE;
static const uint32_t CRASH_MAGIC = 0xC0C0C1A5;

static uint32_t crashCheck(uint32_t missing, uint32_t uptimeS) {
  return ~(CRASH_MAGIC ^ missing ^ (uptimeS * 2654435761UL));
}

static void saveCrashRecord(uint32_t missing) {
  uint32_t up = (uint32_t)(xTaskGetTickCount() / configTICK_RATE_HZ);
  sCrash->missing = missing;
  sCrash->uptimeS = up;
  sCrash->check   = crashCheck(missing, up);
  sCrash->magic   = CRASH_MAGIC;
}

// At boot: was the last reset the watchdog? Then say which task froze, on the
// Serial Monitor and as an urgent alert (buzzer, phone, Alexa).
static void reportLastReset() {
  bool byWatchdog = (RCC->CSR & RCC_CSR_IWDGRSTF) != 0;
  RCC->CSR |= RCC_CSR_RMVF;               // clear the reset-cause flags for next time
  bool recorded = sCrash->magic == CRASH_MAGIC &&
                  sCrash->check == crashCheck(sCrash->missing, sCrash->uptimeS);
  if (byWatchdog) {
    if (recorded) {
      uint32_t up = sCrash->uptimeS > 0xFFFF ? 0xFFFF : sCrash->uptimeS;
      logEvent(LOG_WATCHDOG, 1, (sCrash->missing & 0xFFFF) | (up << 16));
      alertPost(ALERT_WATCHDOG, true, (uint16_t)sCrash->missing);
    } else {
      logEvent(LOG_WATCHDOG, 2, 0);
      alertPost(ALERT_WATCHDOG, true, 0);
    }
  }
  sCrash->magic = 0;
  logEvent(LOG_WATCHDOG, 0, WDT_TIMEOUT_MS);
}

// HealthTask: every window, every watched task must have checked in. Only
// then is the watchdog reloaded. One silent task = a restart, with a record.
static void healthTask(void*) {
  watchdogStart();
  bool condemned = false;    // a task froze: never reload again
  bool wasStress = false;
  for (;;) {
    vTaskDelay(FC_MS(HEALTH_WINDOW_MS));
    EventBits_t seen = xEventGroupClearBits(egHeartbeat, gHeartbeatExpected);  // bits before clearing
    EventBits_t missing = gHeartbeatExpected & ~seen;
    // The stop test starves the low tasks on purpose: don't judge any window
    // it touched (this one, and the one it ended in).
    bool stress = gStress || wasStress;
    wasStress = gStress;
    if (missing && !stress && !condemned) {
      condemned = true;
      saveCrashRecord(missing);
      logEvent(LOG_HEALTH, 0, missing, FC_MS(100));
    }
    if (!condemned) watchdogReload();
  }
}

bool systemStubsStart() {
  reportLastReset();
  for (uint8_t i = 0; i < sizeof(kStubs) / sizeof(kStubs[0]); i++) {
    const StubInfo* s = &kStubs[i];
    if (!startTask(stubTask, s->name, STACK_STUB, s->prio, (void*)s, NULL, s->hb)) return false;
  }
  return startTask(healthTask, "Health", STACK_HEALTH, PRIO_HIGH, NULL, NULL, 0);
}

#endif  // FC_FULL_SYSTEM
