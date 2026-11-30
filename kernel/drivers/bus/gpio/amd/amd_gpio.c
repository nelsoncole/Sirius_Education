#include <kernel/drivers/bus/gpio/amd/amd_gpio.h>
#include <kernel/klib.h>

static int amd_gpio_init(void *context)
{
    amd_gpio_context_t *gpio = (amd_gpio_context_t *)context;

    if (!gpio || !gpio->mmio_base || !gpio->mmio_size ||
        !gpio->pin_count)
        return -1;

    return 0;
}

static int amd_gpio_configure(void *context, uint32_t pin,
                              gpio_direction_t direction)
{
    (void)context;
    (void)pin;
    (void)direction;
    return -1;
}

static int amd_gpio_get_value(void *context, uint32_t pin)
{
    (void)context;
    (void)pin;
    return -1;
}

static int amd_gpio_set_value(void *context, uint32_t pin, int value)
{
    (void)context;
    (void)pin;
    (void)value;
    return -1;
}

static int amd_gpio_register_irq(void *context, uint32_t pin,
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

static int amd_gpio_enable_irq(void *context, uint32_t pin)
{
    (void)context;
    (void)pin;
    return -1;
}

static int amd_gpio_disable_irq(void *context, uint32_t pin)
{
    (void)context;
    (void)pin;
    return -1;
}

static const gpio_controller_ops_t g_amd_gpio_ops = {
    .init = amd_gpio_init,
    .configure = amd_gpio_configure,
    .get_value = amd_gpio_get_value,
    .set_value = amd_gpio_set_value,
    .register_irq = amd_gpio_register_irq,
    .enable_irq = amd_gpio_enable_irq,
    .disable_irq = amd_gpio_disable_irq
};

int amd_gpio_register(amd_gpio_context_t *context,
                      uint8_t *controller_id)
{
    if (!context)
        return -1;

    gpio_controller_t controller = {
        .name = "AMD GPIO",
        .ops = &g_amd_gpio_ops,
        .context = context,
        .pin_count = context->pin_count
    };

    return gpio_register_controller(&controller, controller_id);
}