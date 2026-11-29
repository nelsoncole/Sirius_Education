#ifndef USB_STORAGE_H
#define USB_STORAGE_H

#include <kernel/lib/stdint.h>
#include <kernel/lib/stddef.h>

typedef struct usb_storage_device {
    uint8_t device_id;
    uint8_t lun;
    uint8_t endpoint_in;
    uint8_t endpoint_out;
    uint16_t max_packet_in;
    uint16_t max_packet_out;
    uint32_t sector_size;
    uint32_t next_tag;
    uint64_t total_sectors;
    void *transport_context;
    volatile uint32_t io_lock;
    uint32_t block_id;
    uint8_t block_registered;
} usb_storage_device_t;

int usb_storage_probe(usb_storage_device_t *device);
int usb_storage_read(usb_storage_device_t *device,
                     uint64_t lba, uint32_t count, void *buffer);
int usb_storage_write(usb_storage_device_t *device,
                      uint64_t lba, uint32_t count, void *buffer);
int usb_storage_register_block(usb_storage_device_t *device);

int usb_storage_class_init(void);

#endif