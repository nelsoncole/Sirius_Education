#ifndef _AMD_GPIO_H_
#define _AMD_GPIO_H_

#include <kernel/drivers/bus/gpio/gpio.h>

typedef struct {
    uintptr_t mmio_base;
    uint32_t mmio_size;
    uint32_t pin_count;
    uint32_t instance_id;
    void *platform_data;
} amd_gpio_context_t;

int amd_gpio_register(amd_gpio_context_t *context,
                      uint8_t *controller_id);

#endif
