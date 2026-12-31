#pragma once

#include "freertos/FreeRTOS.h"

typedef struct mock_task *TaskHandle_t;
typedef void (*TaskFunction_t)(void *arg);

BaseType_t xTaskCreate(TaskFunction_t fn, const char *name, uint32_t stack_depth, void *arg, UBaseType_t priority,
                       TaskHandle_t *out_handle);
void       vTaskDelay(TickType_t ticks);
void       vTaskDelete(TaskHandle_t task);
