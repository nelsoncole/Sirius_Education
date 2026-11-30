#include <kernel/drivers/bus/gpio/intel/intel_gpio.h>
#include <kernel/klib.h>

static int intel_gpio_init(void *context)
{
    intel_gpio_context_t *gpio = (intel_gpio_context_t *)context;

    if (!gpio || !gpio->mmio_base || !gpio->mmio_size ||
        !gpio->pin_count)
        return -1;

    return 0;
}

static int intel_gpio_configure(void *context, uint32_t pin,
                                gpio_direction_t direction)
{
    (void)context;
    (void)pin;
    (void)direction;
    return -1;
}

static int intel_gpio_get_value(void *context, uint32_t pin)
{
    (void)context;
    (void)pin;
    return -1;
}

static int intel_gpio_set_value(void *context, uint32_t pin, int value)
{
    (void)context;
    (void)pin;
    (void)value;
    return -1;
}

static int intel_gpio_register_irq(void *context, uint32_t pin,
                                   gpio_irq_trigger_t trigger,
                                   gpio_irq_handler_t handler,
                                   void *handler_context)
{
    (void)context;
    (void)pin;
    (void)trigger;
    (void)handler;
    (void)handler_context;
    return -1;
}

static int intel_gpio_enable_irq(void *context, uint32_t pin)
{
    (void)context;
    (void)pin;
    return -1;
}

static int intel_gpio_disable_irq(void *context, uint32_t pin)
{
    (void)context;
    (void)pin;
    return -1;
}

static const gpio_controller_ops_t g_intel_gpio_ops = {
    .init = intel_gpio_init,
    .configure = intel_gpio_configure,
    .get_value = intel_gpio_get_value,
    .set_value = intel_gpio_set_value,
    .register_irq = intel_gpio_register_irq,
    .enable_irq = intel_gpio_enable_irq,
    .disable_irq = intel_gpio_disable_irq
};

int intel_gpio_register(intel_gpio_context_t *context,
                        uint8_t *controller_id)
{
    if (!context)
        return -1;

    gpio_controller_t controller = {
        .name = "Intel GPIO",
        .ops = &g_intel_gpio_ops,
        .context = context,
        .pin_count = context->pin_count
    };

    return gpio_register_controller(&controller, controller_id);
}
