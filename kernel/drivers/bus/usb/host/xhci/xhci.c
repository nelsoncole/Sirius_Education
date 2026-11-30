#include <kernel/drivers/bus/pci/pci.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci_regs.h>
#include <kernel/drivers/bus/usb/host/xhci/xhci_dma.h>
#include <kernel/arch/x86_64/kapi/irq.h>
#include <kernel/arch/x86_64/kapi/timer.h>
#include <kernel/klib.h>
#include <kernel/kvmm.h>

#ifndef PAGE_SIZE
#define PAGE_SIZE 4096UL
#endif

static xhci_controller_t xhci_controllers[XHCI_MAX_CONTROLLERS];
static uint64_t xhci_intr_trb_phys[XHCI_MAX_CONTROLLERS][XHCI_MAX_DEVS][32];

static xhci_controller_t *xhci_controller_get(uint8_t id)
{
    if (id >= XHCI_MAX_CONTROLLERS)
        return NULL;

    xhci_controller_t *controller = &xhci_controllers[id];
    if (!controller->in_use || !controller->initialized)
        return NULL;

    return controller;
}

static int xhci_controller_id_from_ptr(xhci_controller_t *controller)
{
    if (!controller)
        return -1;

    for (int i = 0; i < XHCI_MAX_CONTROLLERS; ++i) {
        if (&xhci_controllers[i] == controller && controller->in_use)
            return i;
    }

    return -1;
}

int xhci_get_controller_id(pci_device_t *dev)
{
    if (!dev)
        return -1;

    for (int i = 0; i < XHCI_MAX_CONTROLLERS; ++i) {
        if (xhci_controllers[i].in_use && xhci_controllers[i].initialized &&
            xhci_controllers[i].pci == dev)
            return i;
    }

    return -1;
}

static void xhci_abort_init(xhci_controller_t *controller)
{
    if (!controller)
        return;

    for (size_t i = 0; i < XHCI_DMA_ALLOCATION_MAX; ++i) {
        xhci_dma_allocation_t *a = &controller->dma_allocations[i];
        if (a->used) {
            pool_free(a->allocation, a->allocation_size);
            memset(a, 0, sizeof(*a));
        }
    }

    memset(controller, 0, sizeof(*controller));
}

static uint32_t cap_rd32(xhci_controller_t *controller, uint32_t off)
{
    return *(volatile uint32_t *)(controller->cap_regs + off);
}

static uint8_t cap_rd8(xhci_controller_t *controller, uint32_t off)
{
    return *(volatile uint8_t *)(controller->cap_regs + off);
}

static uint16_t cap_rd16(xhci_controller_t *controller, uint32_t off)
{
    return *(volatile uint16_t *)(controller->cap_regs + off);
}

static uint32_t op_rd(xhci_controller_t *controller, uint32_t off)
{
    return controller->op_regs[off / 4];
}

static void op_wr(xhci_controller_t *controller, uint32_t off, uint32_t val)
{
    controller->op_regs[off / 4] = val;
}

static uint32_t rt_rd(xhci_controller_t *controller, uint32_t off)
{
    return controller->rt_regs[off / 4];
}

static void rt_wr(xhci_controller_t *controller, uint32_t off, uint32_t val)
{
    controller->rt_regs[off / 4] = val;
}

static void db_wr(xhci_controller_t *controller, int slot, uint32_t val)
{
    controller->db_regs[slot] = val;
}

static void op_wr64(xhci_controller_t *controller, uint32_t off, uint64_t val)
{
    op_wr(controller, off, (uint32_t)val);
    op_wr(controller, off + 4, (uint32_t)(val >> 32));
}

static void rt_wr64(xhci_controller_t *controller, uint32_t off, uint64_t val)
{
    rt_wr(controller, off, (uint32_t)val);
    rt_wr(controller, off + 4, (uint32_t)(val >> 32));
}

static uint32_t xhci_mfindex(xhci_controller_t *controller) { return controller->rt_regs ? rt_rd(controller, XHCI_RT_MFINDEX) : 0; }

static uint32_t xhci_frame_now(xhci_controller_t *controller) { return (xhci_mfindex(controller) >> 3) & 0x7FF; }
static uint32_t xhci_uframe_now(xhci_controller_t *controller) { return xhci_mfindex(controller) & 0x7; }

uint32_t xhci_isoc_last_frames(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;
 return controller->last_stream_frames; }
int xhci_isoc_clock_live(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;
 return controller->isoc_clock_live; }

void xhci_isoc_stats(uint8_t controller_id, uint32_t *submitted, uint32_t *completed,
                     uint32_t *overruns, uint32_t *underruns,
                     uint32_t *timeouts) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return;

    if (submitted) *submitted = controller->isoc_pkts_submitted;
    if (completed) *completed = controller->isoc_pkts_completed;
    if (overruns)  *overruns  = controller->isoc_overruns;
    if (underruns) *underruns = controller->isoc_underruns;
    if (timeouts)  *timeouts  = controller->isoc_timeouts;
}

static inline uint32_t port_rd(xhci_controller_t *controller, int port) {
    return op_rd(controller, XHCI_PORT_OFFSET + port * XHCI_PORT_STRIDE);
}
static inline void port_wr(xhci_controller_t *controller, int port, uint32_t val) {
    op_wr(controller, XHCI_PORT_OFFSET + port * XHCI_PORT_STRIDE, val);
}

static int xhci_wait_port_clear(xhci_controller_t *controller, int port, uint32_t mask, uint32_t timeout_ms) {
    uint32_t elapsed_ms = 0;

    while (port_rd(controller, port) & mask) {
        if (elapsed_ms >= timeout_ms)
            return -1;

        mdelay(1);
        elapsed_ms++;
    }

    return 0;
}

static const char *speed_name(int speed) {
    switch (speed) {
    case XHCI_SPEED_FULL:  return "full-speed (12 Mbps)";
    case XHCI_SPEED_LOW:   return "low-speed (1.5 Mbps)";
    case XHCI_SPEED_HIGH:  return "high-speed (480 Mbps)";
    case XHCI_SPEED_SUPER: return "super-speed (5 Gbps)";
    default: return "unknown";
    }
}

static void xhci_irq_handler(void)
{
    for (int i = 0; i < XHCI_MAX_CONTROLLERS; ++i) {
        xhci_controller_t *c = &xhci_controllers[i];
        if (!c->in_use || !c->op_regs || !c->rt_regs)
            continue;

        uint32_t sts = c->op_regs[XHCI_OP_USBSTS / 4];
        if (!(sts & XHCI_USBSTS_EINT))
            continue;

        c->irq_count++;

        int port_changed = (sts & XHCI_USBSTS_PCD) ? 1 : 0;
        if (!port_changed && c->event_ring) {
            const xhci_trb_t *head = &c->event_ring[c->event_ring_idx];
            if ((head->flags & XHCI_TRB_CYCLE) == (uint32_t)c->event_ring_cycle &&
                ((head->flags >> XHCI_TRB_TYPE_SHIFT) & 0x3F) == XHCI_TRB_PORT_STATUS_CHANGE)
                port_changed = 1;
        }

        if (port_changed) {
            c->irq_pcd++;
            c->port_change_pending = 1;
        }

        c->op_regs[XHCI_OP_USBSTS / 4] =
            sts & (XHCI_USBSTS_EINT | XHCI_USBSTS_PCD |
                   XHCI_USBSTS_HSE | XHCI_USBSTS_HCE);

        uint32_t iman = c->rt_regs[XHCI_RT_IR_IMAN(0) / 4];
        c->rt_regs[XHCI_RT_IR_IMAN(0) / 4] = iman | XHCI_IR_IMAN_IP;
        c->irq_events++;
    }
}

uint32_t xhci_irq_taken(uint8_t controller_id)      {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;
 return controller->irq_count; }

int xhci_take_port_change(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;

    if (!controller->port_change_pending) return 0;
    controller->port_change_pending = 0;
    return 1;
}
uint32_t xhci_irq_port_changes(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;
 return controller->irq_pcd; }
int      xhci_irq_line_number(uint8_t controller_id)  {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;
 return (int)controller->irq_line; }

int xhci_init(pci_device_t *dev) {
    if (!dev || dev->class_code != PCI_CLASS_SERIAL_BUS ||
        dev->subclass_code != PCI_SUBCLASS_USB || dev->prog_if != PCI_USB_XHCI)
        return -1;

    for (int i = 0; i < XHCI_MAX_CONTROLLERS; ++i) {
        if (xhci_controllers[i].in_use && xhci_controllers[i].pci == dev)
            return xhci_controllers[i].initialized ? 0 : -1;
    }

    xhci_controller_t *controller = NULL;
    for (int i = 0; i < XHCI_MAX_CONTROLLERS; ++i) {
        if (!xhci_controllers[i].in_use) {
            controller = &xhci_controllers[i];
            break;
        }
    }
    if (!controller)
        return -1;

    memset(controller, 0, sizeof(*controller));
    controller->in_use = 1;
    controller->pci = dev;
    controller->irq_line = 0xFF;
    controller->context_size = 32;
    controller->cmd_ring_cycle = 1;
    controller->event_ring_cycle = 1;

    controller->pci_bus = dev->address.bus;
    controller->pci_dev = dev->address.device;
    controller->pci_func = dev->address.function;

    kprintf("[xhci] controller at PCI %u:%u.%u\n",
            controller->pci_bus, controller->pci_dev, controller->pci_func);

    pci_enable_mmio_busmastering(dev);

    uint32_t bar0 = dev->bar[0];
    if (!bar0 || (bar0 & 1u)) {
        kprintf("[xhci] invalid or I/O BAR0\\n");
        xhci_abort_init(controller);
        return -1;
    }

    uint64_t mmio_phys = (uint64_t)(bar0 & ~0xFu);
    if ((bar0 & 0x6u) == 0x4u)
        mmio_phys |= (uint64_t)dev->bar[1] << 32;

    volatile uint8_t *mmio = (volatile uint8_t *)
        vmm_map_device((unsigned long)mmio_phys, 0x10000UL);
    if (!mmio) {
        kprintf("[xhci] failed to map MMIO\\n");
        xhci_abort_init(controller);
        return -1;
    }
    controller->mmio = mmio;
    controller->mmio_phys = mmio_phys;
    controller->cap_regs = mmio;
    

    uint32_t cap0 = cap_rd32(controller, XHCI_CAP_CAPLENGTH);
    controller->op_offset = cap0 & 0xFFu;
    uint16_t hci_ver = (uint16_t)(cap0 >> 16);
    uint32_t hcs1 = cap_rd32(controller, XHCI_CAP_HCSPARAMS1);
    uint32_t hcs2 = cap_rd32(controller, XHCI_CAP_HCSPARAMS2);
    uint32_t hcc1 = cap_rd32(controller, XHCI_CAP_HCCPARAMS1);
    controller->db_offset = cap_rd32(controller, XHCI_CAP_DBOFF);
    controller->rt_offset = cap_rd32(controller, XHCI_CAP_RTSOFF);

    controller->num_ports = (hcs1 & HCSPARAMS1_MAX_PORTS) >> 24;
    controller->num_slots = hcs1 & HCSPARAMS1_MAX_SLOTS;
    controller->max_scratchpads =
        (((hcs2 >> 16) & 0x1Fu) | (((hcs2 >> 21) & 0x1Fu) << 5));
    controller->has_64bit = (hcc1 & HCCPARAMS1_AC64) ? 1 : 0;
    int csz = (hcc1 & HCCPARAMS1_CSZ) ? 1 : 0;
    controller->context_size = csz ? 64 : 32;
    int has_ppc = (hcc1 & HCCPARAMS1_PPC) ? 1 : 0;

    controller->op_regs = (volatile uint32_t *)(uintptr_t)(mmio + controller->op_offset);
    controller->rt_regs = (volatile uint32_t *)(uintptr_t)(mmio + controller->rt_offset);
    controller->db_regs = (volatile uint32_t *)(uintptr_t)(mmio + controller->db_offset);

    kprintf("[xhci] HCI version %x.%02x, %d ports, %d slots, "
            "%d scratchpads, 64-bit=%d, context=%d bytes, PPC=%d\n",
            (hci_ver >> 8) & 0xFF, hci_ver & 0xFF,
            controller->num_ports, controller->num_slots, controller->max_scratchpads,
            controller->has_64bit, controller->context_size, has_ppc);

    op_wr(controller, XHCI_OP_USBCMD, 0);
    int t = 1000000;
    while (!(op_rd(controller, XHCI_OP_USBSTS) & XHCI_USBSTS_HCH) && t-- > 0) {
        __asm__ volatile ("pause");
    }

    op_wr(controller, XHCI_OP_USBCMD, XHCI_USBCMD_HCRST);
    t = 1000000;
    while ((op_rd(controller, XHCI_OP_USBCMD) & XHCI_USBCMD_HCRST) && t-- > 0) {
        __asm__ volatile ("pause");
    }
    if (t < 0) {
        kprintf("[xhci] reset timeout (HCRST still set)\n");
        xhci_abort_init(controller);
        return -1;
    }

    t = 1000000;
    while ((op_rd(controller, XHCI_OP_USBSTS) & XHCI_USBSTS_CNR) && t-- > 0) {
        __asm__ volatile ("pause");
    }

    op_wr(controller, XHCI_OP_CONFIG, controller->num_slots & XHCI_CONFIG_MAX_SLOTS_EN);

    uint32_t dcbaa_size = (controller->num_slots + 1) * 8;
    uint32_t dcbaa_frames = (dcbaa_size + 0xFFF) / 0x1000;
    uint64_t dcbaa_phys = xhci_dma_alloc(controller, (size_t)dcbaa_frames * PAGE_SIZE);
    if (dcbaa_phys == 0) {
        kprintf("[xhci] OOM for DCBAA\n");
        xhci_abort_init(controller);
        return -1;
    }
    controller->dcbaa = (uint64_t *)xhci_dma_virt(controller, dcbaa_phys);
    memset(controller->dcbaa, 0, dcbaa_frames * 0x1000);

    if (controller->max_scratchpads > 0) {
        uint32_t sp_arr_size = controller->max_scratchpads * 8;
        uint64_t sp_arr_phys = xhci_dma_alloc(controller, (size_t)((sp_arr_size + 0xFFF) / 0x1000) * PAGE_SIZE);
        if (sp_arr_phys == 0) {
            kprintf("[xhci] OOM for scratchpad array\n");
            xhci_abort_init(controller);
        return -1;
        }
        controller->scratchpad_arr = (uint64_t *)xhci_dma_virt(controller, sp_arr_phys);
        memset(controller->scratchpad_arr, 0, sp_arr_size);

        for (int i = 0; i < controller->max_scratchpads; i++) {
            uint64_t sp_buf_phys = xhci_dma_alloc(controller, PAGE_SIZE);
            if (sp_buf_phys == 0) {
                kprintf("[xhci] OOM for scratchpad buffer %d\n", i);
                xhci_abort_init(controller);
        return -1;
            }
            controller->scratchpad_arr[i] = sp_buf_phys;
        }

        controller->dcbaa[0] = sp_arr_phys;
        kprintf("[xhci] allocated %d scratchpad buffers\n", controller->max_scratchpads);
    }

    op_wr64(controller, XHCI_OP_DCBAAP, dcbaa_phys);
    

    uint64_t cmd_ring_dma = xhci_dma_alloc(controller, PAGE_SIZE);
    if (cmd_ring_dma == 0) {
        kprintf("[xhci] OOM for command ring\n");
        xhci_abort_init(controller);
        return -1;
    }
    controller->cmd_ring_phys = cmd_ring_dma;
    controller->cmd_ring_idx = 0;
    controller->cmd_ring = (struct xhci_trb *)xhci_dma_virt(controller, cmd_ring_dma);
    memset(controller->cmd_ring, 0, 4096);

    controller->cmd_ring_cycle = 1;
    controller->cmd_ring[255].param = (uint32_t)cmd_ring_dma;
    controller->cmd_ring[255].status = (uint32_t)(cmd_ring_dma >> 32);
    controller->cmd_ring[255].control = 0;
    controller->cmd_ring[255].flags = (XHCI_TRB_LINK << XHCI_TRB_TYPE_SHIFT) |
                          XHCI_TRB_TC | (uint32_t)controller->cmd_ring_cycle;

    op_wr64(controller, XHCI_OP_CRCR, cmd_ring_dma | XHCI_CRCR_RCS);

    uint64_t evt_ring_phys = xhci_dma_alloc(controller, PAGE_SIZE);
    if (evt_ring_phys == 0) {
        kprintf("[xhci] OOM for event ring\n");
        xhci_abort_init(controller);
        return -1;
    }
    controller->event_ring_phys = evt_ring_phys;
    controller->event_ring = (struct xhci_trb *)xhci_dma_virt(controller, evt_ring_phys);
    memset(controller->event_ring, 0, 4096);

    uint64_t erst_phys = xhci_dma_alloc(controller, PAGE_SIZE);
    if (erst_phys == 0) {
        kprintf("[xhci] OOM for ERST\n");
        xhci_abort_init(controller);
        return -1;
    }
    controller->erst = (struct xhci_erst_entry *)xhci_dma_virt(controller, erst_phys);
    memset(controller->erst, 0, 4096);
    controller->erst[0].addr_lo = (uint32_t)evt_ring_phys;
    controller->erst[0].addr_hi = (uint32_t)(evt_ring_phys >> 32);
    controller->erst[0].size = 256;
    controller->event_ring_cycle = 1;
    controller->event_ring_idx = 0;

    rt_wr(controller, XHCI_RT_IR_ERSTSZ(0), 1);
    rt_wr64(controller, XHCI_RT_IR_ERSTBA(0), erst_phys);
    rt_wr64(controller, XHCI_RT_IR_ERDP(0), evt_ring_phys);
    rt_wr(controller, XHCI_RT_IR_IMAN(0), XHCI_IR_IMAN_IE);
    rt_wr(controller, XHCI_RT_IR_IMOD(0), 0);

    kprintf("erst_phys=0x%016llx evt_ring_phys=0x%016llx\n",erst_phys, evt_ring_phys);

    kprintf("[xhci-debug] DCBAAP=0x%016llx\n",
            ((uint64_t)op_rd(controller, XHCI_OP_DCBAAP + 4) << 32) |
            op_rd(controller, XHCI_OP_DCBAAP));

    kprintf("[xhci-debug] CRCR=0x%016llx\n",
            ((uint64_t)op_rd(controller, XHCI_OP_CRCR + 4) << 32) |
            op_rd(controller, XHCI_OP_CRCR));

    kprintf("[xhci-debug] ERSTSZ=%u\n",
            rt_rd(controller, XHCI_RT_IR_ERSTSZ(0)));

    kprintf("[xhci-debug] ERSTBA=0x%016llx\n",
            ((uint64_t)rt_rd(controller, XHCI_RT_IR_ERSTBA(0) + 4) << 32) |
            rt_rd(controller, XHCI_RT_IR_ERSTBA(0)));

    kprintf("[xhci-debug] ERDP=0x%016llx\n",
            ((uint64_t)rt_rd(controller, XHCI_RT_IR_ERDP(0) + 4) << 32) |
            rt_rd(controller, XHCI_RT_IR_ERDP(0)));

    for (int i = 0; i < controller->num_ports; i++) {
        uint32_t ps = port_rd(controller, i);
        if (!(ps & XHCI_PORTSC_PP)) {

            port_wr(controller, i, XHCI_PORTSC_PP);
        }
    }

    mdelay(20);

    op_wr(controller, XHCI_OP_USBCMD, XHCI_USBCMD_INTE | XHCI_USBCMD_RUN);

    for (int p = 0; p < controller->num_ports; p++) {
        uint32_t ps = port_rd(controller, p);

        port_wr(controller, p, (ps & XHCI_PORTSC_PP) | XHCI_PORTSC_WCE | XHCI_PORTSC_WDE);
    }

    kapi_register_irq_handler(dev, xhci_irq_handler);
    controller->irq_line = dev->irq_line;
    kprintf("[xhci] PCI interrupt handler registered (line %u)\n", controller->irq_line);

    t = 1000000;
    while ((op_rd(controller, XHCI_OP_USBSTS) & XHCI_USBSTS_HCH) && t-- > 0) {
        __asm__ volatile ("pause");
    }
    if (t < 0) {
        kprintf("[xhci] controller did not start\n");
    } else {
        kprintf("[xhci] controller running\n");
    }

    mdelay(100);

    kprintf("[xhci] starting port scan: %d ports\n", controller->num_ports);
    controller->port_count = 0;
    for (int i = 0; i < controller->num_ports; i++) {
        uint32_t ps = port_rd(controller, i);
        if (!(ps & XHCI_PORTSC_CCS)) {
            port_wr(controller, i, PORTSC_CLEAR_CHANGES(ps));
            continue;
        }
        int speed = (ps >> XHCI_PORTSC_SPEED_SHIFT) & XHCI_PORTSC_SPEED_MASK;
        kprintf("[xhci] port %d: device attached (%s) (PORTSC=0x%08x)\n", i, speed_name(speed), ps);
        port_wr(controller, i, PORTSC_CLEAR_CHANGES(ps));
        controller->port_count++;
    }

    if (controller->port_count == 0) {
        kprintf("[xhci] no USB devices detected\n");
    } else {
        kprintf("[xhci] %d device(s) ready\n", controller->port_count);
    }

    controller->initialized = 1;
    return 0;
}

int xhci_get_port_count(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;

    return controller->port_count;
}

int xhci_get_max_ports(uint8_t controller_id)
{
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;

    return controller->num_ports;
}

int xhci_port_has_device(uint8_t controller_id, int port) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (controller->op_regs == NULL || port < 0 || port >= controller->num_ports) return 0;
    uint32_t ps = port_rd(controller, port);

    return (ps & XHCI_PORTSC_CCS) ? 1 : 0;
}

int xhci_reset_port(uint8_t controller_id, int port)
{
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller || controller->op_regs == NULL || port < 0 || port >= controller->num_ports)
        return -1;

    uint32_t ps = port_rd(controller, port);
    uint32_t pls = (ps >> XHCI_PORTSC_PLS_SHIFT) & XHCI_PORTSC_PLS_MASK;
    uint32_t speed = (ps >> XHCI_PORTSC_SPEED_SHIFT) & XHCI_PORTSC_SPEED_MASK;

    kprintf("[xhci] reset: port=%d PORTSC=0x%08x CCS=%u PED=%u PLS=%u SPD=%u\n",
            port, ps,
            !!(ps & XHCI_PORTSC_CCS),
            !!(ps & XHCI_PORTSC_PED),
            pls, speed);

    if (!(ps & XHCI_PORTSC_PP))
    {
        port_wr(controller, port, PORTSC_CONTROL(ps) | XHCI_PORTSC_PP);
        mdelay(20);
        ps = port_rd(controller, port);
    }

    if (!(ps & XHCI_PORTSC_CCS))
        return -1;

    port_wr(controller, port, PORTSC_CLEAR_CHANGES(ps) | XHCI_PORTSC_PP);
    ps = port_rd(controller, port);

    if (!(ps & XHCI_PORTSC_PED))
    {
        pls = (ps >> XHCI_PORTSC_PLS_SHIFT) & XHCI_PORTSC_PLS_MASK;
        speed = (ps >> XHCI_PORTSC_SPEED_SHIFT) & XHCI_PORTSC_SPEED_MASK;

        uint32_t reset_bit = XHCI_PORTSC_PR;
        uint32_t change_bit = XHCI_PORTSC_PRC;

        if (speed >= XHCI_SPEED_SUPER && pls == 6)
        {
            reset_bit = XHCI_PORTSC_WPR;
            change_bit = XHCI_PORTSC_WRC;
        }

        port_wr(controller, port, PORTSC_CONTROL(ps) | XHCI_PORTSC_PP | reset_bit);

        if (xhci_wait_port_clear(controller, port, reset_bit, 1000) != 0)
        {
            kprintf("[xhci] reset timeout: port=%d PORTSC=0x%08x\n",
                    port, port_rd(controller, port));
            return -1;
        }

        for (int i = 0; i < 100; i++)
        {
            ps = port_rd(controller, port);
            if (ps & change_bit)
                break;
            mdelay(1);
        }

        port_wr(controller, port, PORTSC_CLEAR_CHANGES(ps) | XHCI_PORTSC_PP);

        ps = port_rd(controller, port);
        if (!(ps & XHCI_PORTSC_PED))
        {
            kprintf("[xhci] reset failed to enable: port=%d PORTSC=0x%08x\n", port, ps);
            return -1;
        }
    }

    mdelay(50);

    ps = port_rd(controller, port);
    if (!(ps & XHCI_PORTSC_CCS) || !(ps & XHCI_PORTSC_PED))
        return -1;

    return 0;
}

int xhci_port_speed(uint8_t controller_id, int port) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;

    if (controller->op_regs == NULL || port < 0 || port >= controller->num_ports) return 0;
    return (int)((port_rd(controller, port) >> XHCI_PORTSC_SPEED_SHIFT) & XHCI_PORTSC_SPEED_MASK);
}

static uint32_t trb_type(const struct xhci_trb *t) {
    return (t->flags >> XHCI_TRB_TYPE_SHIFT) & XHCI_TRB_TYPE_MASK;
}
static uint32_t trb_cc(const struct xhci_trb *t) {
    return (t->control >> 24) & 0xFF;
}

#define XHCI_EV_PENDING_MAX 16

static void xhci_ev_park(xhci_controller_t *controller, const struct xhci_trb *t) {
    if (controller->ev_pending_count >= XHCI_EV_PENDING_MAX) {

        for (int i = 1; i < XHCI_EV_PENDING_MAX; i++)
            controller->ev_pending[i - 1] = controller->ev_pending[i];
        controller->ev_pending_count--;
    }
    controller->ev_pending[controller->ev_pending_count++] = *t;
}

static int xhci_ev_take_parked(xhci_controller_t *controller, uint32_t want_type, struct xhci_trb *out) {
    for (int i = 0; i < controller->ev_pending_count; i++) {
        if (want_type == 0 || trb_type(&controller->ev_pending[i]) == want_type) {
            if (out) *out = controller->ev_pending[i];
            for (int j = i + 1; j < controller->ev_pending_count; j++)
                controller->ev_pending[j - 1] = controller->ev_pending[j];
            controller->ev_pending_count--;
            return 0;
        }
    }
    return -1;
}

static void xhci_ev_advance(xhci_controller_t *controller) {
    controller->event_ring_idx++;
    if (controller->event_ring_idx >= XHCI_RING_TRBS) {
        controller->event_ring_idx = 0;
        controller->event_ring_cycle ^= 1;
    }
    uint64_t erdp = controller->event_ring_phys +
                    (uint64_t)controller->event_ring_idx * sizeof(struct xhci_trb);

    rt_wr64(controller, XHCI_RT_IR_ERDP(0), erdp | XHCI_ERDP_BUSY);
}

static int xhci_ev_dequeue(xhci_controller_t *controller, struct xhci_trb *out) {
    if (controller->event_ring == NULL) return -1;
    struct xhci_trb *t = &controller->event_ring[controller->event_ring_idx];

    if ((t->flags & XHCI_TRB_CYCLE) != (uint32_t)controller->event_ring_cycle) return -1;

    struct xhci_trb copy = *t;
    xhci_ev_advance(controller);
    if (out) *out = copy;
    return 0;
}

static int xhci_poll_event_timeout(xhci_controller_t *controller, uint32_t want_type, struct xhci_trb *out,
                                   uint32_t timeout_ms) {
    if (xhci_ev_take_parked(controller, want_type, out) == 0) return 0;

    uint32_t elapsed_ms = 0;

    for (;;) {
        struct xhci_trb ev;
        while (xhci_ev_dequeue(controller, &ev) == 0) {
            if (want_type == 0 || trb_type(&ev) == want_type) {
                if (out) *out = ev;
                return 0;
            }
            xhci_ev_park(controller, &ev);
        }
        if (elapsed_ms >= timeout_ms)
            return -1;

        mdelay(1);
        elapsed_ms++;
    }
}

#define XHCI_EVENT_TIMEOUT_MS 1000
#define XHCI_BULK_DATA_TIMEOUT_MS 10000

static int xhci_poll_event_type(xhci_controller_t *controller, uint32_t want_type, struct xhci_trb *out) {
    return xhci_poll_event_timeout(controller, want_type, out, XHCI_EVENT_TIMEOUT_MS);
}

static int xhci_wait_command_event(xhci_controller_t *controller,
                                   uint64_t command_phys,
                                   struct xhci_trb *out,
                                   uint32_t timeout_ms)
{
    uint32_t elapsed = 0;

    for (;;) {
        for (int i = 0; i < controller->ev_pending_count; ++i) {
            struct xhci_trb *ev = &controller->ev_pending[i];
            uint64_t pointer = (uint64_t)ev->param | ((uint64_t)ev->status << 32);
            if (trb_type(ev) != XHCI_TRB_CMD_COMPLETION || pointer != command_phys)
                continue;
            if (out) *out = *ev;
            for (int j = i + 1; j < controller->ev_pending_count; ++j)
                controller->ev_pending[j - 1] = controller->ev_pending[j];
            controller->ev_pending_count--;
            return 0;
        }

        struct xhci_trb ev;
        while (xhci_ev_dequeue(controller, &ev) == 0) {
            uint64_t pointer = (uint64_t)ev.param | ((uint64_t)ev.status << 32);
            if (trb_type(&ev) == XHCI_TRB_CMD_COMPLETION && pointer == command_phys) {
                if (out) *out = ev;
                return 0;
            }
            xhci_ev_park(controller, &ev);
        }

        if (elapsed >= timeout_ms)
            return -1;
        mdelay(1);
        elapsed++;
    }
}

static int xhci_cmd_submit(xhci_controller_t *controller, struct xhci_trb trb, struct xhci_trb *event_out) {
    if (!controller || !controller->cmd_ring || !controller->db_regs)
        return -1;
    int idx = controller->cmd_ring_idx;
    uint8_t cycle = controller->cmd_ring_cycle;
    uint64_t command_phys = controller->cmd_ring_phys +
                           (uint64_t)idx * sizeof(struct xhci_trb);

    volatile struct xhci_trb *slot = &controller->cmd_ring[idx];
    slot->param   = trb.param;
    slot->status  = trb.status;
    slot->control = trb.control;
    asm volatile("" ::: "memory");
    slot->flags   = trb.flags | (uint32_t)cycle;

    controller->cmd_ring_idx++;
    if (controller->cmd_ring_idx >= 255) {
        volatile struct xhci_trb *link = &controller->cmd_ring[255];
        link->param   = (uint32_t)controller->cmd_ring_phys;
        link->status  = (uint32_t)(controller->cmd_ring_phys >> 32);
        link->control = 0;
        asm volatile("" ::: "memory");
        link->flags   = (XHCI_TRB_LINK << XHCI_TRB_TYPE_SHIFT) | XHCI_TRB_TC | (uint32_t)cycle;

        controller->cmd_ring_idx = 0;
        controller->cmd_ring_cycle ^= 1;
    }

    asm volatile("mfence" ::: "memory");

    db_wr(controller, 0, 0);

    struct xhci_trb ev;
    if (xhci_wait_command_event(controller, command_phys, &ev,
                                XHCI_EVENT_TIMEOUT_MS) != 0) {

        kprintf("[xhci] command timeout type=%u usbsts=0x%08x iman=0x%08x "
                "erdp_idx=%d ccs=%d ev0={%08x,%08x,%08x,%08x}\n",
                (trb.flags >> XHCI_TRB_TYPE_SHIFT) & 0x3F,
                op_rd(controller, XHCI_OP_USBSTS), rt_rd(controller, XHCI_RT_IR_IMAN(0)),
                controller->event_ring_idx, controller->event_ring_cycle,
                controller->event_ring[0].param, controller->event_ring[0].status,
                controller->event_ring[0].control, controller->event_ring[0].flags);
        return -1;
    }

    if (event_out) *event_out = ev;
    uint32_t cc = trb_cc(&ev);
    if (cc != 1) {
        kprintf("[xhci] command completion cc=%u type=%u slot=%u\n",
                cc, (trb.flags >> XHCI_TRB_TYPE_SHIFT) & 0x3F, ev.flags >> 24);
        return -1;
    }
    return 0;
}

static uint32_t *ctx_ptr(xhci_controller_t *controller, void *base, int ctx_index) {
    return (uint32_t *)((uint8_t *)base + (uint32_t)ctx_index * (uint32_t)controller->context_size);
}

static xhci_dev_t *find_xdev(xhci_controller_t *controller, uint8_t usb_addr) {
    for (int i = 0; i < XHCI_MAX_DEVS; i++)
        if (controller->xdevs[i].in_use && controller->xdevs[i].usb_addr == usb_addr) return &controller->xdevs[i];
    return 0;
}

static xhci_dev_t *alloc_xdev(xhci_controller_t *controller, uint8_t usb_addr) {
    for (int i = 0; i < XHCI_MAX_DEVS; i++) {
        if (!controller->xdevs[i].in_use) {
            memset(&controller->xdevs[i], 0, sizeof(controller->xdevs[i]));
            controller->xdevs[i].in_use = 1;
            controller->xdevs[i].usb_addr = usb_addr;
            return &controller->xdevs[i];
        }
    }
    return 0;
}

static uint16_t xhci_default_max_packet(int speed, uint8_t mps0) {

    if (speed == XHCI_SPEED_SUPER) return 512;
    if (mps0) return mps0;
    if (speed == XHCI_SPEED_HIGH) return 64;
    return 8;
}

static void xhci_decode_port_route(int port, uint8_t *root_port, uint32_t *route) {

    int hub_ports = (port >> 8) & 0xFFFFF;

    *root_port = (uint8_t)((port & 0xFF) + 1);
    *route = (uint32_t)hub_ports;
}

static int xhci_port_depth(int port) {
    uint32_t route = ((uint32_t)port >> 8) & 0xFFFFF;
    int depth = 0;
    while (route) {
        depth++;
        route >>= 4;
    }
    return depth;
}

static int xhci_alloc_ep_ring(xhci_controller_t *controller, xhci_dev_t *xd, int ep_id) {
    if (!controller || !xd || ep_id < 1 || ep_id >= 32) return -1;
    if (xd->ep_ring[ep_id]) return 0;
    uint64_t phys = xhci_dma_alloc(controller, PAGE_SIZE);
    if (!phys) return -1;
    xd->ep_ring_phys[ep_id] = phys;
    xd->ep_ring[ep_id] = (struct xhci_trb *)xhci_dma_virt(controller, phys);
    memset(xd->ep_ring[ep_id], 0, 4096);
    xd->ep_ring[ep_id][255].param = (uint32_t)phys;
    xd->ep_ring[ep_id][255].status = (uint32_t)(phys >> 32);
    xd->ep_ring[ep_id][255].control = 0;
    xd->ep_ring[ep_id][255].flags = (XHCI_TRB_LINK << XHCI_TRB_TYPE_SHIFT) | XHCI_TRB_TC | 1;
    xd->ep_cycle[ep_id] = 1;
    xd->ep_idx[ep_id] = 0;
    return 0;
}

static void xhci_release_xdev(xhci_controller_t *controller, xhci_dev_t *xd) {
    if (!xd || !xd->in_use) return;
    for (int i = 0; i < 32; i++) {
        if (xd->ep_ring_phys[i]) xhci_dma_free(controller, xd->ep_ring_phys[i]);
        xd->ep_ring_phys[i] = 0;
        xd->ep_ring[i] = NULL;

        if (xd->ep_buf_phys[i]) xhci_dma_free(controller, xd->ep_buf_phys[i]);
        xd->ep_buf_phys[i] = 0;
        xd->ep_armed[i] = 0;
    }
    if (xd->dev_ctx_phys) {
        if (xd->slot_id && controller->dcbaa) controller->dcbaa[xd->slot_id] = 0;
        xhci_dma_free(controller, xd->dev_ctx_phys);
    }
    if (xd->input_ctx_phys)
        xhci_dma_free(controller, xd->input_ctx_phys);
    memset(xd, 0, sizeof(*xd));
}

int xhci_address_device_ex(uint8_t controller_id, uint8_t usb_addr, int port, int speed,
                           uint8_t max_packet0,
                           uint8_t *assigned_addr_out,
                           uint8_t *slot_id_out) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (!controller->op_regs || !controller->dcbaa) return -1;

    struct xhci_trb cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.flags = (XHCI_TRB_CMD_ENABLE_SLOT << XHCI_TRB_TYPE_SHIFT);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) {
        kprintf("[xhci] Enable Slot failed\n");
        return -1;
    }
    uint8_t slot = (uint8_t)(ev.flags >> 24);
    if (slot == 0 || slot > controller->num_slots) {
        kprintf("[xhci] Enable Slot returned invalid slot %u\n", slot);
        return -1;
    }

    xhci_dev_t *xd = alloc_xdev(controller, usb_addr);
    if (!xd) {
        kprintf("[xhci] device table full\n");
        goto fail_disable;
    }
    xd->slot_id = slot;
    xd->port = port;
    xd->speed = speed;
    xhci_decode_port_route(port, &xd->root_port, &xd->route_string);

    uint32_t ctx_frames = (XHCI_CTX_BYTES + 0xFFF) / 0x1000;
    uint64_t dev_ctx_phys = xhci_dma_alloc(controller, (size_t)ctx_frames * PAGE_SIZE);
    uint64_t in_ctx_phys  = xhci_dma_alloc(controller, (size_t)ctx_frames * PAGE_SIZE);
    if (!dev_ctx_phys || !in_ctx_phys) {
        if (dev_ctx_phys) xhci_dma_free(controller, dev_ctx_phys);
        if (in_ctx_phys) xhci_dma_free(controller, in_ctx_phys);
        kprintf("[xhci] OOM allocating contexts for slot %u\n", slot);
        xd->dev_ctx_phys = xd->input_ctx_phys = 0;
        xhci_release_xdev(controller, xd);
        goto fail_disable;
    }
    xd->dev_ctx_phys = dev_ctx_phys;
    xd->input_ctx_phys = in_ctx_phys;
    memset(xhci_dma_virt(controller, dev_ctx_phys), 0, XHCI_CTX_BYTES);
    memset(xhci_dma_virt(controller, in_ctx_phys), 0, XHCI_CTX_BYTES);
    controller->dcbaa[slot] = dev_ctx_phys;

    if (xhci_alloc_ep_ring(controller, xd, 1) != 0) {
        kprintf("[xhci] OOM allocating EP0 ring for slot %u\n", slot);
        xhci_release_xdev(controller, xd);
        goto fail_disable;
    }
    uint16_t mps0 = xhci_default_max_packet(speed, max_packet0);
    xd->ep_max_packet[1] = mps0;
    xd->ep_type[1] = XHCI_EP_CONTROL;

    void *inctx = xhci_dma_virt(controller, in_ctx_phys);

    uint32_t *icc = ctx_ptr(controller, inctx, 0);
    icc[1] = 0x3;

    uint32_t *slot_ctx = ctx_ptr(controller, inctx, 1);
    slot_ctx[0] = (xd->route_string & 0xFFFFFu) |
                  ((uint32_t)(speed & 0xF) << 20) |
                  (1u << 27);
    slot_ctx[1] = ((uint32_t)xd->root_port << 16);

    uint32_t *ep0 = ctx_ptr(controller, inctx, 2);
    ep0[0] = 0;
    ep0[1] = (3u << 1) | ((uint32_t)XHCI_EP_CONTROL << 3) |
             ((uint32_t)mps0 << 16);
    ep0[2] = (uint32_t)xd->ep_ring_phys[1] | 1u;
    ep0[3] = (uint32_t)(xd->ep_ring_phys[1] >> 32);
    ep0[4] = 8;

    memset(&cmd, 0, sizeof(cmd));
    cmd.param = (uint32_t)in_ctx_phys;
    cmd.status = (uint32_t)(in_ctx_phys >> 32);
    cmd.flags = (XHCI_TRB_CMD_ADDRESS_DEVICE << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)slot << 24);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) {
        kprintf("[xhci] Address Device failed for slot %u (port %d)\n", slot, port);
        xhci_release_xdev(controller, xd);
        goto fail_disable;
    }

    uint32_t *dev_slot = ctx_ptr(controller, xhci_dma_virt(controller, dev_ctx_phys), 0);
    uint32_t state = (dev_slot[3] >> XHCI_SLOT_STATE_SHIFT) & XHCI_SLOT_STATE_MASK;
    uint8_t dev_addr_hw = (uint8_t)(dev_slot[3] & 0xFF);
    if (state != XHCI_SLOT_STATE_ADDRESSED) {
        kprintf("[xhci] slot %u not Addressed after Address Device (state=%u)\n",
                slot, state);
        xhci_release_xdev(controller, xd);
        goto fail_disable;
    }

    if (dev_addr_hw == 0) {
        kprintf("[xhci] controller returned invalid USB address 0 for slot %u\\n", slot);
        xhci_release_xdev(controller, xd);
        goto fail_disable;
    }

    for (int i = 0; i < XHCI_MAX_DEVS; i++) {
        if (&controller->xdevs[i] != xd && controller->xdevs[i].in_use &&
            controller->xdevs[i].usb_addr == dev_addr_hw) {
            kprintf("[xhci] duplicate hardware USB address %u\\n", dev_addr_hw);
            xhci_release_xdev(controller, xd);
            goto fail_disable;
        }
    }

    xd->usb_addr = dev_addr_hw;
    xd->ep_configured[1] = 1;

    if (assigned_addr_out) *assigned_addr_out = dev_addr_hw;
    if (slot_id_out) *slot_id_out = slot;

    kprintf("[xhci] slot %u addressed (root port %u, route=0x%05x, tier=%d, "
            "speed %s, mps0=%u, hw addr=%u, Slot State=Addressed)\n",
            slot, xd->root_port, xd->route_string,
            xhci_port_depth(port), speed_name(speed), mps0, dev_addr_hw);
    return 0;

fail_disable:
    memset(&cmd, 0, sizeof(cmd));
    cmd.flags = (XHCI_TRB_CMD_DISABLE_SLOT << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)slot << 24);
    (void)xhci_cmd_submit(controller, cmd, &ev);
    if (controller->dcbaa) controller->dcbaa[slot] = 0;
    return -1;
}

int xhci_address_device(uint8_t controller_id, uint8_t usb_addr, int port, int speed,
                       uint8_t max_packet0) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    return xhci_address_device_ex((uint8_t)xhci_controller_id_from_ptr(controller), usb_addr, port, speed, max_packet0,
                                 NULL, NULL);
}

static int xhci_configure_ep(xhci_controller_t *controller, xhci_dev_t *xd, uint8_t endpoint, uint16_t max_packet, int forced_type) {
    int ep_num = endpoint & 0x0F;
    int is_in = endpoint & 0x80;
    int ep_id = ep_num * 2 + (is_in ? 1 : 0);
    if (ep_id <= 1 || ep_id >= 32) return -1;
    if (xd->ep_configured[ep_id]) return 0;
    if (xhci_alloc_ep_ring(controller, xd, ep_id) != 0) return -1;
    if (!max_packet) max_packet = (xd->speed == XHCI_SPEED_HIGH || xd->speed == XHCI_SPEED_SUPER) ? 512 : 64;
    xd->ep_max_packet[ep_id] = max_packet;
    xd->ep_type[ep_id] = forced_type ? (uint8_t)forced_type : (is_in ? XHCI_EP_BULK_IN : XHCI_EP_BULK_OUT);
    void *inctx = xhci_dma_virt(controller, xd->input_ctx_phys);
    memset(inctx, 0, XHCI_CTX_BYTES);
    uint32_t *icc = ctx_ptr(controller, inctx, 0);
    icc[1] = (1u << ep_id) | 0x1;
    uint32_t *slot_ctx = ctx_ptr(controller, inctx, 1);

    uint32_t entries = (uint32_t)ep_id;
    for (int i = 0; i < 32; i++)
        if (xd->ep_configured[i] && (uint32_t)i > entries) entries = (uint32_t)i;
    slot_ctx[0] = (xd->route_string & 0xFFFFFu) | ((uint32_t)(xd->speed & 0xF) << 20) | (entries << 27);
    slot_ctx[1] = ((uint32_t)xd->root_port << 16);
    uint32_t *ep = ctx_ptr(controller, inctx, 1 + ep_id);
    ep[0] = 0;
    ep[1] = (3u << 1) | ((uint32_t)xd->ep_type[ep_id] << 3) |
            ((uint32_t)max_packet << 16);

    ep[2] = (uint32_t)xd->ep_ring_phys[ep_id] | (uint32_t)(xd->ep_cycle[ep_id] & 1);
    ep[3] = (uint32_t)(xd->ep_ring_phys[ep_id] >> 32);
    ep[4] = max_packet;

    struct xhci_trb cmd = {0}, ev;
    cmd.param = (uint32_t)xd->input_ctx_phys;
    cmd.status = (uint32_t)(xd->input_ctx_phys >> 32);
    cmd.flags = (XHCI_TRB_CMD_CONFIGURE_ENDPOINT << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)xd->slot_id << 24);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) return -1;
    xd->ep_configured[ep_id] = 1;
    kprintf("[xhci] configured ep 0x%02x slot=%u ep_id=%d maxpkt=%u\n",
            endpoint, xd->slot_id, ep_id, max_packet);
    return 0;
}

/*
static int xhci_ring_enqueue(xhci_dev_t *xd, int ep_id, struct xhci_trb trb) {
    int idx = xd->ep_idx[ep_id];
    trb.flags |= (uint32_t)xd->ep_cycle[ep_id];
    xd->ep_ring[ep_id][idx] = trb;
    xd->ep_idx[ep_id]++;
    if (xd->ep_idx[ep_id] >= 255) {
        xd->ep_ring[ep_id][255].param = (uint32_t)xd->ep_ring_phys[ep_id];
        xd->ep_ring[ep_id][255].status = (uint32_t)(xd->ep_ring_phys[ep_id] >> 32);
        xd->ep_ring[ep_id][255].control = 0;
        xd->ep_ring[ep_id][255].flags = (XHCI_TRB_LINK << XHCI_TRB_TYPE_SHIFT) |
            XHCI_TRB_TC | (uint32_t)xd->ep_cycle[ep_id];
        xd->ep_idx[ep_id] = 0;
        xd->ep_cycle[ep_id] ^= 1;
    }
    return 0;
}*/

static int xhci_ring_enqueue(xhci_dev_t *xd, int ep_id,
                             struct xhci_trb trb)
{
    if (!xd || ep_id < 1 || ep_id >= 32 ||
        !xd->ep_ring[ep_id])
        return -1;

    int idx = xd->ep_idx[ep_id];

    if (idx < 0 || idx >= 255)
        return -1;

    uint32_t cycle = xd->ep_cycle[ep_id] & 1;

    volatile struct xhci_trb *slot =
        &xd->ep_ring[ep_id][idx];

    slot->param = trb.param;
    slot->status = trb.status;
    slot->control = trb.control;

    asm volatile("mfence" ::: "memory");

    slot->flags = (trb.flags & ~XHCI_TRB_CYCLE) | cycle;

    asm volatile("mfence" ::: "memory");

    xd->ep_idx[ep_id]++;

    if (xd->ep_idx[ep_id] == 255) {
        volatile struct xhci_trb *link =
            &xd->ep_ring[ep_id][255];

        link->param = (uint32_t)xd->ep_ring_phys[ep_id];
        link->status =
            (uint32_t)(xd->ep_ring_phys[ep_id] >> 32);
        link->control = 0;

        asm volatile("mfence" ::: "memory");

        link->flags =
            (XHCI_TRB_LINK << XHCI_TRB_TYPE_SHIFT) |
            XHCI_TRB_TC |
            cycle;

        asm volatile("mfence" ::: "memory");

        xd->ep_idx[ep_id] = 0;
        xd->ep_cycle[ep_id] ^= 1;
    }

    return 0;
}

static void xhci_ring_rollback(xhci_dev_t *xd, int ep_id,
                               uint32_t first_idx, uint8_t first_cycle,
                               uint32_t count)
{
    if (!xd || ep_id < 1 || ep_id >= 32 || !xd->ep_ring[ep_id])
        return;

    for (uint32_t i = 0; i < count && i < 254; ++i) {
        uint32_t idx = (first_idx + i) % 255u;
        memset(&xd->ep_ring[ep_id][idx], 0, sizeof(struct xhci_trb));
    }

    xd->ep_idx[ep_id] = (int)first_idx;
    xd->ep_cycle[ep_id] = first_cycle;
}

static int xhci_recover_endpoint(xhci_controller_t *controller, xhci_dev_t *xd, int ep_id) {
    struct xhci_trb cmd, ev;

    memset(&cmd, 0, sizeof(cmd));
    cmd.flags = (XHCI_TRB_CMD_RESET_ENDPOINT << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)ep_id << 16) | ((uint32_t)xd->slot_id << 24);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) {
        kprintf("[xhci] Reset Endpoint failed slot=%u ep=%d\n", xd->slot_id, ep_id);
        return -1;
    }

    uint64_t deq = xd->ep_ring_phys[ep_id] +
                   (uint64_t)xd->ep_idx[ep_id] * sizeof(struct xhci_trb);
    memset(&cmd, 0, sizeof(cmd));
    cmd.param = (uint32_t)deq | (uint32_t)(xd->ep_cycle[ep_id] & 1);
    cmd.status = (uint32_t)(deq >> 32);
    cmd.flags = (XHCI_TRB_CMD_SET_TR_DEQUEUE << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)ep_id << 16) | ((uint32_t)xd->slot_id << 24);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) {
        kprintf("[xhci] Set TR Dequeue failed slot=%u ep=%d\n", xd->slot_id, ep_id);
        return -1;
    }
    kprintf("[xhci] endpoint recovered after stall: slot=%u ep=%d\n",
            xd->slot_id, ep_id);
    return 0;
}

static int xhci_wait_transfer_event(xhci_controller_t *controller, xhci_dev_t *xd, int ep_id,
                                    uint32_t timeout_ms,
                                    struct xhci_trb *out) {
    uint32_t elapsed_ms = 0;

    for (;;) {

        for (int i = 0; i < controller->ev_pending_count; i++) {
            struct xhci_trb *c = &controller->ev_pending[i];
            if (trb_type(c) != XHCI_TRB_TRANSFER_EVENT) continue;
            if ((uint8_t)(c->flags >> 24) != xd->slot_id) continue;
            if ((int)((c->flags >> 16) & 0x1F) != ep_id) continue;
            if (out) *out = *c;
            for (int j = i + 1; j < controller->ev_pending_count; j++)
                controller->ev_pending[j - 1] = controller->ev_pending[j];
            controller->ev_pending_count--;
            return 0;
        }

        struct xhci_trb tmp;
        while (xhci_ev_dequeue(controller, &tmp) == 0) {
            if (trb_type(&tmp) == XHCI_TRB_TRANSFER_EVENT &&
                (uint8_t)(tmp.flags >> 24) == xd->slot_id &&
                (int)((tmp.flags >> 16) & 0x1F) == ep_id) {
                if (out) *out = tmp;
                return 0;
            }
            xhci_ev_park(controller, &tmp);
        }
        if (elapsed_ms >= timeout_ms)
            return -1;

        mdelay(1);
        elapsed_ms++;
    }
}

static int xhci_wait_transfer_event_td(xhci_controller_t *controller,
                                        xhci_dev_t *xd,
                                        int ep_id,
                                        uint32_t first_idx,
                                        uint32_t trb_count,
                                        uint32_t timeout_ms,
                                        struct xhci_trb *out)
{
    if (!controller || !xd || !xd->ep_ring[ep_id] ||
        trb_count == 0 || trb_count > 254)
        return -1;

    uint32_t elapsed = 0;
    for (;;) {
        for (int i = 0; i < controller->ev_pending_count; ++i) {
            struct xhci_trb *ev = &controller->ev_pending[i];
            if (trb_type(ev) != XHCI_TRB_TRANSFER_EVENT ||
                (uint8_t)(ev->flags >> 24) != xd->slot_id ||
                (int)((ev->flags >> 16) & 0x1F) != ep_id)
                continue;

            uint64_t pointer = (uint64_t)ev->param | ((uint64_t)ev->status << 32);
            int match = 0;
            for (uint32_t n = 0; n < trb_count; ++n) {
                uint32_t idx = (first_idx + n) % 255u;
                uint64_t expected = xd->ep_ring_phys[ep_id] +
                                    (uint64_t)idx * sizeof(struct xhci_trb);
                if (pointer == expected) {
                    match = 1;
                    break;
                }
            }
            if (!match) continue;

            if (out) *out = *ev;
            for (int j = i + 1; j < controller->ev_pending_count; ++j)
                controller->ev_pending[j - 1] = controller->ev_pending[j];
            controller->ev_pending_count--;
            return 0;
        }

        struct xhci_trb ev;
        while (xhci_ev_dequeue(controller, &ev) == 0) {
            if (trb_type(&ev) == XHCI_TRB_TRANSFER_EVENT &&
                (uint8_t)(ev.flags >> 24) == xd->slot_id &&
                (int)((ev.flags >> 16) & 0x1F) == ep_id) {
                uint64_t pointer = (uint64_t)ev.param | ((uint64_t)ev.status << 32);
                int match = 0;
                for (uint32_t n = 0; n < trb_count; ++n) {
                    uint32_t idx = (first_idx + n) % 255u;
                    uint64_t expected = xd->ep_ring_phys[ep_id] +
                                        (uint64_t)idx * sizeof(struct xhci_trb);
                    if (pointer == expected) {
                        match = 1;
                        break;
                    }
                }
                if (match) {
                    if (out) *out = ev;
                    return 0;
                }
            }
            xhci_ev_park(controller, &ev);
        }

        if (elapsed >= timeout_ms)
            return -1;
        mdelay(1);
        elapsed++;
    }
}

static int xhci_wait_transfer_cc_td(xhci_controller_t *controller,
                                    xhci_dev_t *xd,
                                    int ep_id,
                                    uint32_t first_idx,
                                    uint32_t trb_count,
                                    uint32_t *residue_out,
                                    int *cc_out,
                                    uint32_t timeout_ms)
{
    if (residue_out) *residue_out = 0;
    if (cc_out) *cc_out = 0;

    db_wr(controller, xd->slot_id, (uint32_t)ep_id);

    struct xhci_trb ev;
    if (xhci_wait_transfer_event_td(controller, xd, ep_id, first_idx,
                                    trb_count, timeout_ms, &ev) != 0) {
        kprintf("[xhci] transfer timeout slot=%u ep=%d first=%u count=%u\n",
                xd->slot_id, ep_id, first_idx, trb_count);
        return -1;
    }

    uint32_t cc = trb_cc(&ev);
    uint32_t residue = ev.control & 0x00FFFFFFu;
    if (cc_out) *cc_out = (int)cc;
    if (residue_out) *residue_out = residue;

    if (cc == 1 || cc == 13)
        return 0;

    if (cc == 6) {
        kprintf("[xhci] endpoint stalled: slot=%u ep=%d\n", xd->slot_id, ep_id);
        (void)xhci_recover_endpoint(controller, xd, ep_id);
        return -2;
    }

    kprintf("[xhci] transfer event cc=%u slot=%u ep=%u pointer=%08x:%08x\n",
            cc, ev.flags >> 24, (ev.flags >> 16) & 0x1F,
            ev.status, ev.param);
    return -1;
}


int xhci_control_transfer(uint8_t controller_id, uint8_t dev_addr, int low_speed,
                          const void *setup, void *data,
                          uint16_t data_len, uint8_t max_packet0) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    (void)low_speed; (void)max_packet0;
    if (controller->op_regs == NULL || setup == NULL || (data_len && !data)) return -1;
    const uint8_t *sb = (const uint8_t *)setup;

    if (sb[1] == 5 ) return 0;

    xhci_dev_t *xd = find_xdev(controller, dev_addr);
    if (!xd) return -1;
    uint32_t data_frames = data_len ? (uint32_t)((data_len + 0xFFF) / 0x1000) : 0;
    uint64_t setup_phys = xhci_dma_alloc(controller, PAGE_SIZE);
    uint64_t data_phys = data_frames ? xhci_dma_alloc(controller, (size_t)data_frames * PAGE_SIZE) : 0;
    if (!setup_phys || (data_frames && !data_phys)) {
        if (setup_phys) xhci_dma_free(controller, setup_phys);
        if (data_phys) xhci_dma_free(controller, data_phys);
        return -1;
    }
    memcpy(xhci_dma_virt(controller, setup_phys), setup, 8);
    if (data_len && data) memcpy(xhci_dma_virt(controller, data_phys), data, data_len);

    int data_in = (sb[0] & 0x80) ? 1 : 0;
    struct xhci_trb trb;

    memset(&trb, 0, sizeof(trb));
    uint32_t *sp = (uint32_t *)xhci_dma_virt(controller, setup_phys);
    trb.param = sp[0];
    trb.status = sp[1];
    trb.control = 8;
    uint32_t trt = data_len ? (data_in ? 3u : 2u) : 0u;
    trb.flags = (XHCI_TRB_SETUP_STAGE << XHCI_TRB_TYPE_SHIFT) |
                (1u << 6) | (trt << 16);
    uint32_t first_idx = (uint32_t)xd->ep_idx[1];
    uint8_t first_cycle = xd->ep_cycle[1];
    uint32_t td_count = 1;
    if (xhci_ring_enqueue(xd, 1, trb) != 0) {
        if (data_phys) xhci_dma_free(controller, data_phys);
        xhci_dma_free(controller, setup_phys);
        return -1;
    }

    if (data_len) {
        memset(&trb, 0, sizeof(trb));
        trb.param = (uint32_t)data_phys;
        trb.status = (uint32_t)(data_phys >> 32);
        trb.control = data_len;
        trb.flags = (XHCI_TRB_DATA_STAGE << XHCI_TRB_TYPE_SHIFT) |
                    (1u << 2) |
                    (data_in ? (1u << 16) : 0);
        if (xhci_ring_enqueue(xd, 1, trb) != 0) {
            xhci_ring_rollback(xd, 1, first_idx, first_cycle, td_count);
            xhci_dma_free(controller, data_phys);
            xhci_dma_free(controller, setup_phys);
            return -1;
        }
        td_count++;
    }

    memset(&trb, 0, sizeof(trb));
    trb.flags = (XHCI_TRB_STATUS_STAGE << XHCI_TRB_TYPE_SHIFT) | XHCI_TRB_IOC |
                ((data_len == 0 || !data_in) ? (1u << 16) : 0);
    if (xhci_ring_enqueue(xd, 1, trb) != 0) {
        xhci_ring_rollback(xd, 1, first_idx, first_cycle, td_count);
        if (data_phys) xhci_dma_free(controller, data_phys);
        xhci_dma_free(controller, setup_phys);
        return -1;
    }
    td_count++;

    uint32_t residue = 0;
    int cc_out = 0;
    int ret = xhci_wait_transfer_cc_td(controller, xd, 1, first_idx, td_count,
                                       &residue, &cc_out, XHCI_EVENT_TIMEOUT_MS);

    if (cc_out != 13 || residue > (uint32_t)data_len) residue = 0;

    int actual = 0;
    if (ret == 0) {
        actual = (int)data_len - (int)residue;
        if (actual < 0) actual = 0;
        if (data_len && data && data_in)
            memcpy(data, xhci_dma_virt(controller, data_phys), (size_t)actual);
    }

    if (ret != -1 || cc_out != 0) {
        if (data_phys)
            xhci_dma_free(controller, data_phys);
        xhci_dma_free(controller, setup_phys);
    }

    if (ret == -2) return -2;
    return ret == 0 ? actual : -1;
}

int xhci_update_max_packet0(uint8_t controller_id, uint8_t dev_addr, uint16_t mps0) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    xhci_dev_t *xd = find_xdev(controller, dev_addr);
    if (!xd || !mps0) return -1;
    if (xd->speed != XHCI_SPEED_FULL) return 0;
    if (xd->ep_max_packet[1] == mps0) return 0;
    void *inctx = xhci_dma_virt(controller, xd->input_ctx_phys);
    memset(inctx, 0, XHCI_CTX_BYTES);
    uint32_t *icc = ctx_ptr(controller, inctx, 0);
    icc[1] = 0x2;
    uint32_t *ep0 = ctx_ptr(controller, inctx, 2);
    ep0[1] = (3u << 1) | ((uint32_t)XHCI_EP_CONTROL << 3) |
             ((uint32_t)mps0 << 16);
    ep0[2] = (uint32_t)xd->ep_ring_phys[1] | (uint32_t)(xd->ep_cycle[1] & 1);
    ep0[3] = (uint32_t)(xd->ep_ring_phys[1] >> 32);
    ep0[4] = 8;

    struct xhci_trb cmd, ev;
    memset(&cmd, 0, sizeof(cmd));
    cmd.param = (uint32_t)xd->input_ctx_phys;
    cmd.status = (uint32_t)(xd->input_ctx_phys >> 32);
    cmd.flags = (XHCI_TRB_CMD_EVALUATE_CONTEXT << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)xd->slot_id << 24);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) {
        kprintf("[xhci] Evaluate Context failed slot=%u\n", xd->slot_id);
        return -1;
    }
    kprintf("[xhci] EP0 max packet updated %u -> %u (slot %u, full-speed)\n",
            xd->ep_max_packet[1], mps0, xd->slot_id);
    xd->ep_max_packet[1] = mps0;
    return 0;
}

#define XHCI_TRB_MAX_LEN  (4u * 1024u)

int xhci_bulk_transfer(uint8_t controller_id, uint8_t dev_addr, uint8_t endpoint,
                       void *data, uint32_t len, int in, uint16_t max_packet)
{
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller || !controller->op_regs || !data || !len || !max_packet)
        return -1;

    xhci_dev_t *xd = find_xdev(controller, dev_addr);
    if (!xd)
        return -1;

    int ep_num = endpoint & 0x0Fu;
    int ep_in = (endpoint & 0x80u) != 0;
    int ep_id = ep_num * 2 + (ep_in ? 1 : 0);

    if (!ep_num || ep_id <= 1 || ep_id >= 32 || ep_in != (in != 0))
        return -1;

    int wanted_type = in ? XHCI_EP_BULK_IN : XHCI_EP_BULK_OUT;
    if (xd->ep_configured[ep_id]) {
        if (xd->ep_type[ep_id] != (uint8_t)wanted_type ||
            xd->ep_max_packet[ep_id] != max_packet)
            return -1;
    } else if (xhci_configure_ep(controller, xd, endpoint, max_packet,
                                 wanted_type) != 0) {
        return -1;
    }

    uint64_t allocation_size =
        ((uint64_t)len + PAGE_SIZE - 1u) & ~((uint64_t)PAGE_SIZE - 1u);
    if (!allocation_size || allocation_size > 0xFFFFFFFFu)
        return -1;

    uint64_t buf_phys = xhci_dma_alloc(controller, (size_t)allocation_size);
    if (!buf_phys)
        return -1;

    uint8_t *dma_buf = (uint8_t *)xhci_dma_virt(controller, buf_phys);
    if (!dma_buf) {
        xhci_dma_free(controller, buf_phys);
        return -1;
    }

    if (in)
        memset(dma_buf, 0, len);
    else
        memcpy(dma_buf, data, len);

    uint32_t offset = 0;
    int total = 0;
    int result = -1;

    while (offset < len) {
        uint32_t chunk = len - offset;
        if (chunk > XHCI_TRB_MAX_LEN)
            chunk = XHCI_TRB_MAX_LEN;

        uint64_t phys = buf_phys + offset;
        uint32_t boundary = XHCI_TRB_MAX_LEN -
                            (uint32_t)(phys & (XHCI_TRB_MAX_LEN - 1u));
        if (chunk > boundary)
            chunk = boundary;

        if (!chunk || chunk > XHCI_TRB_MAX_LEN)
            break;

        uint32_t first_idx = (uint32_t)xd->ep_idx[ep_id];

        struct xhci_trb trb;
        memset(&trb, 0, sizeof(trb));
        trb.param = (uint32_t)phys;
        trb.status = (uint32_t)(phys >> 32);
        trb.control = chunk;
        trb.flags = (XHCI_TRB_NORMAL << XHCI_TRB_TYPE_SHIFT) |
                    XHCI_TRB_IOC;
        if (in)
            trb.flags |= (1u << 2);

        if (xhci_ring_enqueue(xd, ep_id, trb) != 0)
            break;

        uint32_t residue = 0;
        int cc = 0;
        int ret = xhci_wait_transfer_cc_td(controller, xd, ep_id,
                                           first_idx, 1, &residue, &cc,
                                           XHCI_BULK_DATA_TIMEOUT_MS);

        if (ret != 0) {
            result = (ret == -2) ? -2 : -1;
            if (ret == -1 && cc == 0)
                goto keep_dma_buffer;
            goto release_dma_buffer;
        }

        if (residue > chunk) {
            result = -1;
            goto release_dma_buffer;
        }

        uint32_t transferred = chunk - residue;
        if (in && transferred)
            memcpy((uint8_t *)data + offset, dma_buf + offset, transferred);

        total += (int)transferred;
        offset += chunk;

        if (cc == 13 || transferred < chunk) {
            result = total;
            goto release_dma_buffer;
        }

        if (transferred != chunk) {
            result = -1;
            goto release_dma_buffer;
        }
    }

    result = (offset == len) ? total : -1;

release_dma_buffer:
    xhci_dma_free(controller, buf_phys);
    return result;

keep_dma_buffer:
    return result;
}

int xhci_interrupt_transfer(uint8_t controller_id, uint8_t dev_addr, uint8_t endpoint,
                            int low_speed, uint16_t max_packet,
                            void *data, uint16_t len, int *toggle_io) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    (void)low_speed; (void)toggle_io;
    if (controller->op_regs == NULL || data == NULL || len == 0) return -1;
    if (!(endpoint & 0x80)) return -1;

    xhci_dev_t *xd = find_xdev(controller, dev_addr);
    if (!xd) return -1;

    int xdev_index = (int)(xd - controller->xdevs);
    if (xdev_index < 0 || xdev_index >= XHCI_MAX_DEVS)
        return -1;

    int ep_num = endpoint & 0x0F;
    int ep_id  = ep_num * 2 + 1;
    if (ep_id <= 1 || ep_id >= 32) return -1;

    if (xd->ep_configured[ep_id]) {
        if (xd->ep_type[ep_id] != XHCI_EP_INTR_IN)
            return -1;
    } else if (xhci_configure_ep(controller, xd, endpoint, max_packet ? max_packet : len,
                                 XHCI_EP_INTR_IN) != 0) {
        return -1;
    }

    if (!xd->ep_buf_phys[ep_id]) {
        uint64_t phys = xhci_dma_alloc(controller, PAGE_SIZE);
        if (!phys) return -1;
        xd->ep_buf_phys[ep_id] = phys;
        memset(xhci_dma_virt(controller, phys), 0, PAGE_SIZE);
    }
    if (len > XHCI_TRB_MAX_LEN) len = XHCI_TRB_MAX_LEN;
    if (len > PAGE_SIZE) len = PAGE_SIZE;

    if (!xd->ep_armed[ep_id]) {
        memset(xhci_dma_virt(controller, xd->ep_buf_phys[ep_id]), 0, len);
        struct xhci_trb trb;
        memset(&trb, 0, sizeof(trb));
        trb.param   = (uint32_t)xd->ep_buf_phys[ep_id];
        trb.status  = (uint32_t)(xd->ep_buf_phys[ep_id] >> 32);
        trb.control = len;
        trb.flags   = (XHCI_TRB_NORMAL << XHCI_TRB_TYPE_SHIFT) |
                      (1u << 2) |
                      XHCI_TRB_IOC;
        uint32_t ring_idx = (uint32_t)xd->ep_idx[ep_id];
        if (xhci_ring_enqueue(xd, ep_id, trb) != 0)
            return -1;
        xhci_intr_trb_phys[controller_id][xdev_index][ep_id] =
            xd->ep_ring_phys[ep_id] + (uint64_t)ring_idx * sizeof(struct xhci_trb);
        xd->ep_armed[ep_id] = 1;
        xd->ep_armed_len[ep_id] = len;
        db_wr(controller, xd->slot_id, (uint32_t)ep_id);
        return 0;
    }

    struct xhci_trb ev;
    int got = 0;

    for (int i = 0; i < controller->ev_pending_count; i++) {
        struct xhci_trb *c = &controller->ev_pending[i];
        if (trb_type(c) != XHCI_TRB_TRANSFER_EVENT) continue;
        if ((uint8_t)(c->flags >> 24) != xd->slot_id) continue;
        if ((int)((c->flags >> 16) & 0x1F) != ep_id) continue;
        uint64_t event_trb = (uint64_t)c->param | ((uint64_t)c->status << 32);
        if (event_trb != xhci_intr_trb_phys[controller_id][xdev_index][ep_id]) continue;
        ev = *c;
        for (int j = i + 1; j < controller->ev_pending_count; j++) controller->ev_pending[j - 1] = controller->ev_pending[j];
        controller->ev_pending_count--;
        got = 1;
        break;
    }

    if (!got) {
        struct xhci_trb tmp;
        while (xhci_ev_dequeue(controller, &tmp) == 0) {
            uint64_t event_trb = (uint64_t)tmp.param | ((uint64_t)tmp.status << 32);
            if (trb_type(&tmp) == XHCI_TRB_TRANSFER_EVENT &&
                (uint8_t)(tmp.flags >> 24) == xd->slot_id &&
                (int)((tmp.flags >> 16) & 0x1F) == ep_id &&
                event_trb == xhci_intr_trb_phys[controller_id][xdev_index][ep_id]) {
                ev = tmp;
                got = 1;
                break;
            }
            xhci_ev_park(controller, &tmp);
        }
    }
    if (!got) return 0;

    xd->ep_armed[ep_id] = 0;
    xhci_intr_trb_phys[controller_id][xdev_index][ep_id] = 0;
    uint32_t cc = trb_cc(&ev);
    uint16_t armed = xd->ep_armed_len[ep_id];

    if (cc == 6) {
        kprintf("[xhci] interrupt endpoint stalled: slot=%u ep=%d\n",
                xd->slot_id, ep_id);
        (void)xhci_recover_endpoint(controller, xd, ep_id);
        return -1;
    }
    if (cc != 1 && cc != 13) return -1;

    uint32_t residue = ev.control & 0x00FFFFFFu;
    if (cc != 13 || residue > armed) residue = 0;
    int actual = (int)armed - (int)residue;
    if (actual < 0) actual = 0;
    if (actual > (int)len) actual = (int)len;
    if (actual > 0)
        memcpy(data, xhci_dma_virt(controller, xd->ep_buf_phys[ep_id]),
               (size_t)actual);

    return actual;
}

int xhci_warm_reset_port(uint8_t controller_id, int port) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (controller->op_regs == NULL || port < 0 || port >= controller->num_ports) return -1;
    uint32_t ps = port_rd(controller, port);
    port_wr(controller, port, (ps & 0x1FF) | XHCI_PORTSC_WPR);
    if (xhci_wait_port_clear(controller, port, XHCI_PORTSC_WPR, 1000) != 0) return -1;
    mdelay(20);
    ps = port_rd(controller, port);
    port_wr(controller, port, ps | (ps & (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | XHCI_PORTSC_WRC | XHCI_PORTSC_OCC | XHCI_PORTSC_PRC | XHCI_PORTSC_PLC | XHCI_PORTSC_CEC)));
    return (port_rd(controller, port) & XHCI_PORTSC_CCS) ? 0 : -1;
}
int xhci_suspend_port(uint8_t controller_id, int port) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (controller->op_regs == NULL || port < 0 || port >= controller->num_ports) return -1;
    uint32_t ps = port_rd(controller, port);
    port_wr(controller, port, (ps & 0x1FF) | (3 << XHCI_PORTSC_PLS_SHIFT) | XHCI_PORTSC_LWS);
    kprintf("[xhci] port %d suspended to U3\n", port);
    return 0;
}
int xhci_resume_port(uint8_t controller_id, int port) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (controller->op_regs == NULL || port < 0 || port >= controller->num_ports) return -1;
    uint32_t ps = port_rd(controller, port);
    port_wr(controller, port, (ps & 0x1FF) | (0 << XHCI_PORTSC_PLS_SHIFT) | XHCI_PORTSC_LWS);
    kprintf("[xhci] port %d resumed to U0\n", port);
    return 0;
}
int xhci_suspend(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (controller->op_regs == NULL) return -1;
    op_wr(controller, XHCI_OP_USBCMD, op_rd(controller, XHCI_OP_USBCMD) & ~XHCI_USBCMD_RUN);
    kprintf("[xhci] controller suspended\n");
    return 0;
}
int xhci_resume(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (controller->op_regs == NULL) return -1;
    op_wr(controller, XHCI_OP_USBCMD, op_rd(controller, XHCI_OP_USBCMD) | XHCI_USBCMD_RUN);
    kprintf("[xhci] controller resumed\n");
    return 0;
}
int xhci_configure_endpoint(uint8_t controller_id, uint8_t usb_addr, uint8_t endpoint, uint16_t max_packet, int ep_type) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    xhci_dev_t *xd = find_xdev(controller, usb_addr);
    if (!xd) return -1;
    return xhci_configure_ep(controller, xd, endpoint, max_packet, ep_type);
}
int xhci_disable_slot(uint8_t controller_id, uint8_t slot_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (!controller->op_regs) return -1;
    struct xhci_trb cmd = {0}, ev;
    cmd.flags = (XHCI_TRB_CMD_DISABLE_SLOT << XHCI_TRB_TYPE_SHIFT) | ((uint32_t)slot_id << 24);
    if (xhci_cmd_submit(controller, cmd, &ev) != 0) return -1;
    kprintf("[xhci] disabled slot %d\n", slot_id);
    return 0;
}

int xhci_free_device(uint8_t controller_id, uint8_t usb_addr) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    xhci_dev_t *xd = find_xdev(controller, usb_addr);
    if (!xd) return -1;
    uint8_t slot = xd->slot_id;
    if (slot) (void)xhci_disable_slot((uint8_t)xhci_controller_id_from_ptr(controller), slot);
    xhci_release_xdev(controller, xd);
    return 0;
}

int xhci_active_slot_count(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return 0;

    int n = 0;
    for (int i = 0; i < XHCI_MAX_DEVS; i++)
        if (controller->xdevs[i].in_use && controller->xdevs[i].slot_id) n++;
    return n;
}
int xhci_stop_endpoint(uint8_t controller_id, uint8_t slot_id, uint8_t ep_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller || !slot_id || ep_id == 0 || ep_id >= 32)
        return -1;

    struct xhci_trb cmd = {0};
    cmd.flags = (XHCI_TRB_CMD_STOP_ENDPOINT << XHCI_TRB_TYPE_SHIFT) |
                ((uint32_t)ep_id << 16) |
                ((uint32_t)slot_id << 24);

    return xhci_cmd_submit(controller, cmd, NULL);
}

static int xhci_isoc_configure(xhci_controller_t *controller, xhci_dev_t *xd, uint8_t endpoint, uint16_t max_packet, int is_in) {
    int ep_num = endpoint & 0x0F;
    int ep_id = ep_num * 2 + (is_in ? 1 : 0);
    int want = is_in ? XHCI_EP_ISOCH_IN : XHCI_EP_ISOCH_OUT;
    if (ep_id <= 1 || ep_id >= 32) return -1;

    if (xd->ep_configured[ep_id] && xd->ep_type[ep_id] != (uint8_t)want) {
        xd->ep_configured[ep_id] = 0;
        xd->ep_type[ep_id] = (uint8_t)want;
    }
    return xhci_configure_ep(controller, xd, endpoint, max_packet, want);
}

int xhci_isoc_stream(uint8_t controller_id, uint8_t dev_addr, uint8_t endpoint, uint16_t max_packet,
                     void *data, uint32_t len, uint32_t packet_bytes,
                     uint32_t *frames_out) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (frames_out) *frames_out = 0;
    if (controller->op_regs == NULL || !data || len == 0) return -1;
    xhci_dev_t *xd = find_xdev(controller, dev_addr);
    if (!xd) return -1;
    int is_in = (endpoint & 0x80) ? 1 : 0;
    int ep_num = endpoint & 0x0F;
    int ep_id = ep_num * 2 + (is_in ? 1 : 0);
    if (packet_bytes == 0) packet_bytes = max_packet ? max_packet : len;
    if (packet_bytes == 0) return -1;
    uint32_t npkts = len / packet_bytes;
    if (npkts == 0) npkts = 1;
    if (npkts > XHCI_ISOC_MAX_STREAM_PKTS) npkts = XHCI_ISOC_MAX_STREAM_PKTS;

    if (xhci_isoc_configure(controller, xd, endpoint, max_packet ? max_packet : packet_bytes, is_in) != 0)
        return -1;
    uint64_t buf_phys = xhci_dma_alloc(controller, (size_t)((len + 0xFFF) / 0x1000) * PAGE_SIZE);
    if (!buf_phys) return -1;
    void *buf = xhci_dma_virt(controller, buf_phys);
    if (is_in) memset(buf, 0, len);
    else       memcpy(buf, data, len);

    {
        uint32_t m0 = xhci_mfindex(controller);
        for (volatile int i = 0; i < 200000; i++) { }
        uint32_t m1 = xhci_mfindex(controller);
        controller->isoc_clock_live = (m1 != m0);
    }
    for (uint32_t i = 0; i < npkts; i++) {
        struct xhci_trb trb;
        memset(&trb, 0, sizeof(trb));
        uint32_t off = i * packet_bytes;
        trb.param = (uint32_t)(buf_phys + off);
        trb.status = (uint32_t)((buf_phys + off) >> 32);

        trb.control = 0;

        uint32_t plen = packet_bytes;
        if (off + plen > len) plen = len - off;
        trb.flags = (XHCI_TRB_ISOCH << XHCI_TRB_TYPE_SHIFT) |
                    XHCI_TRB_ISOCH_SIA |
                    (1u << 2) |
                    ((plen & 0x1FFFF)) |
                    XHCI_TRB_IOC;
        if (xhci_ring_enqueue(xd, ep_id, trb) != 0) {
            xhci_dma_free(controller, buf_phys);
            return -1;
        }
        controller->isoc_pkts_submitted++;
    }

    db_wr(controller, xd->slot_id, (uint32_t)ep_id);

    uint32_t frame_start = xhci_frame_now(controller);
    uint32_t completed = 0;
    for (uint32_t i = 0; i < npkts; i++) {
        struct xhci_trb ev;
        if (xhci_wait_transfer_event(controller, xd, ep_id, XHCI_ISOC_PKT_TIMEOUT_MS, &ev) != 0) {
            controller->isoc_timeouts++;
            kprintf("[xhci] isoc timeout: slot=%u ep=%d after %u/%u packet(s), "
                    "gave up at frame %u (waited %u ms/packet)\n",
                    xd->slot_id, ep_id, completed, npkts,
                    (unsigned)xhci_frame_now(controller), (unsigned)XHCI_ISOC_PKT_TIMEOUT_MS);
            break;
        }
        uint32_t cc = trb_cc(&ev);
        if (cc == 1 || cc == 13) completed++;
        else {

            controller->isoc_timeouts++;
        }
    }
    uint32_t frame_end = xhci_frame_now(controller);
    uint32_t elapsed = (frame_end >= frame_start) ? (frame_end - frame_start + 1) : 0;

    controller->isoc_pkts_completed += completed;
    controller->last_stream_frames = elapsed;

    if (completed < npkts) controller->isoc_overruns += (npkts - completed);
    if (completed == 0) controller->isoc_underruns++;

    if (is_in && completed) memcpy(data, buf, len);
    xhci_dma_free(controller, buf_phys);

    if (frames_out) *frames_out = completed;
    return completed > 0 ? (int)(completed * packet_bytes) : -1;
}

int xhci_isochronous_transfer(uint8_t controller_id, uint8_t dev_addr, uint8_t endpoint, int low_speed,
                              uint16_t max_packet, void *data, uint32_t len, int is_in) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    (void)low_speed;
    if (is_in) {  }
    uint32_t frames = 0;
    int r = xhci_isoc_stream((uint8_t)xhci_controller_id_from_ptr(controller), dev_addr, endpoint, max_packet, data, len,
                             max_packet ? max_packet : len, &frames);
    if (r < 0) return -1;
    kprintf("[xhci] isoc transfer dev %d ep 0x%02x len %u -> OK (%u frame(s))\n",
            dev_addr, endpoint, len, frames);
    return r;
}

int xhci_isochronous_transfer_ex(uint8_t controller_id, uint8_t dev_addr, uint8_t endpoint, uint16_t max_packet, void *data, uint32_t len, uint32_t num_tds, uint32_t *transferred) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    if (!data || len == 0) return -1;
    uint32_t total = 0;
    uint32_t chunk = len / (num_tds ? num_tds : 1);
    if (chunk == 0) chunk = len;
    for (uint32_t i = 0; i < (num_tds ? num_tds : 1); i++) {
        uint32_t off = i * chunk;
        if (off >= len) break;
        uint32_t cur = chunk;
        if (off + cur > len) cur = len - off;
        int is_in = (endpoint & 0x80) ? 1 : 0;
        int r = xhci_isochronous_transfer((uint8_t)xhci_controller_id_from_ptr(controller), dev_addr, endpoint, 0, max_packet, (uint8_t*)data + off, cur, is_in);
        if (r < 0) return -1;
        total += cur;
    }
    if (transferred) *transferred = total;
    return 0;
}
int xhci_poll_event(uint8_t controller_id, void *event_trb_out) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    struct xhci_trb ev;
    int r = xhci_poll_event_type(controller, 32, &ev);
    if (r == 0 && event_trb_out) memcpy(event_trb_out, &ev, sizeof(ev));
    return r;
}
int xhci_handle_events(uint8_t controller_id) {
    xhci_controller_t *controller = xhci_controller_get(controller_id);
    if (!controller) return -1;

    struct xhci_trb ev;
    int handled = 0;

    while (xhci_ev_take_parked(controller, 0, &ev) == 0) handled++;
    while (xhci_ev_dequeue(controller, &ev) == 0) handled++;
    if (handled) kprintf("[xhci] handled %d events\n", handled);
    return handled;
}