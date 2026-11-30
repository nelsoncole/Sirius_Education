#include <kernel/drivers/input/mouse.h>
#include <kernel/drivers/bus/pci/pci.h>
#include <kernel/arch/x86_64/mm/vmm.h>
#include <kernel/arch/x86_64/kapi/irq.h>
#include <kernel/klib.h>
#include <kernel/kernel/sched/wait.h>
#include <kernel/kernel/sched/wakeup.h>
#include <kernel/kernel/sched/scheduler.h>

#define IRQ_MOUSE 12

#define PCI_SUBCLASS_SERIAL_OTHER 0x80

#define DW_IC_CON           0x00
#define DW_IC_TAR           0x04
#define DW_IC_DATA_CMD      0x10
#define DW_IC_FS_SCL_HCNT   0x1C
#define DW_IC_FS_SCL_LCNT   0x20
#define DW_IC_INTR_STAT     0x2C
#define DW_IC_INTR_MASK     0x30
#define DW_IC_CLR_INTR      0x40
#define DW_IC_CLR_TX_ABRT   0x54
#define DW_IC_CLR_STOP_DET  0x60
#define DW_IC_TX_ABRT_SOURCE 0x80
#define DW_IC_ENABLE        0x6C
#define DW_IC_STATUS        0x70
#define LPSS_RESETS         0x204

#define IC_CON_MASTER           (1 << 0)
#define IC_CON_SPEED_FAST       (2 << 1)
#define IC_CON_RESTART_EN       (1 << 5)
#define IC_CON_SLAVE_DISABLE    (1 << 6)
#define IC_DATA_CMD_READ        (1 << 8)
#define IC_DATA_CMD_STOP        (1 << 9)
#define IC_STATUS_TFNF          (1 << 1)
#define IC_STATUS_TFE           (1 << 2)
#define IC_STATUS_RFNE          (1 << 3)

#define IC_INTR_RX_FULL          (1 << 2)
#define IC_INTR_TX_ABRT          (1 << 6)
#define IC_INTR_STOP_DET         (1 << 9)

#define HID_I2C_CMD_RESET       0x01
#define HID_I2C_CMD_SET_POWER   0x08
#define HID_I2C_POWER_ON        0x00

typedef struct __attribute__((packed)) {
    uint16_t wHIDDescLength;
    uint16_t bcdVersion;
    uint16_t wReportDescLength;
    uint16_t wReportDescRegister;
    uint16_t wInputRegister;
    uint16_t wMaxInputLength;
    uint16_t wOutputRegister;
    uint16_t wMaxOutputLength;
    uint16_t wCommandRegister;
    uint16_t wDataRegister;
    uint16_t wVendorID;
    uint16_t wProductID;
    uint16_t wVersionID;
    uint32_t reserved;
} hid_i2c_descriptor_t;

static uint8_t g_mouse_cycle = 0;
static uint8_t g_mouse_bytes[3];

#define MOUSE_BUFFER_SIZE 128
static mouse_packet_t g_mouse_buffer[MOUSE_BUFFER_SIZE];
static int g_mouse_head = 0;
static int g_mouse_tail = 0;
static int g_mouse_read_wait;
static size_t g_mouse_dropped;

static uintptr_t g_i2c_mmio = 0;
static uint8_t g_i2c_slave_addr = 0;
static hid_i2c_descriptor_t g_hid_desc;
static uint8_t g_hid_i2c_active = 0;
static uint16_t g_last_x = 0;
static uint16_t g_last_y = 0;
static uint8_t g_touch_active = 0;
static volatile uint32_t g_i2c_irq_count = 0;
static volatile uint32_t g_hid_report_count = 0;

static inline uint8_t inb(uint16_t port)
{
    uint8_t ret;
    __asm__ __volatile__("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outb(uint16_t port, uint8_t val)
{
    __asm__ __volatile__("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline void mmio_write32(uintptr_t base, uint32_t reg, uint32_t val)
{
    *(volatile uint32_t *)(base + reg) = val;
}

static inline uint32_t mmio_read32(uintptr_t base, uint32_t reg)
{
    return *(volatile uint32_t *)(base + reg);
}

static void mouse_push_packet(uint8_t buttons, int16_t dx, int16_t dy)
{
    mouse_packet_t packet;
    packet.buttons = buttons;
    packet.delta_x = dx;
    packet.delta_y = dy;

    int next = (g_mouse_head + 1) % MOUSE_BUFFER_SIZE;
    if (next != g_mouse_tail)
    {
        g_mouse_buffer[g_mouse_head] = packet;
        g_mouse_head = next;
    }
    else
    {
        g_mouse_dropped++;
    }
}

static int i2c_write_read(uintptr_t base, uint8_t addr, const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len)
{
    mmio_write32(base, DW_IC_ENABLE, 0);
    mmio_write32(base, DW_IC_TAR, addr & 0x7F);
    mmio_write32(base, DW_IC_ENABLE, 1);

    for (size_t i = 0; i < tx_len; i++)
    {
        uint32_t timeout = 100000;
        while (!(mmio_read32(base, DW_IC_STATUS) & IC_STATUS_TFNF))
        {
            if (--timeout == 0) return -1;
        }
        uint32_t cmd = tx[i];
        if (rx_len == 0 && i == tx_len - 1) cmd |= IC_DATA_CMD_STOP;
        mmio_write32(base, DW_IC_DATA_CMD, cmd);
    }

    for (size_t i = 0; i < rx_len; i++)
    {
        uint32_t timeout = 100000;
        while (!(mmio_read32(base, DW_IC_STATUS) & IC_STATUS_TFNF))
        {
            if (--timeout == 0) return -1;
        }
        uint32_t cmd = IC_DATA_CMD_READ;
        if (i == rx_len - 1) cmd |= IC_DATA_CMD_STOP;
        mmio_write32(base, DW_IC_DATA_CMD, cmd);

        timeout = 100000;
        while (!(mmio_read32(base, DW_IC_STATUS) & IC_STATUS_RFNE))
        {
            if (--timeout == 0) return -1;
        }
        rx[i] = (uint8_t)(mmio_read32(base, DW_IC_DATA_CMD) & 0xFF);
    }

    uint32_t timeout = 100000;
    while (!(mmio_read32(base, DW_IC_STATUS) & IC_STATUS_TFE))
    {
        if (--timeout == 0) return -1;
    }

    return 0;
}

static int hid_i2c_probe_device(uintptr_t base, uint8_t slave_addr, uint16_t desc_reg)
{
    uint8_t reg_buf[2];
    reg_buf[0] = desc_reg & 0xFF;
    reg_buf[1] = (desc_reg >> 8) & 0xFF;

    if (i2c_write_read(base, slave_addr, reg_buf, 2, (uint8_t *)&g_hid_desc, sizeof(hid_i2c_descriptor_t)) != 0)
        return -1;

    if (g_hid_desc.wHIDDescLength != 0x001E || g_hid_desc.bcdVersion != 0x0100)
        return -1;

    uint8_t cmd[4];
    cmd[0] = g_hid_desc.wCommandRegister & 0xFF;
    cmd[1] = (g_hid_desc.wCommandRegister >> 8) & 0xFF;
    cmd[2] = HID_I2C_POWER_ON;
    cmd[3] = HID_I2C_CMD_SET_POWER;
    i2c_write_read(base, slave_addr, cmd, 4, NULL, 0);

    cmd[0] = g_hid_desc.wCommandRegister & 0xFF;
    cmd[1] = (g_hid_desc.wCommandRegister >> 8) & 0xFF;
    cmd[2] = 0x00;
    cmd[3] = HID_I2C_CMD_RESET;
    i2c_write_read(base, slave_addr, cmd, 4, NULL, 0);

    for (volatile int i = 0; i < 1000000; i++);

    uint8_t reset_resp[2] = {0xFF, 0xFF};
    reg_buf[0] = g_hid_desc.wInputRegister & 0xFF;
    reg_buf[1] = (g_hid_desc.wInputRegister >> 8) & 0xFF;
    i2c_write_read(base, slave_addr, reg_buf, 2, reset_resp, 2);

    if (reset_resp[0] != 0x00 || reset_resp[1] != 0x00)
        return -1;

    return 0;
}

static void hid_i2c_read_input(void)
{
    if (!g_hid_i2c_active || !g_i2c_mmio ||
        g_hid_desc.wMaxInputLength < 2 ||
        g_hid_desc.wMaxInputLength > 64)
        return;

    uint8_t buf[64] = {0};
    uint8_t reg_buf[2] = {
        (uint8_t)(g_hid_desc.wInputRegister & 0xFF),
        (uint8_t)(g_hid_desc.wInputRegister >> 8)
    };

    if (i2c_write_read(g_i2c_mmio, g_i2c_slave_addr,
                       reg_buf, sizeof(reg_buf),
                       buf, g_hid_desc.wMaxInputLength) != 0)
    {
        kprintf("[HID] Falha na leitura I2C. STATUS=0x%x\n",
                mmio_read32(g_i2c_mmio, DW_IC_STATUS));
        return;
    }

    uint16_t packet_len = (uint16_t)buf[0] |
                          ((uint16_t)buf[1] << 8);

    if (packet_len < 2 || packet_len == 0xFFFF ||
        packet_len > g_hid_desc.wMaxInputLength)
        return;

    g_hid_report_count++;

    kprintf("[HID] Relatorio #%u len=%u:",
            g_hid_report_count, packet_len);

    for (uint16_t i = 0; i < packet_len && i < 16; i++)
        kprintf(" %02x", buf[i]);

    kprintf("\n");

    if (packet_len <= 8)
    {
        if (packet_len < 6)
        {
            kprintf("[HID] Relatorio relativo demasiado curto: %u\n",
                    packet_len);
            return;
        }

        uint8_t buttons = buf[3] & 0x07;
        int16_t dx = (int8_t)buf[4];
        int16_t dy = (int8_t)buf[5];

        if (dx || dy || buttons)
        {
            mouse_push_packet(buttons, dx, -dy);
            kprintf("[HID] Mouse: dx=%d dy=%d buttons=0x%x\n",
                    dx, -dy, buttons);
        }
    }
    else
    {
        if (packet_len < 8)
            return;

        uint8_t tip = buf[3] & 0x01;
        uint16_t x = (uint16_t)buf[4] |
                     ((uint16_t)buf[5] << 8);
        uint16_t y = (uint16_t)buf[6] |
                     ((uint16_t)buf[7] << 8);
        uint8_t buttons = (packet_len > 11) ? (buf[11] & 0x03) : 0;

        if (tip)
        {
            if (g_touch_active)
            {
                int16_t dx = (int16_t)((int32_t)x - (int32_t)g_last_x) / 4;
                int16_t dy = (int16_t)((int32_t)y - (int32_t)g_last_y) / 4;

                if (dx || dy || buttons)
                {
                    mouse_push_packet(buttons, dx, -dy);
                    kprintf("[HID] Touch: x=%u y=%u dx=%d dy=%d buttons=0x%x\n",
                            x, y, dx, -dy, buttons);
                }
            }

            g_last_x = x;
            g_last_y = y;
            g_touch_active = 1;
        }
        else
        {
            g_touch_active = 0;

            if (buttons)
            {
                mouse_push_packet(buttons, 0, 0);
                kprintf("[HID] Touch release: buttons=0x%x\n", buttons);
            }
        }
    }
}

__attribute__((force_align_arg_pointer))
void mouse_i2c_handler(void)
{
    if (!g_i2c_mmio)
        return;

    uint32_t intr = mmio_read32(g_i2c_mmio, DW_IC_INTR_STAT);
    if (!intr)
        return;

    g_i2c_irq_count++;

    uint32_t status = mmio_read32(g_i2c_mmio, DW_IC_STATUS);

    kprintf("[I2C IRQ] #%u INTR=0x%x STATUS=0x%x\n",
            g_i2c_irq_count, intr, status);

    if (intr & IC_INTR_TX_ABRT)
    {
        uint32_t source = mmio_read32(g_i2c_mmio, DW_IC_TX_ABRT_SOURCE);
        kprintf("[I2C IRQ] TX_ABRT source=0x%x\n", source);
        mmio_read32(g_i2c_mmio, DW_IC_CLR_TX_ABRT);
    }

    if (intr & IC_INTR_STOP_DET)
        mmio_read32(g_i2c_mmio, DW_IC_CLR_STOP_DET);

    if (intr & IC_INTR_RX_FULL)
        kprintf("[I2C IRQ] RX FIFO tem dados; leitura pela rotina I2C.\n");

    mmio_read32(g_i2c_mmio, DW_IC_CLR_INTR);
}

static int mouse_i2c_pci_probe(pci_device_t *dev)
{
    if (g_hid_i2c_active)
        return -1;

    if (dev->vendor_id != 0x8086 && dev->vendor_id != 0x1022)
        return -1;

    pci_enable_mmio_busmastering(dev);

    uint64_t phys_bar = (uint64_t)(dev->bar[0] & ~0xFULL);
    if ((dev->bar[0] & 0x06) == 0x04)
        phys_bar |= ((uint64_t)dev->bar[1] << 32);

    if (phys_bar == 0)
        return -1;

    uintptr_t mmio_base = (uintptr_t)vmm_map_device(phys_bar, 0x1000);
    if (!mmio_base)
        return -1;

    if (dev->vendor_id == 0x8086)
        mmio_write32(mmio_base, LPSS_RESETS, 0x03);

    mmio_write32(mmio_base, DW_IC_ENABLE, 0);
    mmio_write32(mmio_base, DW_IC_CON, IC_CON_MASTER | IC_CON_SPEED_FAST | IC_CON_RESTART_EN | IC_CON_SLAVE_DISABLE);
    mmio_write32(mmio_base, DW_IC_FS_SCL_HCNT, 0x3C);
    mmio_write32(mmio_base, DW_IC_FS_SCL_LCNT, 0x82);
    mmio_write32(mmio_base, DW_IC_INTR_MASK, 0);
    mmio_read32(mmio_base, DW_IC_CLR_INTR);

    const uint8_t common_addrs[] = { 0x15, 0x2C, 0x20, 0x38 };
    const uint16_t common_regs[] = { 0x0001, 0x0020 };

    for (size_t a = 0; a < 4; a++)
    {
        for (size_t r = 0; r < 2; r++)
        {
            if (hid_i2c_probe_device(mmio_base, common_addrs[a], common_regs[r]) == 0)
            {
                g_i2c_mmio = mmio_base;
                g_i2c_slave_addr = common_addrs[a];
                g_hid_i2c_active = 1;

                uint8_t irq = pci_route_ioapic_irq(dev);
                kapi_register_irq_handler(dev, mouse_i2c_handler);

                mmio_read32(mmio_base, DW_IC_CLR_INTR);
                mmio_write32(mmio_base, DW_IC_INTR_MASK,
                             IC_INTR_RX_FULL | IC_INTR_TX_ABRT | IC_INTR_STOP_DET);

                kprintf("[Rato] HID I2C ativo: VID=0x%x ADDR=0x%x DESC=0x%x IRQ PCI=%u MAX_INPUT=%u\\n",
                        dev->vendor_id, g_i2c_slave_addr, common_regs[r],
                        irq, g_hid_desc.wMaxInputLength);
                kprintf("[HID] IRQ PCI = evento do controlador I2C; nao e o sinal GPIO do HID.\\n");
                return 0;
            }
        }
    }

    return -1;
}

static void mouse_wait(uint8_t type)
{
    uint32_t timeout = 100000;
    if (type == 0)
    {
        while (timeout--)
        {
            if ((inb(MOUSE_STATUS_PORT) & 1) == 1) return;
        }
    }
    else
    {
        while (timeout--)
        {
            if ((inb(MOUSE_STATUS_PORT) & 2) == 0) return;
        }
    }
}

static void mouse_flush_buffer(void)
{
    uint32_t timeout = 10000;
    while ((inb(MOUSE_STATUS_PORT) & 1) && timeout--)
    {
        inb(MOUSE_DATA_PORT);
    }
}

static void mouse_write_cmd(uint8_t cmd)
{
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, MOUSE_CMD_WRITE_NEXT);
    mouse_wait(1);
    outb(MOUSE_DATA_PORT, cmd);
}

void mouse_ps2_init(void)
{
    (void)g_mouse_read_wait;

    g_mouse_cycle = 0;
    g_mouse_head = 0;
    g_mouse_tail = 0;
    g_mouse_dropped = 0;
    g_hid_i2c_active = 0;

    pci_load_devices_by_class(PCI_CLASS_SERIAL_BUS, PCI_SUBCLASS_SERIAL_OTHER, mouse_i2c_pci_probe);
    if (g_hid_i2c_active)
        return;

    kprintf("[Rato] Inicializando barramento auxiliar PS/2 (IRQ %d)...\n", IRQ_MOUSE);
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, 0xAD);
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, 0xA7);
    mouse_flush_buffer();
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, 0x20);
    mouse_wait(0);
    uint8_t status = inb(MOUSE_DATA_PORT);
    status |= (1 << 1);
    status &= ~(1 << 5);
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, 0x60);
    mouse_wait(1);
    outb(MOUSE_DATA_PORT, status);
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, 0xAE);
    mouse_wait(1);
    outb(MOUSE_STATUS_PORT, 0xA8);
    mouse_write_cmd(0xFF);
    mouse_wait(0);
    uint8_t ack = inb(MOUSE_DATA_PORT);
    mouse_wait(0);
    uint8_t bat = inb(MOUSE_DATA_PORT);
    mouse_wait(0);
    uint8_t id = inb(MOUSE_DATA_PORT);
    kprintf("[Rato] PS/2 Reset: ACK=0x%x BAT=0x%x ID=0x%x\n", ack, bat, id);
    mouse_write_cmd(0xF6);
    mouse_wait(0);
    inb(MOUSE_DATA_PORT);
    mouse_write_cmd(MOUSE_CMD_ENABLE_REPT);
    mouse_wait(0);
    inb(MOUSE_DATA_PORT);
    irq_handler(IRQ_MOUSE, mouse_handler);
    kprintf("[Rato] Inicialização PS/2 concluída com sucesso.\n");
}

__attribute__((force_align_arg_pointer))
void mouse_handler(void)
{
    uint8_t status = inb(MOUSE_STATUS_PORT);
    if (!(status & 1)) return;
    if (!(status & 0x20)) return;

    uint8_t mouse_byte = inb(MOUSE_DATA_PORT);

    if (g_mouse_cycle == 0 && !(mouse_byte & (1 << 3))) return;

    g_mouse_bytes[g_mouse_cycle++] = mouse_byte;

    if (g_mouse_cycle == 3)
    {
        g_mouse_cycle = 0;

        uint8_t buttons = g_mouse_bytes[0] & 0x07;
        int16_t delta_x = (g_mouse_bytes[0] & MOUSE_X_SIGN)
                              ? (int16_t)(g_mouse_bytes[1] | 0xFF00)
                              : (int16_t)g_mouse_bytes[1];
        int16_t delta_y = (g_mouse_bytes[0] & MOUSE_Y_SIGN)
                              ? (int16_t)(g_mouse_bytes[2] | 0xFF00)
                              : (int16_t)g_mouse_bytes[2];
        delta_y = -delta_y;
        mouse_push_packet(buttons, delta_x, delta_y);

        kprintf("PS/2 [%dx%d %2x] ",delta_x, delta_y, buttons);
    }
}

int mouse_get_packet(mouse_packet_t *packet)
{
    if (!packet)
        return 0;

    while (g_mouse_tail == g_mouse_head)
    {
        if (g_hid_i2c_active)
        {
            hid_i2c_read_input();

            if (g_mouse_tail != g_mouse_head)
                break;

            schedule();
        }
        else
        {
            __asm__ __volatile__("sti; hlt; sti;" ::: "memory");
            schedule();
        }
    }

    *packet = g_mouse_buffer[g_mouse_tail];
    g_mouse_tail = (g_mouse_tail + 1) % MOUSE_BUFFER_SIZE;
    return 1;
}