#ifndef _XHCI_DMA_H_
#define _XHCI_DMA_H_

#include <kernel/drivers/bus/usb/host/xhci/xhci.h>

uint64_t xhci_dma_alloc(xhci_controller_t *xhci, size_t size);
void *xhci_dma_virt(xhci_controller_t *xhci, uint64_t phys);
void xhci_dma_free(xhci_controller_t *xhci, uint64_t phys);

#endif