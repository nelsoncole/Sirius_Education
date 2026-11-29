#include <kernel/lib/stdint.h>
#include <kernel/lib/string.h>

#include <kernel/drivers/bus/usb/core/usb_core.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci_usb.h>

#include <kernel/klib.h>

typedef struct {
    xhci_controller_id_t controller_id;
    uint8_t host_id;
    uint8_t initialized;

    uint8_t native_port_speed[256];
    int interrupt_toggle[USB_MAX_DEVICES][16];
} xhci_usb_host_t;

static xhci_usb_host_t xhci_usb_hosts[XHCI_MAX_CONTROLLERS];

static xhci_usb_host_t *xhci_usb_get_host(void *host)
{
    return (xhci_usb_host_t *)host;
}

static uint8_t xhci_speed_to_usb(int speed)
{
    switch (speed) {
        case 1: return 2;
        case 2: return 1;
        case 3: return 3;
        case 4: return 4;
        default: return 0;
    }
}

static int usb_speed_to_xhci(uint8_t speed)
{
    switch (speed) {
        case 1: return 2;
        case 2: return 1;
        case 3: return 3;
        case 4: return 4;
        default: return 0;
    }
}

static uint16_t xhci_get_endpoint_packet(
    usb_device_t *dev,
    uint8_t endpoint
)
{
    if (!dev)
        return 0;

    for (uint32_t i = 0; i < dev->endpoint_count; i++) {
        if (dev->endpoint_in[i] == endpoint ||
            dev->endpoint_out[i] == endpoint) {
            return dev->endpoint_packet[i] & 0x07FF;
        }
    }

    return 0;
}

static int xhci_usb_control(
    void *host,
    usb_device_t *dev,
    uint8_t request_type,
    uint8_t request,
    uint16_t value,
    uint16_t index,
    void *data,
    uint16_t length,
    uint32_t timeout_ms
)
{
    (void)timeout_ms;

    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev)
        return -1;

    uint8_t setup[8] = {
        request_type,
        request,
        (uint8_t)value,
        (uint8_t)(value >> 8),
        (uint8_t)index,
        (uint8_t)(index >> 8),
        (uint8_t)length,
        (uint8_t)(length >> 8)
    };

    return xhci_control_transfer(
        xh->controller_id,
        dev->address,
        dev->speed == 1,
        setup,
        data,
        length,
        dev->descriptor.max_packet0
    );
}

static int xhci_usb_bulk(
    void *host,
    usb_device_t *dev,
    uint8_t endpoint,
    void *data,
    uint32_t length,
    uint32_t timeout_ms
)
{
    (void)timeout_ms;

    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev ||
        !endpoint || !data)
        return -1;

    uint16_t max_packet =
        xhci_get_endpoint_packet(dev, endpoint);

    if (!max_packet)
        return -1;

    int in = (endpoint & USB_DIR_IN) != 0;

    return xhci_bulk_transfer(
        xh->controller_id,
        dev->address,
        endpoint,
        data,
        length,
        in,
        max_packet
    );
}

static int xhci_usb_interrupt(
    void *host,
    usb_device_t *dev,
    uint8_t endpoint,
    void *data,
    uint16_t length,
    uint32_t timeout_ms
)
{
    (void)timeout_ms;

    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev ||
        !endpoint || !data)
        return -1;

    if (!(endpoint & USB_DIR_IN))
        return -1;

    uint16_t max_packet =
        xhci_get_endpoint_packet(dev, endpoint);

    if (!max_packet)
        return -1;

    uint8_t ep_num = endpoint & 0x0F;
    uint8_t slot = dev->slot_id;

    if (!ep_num || slot >= USB_MAX_DEVICES || ep_num >= 16)
        return -1;

    return xhci_interrupt_transfer(
        xh->controller_id,
        dev->address,
        endpoint,
        dev->speed == 1,
        max_packet,
        data,
        length,
        &xh->interrupt_toggle[slot][ep_num]
    );
}

static int xhci_usb_address_device(
    void *host,
    usb_device_t *dev
)
{
    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev)
        return -1;

    int port = dev->port_number;

    if (port >= 256)
        return -1;

    int speed = xh->native_port_speed[port];

    if (!speed)
        speed = usb_speed_to_xhci(dev->speed);

    if (!speed)
        return -1;

    uint8_t assigned_addr = 0;
    uint8_t slot_id = 0;

    int result = xhci_address_device_ex(
        xh->controller_id,
        dev->address,
        port,
        speed,
        dev->descriptor.max_packet0,
        &assigned_addr,
        &slot_id
    );

    if (result < 0)
        return result;

    dev->address = assigned_addr;
    dev->slot_id = slot_id;

    if (slot_id < USB_MAX_DEVICES)
        memset(xh->interrupt_toggle[slot_id], 0,
               sizeof(xh->interrupt_toggle[slot_id]));

    return 0;
}

static int xhci_usb_configure_endpoints(
    void *host,
    usb_device_t *dev,
    const uint8_t *config,
    uint16_t config_length
)
{
    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev ||
        !config || config_length < 9)
        return -1;

    uint16_t offset = 0;

    while (offset + 2 <= config_length) {
        uint8_t descriptor_length = config[offset];
        uint8_t descriptor_type = config[offset + 1];

        if (descriptor_length < 2 ||
            offset + descriptor_length > config_length)
            return -1;

        if (descriptor_type == USB_DESC_ENDPOINT &&
            descriptor_length >= 7) {

            const usb_endpoint_descriptor_t *ep =
                (const usb_endpoint_descriptor_t *)&config[offset];

            uint8_t endpoint = ep->endpoint_address;
            uint8_t transfer_type = ep->attributes & 0x03;

            if (transfer_type != USB_ENDPOINT_CONTROL) {
                int ep_type;

                switch (transfer_type) {
                    case USB_ENDPOINT_ISOCHRONOUS:
                        ep_type = (endpoint & USB_DIR_IN) ? 5 : 1;
                        break;

                    case USB_ENDPOINT_BULK:
                        ep_type = (endpoint & USB_DIR_IN) ? 6 : 2;
                        break;

                    case USB_ENDPOINT_INTERRUPT:
                        ep_type = (endpoint & USB_DIR_IN) ? 7 : 3;
                        break;

                    default:
                        return -1;
                }

                uint16_t max_packet =
                    ep->max_packet_size & 0x07FF;

                if (!max_packet)
                    return -1;

                if (xhci_configure_endpoint(
                        xh->controller_id,
                        dev->address,
                        endpoint,
                        max_packet,
                        ep_type) < 0) {
                    return -1;
                }
            }
        }

        offset += descriptor_length;
    }

    return 0;
}

static int xhci_usb_update_ep0_packet(
    void *host,
    usb_device_t *dev,
    uint16_t max_packet
)
{
    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev ||
        !max_packet || max_packet > 255)
        return -1;

    int result = xhci_update_max_packet0(
        xh->controller_id,
        dev->address,
        max_packet
    );

    if (result == 0)
        dev->descriptor.max_packet0 = (uint8_t)max_packet;

    return result;
}

static int xhci_usb_release_device(
    void *host,
    usb_device_t *dev
)
{
    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized || !dev ||
        !dev->address)
        return -1;

    int result = xhci_free_device(
        xh->controller_id,
        dev->address
    );

    if (dev->slot_id < USB_MAX_DEVICES) {
        memset(
            xh->interrupt_toggle[dev->slot_id],
            0,
            sizeof(xh->interrupt_toggle[dev->slot_id])
        );
    }

    return result;
}

static int xhci_usb_reset_port(
    void *host,
    uint8_t root_port
)
{
    xhci_usb_host_t *xh = xhci_usb_get_host(host);

    if (!xh || !xh->initialized)
        return -1;

    kprintf(
        "[xhci-usb] reset requested: controller=%u port=%u\n",
        xh->controller_id,
        root_port
    );

    return xhci_reset_port(
        xh->controller_id,
        root_port
    );
}

static const usb_host_ops_t xhci_usb_ops = {
    .control = xhci_usb_control,
    .bulk = xhci_usb_bulk,
    .interrupt = xhci_usb_interrupt,
    .address_device = xhci_usb_address_device,
    .configure_endpoints = xhci_usb_configure_endpoints,
    .update_ep0_packet = xhci_usb_update_ep0_packet,
    .release_device = xhci_usb_release_device,
    .reset_port = xhci_usb_reset_port
};

int xhci_usb_init(pci_device_t *dev)
{
    if (!dev)
        return -1;

    int result = xhci_init(dev);

    if (result < 0)
        return result;

    int id = xhci_get_controller_id(dev);

    if (id < 0 || id >= XHCI_MAX_CONTROLLERS)
        return -2;

    xhci_usb_host_t *xh = &xhci_usb_hosts[id];

    if (xh->initialized)
        return -3;

    memset(xh, 0, sizeof(*xh));

    xh->controller_id = (xhci_controller_id_t)id;

    if (usb_core_init() < 0)
        return -4;

    result = usb_core_register_host(
        xh,
        &xhci_usb_ops,
        &xh->host_id
    );

    if (result < 0)
        return result;

    xh->initialized = 1;

    kprintf(
        "[xhci-usb] controller registered: controller=%u host=%u\n",
        xh->controller_id,
        xh->host_id
    );

    return 0;
}

int xhci_usb_scan_ports(xhci_controller_id_t controller_id)
{
    if (controller_id >= XHCI_MAX_CONTROLLERS) {
        kprintf("[xhci-usb] invalid controller ID: %u\n",
                controller_id);
        return -1;
    }

    xhci_usb_host_t *xh = &xhci_usb_hosts[controller_id];

    if (!xh->initialized) {
        kprintf("[xhci-usb] controller %u not initialized\n",
                controller_id);
        return -2;
    }

    int total_ports = xhci_get_max_ports(controller_id);

    kprintf(
        "[xhci-usb] scan: controller=%u host=%u ports=%d\n",
        controller_id,
        xh->host_id,
        total_ports
    );

    if (total_ports <= 0)
        return -3;

    int detected = 0;

    for (int port = 0; port < total_ports; port++) {

        int connected = xhci_port_has_device(controller_id, port);

        if (connected <= 0)
            continue;

        int native_speed = xhci_port_speed(controller_id, port);
        uint8_t usb_speed = xhci_speed_to_usb(native_speed);

        kprintf(
            "[xhci-usb] port=%d connected speed=%d usb_speed=%u\n",
            port,
            native_speed,
            usb_speed
        );

        if (!usb_speed)
            continue;

        xh->native_port_speed[port] = (uint8_t)native_speed;

        int result = usb_core_enumerate_port(
            xh->host_id,
            (uint8_t)port,
            usb_speed
        );

        if (result == 0) {
            detected++;
            kprintf(
                "[xhci-usb] enumeration success: port=%d\n",
                port
            );
        } else {
            kprintf(
                "[xhci-usb] enumeration failed: port=%d error=%d\n",
                port,
                result
            );
        }
    }

    kprintf(
        "[xhci-usb] scan completed: controller=%u detected=%d\n",
        controller_id,
        detected
    );

    return detected;
}