#ifndef _GPIO_H_
#define _GPIO_H_

#include <kernel/lib/stdint.h>
#include <kernel/lib/stddef.h>

#define GPIO_MAX_CONTROLLERS 8
#define GPIO_INVALID_CONTROLLER 0xFFu

typedef enum {
    GPIO_DIRECTION_INPUT = 0,
    GPIO_DIRECTION_OUTPUT = 1
} gpio_direction_t;

typedef enum {
    GPIO_IRQ_NONE = 0,
    GPIO_IRQ_EDGE_RISING,
    GPIO_IRQ_EDGE_FALLING,
    GPIO_IRQ_EDGE_BOTH,
    GPIO_IRQ_LEVEL_HIGH,
    GPIO_IRQ_LEVEL_LOW
} gpio_irq_trigger_t;

typedef void (*gpio_irq_handler_t)(uint8_t controller_id,
                                   uint32_t pin,
                                   void *context);

typedef struct {
    int (*init)(void *context);
    int (*configure)(void *context, uint32_t pin,
                     gpio_direction_t direction);
    int (*get_value)(void *context, uint32_t pin);
    int (*set_value)(void *context, uint32_t pin, int value);
    int (*register_irq)(void *context, uint32_t pin,
                        gpio_irq_trigger_t trigger,
                        gpio_irq_handler_t handler,
                        void *handler_context);
    int (*enable_irq)(void *context, uint32_t pin);
    int (*disable_irq)(void *context, uint32_t pin);
} gpio_controller_ops_t;

typedef struct {
    const char *name;
    const gpio_controller_ops_t *ops;
    void *context;
    uint32_t pin_count;
} gpio_controller_t;

int gpio_init(void);
int gpio_register_controller(const gpio_controller_t *controller,
                             uint8_t *controller_id);
int gpio_unregister_controller(uint8_t controller_id);

int gpio_configure(uint8_t controller_id, uint32_t pin,
                   gpio_direction_t direction);
int gpio_get_value(uint8_t controller_id, uint32_t pin);
int gpio_set_value(uint8_t controller_id, uint32_t pin, int value);

int gpio_register_irq(uint8_t controller_id, uint32_t pin,
                      gpio_irq_trigger_t trigger,
                      gpio_irq_handler_t handler,
                      void *handler_context);
int gpio_enable_irq(uint8_t controller_id, uint32_t pin);
int gpio_disable_irq(uint8_t controller_id, uint32_t pin);

#endif