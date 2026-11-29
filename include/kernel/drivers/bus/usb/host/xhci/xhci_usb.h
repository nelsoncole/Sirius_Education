#ifndef _XHCI_USB_H_
#define _XHCI_USB_H_

#include <kernel/drivers/bus/usb/host/xhci/xhci.h>

int xhci_usb_init(pci_device_t *dev);

int xhci_usb_scan_ports(
    xhci_controller_id_t controller_id
);

#endif