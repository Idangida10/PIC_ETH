/**
 * @file    board_config.h
 * @brief   PIC_ETH board constants: clocks, pin assignment, firmware options.
 *
 * Board : PIC_ETH Rev B (55 x 59 mm, 6 layers); GPIO on two 16-pole push-in terminal
 *         blocks J3/J4 (CUI Devices TBL009V-254-16GY-2GY), no programming header
 * MCU   : U7 PIC32MZ2048EFH064-I/PT (TQFP-64)
 * PHY   : U8 LAN8742A-CZ (RMII, REF_CLK In mode, 50 MHz from Y3)
 * MAC   : U9 24AA02E48T (EUI-48 at 0xFA..0xFF, I2C5, address 0x50)
 *
 * Pin assignment, verified against the netlist (design/netlist.json) and the
 * PIC32MZ EF data sheet DS60001320H Table 2 "Pin names for 64-pin QFN and TQFP":
 *
 *  U7 pin  Port  Function used         Net / use
 *  ------  ----  --------------------  -----------------------------------------
 *   1      RE5   ETXEN   (FETHIO=1)    RMII_TXEN_M  -> 22R -> PHY TXEN
 *   2      RE6   ETXD0                 RMII_TXD0_M  -> 22R -> PHY TXD0
 *   3      RE7   ETXD1                 RMII_TXD1_M  -> 22R -> PHY TXD1
 *  58      RE0   ERXD1                 RMII_RXD1    <- 22R <- PHY RXD1/MODE1
 *  61      RE1   ERXD0                 RMII_RXD0    <- 22R <- PHY RXD0/MODE0
 *  62      RE2   ECRSDV                RMII_CRS_DV  <- 22R <- PHY CRS_DV/MODE2
 *  63      RE3   EREFCLK               RMII_REFCLK_MCU <- 33R <- Y3 50 MHz
 *  64      RE4   ERXERR                RMII_RXER    <- 22R <- PHY RXER/PHYAD0
 *  30      RB15  EMDC                  RMII_MDC
 *  49      RD1   EMDIO                 RMII_MDIO (1k5 pull-up R41)
 *  46      RD0   INT0 (GPIO input)     PHY_INT_B, PHY nINT, 10k pull-up R43
 *  53      RD5   GPIO output           PHY_RST_B, PHY nRST, 10k pull-up R42
 *  56      RF0   GPIO output           LED1_DRV -> 1k5 -> D8 green (active high)
 *  57      RF1   GPIO output           LED2_DRV -> 1k5 -> D9 yellow (active high)
 *  52      RD4   GPIO input            USER_BTN_B, SW2 to GND, 10k pull-up, 100 nF
 *  45      RD11  GPIO input            PWR_SRC_POE from TPS2121 ST via R23/R24
 *  41      RF4   SDA5                  I2C_SDA (4k7 pull-up), also J3.14
 *  42      RF5   SCL5                  I2C_SCL (4k7 pull-up), also J3.15
 *  31/32   RC12/RC15 OSC1/OSC2         Y1 24 MHz crystal (HS)
 *  47/48   RC13/RC14 SOSCI/SOSCO       Y2 32.768 kHz crystal
 *  17/18   RB6/RB7 PGEC2/PGED2         PICkit, wired into J4 poles 15 / 14
 *  33      VBUS  USB VBUS sense        VBUS_USB from J1 (USB-C), also the TPS2121 input
 *  36/37   D-/D+ USB D-/D+             J1 A7/B7, A6/B6 through the ESD array U4
 *  34      VUSB3V3                     +3V3 (USB PHY supply)
 *  38      RF3   GPIO (FUSBIDIO = OFF) J4 pole 16, not USBID (see USB below)
 *  28/29   RB13/RB14                   not connected (driven low as outputs)
 *
 * J3 (lower edge) / J4 (upper edge) terminal-block poles (see bsp/hdr_io.c):
 *  J3: 3 RB0/AN0, 4 RB1/AN1, 5 RB2/AN2, 6 RB3/AN3, 7 RB4/AN4, 8 RB5/AN45,
 *      9 RB8/AN48, 10 RB9/AN49, 11 RB10/AN5, 12 RB11/AN6, 13 RB12/AN7,
 *      14 SDA5, 15 SCL5, 1 +5V, 2 GND, 16 +3V3
 *  J4: 3 RG6, 4 RG7, 5 RG8, 6 RG9, 7 RD9, 8 RD10, 9 RD2, 10 RD3, 1 +5V, 2 GND,
 *      11 MCLR, 12 +3V3, 13 GND, 14 PGED2, 15 PGEC2, 16 RF3
 *      (poles 11..16 = PICkit pins 1..6 in PICkit order; PICkit pin 6 on RF3 is unused/LVP,
 *      RF3 stays a user GPIO)
 */
#ifndef BOARD_CONFIG_H
#define BOARD_CONFIG_H

#include <stdint.h>

/* ------------------------------------------------------------------------ */
/* Identity                                                                  */
/* ------------------------------------------------------------------------ */
#define BOARD_NAME              "PIC_ETH"
#define BOARD_HW_REV            "B"

/* ------------------------------------------------------------------------ */
/* Clocks (DS60001320H section 8, Table 37-18/37-19)                         */
/*   POSC 24 MHz -> FPLLIDIV /3 = 8 MHz (PLL input 5..64 MHz, range 5-10)    */
/*   x50 = 400 MHz VCO (350..700 MHz) -> FPLLODIV /2 = 200 MHz SYSCLK        */
/* ------------------------------------------------------------------------ */
#define SYS_CLK_HZ              200000000UL
#define PBCLK_HZ                100000000UL    /* PBCLK1..5, 8: SYSCLK/2 (max 100 MHz) */
#define CORE_TIMER_HZ           (SYS_CLK_HZ / 2UL)  /* CP0 Count runs at SYSCLK/2 */
#define POSC_HZ                 24000000UL
#define SOSC_HZ                 32768UL

/* ------------------------------------------------------------------------ */
/* Ethernet PHY                                                              */
/* ------------------------------------------------------------------------ */
#define PHY_ADDR_STRAPPED       0u     /* RXER/PHYAD0 internal pull-down, no external strap */
#define PHY_RESET_HOLD_MS       30u    /* LAN8742A: nRST >= 100 us, >= 25 ms after power good */
#define PHY_READY_TIMEOUT_MS    100u

/* ------------------------------------------------------------------------ */
/* I2C5 + 24AA02E48                                                          */
/* ------------------------------------------------------------------------ */
#define I2C_BUS_HZ              100000UL   /* bus is also on J3 poles 14/15: external devices/wires */
#define EEPROM_I2C_ADDR         0x50u      /* 24AA02E48: A0..A2 are don't care (answers 0x50..0x57) */
#define EEPROM_EUI48_ADDR       0xFAu
#define EEPROM_USER_SIZE        0x80u      /* 0x00..0x7F writable, 0x80..0xFF write protected */
#define EEPROM_PAGE_SIZE        8u
#define EEPROM_WRITE_MS         5u

/* ------------------------------------------------------------------------ */
/* Network defaults                                                          */
/* ------------------------------------------------------------------------ */
#define NET_FALLBACK_IP         0xC0A801C8UL   /* 192.168.1.200 */
#define NET_FALLBACK_MASK       0xFFFFFF00UL   /* 255.255.255.0 */
#define NET_FALLBACK_GW         0x00000000UL   /* none */
#define NET_DHCP_FALLBACK_S     20u            /* no lease 20 s after link-up -> fallback */
#define NET_DHCP_RETRY_S        30u            /* DHCP discover interval while on fallback */
#define NET_UDP_DISCOVERY_PORT  30303u
#define NET_UDP_COMMAND_PORT    5000u

/* ------------------------------------------------------------------------ */
/* Power source detection (PWR_SRC_POE, RD11)                                */
/*                                                                           */
/* The TPS2121 ST pin is an open-drain status output: released (high-Z) when  */
/* IN1 (PoE) powers OUT, pulled low when IN2 (USB) powers OUT. It needs an    */
/* external pull-up (TPS2121 SLVSEA3F, Recommended Operating Conditions,      */
/* RST = 6..20 kOhm). Rev B (as Rev A as built, decision D-STPU): R23 1k     */
/* from ST to the pin, R24 10k from the pin to +3V3: 1 = PoE (3.3 V),        */
/* 0 = USB (0.3 V). Set to 0 only for an early board without the pull-up     */
/* (then a high level reads "poe" and a low level "unknown").               */
/* ------------------------------------------------------------------------ */
#ifndef BSP_PWRSRC_PULLUP_FITTED
#define BSP_PWRSRC_PULLUP_FITTED 1   /* R24 10k pull-up to +3V3, R23 1k series (fitted on Rev B, decision D-STPU) */
#endif

/* ------------------------------------------------------------------------ */
/* Watchdog                                                                  */
/* WDT runs from LPRC with WDTPS = 1:2048 -> about 2.048 s time-out.          */
/* Enabled by software at the end of start-up; release builds only by default */
/* (MPLAB X defines __DEBUG for debug builds).                               */
/* ------------------------------------------------------------------------ */
#ifndef FW_WDT_ENABLE
#  ifdef __DEBUG
#    define FW_WDT_ENABLE       0
#  else
#    define FW_WDT_ENABLE       1
#  endif
#endif

/* ------------------------------------------------------------------------ */
/* USB device: CDC-ACM virtual COM port on the USB-C connector J1             */
/* (drivers/usb_cdc.c, app/app_usb.c). The USB-C port has Rd on CC1/CC2       */
/* (sink); VBUS is sensed on pin 33, so a host may come and go at any time.   */
/* ------------------------------------------------------------------------ */
#ifndef FW_USB_ENABLE
#define FW_USB_ENABLE           1   /* 0: USB module off (PMD), USB-C is a power input only (as 1.0.x) */
#endif
#ifndef USB_HIGH_SPEED
#define USB_HIGH_SPEED          0   /* 0: full speed 12 Mbit/s (HSEN = 0), the safe default;        */
#endif                              /* 1: negotiate high speed 480 Mbit/s (not yet tried on a board)  */
#ifndef USB_VBUS_SENSE
#define USB_VBUS_SENSE          1   /* 1: D+ pull-up only while VBUS is valid (USB rule);            */
#endif                              /* 0: always attached (bring-up aid only)                         */

/* !! PLACEHOLDER IDs !! Microchip's VID with the PID of Microchip's CDC demo.
 * Fine on the bench; a product that is sold or shipped needs its own PID
 * (Microchip sub-licenses free PIDs under VID 0x04D8 on request) or its own
 * VID from the USB-IF. Change both here only; nothing else depends on them. */
#define USB_VID                 0x04D8u
#define USB_PID                 0x000Au

#define USB_MAX_POWER_MA        500u   /* bMaxPower: VBUS current when the board runs from USB-C */

#endif /* BOARD_CONFIG_H */
