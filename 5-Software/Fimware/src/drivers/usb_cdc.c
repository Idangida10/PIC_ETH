/**
 * @file    usb_cdc.c
 * @brief   Bare-metal USBHS device driver, one CDC-ACM port (see usb_cdc.h).
 *
 * References:
 *  - PIC32 FRM DS60001326B section 51 (Hi-Speed USB with OTG): register map
 *    and bits (Registers 51-1..51-30); the module is a Mentor MUSB core, the
 *    8/16-bit register layout is the one Harmony v3 uses (usbhs_registers.h).
 *    FIFO rule (51.x): all accesses for one packet must have the same width,
 *    so packets are moved with byte accesses only (as Harmony v3 does),
 *    except the 8-byte SETUP packet, read as two 32-bit words.
 *  - Silicon errata DS80000663 (rev Q):
 *      item 9  USBSSEN must stay 0 (done in sys_init),
 *      item 16 no remote wake-up (not offered in the descriptors),
 *      item 35 no LPM (bcdUSB 2.00 without a BOS descriptor, never requested),
 *      item 40 TX FLUSH alone does not work: set FLUSH and clear TXPKTRDY in
 *              one write, twice (tx_fifo_flush()).
 *  - Interrupt priority 1 with shadow register set 2 (PRISS, set in sys_init).
 *  - Interrupts on PIC32MZ EF are persistent: IFS4.USBIF is cleared after the
 *    read-to-clear module flags have been read (as Harmony v3 does on EF).
 *  - The soft reset bits (USBEOFRST<25:24>) clear themselves when the USB
 *    clock domains have come out of reset (Harmony v3 polls for that too); a
 *    time-out means the USB clock (UPLL from the 24 MHz POSC) is not running.
 *
 * Control transfers (EP0, all in the interrupt):
 *  - no data stage: SVCRPR | DATAEND; SET_ADDRESS is applied to FADDR only in
 *    the interrupt that reports the end of the status stage (MUSB rule).
 *  - IN data stage: SVCRPR, wait (bounded) for RXPKTRDY to clear, load at most
 *    64 bytes, TXPKTRDY (| DATAEND on the last packet); a zero-length packet
 *    ends a reply that is shorter than wLength and a multiple of 64 bytes.
 *  - OUT data stage (SET_LINE_CODING): SVCRPR per packet, SVCRPR | DATAEND
 *    after the last one.
 *  - unknown request: SVCRPR | SENDSTALL.
 *
 * Nothing here loops without a bound: the longest wait is the soft reset at
 * start-up (20 ms, before the watchdog runs); in the interrupt the longest is
 * the RXPKTRDY wait of at most 50 us.
 */
#include <xc.h>
#include <sys/attribs.h>
#include <stddef.h>
#include <string.h>
#include "drivers/usb_cdc.h"
#include "drivers/usb_desc.h"
#include "bsp/systick.h"
#include "bsp/board.h"
#include "board_config.h"

#if FW_USB_ENABLE

/* ------------------------------------------------------------------ */
/* Registers (byte / half-word view of USBCSR0.. at 0xBF8E3000)        */
/* ------------------------------------------------------------------ */
#define USBHS_BASE      ((uintptr_t)&USBCSR0)
#define UREG8(o)        (*(volatile uint8_t  *)(USBHS_BASE + (o)))
#define UREG16(o)       (*(volatile uint16_t *)(USBHS_BASE + (o)))
#define UREG32(o)       (*(volatile uint32_t *)(USBHS_BASE + (o)))

#define R_FADDR         UREG8(0x00u)        /* USBCSR0<6:0>   FUNC            */
#define R_POWER         UREG8(0x01u)        /* USBCSR0<15:8>                  */
#define R_INTRTX        UREG16(0x02u)       /* USBCSR0<23:16> read clears     */
#define R_INTRRX        UREG16(0x04u)       /* USBCSR1<7:0>   read clears     */
#define R_INTRTXE       UREG16(0x06u)       /* USBCSR1<23:16>                 */
#define R_INTRRXE       UREG16(0x08u)       /* USBCSR2<7:0>                   */
#define R_INTRUSB       UREG8(0x0Au)        /* USBCSR2<23:16> read clears     */
#define R_INTRUSBE      UREG8(0x0Bu)        /* USBCSR2<31:24>                 */
#define R_INDEX         UREG8(0x0Eu)        /* USBCSR3<19:16>                 */
#define FIFO8(ep)       (*(volatile uint8_t *)(USBHS_BASE + 0x20u + 4u * (ep)))
#define FIFO8_AT(ep, i) (*(volatile uint8_t *)(USBHS_BASE + 0x20u + 4u * (ep) + ((i) & 3u)))
#define FIFO32(ep)      UREG32(0x20u + 4u * (ep))
#define R_DEVCTL        UREG8(0x60u)        /* USBOTG<7:0>                    */
#define R_TXFIFOSZ      UREG8(0x62u)        /* USBOTG<20:16> (indexed)        */
#define R_RXFIFOSZ      UREG8(0x63u)        /* USBOTG<28:24> (indexed)        */
#define R_TXFIFOAD      UREG16(0x64u)       /* USBFIFOA<12:0> (indexed)       */
#define R_RXFIFOAD      UREG16(0x66u)       /* USBFIFOA<28:16> (indexed)      */
#define R_SOFTRST       UREG8(0x7Fu)        /* USBEOFRST<25:24> NRSTX, NRST   */

/* Endpoint n registers (non-indexed copies USBEnCSR0..3 at 0x100 + 0x10 n) */
#define EP_TXMAXP(n)    UREG16(0x100u + 0x10u * (n))
#define EP_CSRL(n)      UREG8(0x102u + 0x10u * (n))     /* CSR0L or TXCSRL */
#define EP_CSRH(n)      UREG8(0x103u + 0x10u * (n))     /* CSR0H or TXCSRH */
#define EP_RXMAXP(n)    UREG16(0x104u + 0x10u * (n))
#define EP_RXCSRL(n)    UREG8(0x106u + 0x10u * (n))
#define EP_RXCSRH(n)    UREG8(0x107u + 0x10u * (n))
#define EP_COUNT(n)     UREG16(0x108u + 0x10u * (n))    /* COUNT0 or RXCOUNT */

/* Bits of the byte registers, derived from the 32-bit masks of the device
 * header. (The header's non-indexed _USBEnCSR1_SENDSTALL / _SENTSTALL masks
 * are the TX positions; the RX bits are taken from _USBIENCSR1_*.) */
#define BYTE1(m)        ((uint8_t)((uint32_t)(m) >> 8))
#define BYTE2(m)        ((uint8_t)((uint32_t)(m) >> 16))
#define BYTE3(m)        ((uint8_t)((uint32_t)(m) >> 24))

#define PWR_SUSPMODE    BYTE1(_USBCSR0_SUSPMODE_MASK)
#define PWR_HSMODE      BYTE1(_USBCSR0_HSMODE_MASK)
#define PWR_HSEN        BYTE1(_USBCSR0_HSEN_MASK)
#define PWR_SOFTCONN    BYTE1(_USBCSR0_SOFTCONN_MASK)

#define INT_SUSP        BYTE2(_USBCSR2_SUSPIF_MASK)
#define INT_RESUME      BYTE2(_USBCSR2_RESUMEIF_MASK)
#define INT_RESET       BYTE2(_USBCSR2_RESETIF_MASK)
#define INT_DISCON      BYTE2(_USBCSR2_DISCONIF_MASK)

#define CSR0_RXPKTRDY   BYTE2(_USBE0CSR0_RXRDY_MASK)
#define CSR0_TXPKTRDY   BYTE2(_USBE0CSR0_TXRDY_MASK)
#define CSR0_SENTSTALL  BYTE2(_USBE0CSR0_STALLED_MASK)
#define CSR0_DATAEND    BYTE2(_USBE0CSR0_DATAEND_MASK)
#define CSR0_SETUPEND   BYTE2(_USBE0CSR0_SETEND_MASK)
#define CSR0_SENDSTALL  BYTE2(_USBE0CSR0_STALL_MASK)
#define CSR0_SVCRPR     BYTE2(_USBE0CSR0_RXRDYC_MASK)
#define CSR0_SVCSETEND  BYTE2(_USBE0CSR0_SETENDC_MASK)

#define TX_TXPKTRDY     BYTE2(_USBIENCSR0_TXPKTRDY_MASK)
#define TX_FLUSH        BYTE2(_USBIENCSR0_FLUSH_MASK)
#define TX_SENDSTALL    BYTE2(_USBIENCSR0_SENDSTALL_MASK)
#define TX_SENTSTALL    BYTE2(_USBIENCSR0_SENTSTALL_MASK)
#define TX_CLRDT        BYTE2(_USBIENCSR0_CLRDT_MASK)
#define TXH_ISO         BYTE3(_USBIENCSR0_ISO_MASK)
#define TXH_AUTOSET     BYTE3(_USBIENCSR0_AUTOSET_MASK)

#define RX_RXPKTRDY     BYTE2(_USBIENCSR1_RXPKTRDY_MASK)
#define RX_FLUSH        BYTE2(_USBIENCSR1_FLUSH_MASK)
#define RX_SENDSTALL    BYTE2(_USBIENCSR1_SENDSTALL_MASK)
#define RX_SENTSTALL    BYTE2(_USBIENCSR1_SENTSTALL_MASK)
#define RX_CLRDT        BYTE2(_USBIENCSR1_CLRDT_MASK)
#define RXH_DISNYET     BYTE3(_USBIENCSR1_DISNYET_MASK)
#define RXH_ISO         BYTE3(_USBIENCSR1_ISO_MASK)
#define RXH_AUTOCLR     BYTE3(_USBIENCSR1_AUTOCLR_MASK)

#define DEVCTL_VBUS     ((uint8_t)_USBOTG_VBUS_MASK)        /* 0x18 = above VBUS valid */
#define SOFTRST_BITS    BYTE3(_USBEOFRST_NRST_MASK | _USBEOFRST_NRSTX_MASK)

/* The values the code relies on, checked against the FRM bit positions */
_Static_assert(PWR_HSEN == 0x20u && PWR_SOFTCONN == 0x40u && PWR_HSMODE == 0x10u, "POWER bits");
_Static_assert(INT_RESET == 0x04u && INT_SUSP == 0x01u && INT_RESUME == 0x02u && INT_DISCON == 0x20u, "INTRUSB bits");
_Static_assert(CSR0_RXPKTRDY == 0x01u && CSR0_TXPKTRDY == 0x02u && CSR0_SENTSTALL == 0x04u &&
               CSR0_DATAEND == 0x08u && CSR0_SETUPEND == 0x10u && CSR0_SENDSTALL == 0x20u &&
               CSR0_SVCRPR == 0x40u && CSR0_SVCSETEND == 0x80u, "CSR0L bits");
_Static_assert(TX_TXPKTRDY == 0x01u && TX_FLUSH == 0x08u && TX_SENDSTALL == 0x10u &&
               TX_SENTSTALL == 0x20u && TX_CLRDT == 0x40u && TXH_ISO == 0x40u, "TXCSR bits");
_Static_assert(RX_RXPKTRDY == 0x01u && RX_FLUSH == 0x10u && RX_SENDSTALL == 0x20u &&
               RX_SENTSTALL == 0x40u && RX_CLRDT == 0x80u && RXH_DISNYET == 0x10u, "RXCSR bits");
_Static_assert(DEVCTL_VBUS == 0x18u && SOFTRST_BITS == 0x03u, "DEVCTL / SOFTRST bits");
_Static_assert(_USB_VECTOR == 132, "USB vector");

/* ------------------------------------------------------------------ */
/* FIFO RAM (4 KB, addresses in 8-byte units; EP0 uses 0..63)          */
/* ------------------------------------------------------------------ */
#define FIFO_EP1_TX_AD      (64u / 8u)
#define FIFO_EP1_RX_AD      ((64u + 512u) / 8u)
#define FIFO_EP2_TX_AD      ((64u + 512u + 512u) / 8u)
#define FIFOSZ_16           1u              /* 2^(n+3) bytes, single buffered */
#define FIFOSZ_512          6u

#define VBUS_DEBOUNCE_MS    20u
#define SOFTRST_TIMEOUT_MS  20u
#define EP0_RXWAIT_US       50u
#define TX_MASK             (USB_CDC_TX_RING_SIZE - 1u)
#define RX_MASK             (USB_CDC_RX_RING_SIZE - 1u)

_Static_assert((USB_CDC_TX_RING_SIZE & TX_MASK) == 0u, "TX ring size: power of two");
_Static_assert((USB_CDC_RX_RING_SIZE & RX_MASK) == 0u, "RX ring size: power of two");

/* Standard and CDC requests */
#define REQ_GET_STATUS          0x00u
#define REQ_CLEAR_FEATURE       0x01u
#define REQ_SET_FEATURE         0x03u
#define REQ_SET_ADDRESS         0x05u
#define REQ_GET_DESCRIPTOR      0x06u
#define REQ_GET_CONFIGURATION   0x08u
#define REQ_SET_CONFIGURATION   0x09u
#define REQ_GET_INTERFACE       0x0Au
#define REQ_SET_INTERFACE       0x0Bu
#define CDC_SET_LINE_CODING     0x20u
#define CDC_GET_LINE_CODING     0x21u
#define CDC_SET_CONTROL_LINE    0x22u
#define CDC_SEND_BREAK          0x23u
#define FEAT_ENDPOINT_HALT      0u

typedef enum { EP0_IDLE = 0, EP0_TX, EP0_RX, EP0_STATUS } ep0_state_t;

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */
static uint8_t           s_tx_ring[USB_CDC_TX_RING_SIZE];
static volatile uint32_t s_tx_head;         /* written by the main loop   */
static volatile uint32_t s_tx_tail;         /* written by the interrupt   */
static volatile bool     s_tx_busy;         /* an IN packet is loaded      */
static volatile bool     s_tx_last_full;    /* last packet had MPS bytes   */

static uint8_t           s_rx_ring[USB_CDC_RX_RING_SIZE];
static volatile uint32_t s_rx_head;         /* written by the interrupt   */
static volatile uint32_t s_rx_tail;         /* written by the main loop   */
static volatile bool     s_rx_blocked;      /* OUT packet left in the FIFO */

static volatile ep0_state_t s_ep0_state;
static const uint8_t    *s_ep0_ptr;
static uint16_t          s_ep0_left;
static bool              s_ep0_zlp;
static uint8_t           s_ep0_req;
static uint16_t          s_ep0_out_len;
static uint16_t          s_ep0_out_got;
static uint8_t           s_ep0_buf[64];
static uint8_t           s_pending_addr;
static bool              s_addr_pending;    /* SET_ADDRESS waiting for its status stage */

static uint8_t           s_line_coding[7];  /* dwDTERate, bCharFormat, bParityType, bDataBits */

static volatile bool     s_clock_ok;
static bool              s_vbus;
static bool              s_vbus_raw;
static uint32_t          s_vbus_t;
static volatile bool     s_attached;
static volatile bool     s_configured;
static volatile bool     s_suspended;
static volatile bool     s_dtr;
static volatile bool     s_rts;
static volatile bool     s_high_speed;
static volatile bool     s_halt_in1;
static volatile bool     s_halt_out1;
static volatile bool     s_halt_in2;
static volatile uint32_t s_rx_bytes;
static volatile uint32_t s_tx_bytes;
static volatile uint32_t s_bus_resets;
static volatile uint32_t s_dtr_rises;
static volatile uint32_t s_sessions;

/* Main-loop critical sections: the interrupt may run between any two lines
 * otherwise. Kept short (at most one 64-byte FIFO load, a few us). */
static inline uint32_t irq_off(void)
{
    return __builtin_disable_interrupts();
}

static inline void irq_restore(uint32_t st)
{
    if ((st & 1u) != 0u) {
        __builtin_enable_interrupts();
    }
}

#define COMPILER_BARRIER()  __asm__ volatile ("" ::: "memory")

static uint16_t bulk_mps(void)
{
    return s_high_speed ? USB_BULK_MPS_HS : USB_BULK_MPS_FS;
}

/* ------------------------------------------------------------------ */
/* Endpoint 1 data path                                                */
/* ------------------------------------------------------------------ */

/* Drop the IN packet loaded in the FIFO. Only while TXPKTRDY is set (the
 * MUSB core may corrupt the FIFO pointers otherwise). Errata item 40: FLUSH
 * together with TXPKTRDY = 0 in one write, twice. */
static void tx_fifo_flush(unsigned ep)
{
    if ((EP_CSRL(ep) & TX_TXPKTRDY) != 0u) {
        EP_CSRL(ep) = TX_FLUSH;
        EP_CSRL(ep) = TX_FLUSH;
    }
}

/* Load the next IN packet (interrupt, or main loop with interrupts off). */
static void tx_load_next(void)
{
    uint32_t tail = s_tx_tail;
    uint32_t avail = (s_tx_head - tail) & TX_MASK;
    uint16_t mps = bulk_mps();
    uint16_t n;
    uint16_t i;

    if (!s_configured || s_halt_in1) {
        s_tx_busy = false;
        return;
    }
    if (avail == 0u) {
        if (s_tx_last_full) {
            s_tx_last_full = false;     /* zero-length packet ends the transfer */
            s_tx_busy = true;
            EP_CSRL(USB_EP_DATA) = TX_TXPKTRDY;
        } else {
            s_tx_busy = false;
        }
        return;
    }
    n = (avail < mps) ? (uint16_t)avail : mps;
    for (i = 0u; i < n; i++) {
        FIFO8(USB_EP_DATA) = s_tx_ring[tail];
        tail = (tail + 1u) & TX_MASK;
    }
    s_tx_tail = tail;
    s_tx_bytes += n;
    s_tx_last_full = (n == mps);
    s_tx_busy = true;
    EP_CSRL(USB_EP_DATA) = TX_TXPKTRDY;
}

/* Move one OUT packet from the FIFO into the RX ring if it fits. */
static void rx_unload(void)
{
    uint8_t csr = EP_RXCSRL(USB_EP_DATA);
    uint32_t head;
    uint32_t space;
    uint16_t n;
    uint16_t i;

    if ((csr & RX_RXPKTRDY) == 0u) {
        s_rx_blocked = false;
        return;
    }
    n = (uint16_t)(EP_COUNT(USB_EP_DATA) & 0x3FFFu);
    head = s_rx_head;
    space = (USB_CDC_RX_RING_SIZE - 1u) - ((head - s_rx_tail) & RX_MASK);
    if (n > space) {
        s_rx_blocked = true;            /* leave it in the FIFO: the host is NAKed */
        return;
    }
    for (i = 0u; i < n; i++) {
        s_rx_ring[head] = FIFO8_AT(USB_EP_DATA, i);
        head = (head + 1u) & RX_MASK;
    }
    s_rx_head = head;
    s_rx_bytes += n;
    s_rx_blocked = false;
    EP_RXCSRL(USB_EP_DATA) = (uint8_t)(csr & RX_SENDSTALL);     /* RXPKTRDY = 0 */
}

static void ep1_tx_isr(void)
{
    uint8_t csr = EP_CSRL(USB_EP_DATA);
    if ((csr & TX_SENTSTALL) != 0u) {
        EP_CSRL(USB_EP_DATA) = (uint8_t)(csr & TX_SENDSTALL);   /* clear SENTSTALL */
        return;
    }
    if (((csr & TX_TXPKTRDY) == 0u) && s_tx_busy) {
        tx_load_next();
    }
}

static void ep1_rx_isr(void)
{
    uint8_t csr = EP_RXCSRL(USB_EP_DATA);
    if ((csr & RX_SENTSTALL) != 0u) {
        EP_RXCSRL(USB_EP_DATA) = (uint8_t)(csr & (RX_SENDSTALL | RX_RXPKTRDY));
    }
    if (!s_halt_out1) {
        rx_unload();
    }
}

/* ------------------------------------------------------------------ */
/* Bus state                                                           */
/* ------------------------------------------------------------------ */
static void session_reset(void)
{
    s_ep0_state = EP0_IDLE;
    s_pending_addr = 0u;
    s_addr_pending = false;
    s_configured = false;
    s_suspended = false;
    s_dtr = false;
    s_rts = false;
    s_halt_in1 = false;
    s_halt_out1 = false;
    s_halt_in2 = false;
    s_tx_busy = false;
    s_tx_last_full = false;
    s_tx_tail = s_tx_head;              /* consumer side: drop what was queued */
    s_rx_blocked = false;
}

static void bus_reset(void)
{
    session_reset();
    s_bus_resets++;
#if USB_HIGH_SPEED
    s_high_speed = (R_POWER & PWR_HSMODE) != 0u;
#else
    s_high_speed = false;
#endif
    /* The core clears FADDR and the endpoint registers; FADDR and the
     * interrupt enables are written again so a reset never changes them. */
    R_FADDR = 0u;
    R_INTRTXE = 0x0001u;                /* EP0 */
    R_INTRRXE = 0x0000u;
    R_INTRUSBE = (uint8_t)(INT_RESET | INT_SUSP | INT_RESUME | INT_DISCON);
}

static void ep_configure(void)
{
    uint16_t mps = bulk_mps();

    /* EP1 IN: bulk, 512-byte FIFO (fits both speeds), single buffered */
    R_INDEX = USB_EP_DATA;
    EP_TXMAXP(USB_EP_DATA) = mps;
    R_TXFIFOAD = FIFO_EP1_TX_AD;
    R_TXFIFOSZ = FIFOSZ_512;
    EP_CSRH(USB_EP_DATA) = (uint8_t)(EP_CSRH(USB_EP_DATA) & (uint8_t)~(TXH_ISO | TXH_AUTOSET));
    tx_fifo_flush(USB_EP_DATA);
    EP_CSRL(USB_EP_DATA) = TX_CLRDT;

    /* EP1 OUT: bulk */
    EP_RXMAXP(USB_EP_DATA) = mps;
    R_RXFIFOAD = FIFO_EP1_RX_AD;
    R_RXFIFOSZ = FIFOSZ_512;
    EP_RXCSRH(USB_EP_DATA) = (uint8_t)(EP_RXCSRH(USB_EP_DATA) & (uint8_t)~(RXH_ISO | RXH_DISNYET | RXH_AUTOCLR));
    if ((EP_RXCSRL(USB_EP_DATA) & RX_RXPKTRDY) != 0u) {
        EP_RXCSRL(USB_EP_DATA) = RX_FLUSH;
    }
    EP_RXCSRL(USB_EP_DATA) = RX_CLRDT;

    /* EP2 IN: interrupt, notifications (never loaded: the host gets NAKs) */
    R_INDEX = USB_EP_NOTIFY;
    EP_TXMAXP(USB_EP_NOTIFY) = USB_NOTIFY_MPS;
    R_TXFIFOAD = FIFO_EP2_TX_AD;
    R_TXFIFOSZ = FIFOSZ_16;
    EP_CSRH(USB_EP_NOTIFY) = (uint8_t)(EP_CSRH(USB_EP_NOTIFY) & (uint8_t)~(TXH_ISO | TXH_AUTOSET));
    EP_CSRL(USB_EP_NOTIFY) = TX_CLRDT;

    R_INDEX = 0u;
    R_INTRTXE = (uint16_t)(0x0001u | (1u << USB_EP_DATA));
    R_INTRRXE = (uint16_t)(1u << USB_EP_DATA);
}

static void ep_unconfigure(void)
{
    R_INTRTXE = 0x0001u;
    R_INTRRXE = 0x0000u;
    session_reset();
}

/* ------------------------------------------------------------------ */
/* Endpoint 0                                                          */
/* ------------------------------------------------------------------ */
static void ep0_stall(void)
{
    EP_CSRL(0) = (uint8_t)(CSR0_SVCRPR | CSR0_SENDSTALL);
    s_ep0_state = EP0_IDLE;
}

static void ep0_ack_nodata(void)
{
    EP_CSRL(0) = (uint8_t)(CSR0_SVCRPR | CSR0_DATAEND);
    s_ep0_state = EP0_STATUS;
}

static void ep0_tx_next(void)
{
    uint16_t n = (s_ep0_left < USB_EP0_MPS) ? s_ep0_left : USB_EP0_MPS;
    uint16_t i;
    for (i = 0u; i < n; i++) {
        FIFO8(0) = s_ep0_ptr[i];
    }
    s_ep0_ptr += n;
    s_ep0_left = (uint16_t)(s_ep0_left - n);
    if ((s_ep0_left == 0u) && ((n < USB_EP0_MPS) || !s_ep0_zlp)) {
        EP_CSRL(0) = (uint8_t)(CSR0_TXPKTRDY | CSR0_DATAEND);
        s_ep0_state = EP0_STATUS;
    } else {
        EP_CSRL(0) = CSR0_TXPKTRDY;
        s_ep0_state = EP0_TX;
    }
}

/* Start an IN data stage with `len` bytes (cut to wLength). */
static void ep0_send(const uint8_t *data, uint16_t len, uint16_t wlength)
{
    uint32_t t0;
    if (len > wlength) {
        len = wlength;
    }
    s_ep0_ptr = data;
    s_ep0_left = len;
    s_ep0_zlp = (len < wlength) && ((len % USB_EP0_MPS) == 0u);
    EP_CSRL(0) = CSR0_SVCRPR;
    t0 = core_count();
    while ((EP_CSRL(0) & CSR0_RXPKTRDY) != 0u) {
        if ((uint32_t)(core_count() - t0) > (EP0_RXWAIT_US * (CORE_TIMER_HZ / 1000000UL))) {
            break;
        }
    }
    ep0_tx_next();
}

static bool ep_halt_get(uint8_t ep_addr, bool *halted)
{
    switch (ep_addr) {
    case 0x00u:
    case 0x80u:                         *halted = false;       return true;
    case (0x80u | USB_EP_DATA):         *halted = s_halt_in1;  return s_configured;
    case USB_EP_DATA:                   *halted = s_halt_out1; return s_configured;
    case (0x80u | USB_EP_NOTIFY):       *halted = s_halt_in2;  return s_configured;
    default:                            return false;
    }
}

static bool ep_halt_set(uint8_t ep_addr, bool halt)
{
    switch (ep_addr) {
    case 0x00u:
    case 0x80u:
        return !halt;                   /* EP0 halt: request error */
    case (0x80u | USB_EP_DATA):
        if (!s_configured) { return false; }
        /* Halt, and also a clear on an endpoint that is not halted (a host
         * "pipe reset"): the packet in the FIFO is dropped, so the next one
         * starts clean with DATA0 (as Linux musb does). */
        s_halt_in1 = halt;
        tx_fifo_flush(USB_EP_DATA);
        s_tx_busy = false;
        s_tx_last_full = false;
        if (halt) {
            EP_CSRL(USB_EP_DATA) = TX_SENDSTALL;
        } else {
            EP_CSRL(USB_EP_DATA) = TX_CLRDT;    /* SENDSTALL / SENTSTALL off, DATA0 */
            tx_load_next();
        }
        return true;
    case USB_EP_DATA:
        if (!s_configured) { return false; }
        s_halt_out1 = halt;
        EP_RXCSRL(USB_EP_DATA) = halt ? RX_SENDSTALL : RX_CLRDT;
        if (!halt) {
            rx_unload();
        }
        return true;
    case (0x80u | USB_EP_NOTIFY):
        if (!s_configured) { return false; }
        s_halt_in2 = halt;
        EP_CSRL(USB_EP_NOTIFY) = halt ? TX_SENDSTALL : TX_CLRDT;
        return true;
    default:
        return false;
    }
}

static void line_coding_default(void)
{
    static const uint8_t def[7] = { 0x00u, 0xC2u, 0x01u, 0x00u, 0u, 0u, 8u };   /* 115200 8N1 */
    memcpy(s_line_coding, def, sizeof(s_line_coding));
}

/* Process a SETUP packet. */
static void ep0_setup(const uint8_t s[8])
{
    uint8_t  rtype = s[0];
    uint8_t  req = s[1];
    uint16_t wvalue = (uint16_t)(s[2] | ((uint16_t)s[3] << 8));
    uint16_t windex = (uint16_t)(s[4] | ((uint16_t)s[5] << 8));
    uint16_t wlength = (uint16_t)(s[6] | ((uint16_t)s[7] << 8));
    uint8_t  type = (uint8_t)((rtype >> 5) & 3u);
    uint8_t  recip = (uint8_t)(rtype & 0x1Fu);
    bool     halted;

    if (type == 0u) {                                   /* standard */
        switch (req) {
        case REQ_GET_STATUS:
            s_ep0_buf[0] = 0u;
            s_ep0_buf[1] = 0u;
            if (recip == 0u) {
                s_ep0_buf[0] = (pwrsrc_get() == PWRSRC_POE) ? 1u : 0u;      /* self powered */
            } else if (recip == 1u) {
                if (windex > USB_IF_DATA) { ep0_stall(); return; }
            } else if (recip == 2u) {
                if (!ep_halt_get((uint8_t)windex, &halted)) { ep0_stall(); return; }
                s_ep0_buf[0] = halted ? 1u : 0u;
            } else {
                ep0_stall();
                return;
            }
            ep0_send(s_ep0_buf, 2u, wlength);
            return;

        case REQ_CLEAR_FEATURE:
        case REQ_SET_FEATURE:
            if ((recip == 2u) && (wvalue == FEAT_ENDPOINT_HALT) &&
                ep_halt_set((uint8_t)windex, req == REQ_SET_FEATURE)) {
                ep0_ack_nodata();
            } else if ((recip == 0u) && (req == REQ_CLEAR_FEATURE) && (wvalue == 1u)) {
                ep0_ack_nodata();       /* remote wake-up off: it never is on */
            } else {
                ep0_stall();            /* remote wake-up (errata 16), test mode */
            }
            return;

        case REQ_SET_ADDRESS:
            if ((recip != 0u) || (wvalue > 127u)) { ep0_stall(); return; }
            s_pending_addr = (uint8_t)wvalue;   /* FADDR after the status stage */
            s_addr_pending = true;
            ep0_ack_nodata();
            return;

        case REQ_GET_DESCRIPTOR: {
            uint16_t len = 0u;
            const uint8_t *d = usb_desc_get((uint8_t)(wvalue >> 8), (uint8_t)wvalue, s_high_speed, &len);
            if ((d == NULL) || ((rtype & 0x80u) == 0u)) { ep0_stall(); return; }
            ep0_send(d, len, wlength);
            return;
        }

        case REQ_GET_CONFIGURATION:
            s_ep0_buf[0] = s_configured ? 1u : 0u;
            ep0_send(s_ep0_buf, 1u, wlength);
            return;

        case REQ_SET_CONFIGURATION:
            if (wvalue == 1u) {
                ep_configure();
                session_reset();
                s_configured = true;
                s_sessions++;
                ep0_ack_nodata();
            } else if (wvalue == 0u) {
                ep_unconfigure();
                ep0_ack_nodata();
            } else {
                ep0_stall();
            }
            return;

        case REQ_GET_INTERFACE:
            if (!s_configured || (windex > USB_IF_DATA)) { ep0_stall(); return; }
            s_ep0_buf[0] = 0u;
            ep0_send(s_ep0_buf, 1u, wlength);
            return;

        case REQ_SET_INTERFACE:
            if (!s_configured || (windex > USB_IF_DATA) || (wvalue != 0u)) { ep0_stall(); return; }
            ep0_ack_nodata();
            return;

        default:
            ep0_stall();
            return;
        }
    }

    if ((type == 1u) && (recip == 1u) && ((windex & 0xFFu) == USB_IF_COMM)) {     /* CDC class */
        switch (req) {
        case CDC_SET_LINE_CODING:
            if ((wlength == 0u) || (wlength > sizeof(s_ep0_buf))) { ep0_stall(); return; }
            s_ep0_req = req;
            s_ep0_out_len = wlength;
            s_ep0_out_got = 0u;
            EP_CSRL(0) = CSR0_SVCRPR;
            s_ep0_state = EP0_RX;
            return;
        case CDC_GET_LINE_CODING:
            ep0_send(s_line_coding, sizeof(s_line_coding), wlength);
            return;
        case CDC_SET_CONTROL_LINE: {
            bool dtr = (wvalue & 1u) != 0u;
            if (dtr && !s_dtr) {
                s_dtr_rises++;
            }
            s_dtr = dtr;
            s_rts = (wvalue & 2u) != 0u;
            ep0_ack_nodata();
            return;
        }
        case CDC_SEND_BREAK:
            ep0_ack_nodata();           /* accepted, no effect */
            return;
        default:
            ep0_stall();
            return;
        }
    }
    ep0_stall();                        /* vendor / other class requests */
}

/* OUT data stage packet (SET_LINE_CODING). */
static void ep0_rx_data(void)
{
    uint16_t n = (uint16_t)(EP_COUNT(0) & 0x7Fu);
    uint16_t i;
    for (i = 0u; i < n; i++) {
        uint8_t b = FIFO8_AT(0, i);
        if (s_ep0_out_got < sizeof(s_ep0_buf)) {
            s_ep0_buf[s_ep0_out_got] = b;
        }
        s_ep0_out_got++;
    }
    if ((s_ep0_out_got >= s_ep0_out_len) || (n < USB_EP0_MPS)) {
        if ((s_ep0_req == CDC_SET_LINE_CODING) && (s_ep0_out_got >= sizeof(s_line_coding))) {
            memcpy(s_line_coding, s_ep0_buf, sizeof(s_line_coding));    /* any value is accepted */
        }
        EP_CSRL(0) = (uint8_t)(CSR0_SVCRPR | CSR0_DATAEND);
        s_ep0_state = EP0_STATUS;
    } else {
        EP_CSRL(0) = CSR0_SVCRPR;
    }
}

static void ep0_isr(void)
{
    uint8_t csr = EP_CSRL(0);

    if ((csr & CSR0_SENTSTALL) != 0u) {
        EP_CSRL(0) = (uint8_t)(csr & (uint8_t)~CSR0_SENTSTALL);     /* as Linux musb / Harmony */
        s_ep0_state = EP0_IDLE;
    }
    if ((csr & CSR0_SETUPEND) != 0u) {
        EP_CSRL(0) = CSR0_SVCSETEND;    /* host ended the transfer early */
        s_ep0_state = EP0_IDLE;
    }

    /* End of a status stage (may arrive together with the next SETUP) */
    if (s_ep0_state == EP0_STATUS) {
        if (s_addr_pending) {
            R_FADDR = s_pending_addr;
            s_addr_pending = false;
        }
        s_ep0_state = EP0_IDLE;
    }

    csr = EP_CSRL(0);
    if ((csr & CSR0_RXPKTRDY) != 0u) {
        if (s_ep0_state == EP0_RX) {
            ep0_rx_data();
        } else {
            uint32_t w[2];
            uint16_t n = (uint16_t)(EP_COUNT(0) & 0x7Fu);
            s_ep0_state = EP0_IDLE;
            if (n != 8u) {
                ep0_stall();
                return;
            }
            w[0] = FIFO32(0);
            w[1] = FIFO32(0);
            ep0_setup((const uint8_t *)w);
        }
    } else if ((s_ep0_state == EP0_TX) && ((csr & CSR0_TXPKTRDY) == 0u)) {
        ep0_tx_next();
    } else {
        /* nothing to do */
    }
}

/* ------------------------------------------------------------------ */
/* Interrupt                                                           */
/* ------------------------------------------------------------------ */
void __ISR(_USB_VECTOR, IPL1SRS) usb_isr(void)
{
    uint8_t  usb = R_INTRUSB;           /* the three flag registers clear on read */
    uint16_t tx = R_INTRTX;
    uint16_t rx = R_INTRRX;

    if ((usb & INT_RESET) != 0u) {
        bus_reset();
    }
    if ((usb & INT_SUSP) != 0u) {
        s_suspended = true;
    }
    if ((usb & (INT_RESUME | INT_RESET)) != 0u) {
        s_suspended = false;
    }
    if ((usb & INT_DISCON) != 0u) {
        session_reset();                /* session ended (VBUS gone) */
    }
    if ((tx & 0x0001u) != 0u) {
        ep0_isr();
    }
    if (s_configured) {
        if ((tx & (1u << USB_EP_DATA)) != 0u) {
            ep1_tx_isr();
        }
        if ((rx & (1u << USB_EP_DATA)) != 0u) {
            ep1_rx_isr();
        }
    }
    IFS4CLR = _IFS4_USBIF_MASK;         /* persistent interrupt: clear after the sources */
}

/* ------------------------------------------------------------------ */
/* Main-loop API                                                       */
/* ------------------------------------------------------------------ */
void usb_cdc_init(const uint8_t mac[6])
{
    uint32_t t0;

    usb_desc_build_serial(mac);
    line_coding_default();
    s_tx_head = 0u;
    s_tx_tail = 0u;
    s_rx_head = 0u;
    s_rx_tail = 0u;
    session_reset();

    IEC4CLR = _IEC4_USBIE_MASK;
    IFS4CLR = _IFS4_USBIF_MASK;

    /* Device role without the USBID pin (FUSBIDIO = OFF, RF3 is J4 I/O): ID
     * forced to 1 (B-device), the same bits Harmony v3 sets for device mode
     * where the override is used. General USB interrupt on (needed on EF).
     * VBUS/session monitors, wake-up and resume interrupts off. USBCRCON has
     * no SET/CLR registers and reserved bits read as 1: read-modify-write. */
    USBCRCON = (USBCRCON & ~(_USBCRCON_USBWKUPEN_MASK | _USBCRCON_USBRIE_MASK |
                             _USBCRCON_SENDMONEN_MASK | _USBCRCON_BSVALMONEN_MASK |
                             _USBCRCON_ASVALMONEN_MASK | _USBCRCON_VBUSMONEN_MASK))
               | _USBCRCON_USBIDOVEN_MASK | _USBCRCON_PHYIDEN_MASK | _USBCRCON_USBIDVAL_MASK
               | _USBCRCON_USBIE_MASK;

    /* Soft reset of both clock domains; the bits clear when it is done */
    R_SOFTRST = SOFTRST_BITS;
    t0 = systick_ms();
    s_clock_ok = true;
    while ((R_SOFTRST & SOFTRST_BITS) != 0u) {
        if (systick_elapsed(t0, SOFTRST_TIMEOUT_MS)) {
            R_SOFTRST = 0u;
            s_clock_ok = false;         /* USB clock not running (self-test "usb") */
            break;
        }
    }

    R_POWER = USB_HIGH_SPEED ? PWR_HSEN : 0u;      /* HSEN resets to 1; SOFTCONN off */
    R_FADDR = 0u;
    R_INDEX = 0u;
    R_INTRTXE = 0x0001u;
    R_INTRRXE = 0x0000u;
    R_INTRUSBE = (uint8_t)(INT_RESET | INT_SUSP | INT_RESUME | INT_DISCON);
    (void)R_INTRUSB;
    (void)R_INTRTX;
    (void)R_INTRRX;

    IPC33CLR = _IPC33_USBIP_MASK | _IPC33_USBIS_MASK;
    IPC33SET = (1u << _IPC33_USBIP_POSITION);      /* priority 1 (core timer is 2) */
    IFS4CLR = _IFS4_USBIF_MASK;
    IEC4SET = _IEC4_USBIE_MASK;

    s_vbus = false;
    s_vbus_raw = false;
    s_vbus_t = systick_ms();
}

static void attach(void)
{
    uint32_t st = irq_off();
    session_reset();
    R_FADDR = 0u;
    R_POWER = (uint8_t)(PWR_SOFTCONN | (USB_HIGH_SPEED ? PWR_HSEN : 0u));
    s_attached = true;
    irq_restore(st);
}

static void detach(void)
{
    uint32_t st = irq_off();
    R_POWER = USB_HIGH_SPEED ? PWR_HSEN : 0u;
    R_INTRTXE = 0x0001u;
    R_INTRRXE = 0x0000u;
    session_reset();
    s_attached = false;
    irq_restore(st);
}

void usb_cdc_task(void)
{
    bool v;

    /* VBUS: attach (D+ pull-up) only while a host supplies VBUS, so the board
     * never drives D+ into an unpowered host when it runs from PoE. */
#if USB_VBUS_SENSE
    v = (R_DEVCTL & DEVCTL_VBUS) == DEVCTL_VBUS;
#else
    v = true;
#endif
    if (v != s_vbus_raw) {
        s_vbus_raw = v;
        s_vbus_t = systick_ms();
    } else if ((v != s_vbus) && systick_elapsed(s_vbus_t, VBUS_DEBOUNCE_MS)) {
        s_vbus = v;
        if (v) {
            attach();
        } else {
            detach();
        }
    } else {
        /* stable */
    }

    if (s_configured) {
        if (!s_tx_busy && (s_tx_head != s_tx_tail)) {
            uint32_t st = irq_off();
            if (!s_tx_busy) {
                tx_load_next();
            }
            irq_restore(st);
        }
        if (s_rx_blocked) {
            uint32_t st = irq_off();
            if (s_rx_blocked && !s_halt_out1) {
                rx_unload();
            }
            irq_restore(st);
        }
    }
}

void usb_cdc_get_state(usb_cdc_state_t *st)
{
    st->enabled = true;
    st->clock_ok = s_clock_ok;
    st->vbus = s_vbus;
    st->attached = s_attached;
    st->configured = s_configured;
    st->suspended = s_suspended;
    st->dtr = s_dtr;
    st->rts = s_rts;
    st->high_speed = s_high_speed;
    st->baud = (uint32_t)s_line_coding[0] | ((uint32_t)s_line_coding[1] << 8) |
               ((uint32_t)s_line_coding[2] << 16) | ((uint32_t)s_line_coding[3] << 24);
    st->stop_bits = s_line_coding[4];
    st->parity = s_line_coding[5];
    st->data_bits = s_line_coding[6];
    st->rx_bytes = s_rx_bytes;
    st->tx_bytes = s_tx_bytes;
    st->bus_resets = s_bus_resets;
    st->dtr_rises = s_dtr_rises;
    st->sessions = s_sessions;
}

bool usb_cdc_configured(void)
{
    return s_configured;
}

uint16_t usb_cdc_tx_free(void)
{
    if (!s_configured) {
        return 0u;
    }
    return (uint16_t)((USB_CDC_TX_RING_SIZE - 1u) - ((s_tx_head - s_tx_tail) & TX_MASK));
}

bool usb_cdc_write(const void *data, uint16_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t head;
    uint16_t i;

    if (len == 0u) {
        return true;
    }
    if (len > usb_cdc_tx_free()) {
        return false;
    }
    head = s_tx_head;
    for (i = 0u; i < len; i++) {
        s_tx_ring[head] = p[i];
        head = (head + 1u) & TX_MASK;
    }
    COMPILER_BARRIER();                 /* data before the index */
    s_tx_head = head;
    if (!s_tx_busy) {
        uint32_t st = irq_off();
        if (!s_tx_busy) {
            tx_load_next();
        }
        irq_restore(st);
    }
    return true;
}

void usb_cdc_tx_flush(void)
{
    uint32_t st = irq_off();
    s_tx_tail = s_tx_head;
    s_tx_last_full = false;
    if (s_configured && !s_halt_in1) {
        tx_fifo_flush(USB_EP_DATA);
    }
    s_tx_busy = false;
    irq_restore(st);
}

uint16_t usb_cdc_read(uint8_t *buf, uint16_t max)
{
    uint32_t tail = s_rx_tail;
    uint32_t avail = (s_rx_head - tail) & RX_MASK;
    uint16_t n = (avail < max) ? (uint16_t)avail : max;
    uint16_t i;

    for (i = 0u; i < n; i++) {
        buf[i] = s_rx_ring[tail];
        tail = (tail + 1u) & RX_MASK;
    }
    COMPILER_BARRIER();
    s_rx_tail = tail;
    if (s_rx_blocked && (n > 0u)) {
        uint32_t st = irq_off();
        if (s_rx_blocked && s_configured && !s_halt_out1) {
            rx_unload();
        }
        irq_restore(st);
    }
    return n;
}

#else /* FW_USB_ENABLE == 0: module disabled in PMD5, USB-C is a power input only */

void usb_cdc_init(const uint8_t mac[6])
{
    (void)mac;
}

void usb_cdc_task(void)
{
}

void usb_cdc_get_state(usb_cdc_state_t *st)
{
    memset(st, 0, sizeof(*st));
}

bool usb_cdc_configured(void)
{
    return false;
}

uint16_t usb_cdc_tx_free(void)
{
    return 0u;
}

bool usb_cdc_write(const void *data, uint16_t len)
{
    (void)data;
    return len == 0u;
}

void usb_cdc_tx_flush(void)
{
}

uint16_t usb_cdc_read(uint8_t *buf, uint16_t max)
{
    (void)buf;
    (void)max;
    return 0u;
}

#endif /* FW_USB_ENABLE */
