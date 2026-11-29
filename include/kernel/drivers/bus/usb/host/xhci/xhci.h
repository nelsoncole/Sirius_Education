#ifndef _XHCI_H_
#define _XHCI_H_

#include <kernel/lib/stdint.h>
#include <kernel/lib/stddef.h>
#include <kernel/drivers/bus/pci/pci.h>


/* Limites de recursos do controlador. */
#define XHCI_MAX_CONTROLLERS       8
#define XHCI_MAX_DEVS              16
#define XHCI_RING_TRBS             256
#define XHCI_CTX_BYTES             2048
#define XHCI_DMA_ALLOCATION_MAX    1024
#define XHCI_EV_PENDING_MAX        16

/* Identificadores dos endpoints definidos pelo xHCI. */
#define XHCI_EP_CONTROL            4
#define XHCI_EP_BULK_OUT           2
#define XHCI_EP_BULK_IN            6
#define XHCI_EP_INTR_OUT           3
#define XHCI_EP_INTR_IN            7
#define XHCI_EP_ISOCH_OUT          1
#define XHCI_EP_ISOCH_IN           5

/* Registo MFINDEX na área de runtime. */
#define XHCI_RT_MFINDEX            0x00

/* Limites e tempos usados nas transferências isócronas. */
#define XHCI_ISOC_MAX_STREAM_PKTS  32u
#define XHCI_ISOC_PKT_TIMEOUT_MS   20u

/*
 * TRB de 16 bytes.
 * Cada campo representa um DWORD do TRB.
 */
typedef struct xhci_trb {
    uint32_t param;
    uint32_t status;
    uint32_t control;
    uint32_t flags;
} __attribute__((packed)) xhci_trb_t;

/* Entrada da tabela Event Ring Segment Table. */
typedef struct xhci_erst_entry {
    uint32_t addr_lo;
    uint32_t addr_hi;
    uint32_t size;
    uint32_t reserved;
} __attribute__((packed)) xhci_erst_entry_t;

/* Registo de uma alocação de memória DMA. */
typedef struct {
    uint64_t phys;
    void *virt;
    void *allocation;
    size_t allocation_size;
    size_t size;
    int used;
} xhci_dma_allocation_t;

/* Estado de um dispositivo USB associado ao controlador. */
typedef struct {
    int in_use;
    uint8_t usb_addr;
    uint8_t slot_id;
    int port;
    uint8_t root_port;
    uint32_t route_string;
    int speed;

    uint64_t dev_ctx_phys;
    uint64_t input_ctx_phys;

    uint64_t ep_ring_phys[32];
    xhci_trb_t *ep_ring[32];

    uint16_t ep_max_packet[32];
    uint8_t ep_type[32];
    int ep_cycle[32];
    int ep_idx[32];
    int ep_configured[32];

    uint64_t ep_buf_phys[32];
    uint16_t ep_armed_len[32];
    uint8_t ep_armed[32];
} xhci_dev_t;

/*
 * Estado do controlador xHCI.
 * As estruturas e os buffers referenciados pelo hardware são alocados
 * através do gestor DMA; os restantes campos são usados pelo kernel.
 */
typedef struct xhci_controller {
    int in_use;
    int initialized;

    pci_device_t *pci;
    uint8_t pci_bus;
    uint8_t pci_dev;
    uint8_t pci_func;
    uint8_t irq_line;

    volatile uint32_t irq_count;
    volatile uint32_t irq_events;
    volatile uint32_t irq_pcd;
    volatile int port_change_pending;

    volatile uint8_t *mmio;
    volatile uint8_t *cap_regs;
    volatile uint32_t *op_regs;
    volatile uint32_t *rt_regs;
    volatile uint32_t *db_regs;

    uint64_t mmio_phys;
    uint32_t op_offset;
    uint32_t rt_offset;
    uint32_t db_offset;

    int num_ports;
    int num_slots;
    int max_scratchpads;
    int context_size;
    int port_count;
    int has_64bit;

    uint64_t *dcbaa;
    uint64_t *scratchpad_arr;
    xhci_trb_t *cmd_ring;
    xhci_trb_t *event_ring;
    xhci_erst_entry_t *erst;

    uint64_t dcbaa_phys;
    uint64_t cmd_ring_phys;
    uint64_t event_ring_phys;
    uint64_t erst_phys;

    int cmd_ring_cycle;
    int cmd_ring_idx;
    int event_ring_cycle;
    int event_ring_idx;

    xhci_trb_t ev_pending[XHCI_EV_PENDING_MAX];
    int ev_pending_count;

    xhci_dma_allocation_t dma_allocations[XHCI_DMA_ALLOCATION_MAX];

    uint32_t isoc_pkts_submitted;
    uint32_t isoc_pkts_completed;
    uint32_t isoc_overruns;
    uint32_t isoc_underruns;
    uint32_t isoc_timeouts;
    uint32_t last_stream_frames;
    int isoc_clock_live;

    xhci_dev_t xdevs[XHCI_MAX_DEVS];
} xhci_controller_t;

/* Identificador usado para selecionar uma instância do controlador. */
typedef uint8_t xhci_controller_id_t;
#define XHCI_CONTROLLER_INVALID    0xFFu

/* Inicialização e identificação do controlador. */
int xhci_init(pci_device_t *dev);
int xhci_get_controller_id(pci_device_t *dev);

/* Operações sobre as portas USB. */
int xhci_get_port_count(xhci_controller_id_t controller_id);
int xhci_get_max_ports(xhci_controller_id_t controller_id);
int xhci_port_has_device(xhci_controller_id_t controller_id, int port);
int xhci_port_speed(xhci_controller_id_t controller_id, int port);
int xhci_reset_port(xhci_controller_id_t controller_id, int port);
int xhci_warm_reset_port(xhci_controller_id_t controller_id, int port);

/* Endereçamento e configuração inicial dos dispositivos. */
int xhci_address_device(xhci_controller_id_t controller_id, uint8_t usb_addr,
                        int port, int speed, uint8_t max_packet0);
int xhci_address_device_ex(xhci_controller_id_t controller_id, uint8_t usb_addr,
                           int port, int speed, uint8_t max_packet0,
                           uint8_t *assigned_addr_out, uint8_t *slot_id_out);
int xhci_update_max_packet0(xhci_controller_id_t controller_id,
                            uint8_t dev_addr, uint16_t max_packet0);

/* Transferências USB de controlo, bulk, interrupção e isócronas. */
int xhci_control_transfer(xhci_controller_id_t controller_id, uint8_t dev_addr,
                          int low_speed, const void *setup, void *data,
                          uint16_t data_len, uint8_t max_packet0);
int xhci_bulk_transfer(xhci_controller_id_t controller_id, uint8_t dev_addr,
                       uint8_t endpoint, void *data, uint32_t len, int in,
                       uint16_t max_packet);
int xhci_interrupt_transfer(xhci_controller_id_t controller_id, uint8_t dev_addr,
                            uint8_t endpoint, int low_speed,
                            uint16_t max_packet, void *data, uint16_t len,
                            int *toggle_io);
int xhci_isochronous_transfer(xhci_controller_id_t controller_id, uint8_t dev_addr,
                              uint8_t endpoint, int low_speed,
                              uint16_t max_packet, void *data, uint32_t len,
                              int is_in);
int xhci_isochronous_transfer_ex(xhci_controller_id_t controller_id,
                                 uint8_t dev_addr, uint8_t endpoint,
                                 uint16_t max_packet, void *data, uint32_t len,
                                 uint32_t num_tds, uint32_t *transferred);
int xhci_isoc_stream(xhci_controller_id_t controller_id, uint8_t dev_addr,
                     uint8_t endpoint, uint16_t max_packet, void *data,
                     uint32_t len, uint32_t packet_bytes, uint32_t *frames_out);

/* Gestão dos endpoints e dos slots dos dispositivos. */
int xhci_configure_endpoint(xhci_controller_id_t controller_id, uint8_t usb_addr,
                            uint8_t endpoint, uint16_t max_packet, int ep_type);
int xhci_disable_slot(xhci_controller_id_t controller_id, uint8_t slot_id);
int xhci_free_device(xhci_controller_id_t controller_id, uint8_t usb_addr);
int xhci_active_slot_count(xhci_controller_id_t controller_id);
int xhci_stop_endpoint(xhci_controller_id_t controller_id, uint8_t slot_id,
                       uint8_t ep_id);

/* Consulta e processamento de eventos e interrupções. */
int xhci_poll_event(xhci_controller_id_t controller_id, void *event_trb_out);
int xhci_handle_events(xhci_controller_id_t controller_id);
int xhci_take_port_change(xhci_controller_id_t controller_id);
uint32_t xhci_irq_taken(xhci_controller_id_t controller_id);
uint32_t xhci_irq_port_changes(xhci_controller_id_t controller_id);
int xhci_irq_line_number(xhci_controller_id_t controller_id);

/* Gestão de energia das portas e do controlador. */
int xhci_suspend_port(xhci_controller_id_t controller_id, int port);
int xhci_resume_port(xhci_controller_id_t controller_id, int port);
int xhci_suspend(xhci_controller_id_t controller_id);
int xhci_resume(xhci_controller_id_t controller_id);

/* Estatísticas das transferências isócronas. */
uint32_t xhci_isoc_last_frames(xhci_controller_id_t controller_id);
int xhci_isoc_clock_live(xhci_controller_id_t controller_id);
void xhci_isoc_stats(xhci_controller_id_t controller_id, uint32_t *submitted,
                     uint32_t *completed, uint32_t *overruns,
                     uint32_t *underruns, uint32_t *timeouts);

#endif