// rtos_port.h - one include that gives the plain FreeRTOS API on both boards.
//
// Uno R3        : Library Manager -> "FreeRTOS" (Richard Barry / Phillip Stevens)
// Nucleo-L476RG : Library Manager -> "STM32duino FreeRTOS"
//
// Everything else in Fort Cluck uses only standard FreeRTOS calls plus the
// three helpers below, so the same files build on both.
#pragma once
#include <Arduino.h>

#if defined(ARDUINO_ARCH_AVR)
  #include <Arduino_FreeRTOS.h>
#elif defined(ARDUINO_ARCH_STM32)
  #include <STM32FreeRTOS.h>
#else
  #error "Fort Cluck builds for the Uno (AVR core) or the Nucleo-L476RG (STM32duino core)."
#endif
#include <task.h>
#include <queue.h>
#include <semphr.h>
#include <timers.h>
#include <event_groups.h>

// Milliseconds -> ticks, never 0 for a nonzero time.
// The Uno's tick comes from the AVR watchdog and is 16 ms, so plain
// pdMS_TO_TICKS(10) would be 0, which means "don't wait at all".
// Use with constants only (the math folds at compile time).
#define FC_MS(ms) ((TickType_t)(pdMS_TO_TICKS(ms) > 0 ? pdMS_TO_TICKS(ms) : ((ms) > 0 ? 1 : 0)))

// Request a context switch at the end of an ISR. The AVR port's macro takes no argument.
#if defined(ARDUINO_ARCH_AVR)
  #define FC_YIELD_FROM_ISR(woken) do { if (woken) { portYIELD_FROM_ISR(); } } while (0)
#else
  #define FC_YIELD_FROM_ISR(woken) portYIELD_FROM_ISR(woken)
#endif

// Ticks elapsed since 'start' (correct across tick-counter wraparound).
// On the Uno TickType_t is 16 bits and wraps every ~17 minutes, so every
// timeout in this project is measured as "elapsed since", never "until".
static inline TickType_t ticksSince(TickType_t start) {
  return (TickType_t)(xTaskGetTickCount() - start);
}
