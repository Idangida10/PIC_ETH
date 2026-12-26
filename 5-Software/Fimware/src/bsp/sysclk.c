/**
 * @file    sysclk.c
 * @brief   System clock / bus / cache set-up for PIC32MZ2048EFH064 at 200 MHz.
 *
 * References (DS60001320H):
 *  - Table 37-18 OS51/OS55: SYSCLK <= 200 MHz, PBCLKx <= 100 MHz (x != 4, 7).
 *  - Table 8-1: peripheral clock distribution (I2C/UART on PBCLK2, ADC/timers on
 *    PBCLK3, ports on PBCLK4, Ethernet/USB/flash on PBCLK5, CPU on PBCLK7).
 *  - Table 37-13: 2 flash wait states for 140 (120 with ECC) < SYSCLK <= 200 MHz,
 *    prefetch must be enabled for the wait states to apply (PRECON).
 *    Silicon errata DS80000663 (rev Q) item 38, revision B2: 3 wait states are
 *    needed for 184 < SYSCLK <= 200 MHz. 3 are used (costs < 2 % with the cache).
 *  - Register 8-6 PBxDIV: writes need the system unlock sequence.
 */
#include <xc.h>
#include "bsp/sysclk.h"
#include "board_config.h"

#define SYSKEY_UNLOCK_1     0xAA996655UL
#define SYSKEY_UNLOCK_2     0x556699AAUL
#define SYSKEY_LOCK         0x33333333UL

#define OSC_COSC_SPLL       1u

uint32_t sys_unlock(void)
{
    uint32_t st = __builtin_disable_interrupts();
    SYSKEY = 0x00000000UL;
    SYSKEY = SYSKEY_UNLOCK_1;
    SYSKEY = SYSKEY_UNLOCK_2;
    return st;
}

void sys_lock(uint32_t int_state)
{
    SYSKEY = SYSKEY_LOCK;
    if ((int_state & 0x1u) != 0u) {          /* CP0 Status.IE was set */
        __builtin_enable_interrupts();
    }
}

/* Write one PBxDIV register (divider value d means SYSCLK / (d + 1)). */
static void pb_div_set(volatile uint32_t *reg, uint32_t div_field, bool on)
{
    while ((*reg & _PB2DIV_PBDIVRDY_MASK) == 0u) {
        /* wait until the divider logic is idle */
    }
    *reg = (on ? _PB2DIV_ON_MASK : 0u) | (div_field & _PB2DIV_PBDIV_MASK);
}

void sys_init(void)
{
    uint32_t st;

    /* 1. Flash: 3 wait states (errata item 38 at 200 MHz), predictive prefetch
     *    for any address. (Reset value is 7 wait states.) */
    PRECON = (3u << _PRECON_PFMWS_POSITION) | (3u << _PRECON_PREFEN_POSITION);

    /* 2. Peripheral bus clocks. PB1 (system) and PB2/3/4/5/8 at SYSCLK/2 = 100 MHz,
     *    PB7 (CPU) at SYSCLK. These are the reset defaults; written explicitly so the
     *    firmware does not depend on them. */
    st = sys_unlock();
    pb_div_set(&PB1DIV, 1u, true);
    pb_div_set(&PB2DIV, 1u, true);   /* I2C, UART, SPI, PMP            */
    pb_div_set(&PB3DIV, 1u, true);   /* ADC SFRs, timers, OC/IC        */
    pb_div_set(&PB4DIV, 1u, true);   /* ports                          */
    pb_div_set(&PB5DIV, 1u, true);   /* Ethernet, USB, flash, crypto   */
    pb_div_set(&PB7DIV, 0u, true);   /* CPU = SYSCLK                   */
    pb_div_set(&PB8DIV, 1u, true);   /* EBI                            */

    /* 3. Disable modules that are not used: CAN1, CAN2 (and USB when the build
     *    has FW_USB_ENABLE = 0). USBSSEN = 0 keeps the USB PHY running in Sleep
     *    (errata DS80000663 item 9; Sleep is not used anyway). PMDL1WAY = ON:
     *    this is the only PMD write. */
    CFGCON &= ~(_CFGCON_PMDLOCK_MASK |      /* CFGCON has no SET/CLR registers */
                _CFGCON_JTAGEN_MASK |       /* JTAG off: RB10..RB12 are J3 I/O */
                _CFGCON_USBSSEN_MASK);
#if FW_USB_ENABLE
    PMD5CLR = _PMD5_USBMD_MASK;
    PMD5SET = _PMD5_CAN1MD_MASK | _PMD5_CAN2MD_MASK;
#else
    PMD5SET = _PMD5_USBMD_MASK | _PMD5_CAN1MD_MASK | _PMD5_CAN2MD_MASK;
#endif
    CFGCON |= _CFGCON_PMDLOCK_MASK;
    sys_lock(st);

    /* 4. KSEG0 cacheability: the XC32 start-up code (__pic32_init_cache) already
     *    sets Config.K0 = 3 (cacheable, write-back, write-allocate). Make sure. */
    {
        uint32_t cfg = _CP0_GET_CONFIG();
        if ((cfg & 0x7u) != 3u) {
            _mtc0(_CP0_CONFIG, _CP0_CONFIG_SELECT, (cfg & ~0x7u) | 3u);
            _ehb();
        }
    }

    /* 5. Interrupt controller in multi-vector mode (vector offsets are set by the
     *    XC32 start-up code from the device pack). Priority 2 (core timer tick)
     *    uses shadow register set 1 and priority 1 (USB) set 2, so those ISRs
     *    are declared IPL2SRS and IPL1SRS. */
    PRISS = (1u << _PRISS_PRI2SS_POSITION) | (2u << _PRISS_PRI1SS_POSITION);
    INTCONSET = _INTCON_MVEC_MASK;
}

uint32_t sys_clock_source(void)
{
    return (OSCCON & _OSCCON_COSC_MASK) >> _OSCCON_COSC_POSITION;
}

bool sys_clock_ok(void)
{
    return (sys_clock_source() == OSC_COSC_SPLL) && ((OSCCON & _OSCCON_CF_MASK) == 0u);
}

void sys_irq_enable(void)
{
    __builtin_enable_interrupts();
}
