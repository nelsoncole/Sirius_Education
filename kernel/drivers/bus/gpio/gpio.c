#include <kernel/drivers/bus/gpio/gpio.h>
#include <kernel/klib.h>

typedef struct {
    gpio_controller_t controller;
    uint8_t used;
} gpio_controller_slot_t;

static gpio_controller_slot_t g_gpio_controllers[GPIO_MAX_CONTROLLERS];
static uint8_t g_gpio_initialized;

static int gpio_valid_controller(uint8_t controller_id)
{
    return controller_id < GPIO_MAX_CONTROLLERS &&
           g_gpio_controllers[controller_id].used;
}

static int gpio_valid_pin(uint8_t controller_id, uint32_t pin)
{
    return gpio_valid_controller(controller_id) &&
           pin < g_gpio_controllers[controller_id].controller.pin_count;
}

int gpio_init(void)
{
    for (uint32_t i = 0; i < GPIO_MAX_CONTROLLERS; i++)
        g_gpio_controllers[i].used = 0;

    g_gpio_initialized = 1;
    return 0;
}

int gpio_register_controller(const gpio_controller_t *controller,
                             uint8_t *controller_id)
{
    if (!g_gpio_initialized || !controller || !controller->ops ||
        !controller->name || !controller->pin_count)
        return -1;

    for (uint32_t i = 0; i < GPIO_MAX_CONTROLLERS; i++) {
        if (g_gpio_controllers[i].used)
            continue;

        g_gpio_controllers[i].controller = *controller;
        g_gpio_controllers[i].used = 1;

        if (controller_id)
            *controller_id = (uint8_t)i;

        if (controller->ops->init &&
            controller->ops->init(controller->context) != 0) {
            g_gpio_controllers[i].used = 0;
            return -1;
        }

        kprintf("[GPIO] Controlador registado: %s id=%u pins=%u\n",
                controller->name, i, controller->pin_count);
        return 0;
    }

    return -1;
}

int gpio_unregister_controller(uint8_t controller_id)
{
    if (!gpio_valid_controller(controller_id))
        return -1;

    g_gpio_controllers[controller_id].used = 0;
    return 0;
}

int gpio_configure(uint8_t controller_id, uint32_t pin,
                   gpio_direction_t direction)
{
    if (!gpio_valid_pin(controller_id, pin))
        return -1;

    const gpio_controller_ops_t *ops =
        g_gpio_controllers[controller_id].controller.ops;

    if (!ops->configure)
        return -1;

    return ops->configure(
        g_gpio_controllers[controller_id].controller.context,
        pin, direction);
}

int gpio_get_value(uint8_t controller_id, uint32_t pin)
{
    if (!gpio_valid_pin(controller_id, pin))
        return -1;

    const gpio_controller_ops_t *ops =
        g_gpio_controllers[controller_id].controller.ops;

    if (!ops->get_value)
        return -1;

    return ops->get_value(
        g_gpio_controllers[controller_id].controller.context, pin);
}

int gpio_set_value(uint8_t controller_id, uint32_t pin, int value)
{
    if (!gpio_valid_pin(controller_id, pin))
        return -1;

    const gpio_controller_ops_t *ops =
        g_gpio_controllers[controller_id].controller.ops;

    if (!ops->set_value)
        return -1;

    return ops->set_value(
        g_gpio_controllers[controller_id].controller.context,
        pin, value != 0);
}

int gpio_register_irq(uint8_t controller_id, uint32_t pin,
                      gpio_irq_trigger_t trigger,
                      gpio_irq_handler_t handler,
                      void *handler_context)
{
    if (!gpio_valid_pin(controller_id, pin) || !handler ||
        trigger == GPIO_IRQ_NONE)
        return -1;

    const gpio_controller_ops_t *ops =
        g_gpio_controllers[controller_id].controller.ops;

    if (!ops->register_irq)
        return -1;

    return ops->register_irq(
        g_gpio_controllers[controller_id].controller.context,
        pin, trigger, handler, handler_context);
}

int gpio_enable_irq(uint8_t controller_id, uint32_t pin)
{
    if (!gpio_valid_pin(controller_id, pin))
        return -1;

    const gpio_controller_ops_t *ops =
        g_gpio_controllers[controller_id].controller.ops;

    if (!ops->enable_irq)
        return -1;

    return ops->enable_irq(
        g_gpio_controllers[controller_id].controller.context, pin);
}

int gpio_disable_irq(uint8_t controller_id, uint32_t pin)
{
    if (!gpio_valid_pin(controller_id, pin))
        return -1;

    const gpio_controller_ops_t *ops =
        g_gpio_controllers[controller_id].controller.ops;

    if (!ops->disable_irq)
        return -1;

    return ops->disable_irq(
        g_gpio_controllers[controller_id].controller.context, pin);
}