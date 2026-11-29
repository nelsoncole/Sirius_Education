#ifndef _XHCI_REGS_H_
#define _XHCI_REGS_H_

/* ---- xHCI capability registers (offsets from BAR0) ---- */
#define XHCI_CAP_CAPLENGTH  0x00    /* Capability Register Length (8-bit) + HCIVERSION */
#define XHCI_CAP_HCSPARAMS1 0x04    /* Structural Parameters 1 */
#define XHCI_CAP_HCSPARAMS2 0x08    /* Structural Parameters 2 */
#define XHCI_CAP_HCSPARAMS3 0x0C    /* Structural Parameters 3 */
#define XHCI_CAP_HCCPARAMS1 0x10    /* Capability Parameters 1 */
#define XHCI_CAP_DBOFF      0x14    /* Doorbell Offset */
#define XHCI_CAP_RTSOFF     0x18    /* Runtime Register Space Offset */
#define XHCI_CAP_HCCPARAMS2 0x1C    /* Capability Parameters 2 */

/* HCSPARAMS1 fields. QEMU's xHCI uses bits 24-31 for MaxPorts. */
#define HCSPARAMS1_MAX_SLOTS   0x000000FF   /* bits 0-7 */
#define HCSPARAMS1_MAX_INTRS   0x0000FF00   /* bits 8-15 */
#define HCSPARAMS1_MAX_PORTS   0xFF000000   /* bits 24-31 */

/* HCSPARAMS2 fields */
#define HCSPARAMS2_SCRATCHPAD_RESET  (1u << 27)  /* bit 27 (ERS) */
#define HCSPARAMS2_MAX_SCRATCHPADS_HI 0x01E00000  /* bits 21-25 (SPB hi) */
#define HCSPARAMS2_MAX_SCRATCHPADS_LO 0x000F8000  /* bits 15-19 (SPB lo) */
#define HCSPARAMS2_SPB_SHIFT   15
#define HCSPARAMS2_SPB_MASK    0x3FF   /* 10 bits total (15-25) */

/* HCCPARAMS1 fields */
#define HCCPARAMS1_AC64        (1u << 0)    /* 64-bit Addressing Capability */
#define HCCPARAMS1_BNC         (1u << 1)    /* BW Negotiation Capability */
#define HCCPARAMS1_CSZ         (1u << 2)    /* Context Size (0=32-byte, 1=64-byte) */
#define HCCPARAMS1_PPC         (1u << 3)    /* Port Power Control */
#define HCCPARAMS1_PIND        (1u << 4)    /* Port Indicators */
#define HCCPARAMS1_LHRC        (1u << 5)    /* Light HC Reset Capability */
#define HCCPARAMS1_LTC         (1u << 6)    /* Latency Tolerance Messaging */
#define HCCPARAMS1_NSS         (1u << 7)    /* No Secondary SID Support */
#define HCCPARAMS1_SEC_TYPE    0xFF000000   /* bits 24-31 */
#define HCCPARAMS1_XECP_SHIFT  16
#define HCCPARAMS1_XECP_MASK   0xFFFF

/* ---- xHCI operational registers (offset = CAPLENGTH from BAR0) ---- */
#define XHCI_OP_USBCMD        0x00    /* USB Command */
#define XHCI_OP_USBSTS        0x04    /* USB Status */
#define XHCI_OP_PAGESIZE      0x08    /* Page Size */
#define XHCI_OP_DNCTRL        0x14    /* Device Notification Control */
#define XHCI_OP_CRCR          0x18    /* Command Ring Control Register */
#define XHCI_OP_DCBAAP        0x30    /* Device Context Base Address Array Pointer */
#define XHCI_OP_CONFIG        0x38    /* Configure Register */

/* USBCMD bits */
#define XHCI_USBCMD_RUN       (1u << 0)    /* Run/Stop */
#define XHCI_USBCMD_HCRST     (1u << 1)    /* Host Controller Reset */
#define XHCI_USBCMD_INTE      (1u << 2)    /* Interrupter Enable */
#define XHCI_USBCMD_HSEE      (1u << 3)    /* Host System Error Enable */
#define XHCI_USBCMD_LHCRST    (1u << 7)    /* Light HC Reset */

/* USBSTS bits */
#define XHCI_USBSTS_HCH       (1u << 0)    /* HC Halted */
#define XHCI_USBSTS_HSE       (1u << 2)    /* Host System Error */
#define XHCI_USBSTS_PCD       (1u << 4)    /* Port Change Detect */
#define XHCI_USBSTS_CNR       (1u << 11)   /* Controller Not Ready */
#define XHCI_USBSTS_HCE       (1u << 12)   /* HC Error */
#define XHCI_USBSTS_EINT      (1u << 3)    /* Event Interrupt (RW1C) */

/* CRCR (Command Ring Control Register) bits */
#define XHCI_CRCR_RCS         (1u << 0)    /* Ring Cycle State */
#define XHCI_CRCR_CS          (1u << 1)    /* Command Stop */
#define XHCI_CRCR_CA          (1u << 2)    /* Command Abort */
#define XHCI_CRCR_CRR         (1u << 3)    /* Command Ring Running */
#define XHCI_CRCR_MASK        0xFFFFFFFFFFFFFFF8ULL  /* mask low 3 bits for ptr */

/* CONFIG register */
#define XHCI_CONFIG_MAX_SLOTS_EN  0x000000FF   /* bits 0-7 */

/* ---- Runtime registers (offset = RTSOFF from BAR0) ---- */
/* Interrupter Register Set N: offset = RTSOFF + (0x20 * N) */
#define XHCI_RT_IR_IMAN(n)    (0x20 + 0x20 * n)  /* Interrupter Management */
#define XHCI_RT_IR_IMOD(n)    (0x24 + 0x20 * n)  /* Interrupter Moderation */
#define XHCI_RT_IR_ERSTSZ(n)  (0x28 + 0x20 * n)  /* Event Ring Segment Table Size */
#define XHCI_RT_IR_ERSTBA(n)  (0x30 + 0x20 * n)  /* Event Ring Segment Table BA */
#define XHCI_RT_IR_ERDP(n)    (0x38 + 0x20 * n)  /* Event Ring Dequeue Pointer */

#define XHCI_IR_IMAN_IE       (1u << 1)    /* Interrupt Enable */
#define XHCI_IR_IMAN_IP       (1u << 0)    /* Interrupt Pending */

#define XHCI_ERDP_BUSY        (1u << 3)    /* Event Handler Busy */

/* ---- Port Status and Control (offset = 0x400 from operational base) ---- */
#define XHCI_PORT_OFFSET      0x400
#define XHCI_PORT_STRIDE      0x10    /* each port is 16 bytes */

#define XHCI_PORTSC_CCS        (1u << 0)    /* Current Connect Status */
#define XHCI_PORTSC_PED       (1u << 1)    /* Port Enabled/Disabled */
#define XHCI_PORTSC_OCA       (1u << 3)    /* Over-Current Active */
#define XHCI_PORTSC_PR        (1u << 4)    /* Port Reset */
#define XHCI_PORTSC_PLS_SHIFT  5           /* Port Link State (bits 5-8) */
#define XHCI_PORTSC_PLS_MASK  0x0F
#define XHCI_PORTSC_PP        (1u << 9)    /* Port Power */
#define XHCI_PORTSC_SPEED_SHIFT 10         /* Port Speed (bits 10-13) */
#define XHCI_PORTSC_SPEED_MASK  0x0F
#define XHCI_PORTSC_LWS       (1u << 16)   /* Port Link State Write Strobe */
#define XHCI_PORTSC_CSC       (1u << 17)   /* Connect Status Change */
#define XHCI_PORTSC_PEC       (1u << 18)   /* Port Enabled/Disabled Change */
#define XHCI_PORTSC_WRC       (1u << 19)   /* Warm Port Reset Change */
#define XHCI_PORTSC_OCC       (1u << 20)   /* Over-Current Change */
#define XHCI_PORTSC_PRC       (1u << 21)   /* Port Reset Change */
#define XHCI_PORTSC_PLC       (1u << 22)   /* Port Link State Change */
#define XHCI_PORTSC_CEC       (1u << 23)   /* Config Error Change */
#define XHCI_PORTSC_WCE       (1u << 25)   /* Wake on Connect Enable */
#define XHCI_PORTSC_WDE       (1u << 26)   /* Wake on Disconnect Enable */
#define XHCI_PORTSC_WOE       (1u << 27)   /* Wake on Over-current Enable */
#define XHCI_PORTSC_DR        (1u << 30)   /* Device Removable */
#define XHCI_PORTSC_WPR       (1u << 31)   /* Warm Port Reset */

/* Port speed values */
#define XHCI_SPEED_FULL       1    /* 12 Mbps */
#define XHCI_SPEED_LOW        2    /* 1.5 Mbps */
#define XHCI_SPEED_HIGH       3    /* 480 Mbps */
#define XHCI_SPEED_SUPER      4    /* 5 Gbps */

/* TRB types (bits 10-15 of the control field). */
#define XHCI_TRB_TYPE_SHIFT   10
#define XHCI_TRB_TYPE_MASK    0x3F
#define XHCI_TRB_NORMAL       1
#define XHCI_TRB_SETUP_STAGE  2
#define XHCI_TRB_DATA_STAGE   3
#define XHCI_TRB_STATUS_STAGE 4
#define XHCI_TRB_LINK         6
#define XHCI_TRB_TRANSFER_EVENT 32
#define XHCI_TRB_PORT_STATUS_CHANGE 34   /* U8: Port Status Change Event */
#define XHCI_TRB_ISOCH          5        /* U9: Isoch TRB (xHCI 1.2 6.4.1.3) */
#define XHCI_TRB_ISOCH_SIA      (1u << 31) /* Start Isoch ASAP */
#define XHCI_TRB_CMD_COMPLETION 33
#define XHCI_TRB_CMD_NOOP     23
#define XHCI_TRB_CMD_ENABLE_SLOT  9
#define XHCI_TRB_CMD_DISABLE_SLOT 10
#define XHCI_TRB_CMD_ADDRESS_DEVICE 11
#define XHCI_TRB_CMD_EVALUATE_CONTEXT 13
#define XHCI_TRB_CMD_RESET_ENDPOINT 14
#define XHCI_TRB_CMD_STOP_ENDPOINT 15
#define XHCI_TRB_CMD_SET_TR_DEQUEUE 16

/* Slot Context dword 3, bits 31:27 -- Slot State (xHCI 1.2 table 6-7).
 * Read back after Address Device to prove the *controller* accepted it,
 * which is the one assertion a fabricated implementation cannot satisfy. */
#define XHCI_SLOT_STATE_SHIFT   27
#define XHCI_SLOT_STATE_MASK    0x1F
#define XHCI_SLOT_STATE_ENABLED    0
#define XHCI_SLOT_STATE_DEFAULT    1
#define XHCI_SLOT_STATE_ADDRESSED  2
#define XHCI_SLOT_STATE_CONFIGURED 3
#define XHCI_TRB_CMD_CONFIGURE_ENDPOINT 12

/* TRB cycle bit */
#define XHCI_TRB_CYCLE       (1u << 0)
#define XHCI_TRB_TC          (1u << 1)    /* Toggle Cycle (Link TRB) */
#define XHCI_TRB_IOC         (1u << 5)    /* Interrupt On Completion */

/* ---- Driver state ---- */
/* U8: interrupt state.  The counters are deliberately observable -- the gate
 * has to prove the IRQ is genuinely being taken, not merely registered. */



/* DMA-allocated structures (via PMM, accessed via HHDM). */

/* Ring state. */

#define XHCI_MAX_DEVS 16
#define XHCI_RING_TRBS 256
#define XHCI_CTX_BYTES 2048
#define XHCI_EP_CONTROL 4
#define XHCI_EP_BULK_OUT 2
#define XHCI_EP_BULK_IN  6
#define XHCI_EP_INTR_OUT 3
#define XHCI_EP_INTR_IN  7
/* C5: the isochronous endpoint types (xHCI 1.2 table 6-5, EP Type field of
 * the Endpoint Context dword 1).  The U9 isoc TRB was queued on an endpoint
 * configured as INTERRUPT (3/7) -- the TRB type was right and the endpoint it
 * named was not, which no amount of "the TRB was issued" logging can catch. */
#define XHCI_EP_ISOCH_OUT 1
#define XHCI_EP_ISOCH_IN  5

/* Isoclock.  MFINDEX is the FIRST register of the RUNTIME space (xHCI 1.2
 * table 5-40: microframe index at runtime offset 0x00, interrupter sets from
 * +0x20), NOT an operational register -- reading operational 0x1C returns
 * the high dword of CRCR and always looked like a frozen clock at frame 0.
 * Bits 13:3 are the frame index, bits 2:0 the microframe within it. */
#define XHCI_RT_MFINDEX   0x00
/* One burst of a stream is bounded on both ends: at most this many packets
 * are queued at once (32 frames = 32 ms of full-speed audio, and the ring has
 * 256 TRBs), and each packet waits this long before it is declared lost. */
#define XHCI_ISOC_MAX_STREAM_PKTS 32u
#define XHCI_ISOC_PKT_TIMEOUT_MS  20u


/* Todos os bits de mudança RW1C (bits 17 a 23) */
#define XHCI_PORTSC_CHANGE_BITS ( \
    XHCI_PORTSC_CSC | \
    XHCI_PORTSC_PEC | \
    XHCI_PORTSC_WRC | \
    XHCI_PORTSC_OCC | \
    XHCI_PORTSC_PRC | \
    XHCI_PORTSC_PLC | \
    XHCI_PORTSC_CEC )

/* Bits RW reais que devem ser preservados ao escrever no PORTSC */
#define XHCI_PORTSC_RW_MASK ( \
    XHCI_PORTSC_PP  | \
    XHCI_PORTSC_WCE | \
    XHCI_PORTSC_WDE | \
    XHCI_PORTSC_WOE )

/* Zera PED e todos os bits RW1C para não limpar eventos nem desabilitar a porta */
#define PORTSC_CONTROL(ps)       ((ps) & XHCI_PORTSC_RW_MASK)

/* Preserva bits RW e limpa apenas os bits RW1C que estiverem em 1 */
#define PORTSC_CLEAR_CHANGES(ps) (((ps) & XHCI_PORTSC_RW_MASK) | ((ps) & XHCI_PORTSC_CHANGE_BITS))




#endif