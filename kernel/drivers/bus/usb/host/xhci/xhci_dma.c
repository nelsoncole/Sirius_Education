#include <kernel/drivers/bus/usb/host/xhci/xhci.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci_dma.h>
#include <kernel/kvmm.h>
#include <kernel/klib.h>

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096UL
#endif

uint64_t xhci_dma_alloc(xhci_controller_t *xhci, size_t size)
{
    if (!size || size > (size_t)-1 - (PAGE_SIZE - 1))
        return 0;

    size_t dma_size = (size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    if (dma_size > (size_t)-1 - (PAGE_SIZE - 1))
        return 0;

    size_t allocation_size = dma_size + PAGE_SIZE - 1;
    void *allocation = pool_alloc(allocation_size);
    if (!allocation)
        return 0;

    uintptr_t aligned_virt = ((uintptr_t)allocation + PAGE_SIZE - 1) &
                             ~((uintptr_t)PAGE_SIZE - 1);
    uint64_t phys = (uint64_t)vmm_get_physical(aligned_virt);

    if (!phys || (phys & (PAGE_SIZE - 1)) ||
        (!xhci->has_64bit && (phys > 0xFFFFFFFFULL ||
         dma_size - 1 > 0xFFFFFFFFULL - phys))) {
        pool_free(allocation, allocation_size);
        return 0;
    }

    size_t slot;
    for (slot = 0; slot < XHCI_DMA_ALLOCATION_MAX; slot++) {
        if (!xhci->dma_allocations[slot].used)
            break;
    }

    if (slot == XHCI_DMA_ALLOCATION_MAX) {
        pool_free(allocation, allocation_size);
        return 0;
    }

    memset((void *)aligned_virt, 0, dma_size);

    xhci->dma_allocations[slot].phys = phys;
    xhci->dma_allocations[slot].virt = (void *)aligned_virt;
    xhci->dma_allocations[slot].allocation = allocation;
    xhci->dma_allocations[slot].allocation_size = allocation_size;
    xhci->dma_allocations[slot].size = dma_size;
    xhci->dma_allocations[slot].used = 1;

    return phys;
}

void *xhci_dma_virt(xhci_controller_t *xhci, uint64_t phys)
{
    if (!phys)
        return NULL;

    for (size_t i = 0; i < XHCI_DMA_ALLOCATION_MAX; i++) {
        if (xhci->dma_allocations[i].used &&
            xhci->dma_allocations[i].phys == phys)
            return xhci->dma_allocations[i].virt;
    }

    return NULL;
}

void xhci_dma_free(xhci_controller_t *xhci, uint64_t phys)
{
    if (!phys)
        return;

    for (size_t i = 0; i < XHCI_DMA_ALLOCATION_MAX; i++) {
        xhci_dma_allocation_t *a = &xhci->dma_allocations[i];
        if (a->used && a->phys == phys) {
            pool_free(a->allocation, a->allocation_size);
            memset(a, 0, sizeof(*a));
            return;
        }
    }
}