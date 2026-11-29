#include <kernel/lib/stdint.h>
#include <kernel/lib/string.h>

#include <kernel/drivers/bus/usb/core/usb_core.h>
#include <kernel/klib.h>

static uint16_t usb_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint16_t usb_initial_ep0_packet(uint8_t speed)
{
    switch (speed) {
        case 1:
        case 2:
            return 8;

        case 3:
            return 64;

        case 4:
            return 512;

        default:
            return 0;
    }
}

static uint16_t usb_get_ep0_packet_size(const usb_device_t *dev)
{
    if (dev->speed == 4)
        return 512;

    return dev->descriptor.max_packet0;
}

static int usb_read_descriptors(
    usb_bus_t *bus,
    usb_device_t *dev,
    uint8_t *config,
    uint16_t *config_len
)
{
    if (!bus || !bus->ops || !bus->ops->control ||
        !dev || !config || !config_len)
        return -1;

    uint8_t device_header[8] = {0};

    int rc = bus->ops->control(
        bus->host,
        dev,
        USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
        USB_REQ_GET_DESCRIPTOR,
        (USB_DESC_DEVICE << 8),
        0,
        device_header,
        sizeof(device_header),
        1000
    );

    if (rc < 0) {
        kprintf("[usb-enum] Device header transfer failed: %d\n", rc);
        return -2;
    }

    if (rc != sizeof(device_header)) {
        kprintf("[usb-enum] Incomplete device header: %d/8\n", rc);
        return -3;
    }

    if (device_header[0] < 8 ||
        device_header[1] != USB_DESC_DEVICE)
        return -4;

    dev->descriptor.max_packet0 = device_header[7];

    uint16_t actual_ep0_packet =
        usb_get_ep0_packet_size(dev);

    if (!actual_ep0_packet)
        return -5;

    uint16_t initial_ep0_packet =
        usb_initial_ep0_packet(dev->speed);

    if (actual_ep0_packet != initial_ep0_packet) {
        if (!bus->ops->update_ep0_packet)
            return -6;

        rc = bus->ops->update_ep0_packet(
            bus->host,
            dev,
            actual_ep0_packet
        );

        if (rc < 0) {
            kprintf("[usb-enum] EP0 update failed: %d\n", rc);
            return -7;
        }
    }

    memset(&dev->descriptor, 0, sizeof(dev->descriptor));

    rc = bus->ops->control(
        bus->host,
        dev,
        USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
        USB_REQ_GET_DESCRIPTOR,
        (USB_DESC_DEVICE << 8),
        0,
        &dev->descriptor,
        sizeof(usb_device_descriptor_t),
        1000
    );

    if (rc < 0) {
        kprintf("[usb-enum] Full device descriptor failed: %d\n", rc);
        return -8;
    }

    if (rc != sizeof(usb_device_descriptor_t))
        return -9;

    if (dev->descriptor.length <
            sizeof(usb_device_descriptor_t) ||
        dev->descriptor.descriptor_type != USB_DESC_DEVICE)
        return -10;

    if (dev->descriptor.max_packet0 != device_header[7])
        return -11;

    uint8_t config_header[9] = {0};

    rc = bus->ops->control(
        bus->host,
        dev,
        USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
        USB_REQ_GET_DESCRIPTOR,
        (USB_DESC_CONFIGURATION << 8),
        0,
        config_header,
        sizeof(config_header),
        1000
    );

    if (rc < 0) {
        kprintf("[usb-enum] Configuration header failed: %d\n", rc);
        return -12;
    }

    if (rc != sizeof(config_header))
        return -13;

    if (config_header[0] < 9 ||
        config_header[1] != USB_DESC_CONFIGURATION)
        return -14;

    uint16_t total_length = usb_le16(&config_header[2]);

    if (total_length < sizeof(usb_configuration_descriptor_t) ||
        total_length > USB_MAX_CONFIG_SIZE)
        return -15;

    memset(config, 0, total_length);

    rc = bus->ops->control(
        bus->host,
        dev,
        USB_DIR_IN | USB_TYPE_STANDARD | USB_RECIP_DEVICE,
        USB_REQ_GET_DESCRIPTOR,
        (USB_DESC_CONFIGURATION << 8),
        0,
        config,
        total_length,
        2000
    );

    if (rc < 0) {
        kprintf("[usb-enum] Configuration descriptor failed: %d\n", rc);
        return -16;
    }

    if (rc < total_length) {
        kprintf(
            "[usb-enum] Incomplete configuration: received=%d expected=%u\n",
            rc,
            total_length
        );
        return -17;
    }

    if (config[0] < sizeof(usb_configuration_descriptor_t) ||
        config[1] != USB_DESC_CONFIGURATION)
        return -18;

    if (usb_le16(&config[2]) != total_length)
        return -19;

    *config_len = total_length;

    kprintf(
        "[usb-enum] descriptors read: address=%u VID=%04x PID=%04x config_size=%u\n",
        dev->address,
        dev->descriptor.vendor_id,
        dev->descriptor.product_id,
        total_length
    );

    return 0;
}

static int usb_parse_configuration(
    usb_device_t *dev,
    const uint8_t *buf,
    uint16_t len
)
{
    if (!dev || !buf || len < 9)
        return -1;

    uint16_t off = 0;

    uint8_t current_interface = 0;
    uint8_t selected_interface = 0;
    uint8_t interface_found = 0;

    dev->endpoint_count = 0;

    dev->interface_class = 0;
    dev->interface_subclass = 0;
    dev->interface_protocol = 0;

    memset(dev->endpoint_in, 0, sizeof(dev->endpoint_in));
    memset(dev->endpoint_out, 0, sizeof(dev->endpoint_out));
    memset(dev->endpoint_attributes, 0,
           sizeof(dev->endpoint_attributes));
    memset(dev->endpoint_packet, 0,
           sizeof(dev->endpoint_packet));

    while (off + 2 <= len) {
        uint8_t dlen = buf[off];
        uint8_t dtype = buf[off + 1];

        if (dlen < 2 || off + dlen > len)
            return -2;

        if (dtype == USB_DESC_INTERFACE) {
            if (dlen < 9)
                return -3;

            current_interface = buf[off + 2];

            if (!interface_found) {
                selected_interface = current_interface;

                dev->interface_class = buf[off + 5];
                dev->interface_subclass = buf[off + 6];
                dev->interface_protocol = buf[off + 7];

                interface_found = 1;
            }
        }
        else if (dtype == USB_DESC_ENDPOINT) {
            if (dlen < 7)
                return -4;

            if (!interface_found ||
                current_interface != selected_interface)
                goto next_descriptor;

            uint8_t address = buf[off + 2];
            uint8_t endpoint_number = address & 0x0F;
            uint8_t attributes = buf[off + 3] & 0x03;
            uint16_t packet = usb_le16(&buf[off + 4]) & 0x07FF;

            if (!endpoint_number || !packet)
                return -5;

            if (dev->endpoint_count >= USB_MAX_ENDPOINTS)
                return -6;

            uint8_t n = dev->endpoint_count;

            if (address & USB_DIR_IN)
                dev->endpoint_in[n] = address;
            else
                dev->endpoint_out[n] = address;

            dev->endpoint_attributes[n] = attributes;
            dev->endpoint_packet[n] = packet;

            dev->endpoint_count++;
        }

next_descriptor:
        off += dlen;
    }

    if (!interface_found)
        return -7;

    kprintf(
        "[usb-enum] interface: class=%02x subclass=%02x protocol=%02x endpoints=%u\n",
        dev->interface_class,
        dev->interface_subclass,
        dev->interface_protocol,
        dev->endpoint_count
    );

    return 0;
}

static void usb_release_failed_device(
    usb_bus_t *bus,
    usb_device_t *dev
)
{
    if (!dev)
        return;

    if (bus && bus->ops && bus->ops->release_device &&
        (dev->slot_id || dev->address)) {
        bus->ops->release_device(bus->host, dev);
    }

    memset(dev, 0, sizeof(*dev));
}

int usb_enumerate_device(
    usb_bus_t *bus,
    uint8_t root_port,
    uint8_t speed,
    usb_device_t **out_device
)
{
    if (out_device)
        *out_device = NULL;

    if (!bus || !bus->initialized || !bus->host ||
        !bus->ops || !bus->ops->control ||
        !bus->ops->address_device ||
        !bus->ops->configure_endpoints)
        return -1;

    if (bus->device_count >= USB_MAX_DEVICES)
        return -2;

    uint16_t ep0_packet = usb_initial_ep0_packet(speed);

    if (!ep0_packet)
        return -3;

    kprintf(
        "[usb-enum] start: host=%u root_port=%u speed=%u\n",
        bus->host_id,
        root_port,
        speed
    );

    if (bus->ops->reset_port) {
        int rc = bus->ops->reset_port(bus->host, root_port);

        if (rc < 0) {
            kprintf(
                "[usb-enum] port reset failed: host=%u port=%u error=%d\n",
                bus->host_id,
                root_port,
                rc
            );
            return -4;
        }
    }

    usb_device_t *dev = &bus->devices[bus->device_count];

    memset(dev, 0, sizeof(*dev));

    dev->port_number = root_port;
    dev->speed = speed;
    dev->connected = 1;

    /*
     * SuperSpeed: bMaxPacketSize0 contém o expoente 9.
     * O xHCI converte esse valor para 512 bytes.
     */
    dev->descriptor.max_packet0 =
        (speed == 4) ? 9 : (uint8_t)ep0_packet;

    /*
     * O xHCI executa Enable Slot e Address Device.
     * A porta é passada em índice zero-based.
     * O xHCI converte-a para root port físico no Slot Context.
     */
    int rc = bus->ops->address_device(bus->host, dev);

    if (rc < 0) {
        kprintf(
            "[usb-enum] Address Device failed: host=%u port=%u error=%d\n",
            bus->host_id,
            root_port,
            rc
        );

        usb_release_failed_device(bus, dev);
        return -5;
    }

    kprintf(
        "[usb-enum] addressed: host=%u port=%u address=%u slot=%u\n",
        bus->host_id,
        root_port,
        dev->address,
        dev->slot_id
    );

    uint8_t config[USB_MAX_CONFIG_SIZE];
    uint16_t config_len = 0;

    memset(config, 0, sizeof(config));

    rc = usb_read_descriptors(
        bus,
        dev,
        config,
        &config_len
    );

    if (rc < 0) {
        kprintf("[usb-enum] descriptor stage failed: %d\n", rc);
        usb_release_failed_device(bus, dev);
        return -6;
    }

    usb_configuration_descriptor_t *cd =
        (usb_configuration_descriptor_t *)config;

    if (cd->descriptor_type != USB_DESC_CONFIGURATION ||
        cd->length < sizeof(usb_configuration_descriptor_t)) {
        usb_release_failed_device(bus, dev);
        return -7;
    }

    if (!cd->configuration_value) {
        usb_release_failed_device(bus, dev);
        return -8;
    }

    uint8_t configuration_value = cd->configuration_value;

    rc = usb_parse_configuration(
        dev,
        config,
        config_len
    );

    if (rc < 0) {
        kprintf("[usb-enum] configuration parsing failed: %d\n", rc);
        usb_release_failed_device(bus, dev);
        return -9;
    }

    rc = bus->ops->configure_endpoints(
        bus->host,
        dev,
        config,
        config_len
    );

    if (rc < 0) {
        kprintf("[usb-enum] endpoint configuration failed: %d\n", rc);
        usb_release_failed_device(bus, dev);
        return -10;
    }

    rc = bus->ops->control(
        bus->host,
        dev,
        USB_TYPE_STANDARD | USB_RECIP_DEVICE,
        USB_REQ_SET_CONFIGURATION,
        configuration_value,
        0,
        NULL,
        0,
        1000
    );

    if (rc < 0) {
        kprintf("[usb-enum] SET_CONFIGURATION failed: %d\n", rc);
        usb_release_failed_device(bus, dev);
        return -11;
    }

    dev->configuration = configuration_value;
    dev->configured = 1;

    dev->is_hub =
        (dev->interface_class == USB_CLASS_HUB);

    bus->device_count++;

    if (out_device)
        *out_device = dev;

    kprintf(
        "[usb-enum] completed: host=%u address=%u slot=%u port=%u\n",
        bus->host_id,
        dev->address,
        dev->slot_id,
        dev->port_number
    );

    if (bus->ops->device_added)
        bus->ops->device_added(dev);

    if (dev->is_hub)
        usb_hub_initialize(bus, dev);

    return 0;
}
