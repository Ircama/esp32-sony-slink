/* PSRAM-first allocation and task stacks (mem.h) */
#include <string.h>
#include "sdkconfig.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/idf_additions.h"
#include "mem.h"

#define CAPS_PSRAM (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
#define CAPS_INT   (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)

bool mem_has_psram(void) { return heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0; }
uint32_t mem_caps(void) { return mem_has_psram() ? CAPS_PSRAM : CAPS_INT; }
uint32_t mem_stack(uint32_t with_psram, uint32_t without) { return mem_has_psram() ? with_psram : without; }

void *mem_alloc(size_t n) { return heap_caps_malloc_prefer(n, 2, CAPS_PSRAM, CAPS_INT); }
void *mem_zalloc(size_t n, size_t size) { return heap_caps_calloc_prefer(n, size, 2, CAPS_PSRAM, CAPS_INT); }

BaseType_t mem_task(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    return xTaskCreatePinnedToCoreWithCaps(fn, name, stack, arg, prio, out, tskNO_AFFINITY, mem_caps());
}

void mem_task_exit(void) { vTaskDeleteWithCaps(NULL); }

typedef struct { void (*fn)(void *); void *arg; SemaphoreHandle_t done; } job_t;

static void job_task(void *p)
{
    job_t *j = p;
    SemaphoreHandle_t done = j->done;
    j->fn(j->arg);                              /* j is on the caller's stack (PSRAM): read before and after, not while the flash is in use */
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

bool mem_run_internal(void (*fn)(void *), void *arg, uint32_t stack)
{
    int probe;
    if (esp_ptr_internal(&probe)) { fn(arg); return true; }
    job_t j = { .fn = fn, .arg = arg, .done = xSemaphoreCreateBinary() };
    if (!j.done) return false;
    bool ok = xTaskCreate(job_task, "slink_flash", stack, &j, uxTaskPriorityGet(NULL), NULL) == pdPASS;
    if (ok) xSemaphoreTake(j.done, portMAX_DELAY);
    vSemaphoreDelete(j.done);
    return ok;
}

/* mDNS (not in the ESP32-H2 build): its stack and tables go to the PSRAM when there is one. The component's own option takes the PSRAM only and would
 * fail on a board without it. */
#if CONFIG_MDNS_MEMORY_CUSTOM_IMPL
void *mdns_mem_malloc(size_t n) { return mem_alloc(n); }
void *mdns_mem_calloc(size_t n, size_t size) { return mem_zalloc(n, size); }
void mdns_mem_free(void *p) { heap_caps_free(p); }
char *mdns_mem_strndup(const char *s, size_t n)
{
    if (!s) return NULL;
    size_t len = strnlen(s, n);
    char *c = mem_alloc(len + 1);
    if (c) { memcpy(c, s, len); c[len] = 0; }
    return c;
}
char *mdns_mem_strdup(const char *s) { return s ? mdns_mem_strndup(s, strlen(s)) : NULL; }
void *mdns_mem_task_malloc(size_t n) { return mem_alloc(n); }
void mdns_mem_task_free(void *p) { heap_caps_free(p); }
#endif
