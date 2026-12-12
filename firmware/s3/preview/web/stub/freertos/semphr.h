#pragma once
typedef void *SemaphoreHandle_t;
#define xSemaphoreCreateMutex() ((SemaphoreHandle_t)1)
static inline int xSemaphoreTake(SemaphoreHandle_t m, unsigned t) { (void)m; (void)t; return 1; }
#define xSemaphoreGive(m) ((void)(m))
