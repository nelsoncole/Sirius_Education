#ifndef _INTEL_GPIO_H_
#define _INTEL_GPIO_H_

#include <kernel/drivers/bus/gpio/gpio.h>

typedef struct {
    uintptr_t mmio_base;
    uint32_t mmio_size;
    uint32_t pin_count;
    uint32_t community_count;
    void *platform_data;
} intel_gpio_context_t;

int intel_gpio_register(intel_gpio_context_t *context,
                        uint8_t *controller_id);

#endif
