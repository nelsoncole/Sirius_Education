/*
 * ============================================================================
 *        Project: Sirius_Education
 *       Filename: usb.c
 *    Description: Implementacao do subsistema USB. Responsavel por identificar
 *                 os controladores USB registados no barramento PCI e
 *                 inicializar os controladores xHCI suportados.
 *
 *         Author: Nelson Cole
 *   Created Date: 26/11/2026
 *
 *    Modified By: Nelson Cole
 *  Modified Date: 26/11/2026
 *
 *        License: MIT
 * ============================================================================
 */
#include <kernel/drivers/bus/usb/usb.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci_usb.h>
#include <kernel/drivers/bus/usb/class/storage/usb_storage.h>
#include <kernel/drivers/bus/usb/core/usb_core.h>
#include <kernel/klib.h>

static int usb_subsystem_init(void)
{
    int result = usb_core_init();

    if (result < 0)
        return result;

    result = usb_storage_class_init();

    if (result < 0)
        return result;

    return 0;
}

int usb_init(pci_device_t *dev)
{
    if (!dev)
        return -1;

    switch (dev->prog_if)
    {
        case PCI_USB_XHCI:
        {
            kprintf("[USB] Controlador xHCI encontrado.\n");

            int rc = xhci_usb_init(dev);

            if (rc < 0) {
                kprintf("[USB] Falha ao inicializar xHCI: %d\n", rc);
                return -1;
            }

            int controller_id = xhci_get_controller_id(dev);

            if (controller_id < 0) {
                kprintf("[USB] Falha ao obter ID do controlador.\n");
                return -1;
            }

            kprintf("[USB] xHCI inicializado: controller=%u\n",
                    controller_id);

            rc = xhci_usb_scan_ports(
                (xhci_controller_id_t)controller_id
            );

            if (rc < 0) {
                kprintf("[USB] Falha ao enumerar dispositivos USB: %d\n", rc);
                return -1;
            }

            kprintf("[USB] Enumeracao USB concluida. Dispositivos: %d\n", rc);
            return 0;
        }

        default:
            kprintf("[USB] Interface USB nao suportada: 0x%x\n",
                    dev->prog_if);
            return -1;
    }
}

void usb_driver_init(void)
{
    if (usb_subsystem_init() < 0)
    {
        kprintf("[USB] Falha ao inicializar subsistema USB.\n");
        return;
    }

    pci_load_devices_by_class(
        PCI_CLASS_SERIAL_BUS,
        PCI_SUBCLASS_USB,
        usb_init
    );
}