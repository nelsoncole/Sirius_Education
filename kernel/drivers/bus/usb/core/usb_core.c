#include <kernel/drivers/bus/usb/core/usb_core.h>
#include <kernel/lib/string.h>
#include <kernel/klib.h>

static usb_bus_t usb_buses[USB_MAX_HOSTS];
static usb_host_ops_t usb_host_ops[USB_MAX_HOSTS];
static usb_class_driver_t usb_class_drivers[USB_MAX_CLASS_DRIVERS];

static uint8_t usb_core_initialized;

static usb_bus_t *usb_core_find_device_bus(usb_device_t *device)
{
    if (!device)
        return NULL;

    for (uint32_t i = 0; i < USB_MAX_HOSTS; i++) {
        usb_bus_t *bus = &usb_buses[i];

        if (!bus->initialized)
            continue;

        for (uint32_t j = 0; j < bus->device_count; j++) {
            if (&bus->devices[j] == device)
                return bus;
        }
    }

    return NULL;
}

static void usb_core_device_added(usb_device_t *device)
{
    if (!device)
        return;

    usb_bus_t *bus = usb_core_find_device_bus(device);

    if (!bus)
        return;

    kprintf(
        "[usb-core] device connected: host=%u address=%u slot=%u port=%u class=0x%02x\n",
        bus->host_id,
        device->address,
        device->slot_id,
        device->port_number,
        device->interface_class
    );

    for (uint32_t i = 0; i < USB_MAX_CLASS_DRIVERS; i++) {
        usb_class_driver_t *driver = &usb_class_drivers[i];

        kprintf(
            "[usb-core] checking driver[%u]: registered=%u class=0x%02x device_class=0x%02x\n",
            i,
            driver->registered,
            driver->class_code,
            device->interface_class
        );

        if (!driver->registered ||
            driver->class_code != device->interface_class)
            continue;

        if (driver->probe(bus, device) != 0) {
            kprintf(
                "[usb-core] class driver 0x%02x failed for host=%u slot=%u\n",
                driver->class_code,
                bus->host_id,
                device->slot_id
            );
        }

        return;
    }

    kprintf(
        "[usb-core] no class driver for class 0x%02x\n",
        device->interface_class
    );
}

static void usb_core_device_removed(usb_device_t *device)
{
    if (!device)
        return;

    usb_bus_t *bus = usb_core_find_device_bus(device);

    if (!bus)
        return;

    for (uint32_t i = 0; i < USB_MAX_CLASS_DRIVERS; i++) {
        usb_class_driver_t *driver = &usb_class_drivers[i];

        if (!driver->registered ||
            driver->class_code != device->interface_class)
            continue;

        if (driver->remove)
            driver->remove(bus, device);

        break;
    }

    kprintf(
        "[usb-core] device removed: host=%u slot=%u port=%u\n",
        bus->host_id,
        device->slot_id,
        device->port_number
    );

    device->connected = 0;
    device->configured = 0;
}

int usb_core_init(void)
{
    if (usb_core_initialized)
        return 0;

    memset(usb_buses, 0, sizeof(usb_buses));
    memset(usb_host_ops, 0, sizeof(usb_host_ops));
    memset(usb_class_drivers, 0, sizeof(usb_class_drivers));

    usb_core_initialized = 1;

    kprintf("[usb-core] USB subsystem initialized\n");

    return 0;
}

int usb_core_register_host(
    void *host,
    const usb_host_ops_t *ops,
    uint8_t *host_id_out
)
{
    if (!usb_core_initialized)
        return -1;

    if (!host || !ops ||
        !ops->control ||
        !ops->address_device ||
        !ops->configure_endpoints)
        return -2;

    for (uint32_t i = 0; i < USB_MAX_HOSTS; i++) {
        usb_bus_t *bus = &usb_buses[i];

        if (bus->initialized)
            continue;

        memcpy(&usb_host_ops[i], ops, sizeof(usb_host_ops_t));

        usb_host_ops[i].device_added = usb_core_device_added;
        usb_host_ops[i].device_removed = usb_core_device_removed;

        memset(bus, 0, sizeof(*bus));

        bus->host = host;
        bus->ops = &usb_host_ops[i];
        bus->host_id = (uint8_t)i;
        bus->device_count = 0;
        bus->initialized = 1;

        if (host_id_out)
            *host_id_out = (uint8_t)i;

        kprintf("[usb-core] host registered: id=%u\n", i);

        return 0;
    }

    return -3;
}

int usb_core_register_class_driver(
    uint8_t class_code,
    int (*probe)(usb_bus_t *bus, usb_device_t *device),
    void (*remove)(usb_bus_t *bus, usb_device_t *device)
)
{
    if (!probe)
        return -1;

    for (uint32_t i = 0; i < USB_MAX_CLASS_DRIVERS; i++) {
        usb_class_driver_t *driver = &usb_class_drivers[i];

        if (driver->registered &&
            driver->class_code == class_code)
            return -2;
    }

    for (uint32_t i = 0; i < USB_MAX_CLASS_DRIVERS; i++) {
        usb_class_driver_t *driver = &usb_class_drivers[i];

        if (driver->registered)
            continue;

        driver->class_code = class_code;
        driver->probe = probe;
        driver->remove = remove;
        driver->registered = 1;

        kprintf(
            "[usb-core] class driver registered: 0x%02x\n",
            class_code
        );

        return 0;
    }

    return -3;
}

int usb_core_enumerate_port(
    uint8_t host_id,
    uint8_t port,
    uint8_t speed
)
{
    if (!usb_core_initialized)
        return -1;

    if (host_id >= USB_MAX_HOSTS)
        return -2;

    if (!speed)
        return -3;

    usb_bus_t *bus = &usb_buses[host_id];

    if (!bus->initialized)
        return -4;

    if (bus->device_count >= USB_MAX_DEVICES)
        return -5;

    usb_device_t *device = NULL;

    int rc = usb_enumerate_device(
        bus,
        port,
        speed,
        &device
    );

    if (rc != 0) {
        kprintf(
            "[usb-core] enumeration failed: host=%u port=%u speed=%u error=%d\n",
            host_id,
            port,
            speed,
            rc
        );

        return rc;
    }

    return 0;
}

void usb_core_remove_device(
    uint8_t host_id,
    uint8_t slot_id
)
{
    if (!usb_core_initialized ||
        host_id >= USB_MAX_HOSTS ||
        !slot_id)
        return;

    usb_bus_t *bus = &usb_buses[host_id];

    if (!bus->initialized)
        return;

    for (uint32_t i = 0; i < bus->device_count; i++) {
        usb_device_t *device = &bus->devices[i];

        if (!device->connected ||
            device->slot_id != slot_id)
            continue;

        if (bus->ops->device_removed)
            bus->ops->device_removed(device);

        if (bus->ops->release_device)
            bus->ops->release_device(bus->host, device);

        memset(device, 0, sizeof(*device));

        if (i == bus->device_count - 1) {
            bus->device_count--;

            while (bus->device_count > 0 &&
                !bus->devices[bus->device_count - 1].connected) {
                bus->device_count--;
            }
        }

        return;
    }
}

usb_bus_t *usb_core_get_bus(uint8_t host_id)
{
    if (!usb_core_initialized ||
        host_id >= USB_MAX_HOSTS ||
        !usb_buses[host_id].initialized)
        return NULL;

    return &usb_buses[host_id];
}

usb_bus_t *usb_core_get_bus_by_device(usb_device_t *device)
{
    return usb_core_find_device_bus(device);
}