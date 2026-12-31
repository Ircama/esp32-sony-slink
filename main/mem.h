#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Where the memory goes: everything that can live in the PSRAM goes there, and falls back to the internal RAM on the chips and boards without it (see docs/MEMORY.md). */

#ifdef __cplusplus
extern "C" {
#endif

bool  mem_has_psram(void);
void *mem_alloc(size_t n);                  /* PSRAM first, else internal RAM */
void *mem_zalloc(size_t n, size_t size);
uint32_t mem_caps(void);                    /* the capabilities for the "...WithCaps" objects (message and stream buffers, task stacks) */

/* stack size of a task whose stack goes to the PSRAM: generous there, small where the stack takes the internal RAM */
uint32_t mem_stack(uint32_t with_psram, uint32_t without);

/* A task with its stack in the PSRAM. Such a task must NEVER touch the flash (NVS, OTA, partitions): the cache is off during flash operations and the PSRAM cannot be
 * reached, which is a crash. Use mem_run_internal() for the few calls that need it. A task made here ends with mem_task_exit(), not vTaskDelete(). */
BaseType_t mem_task(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out);
void mem_task_exit(void);

/* Runs fn(arg) on a stack in the internal RAM, so that it may use the flash. From a task whose stack is internal already it is a plain call; otherwise a short-lived task
 * with "stack" bytes does it while the caller waits. false = the task could not be made (fn did not run). */
bool mem_run_internal(void (*fn)(void *), void *arg, uint32_t stack);

#ifdef __cplusplus
}
#endif
