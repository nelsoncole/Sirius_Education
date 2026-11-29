#include <kernel/lib/stdint.h>
#include <kernel/lib/stddef.h>
#include <kernel/klib.h>

#include <kernel/drivers/bus/usb/core/usb_core.h>
#include <kernel/drivers/bus/usb/class/storage/usb_storage.h>
#include <kernel/drivers/storage/block.h>

#define USB_BOT_CBW_SIGNATURE 0x43425355U
#define USB_BOT_CSW_SIGNATURE 0x53425355U
#define USB_BOT_CBW_SIZE 31U
#define USB_BOT_CSW_SIZE 13U
#define USB_STORAGE_TIMEOUT_MS 5000U
#define USB_STORAGE_MAX_TRANSFER (64U * 1024U)

#define USB_SCSI_TEST_UNIT_READY  0x00
#define USB_SCSI_INQUIRY          0x12
#define USB_SCSI_READ_CAPACITY10  0x25
#define USB_SCSI_READ_CAPACITY16  0x9E
#define USB_SCSI_READ10           0x28
#define USB_SCSI_WRITE10          0x2A
#define USB_SCSI_READ16           0x88
#define USB_SCSI_WRITE16          0x8A

typedef struct __attribute__((packed)) {
    uint32_t signature;
    uint32_t tag;
    uint32_t data_transfer_length;
    uint8_t flags;
    uint8_t lun;
    uint8_t cb_length;
    uint8_t command[16];
} usb_bot_cbw_t;

typedef struct __attribute__((packed)) {
    uint32_t signature;
    uint32_t tag;
    uint32_t residue;
    uint8_t status;
} usb_bot_csw_t;

static block_device_t usb_block_devices[BLOCK_MAX_DEVICES];
static uint8_t usb_block_used[BLOCK_MAX_DEVICES];
static usb_storage_device_t usb_storage_devices[USB_MAX_HOSTS][USB_MAX_DEVICES];

static uint32_t usb_read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint64_t usb_read_be64(const uint8_t *p)
{
    return ((uint64_t)usb_read_be32(p) << 32) | usb_read_be32(p + 4);
}

static void usb_write_be32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static void usb_write_be64(uint8_t *p, uint64_t value)
{
    usb_write_be32(p, (uint32_t)(value >> 32));
    usb_write_be32(p + 4, (uint32_t)value);
}

static void usb_storage_lock(usb_storage_device_t *device)
{
    while (__sync_lock_test_and_set(&device->io_lock, 1))
        __asm__ volatile("pause");
}

static void usb_storage_unlock(usb_storage_device_t *device)
{
    __sync_lock_release(&device->io_lock);
}

static int usb_storage_bulk(
    usb_storage_device_t *storage,
    uint8_t endpoint,
    void *buffer,
    uint32_t length
)
{
    if (!storage || !storage->transport_context ||
        !buffer || !length)
        return -1;

    usb_device_t *device =
        (usb_device_t *)storage->transport_context;

    if (!device->connected)
        return -1;

    usb_bus_t *bus = usb_core_get_bus_by_device(device);

    if (!bus || !bus->initialized ||
        !bus->ops || !bus->ops->bulk)
        return -1;

    int transferred = bus->ops->bulk(
        bus->host,
        device,
        endpoint,
        buffer,
        length,
        USB_STORAGE_TIMEOUT_MS
    );

    return transferred == (int)length ? 0 : -1;
}

static int usb_storage_scsi_command(usb_storage_device_t *device,
                                    const uint8_t *command,
                                    uint8_t command_length,
                                    void *data, uint32_t data_length,
                                    int direction_in)
{
    if (!device || !command || !command_length || command_length > 16 ||
        (data_length && !data))
        return -1;

    int result = -1;
    usb_bot_cbw_t cbw;
    usb_bot_csw_t csw;

    usb_storage_lock(device);
    memset(&cbw, 0, sizeof(cbw));
    memset(&csw, 0, sizeof(csw));

    uint32_t tag = ++device->next_tag;
    if (!tag)
        tag = ++device->next_tag;

    cbw.signature = USB_BOT_CBW_SIGNATURE;
    cbw.tag = tag;
    cbw.data_transfer_length = data_length;
    cbw.flags = direction_in ? 0x80 : 0;
    cbw.lun = device->lun;
    cbw.cb_length = command_length;
    memcpy(cbw.command, command, command_length);

    if (usb_storage_bulk(device, device->endpoint_out,
                        &cbw, USB_BOT_CBW_SIZE))
    {
        kprintf("[usb-storage] BOT CBW transfer failed\n");
        goto out;
    }

    if (data_length)
    {
        uint8_t endpoint = direction_in
            ? device->endpoint_in : device->endpoint_out;

        if (usb_storage_bulk(device, endpoint, data, data_length))
        {
            kprintf("[usb-storage] BOT DATA transfer failed: ep=0x%x len=%u\n",
                    endpoint, data_length);
            goto out;
        }
    }

    if (usb_storage_bulk(device, device->endpoint_in,
                        &csw, USB_BOT_CSW_SIZE))
    {
        kprintf("[usb-storage] BOT CSW transfer failed\n");
        goto out;
    }
    
    if (csw.signature != USB_BOT_CSW_SIGNATURE ||
        csw.tag != tag || csw.residue > data_length ||
        csw.status != 0 || csw.residue != 0)
        goto out;

    result = 0;

out:
    usb_storage_unlock(device);
    return result;
}

static int usb_storage_request_sense(usb_storage_device_t *device)
{
    uint8_t command[6] = {0};
    uint8_t response[18] = {0};

    command[0] = 0x03;
    command[4] = sizeof(response);

    int result = usb_storage_scsi_command(
        device,
        command,
        sizeof(command),
        response,
        sizeof(response),
        1
    );

    if (result < 0)
        return result;

    uint8_t sense_key = response[2] & 0x0F;
    uint8_t asc = response[12];
    uint8_t ascq = response[13];

    kprintf(
        "[usb-storage] SENSE: key=0x%x ASC=0x%x ASCQ=0x%x\n",
        sense_key, asc, ascq
    );

    return 0;
}

static int usb_storage_test_unit_ready(usb_storage_device_t *device)
{
    uint8_t command[6] = { USB_SCSI_TEST_UNIT_READY };

    int result = usb_storage_scsi_command(
        device,
        command,
        sizeof(command),
        NULL,
        0,
        0
    );

    if (result < 0)
    {
        kprintf("[usb-storage] TEST UNIT READY failed, requesting sense\n");
        usb_storage_request_sense(device);
        return -1;
    }

    return 0;
}

static int usb_storage_inquiry(usb_storage_device_t *device)
{
    uint8_t command[6] = {0};
    uint8_t response[36] = {0};

    command[0] = USB_SCSI_INQUIRY;
    command[4] = sizeof(response);

    return usb_storage_scsi_command(device, command, sizeof(command),
                                    response, sizeof(response), 1);
}

static int usb_storage_read_capacity(usb_storage_device_t *device)
{
    uint8_t command[10] = {0};
    uint8_t response[8] = {0};

    command[0] = USB_SCSI_READ_CAPACITY10;

    if (usb_storage_scsi_command(device, command, sizeof(command),
                                 response, sizeof(response), 1))
        return -1;

    uint32_t last_lba = usb_read_be32(response);
    uint32_t sector_size = usb_read_be32(response + 4);

    if (!sector_size)
        return -1;

    if (last_lba != 0xFFFFFFFFU) {
        device->total_sectors = (uint64_t)last_lba + 1;
        device->sector_size = sector_size;
        return 0;
    }

    uint8_t command16[16] = {0};
    uint8_t response16[32] = {0};

    command16[0] = USB_SCSI_READ_CAPACITY16;
    command16[1] = 0x10;
    usb_write_be32(command16 + 10, sizeof(response16));

    if (usb_storage_scsi_command(device, command16, sizeof(command16),
                                 response16, sizeof(response16), 1))
        return -1;

    uint64_t last_lba64 = usb_read_be64(response16);
    sector_size = usb_read_be32(response16 + 8);

    if (!sector_size || last_lba64 == UINT64_MAX)
        return -1;

    device->total_sectors = last_lba64 + 1;
    device->sector_size = sector_size;
    return 0;
}

static int usb_storage_rw(usb_storage_device_t *device, uint64_t lba,
                          uint32_t count, void *buffer, int write)
{
    if (!device || !buffer || !device->sector_size)
        return -1;

    if (!count)
        return 0;

    if (lba >= device->total_sectors ||
        count > device->total_sectors - lba)
        return -1;

    uint32_t max_sectors = USB_STORAGE_MAX_TRANSFER / device->sector_size;
    if (!max_sectors)
        return -1;

    uint8_t *ptr = (uint8_t *)buffer;

    while (count) {
        uint32_t chunk = count > max_sectors ? max_sectors : count;
        uint32_t bytes = chunk * device->sector_size;
        uint8_t command[16] = {0};
        uint8_t command_length;

        if (lba <= 0xFFFFFFFFULL && chunk <= 0xFFFFU) {
            command[0] = write ? USB_SCSI_WRITE10 : USB_SCSI_READ10;
            usb_write_be32(command + 2, (uint32_t)lba);
            command[7] = (uint8_t)(chunk >> 8);
            command[8] = (uint8_t)chunk;
            command_length = 10;
        } else {
            command[0] = write ? USB_SCSI_WRITE16 : USB_SCSI_READ16;
            usb_write_be64(command + 2, lba);
            usb_write_be32(command + 10, chunk);
            command_length = 16;
        }

        if (usb_storage_scsi_command(device, command, command_length,
                                     ptr, bytes, write ? 0 : 1))
            return -1;

        ptr += bytes;
        lba += chunk;
        count -= chunk;
    }

    return 0;
}

int usb_storage_read(usb_storage_device_t *device, uint64_t lba,
                     uint32_t count, void *buffer)
{
    return usb_storage_rw(device, lba, count, buffer, 0);
}

int usb_storage_write(usb_storage_device_t *device, uint64_t lba,
                      uint32_t count, void *buffer)
{
    return usb_storage_rw(device, lba, count, buffer, 1);
}

static int usb_block_read(block_device_t *block, uint64_t lba,
                          uint32_t count, void *buffer)
{
    if (!block || !block->private_data)
        return -1;

    return usb_storage_read((usb_storage_device_t *)block->private_data,
                            lba, count, buffer);
}

static int usb_block_write(block_device_t *block, uint64_t lba,
                           uint32_t count, void *buffer)
{
    if (!block || !block->private_data)
        return -1;

    return usb_storage_write((usb_storage_device_t *)block->private_data,
                             lba, count, buffer);
}

int usb_storage_register_block(usb_storage_device_t *device)
{
    if (!device || device->block_registered ||
        !device->total_sectors || !device->sector_size)
        return -1;

    int slot = -1;
    for (int i = 0; i < BLOCK_MAX_DEVICES; i++) {
        if (!usb_block_used[i]) {
            slot = i;
            break;
        }
    }

    if (slot < 0)
        return -1;

    block_device_t *block = &usb_block_devices[slot];
    memset(block, 0, sizeof(*block));

    block->name[0] = 'u';
    block->name[1] = 's';
    block->name[2] = 'b';
    block->name[3] = '0' + (char)(slot % 10);
    block->name[4] = '\0';
    block->total_sectors = device->total_sectors;
    block->sector_size = device->sector_size;
    block->read_blocks = usb_block_read;
    block->write_blocks = usb_block_write;
    block->private_data = device;
    block->is_raw = 1;

    int id = register_block_device(block);
    if (id < 0) {
        memset(block, 0, sizeof(*block));
        return -1;
    }

    block->id = (uint32_t)id;
    device->block_id = (uint32_t)id;
    device->block_registered = 1;
    usb_block_used[slot] = 1;

    kprintf("[usb-storage] registered %s (ID %u)\n",
            block->name, block->id);

    kprintf("[USB-STORAGE] Disco '%s' Registado (ID: %u)\n"
                "       Modelo: %s\n"
                "       S/N:    %s\n"
                "       Tam:    %lu setores (~%lu MB)\n",
                block->name, block->id, "", "", 
                (unsigned long)device->total_sectors,
                (unsigned long)((device->total_sectors * device->sector_size) / (1024 * 1024)));

    return 0;
}

int usb_storage_probe(usb_storage_device_t *device)
{
    if (!device || !device->device_id ||
        !device->endpoint_in || !device->endpoint_out ||
        !device->max_packet_in || !device->max_packet_out ||
        !device->transport_context)
        return -1;

    device->next_tag = 1;
    device->io_lock = 0;

    if (usb_storage_inquiry(device))
    {
        kprintf("[usb-storage] INQUIRY failed\n");
        return -2;
    }

    if (usb_storage_test_unit_ready(device))
    {
        kprintf("[usb-storage] TEST UNIT READY failed\n");
        return -3;
    }

    if (usb_storage_read_capacity(device))
    {
        kprintf("[usb-storage] READ CAPACITY failed\n");
        return -4;
    }

    kprintf("[usb-storage] device %u: %llu sectors, sector size %u\n",
            device->device_id,
            (unsigned long long)device->total_sectors,
            device->sector_size);

    return usb_storage_register_block(device);
}

static int usb_mass_storage_class_probe(
    usb_bus_t *bus,
    usb_device_t *device
)
{
    if (!bus || !device || !bus->initialized)
        return -1;

    if (!device->connected || !device->configured)
        return -1;

    if (device->interface_class != USB_CLASS_MASS_STORAGE)
        return -1;

    if (bus->host_id >= USB_MAX_HOSTS)
        return -1;

    int device_index = -1;

    for (int i = 0; i < USB_MAX_DEVICES; i++)
    {
        if (&bus->devices[i] == device)
        {
            device_index = i;
            break;
        }
    }

    if (device_index < 0)
        return -1;

    usb_storage_device_t *storage =
        &usb_storage_devices[bus->host_id][device_index];

    if (storage->block_registered)
        return 0;

    memset(storage, 0, sizeof(*storage));

    storage->device_id = device->address;
    storage->lun = 0;
    storage->transport_context = device;

    for (uint8_t i = 0; i < device->endpoint_count; i++)
    {
        if ((device->endpoint_attributes[i] & 0x03) != USB_ENDPOINT_BULK)
            continue;

        if (device->endpoint_in[i])
        {
            storage->endpoint_in = device->endpoint_in[i];
            storage->max_packet_in = device->endpoint_packet[i];
        }

        if (device->endpoint_out[i])
        {
            storage->endpoint_out = device->endpoint_out[i];
            storage->max_packet_out = device->endpoint_packet[i];
        }
    }

    if (!storage->endpoint_in || !storage->endpoint_out)
        return -1;

    if (!storage->max_packet_in || !storage->max_packet_out)
        return -1;

    kprintf(
        "[usb-storage] probing device=%u IN=0x%x OUT=0x%x\n",
        storage->device_id,
        storage->endpoint_in,
        storage->endpoint_out
    );

    int result = usb_storage_probe(storage);

    if (result < 0)
    {
        kprintf("[usb-storage] probe failed: device=%u\n",
                storage->device_id);

        memset(storage, 0, sizeof(*storage));
        return result;
    }

    return 0;
}

static void usb_mass_storage_class_remove(
    usb_bus_t *bus,
    usb_device_t *device
)
{
    if (!bus || !device || bus->host_id >= USB_MAX_HOSTS)
        return;

    for (int i = 0; i < USB_MAX_DEVICES; i++)
    {
        if (&bus->devices[i] != device)
            continue;

        usb_storage_device_t *storage =
            &usb_storage_devices[bus->host_id][i];

        storage->transport_context = NULL;

        kprintf("[usb-storage] device removed: %u\n",
                storage->device_id);

        return;
    }
}

int usb_storage_class_init(void)
{
    int result = usb_core_register_class_driver(
        USB_CLASS_MASS_STORAGE,
        usb_mass_storage_class_probe,
        usb_mass_storage_class_remove
    );

    if (result < 0)
    {
        kprintf("[USB] Failed to register Mass Storage: %d\n", result);
        return result;
    }

    kprintf("[USB] Mass Storage class registered.\n");

    return 0;
}