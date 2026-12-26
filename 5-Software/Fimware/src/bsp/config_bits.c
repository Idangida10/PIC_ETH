/**
 * @file    config_bits.c
 * @brief   PIC32MZ2048EFH064 device configuration words (DEVCFG0..3, DEVCP0).
 *
 * Names and values checked against the device pack PIC32MZ-EF_DFP 1.5.173
 * (atdf/PIC32MZ2048EFH064.atdf, FUSECONFIG module) and DS60001320H section 34.
 */
#include <xc.h>
#include "version.h"

/* ---------------- DEVCFG3 ---------------- */
/* USERID = firmware version (1.1.0 -> 0x1010). "#pragma config" does not expand
 * macros, so the pragma is built with _Pragma from the literal in version.h. */
#define CFG_STR_(x) #x
#define CFG_STR(x)  CFG_STR_(x)
_Pragma(CFG_STR(config USERID = FW_VERSION_USERID_LIT))
_Static_assert(FW_VERSION_USERID_LIT == FW_VERSION_USERID, "USERID literal does not match version.h");
#pragma config FMIIEN   = OFF               /* Ethernet RMII (not MII)                        */
#pragma config FETHIO   = ON                /* default Ethernet pins (RE0..RE7, RB15, RD1)     */
#pragma config PGL1WAY  = ON
#pragma config PMDL1WAY = ON
#pragma config IOL1WAY  = ON
#pragma config FUSBIDIO = OFF               /* RF3 is a port pin (J4 pole 16), not USBID; the   */
                                            /* USB driver forces ID = 1 (device) in USBCRCON    */
/* FVBUSONIO does not exist on PIC32MZ EF: DEVCFG3 bit 31 is unimplemented (EDC impl
 * mask 0x7B00FFFF) and no pin has a VBUSON function, so RB5 (J3.8) stays a GPIO.  */

/* ---------------- DEVCFG2 ---------------- */
/* 24 MHz POSC / 3 = 8 MHz -> x50 = 400 MHz VCO -> / 2 = 200 MHz SYSCLK */
#pragma config FPLLIDIV = DIV_3
#pragma config FPLLRNG  = RANGE_5_10_MHZ
#pragma config FPLLICLK = PLL_POSC
#pragma config FPLLMULT = MUL_50
#pragma config FPLLODIV = DIV_2
#pragma config UPLLFSEL = FREQ_24MHZ        /* USB PHY PLL input = 24 MHz POSC (Y1)            */

/* ---------------- DEVCFG1 ---------------- */
#pragma config FNOSC    = SPLL              /* system clock = SPLL                             */
#pragma config DMTINTV  = WIN_127_128
#pragma config FSOSCEN  = ON                /* 32.768 kHz SOSC on (clock self-test reference)  */
#pragma config IESO     = ON                /* two-speed start-up (FRC until POSC/PLL ready)   */
#pragma config POSCMOD  = HS                /* 24 MHz crystal                                  */
#pragma config OSCIOFNC = OFF               /* no CLKO                                         */
#pragma config FCKSM    = CSECME            /* clock switching + fail-safe clock monitor       */
#pragma config WDTPS    = PS2048            /* ~2.048 s WDT period (enabled by software)       */
#pragma config WDTSPGM  = STOP
#pragma config WINDIS   = NORMAL
#pragma config FWDTEN   = OFF               /* software controlled, see board_config.h         */
#pragma config FWDTWINSZ = WINSZ_25
#pragma config DMTCNT   = DMT31
#pragma config FDMTEN   = OFF               /* deadman timer off                               */

/* ---------------- DEVCFG0 ---------------- */
#pragma config DEBUG    = OFF               /* MPLAB X overrides this for debug sessions       */
#pragma config JTAGEN   = OFF               /* RB10/RB11/RB12 (TMS/TDO/TCK) used as J3 I/O     */
#pragma config ICESEL   = ICS_PGx2          /* PICkit on PGEC2/PGED2 (J4 poles 15/14)          */
#pragma config TRCEN    = OFF
#pragma config BOOTISA  = MIPS32
#pragma config FECCCON  = OFF_UNLOCKED
#pragma config FSLEEP   = OFF
#pragma config DBGPER   = PG_ALL
#pragma config SMCLR    = MCLR_NORM
#pragma config SOSCGAIN = GAIN_LEVEL_3
#pragma config SOSCBOOST = ON
#pragma config POSCGAIN = GAIN_LEVEL_3
#pragma config POSCBOOST = ON
#pragma config EJTAGBEN = NORMAL

/* ---------------- DEVCP0 ----------------- */
#pragma config CP       = OFF               /* set ON for locked production parts if required  */
