/**
 * @file    selftest.h
 * @brief   Board self-test (run at start-up and on the "selftest" command).
 *
 *  bit  name        class  check
 *   0   clock       fault  CPU on SPLL, no clock-fail flag, SYSCLK measured
 *                          against the 32.768 kHz SOSC within +-1 %
 *   1   sosc        fault  secondary oscillator ready and counting
 *   2   eeprom_mac  fault  EUI-48 read from the 24AA02E48 and valid
 *   3   phy_id      fault  LAN8742A ID 0x0007 / 0xC13x on MDIO
 *   4   link        info   Ethernet link up
 *   5   adc_vref    fault  ADC ready, AVDD from band-gap within 3.0..3.6 V
 *   6   temp        fault  die temperature within -40..125 C
 *   7   config      info   stored network configuration valid
 *   8   usb         info   USB module out of soft reset (USB clock from the UPLL
 *                          running); the detail also shows VBUS / configured /
 *                          port open. No host (no VBUS) is not a failure.
 */
#ifndef APP_SELFTEST_H
#define APP_SELFTEST_H

#include <stdint.h>
#include <stdbool.h>

#define ST_CLOCK        0u
#define ST_SOSC         1u
#define ST_EEPROM_MAC   2u
#define ST_PHY_ID       3u
#define ST_LINK         4u
#define ST_ADC_VREF     5u
#define ST_TEMP         6u
#define ST_CONFIG       7u
#define ST_USB          8u
#define ST_COUNT        9u

typedef struct {
    const char *name;
    bool        info;           /* informational: not counted in "pass" */
    bool        pass;
    bool        pending;        /* waiting for the SOSC to start        */
    char        detail[48];
} st_result_t;

/** Run every test now. The SOSC-based clock measurement is deferred (see
 *  selftest_task) if the 32 kHz oscillator has not started yet. */
void selftest_run(void);

/** Finishes deferred tests (SOSC start-up can take up to ~2 s). */
void selftest_task(void);

uint32_t selftest_fail_mask(void);
bool     selftest_pass(void);
const st_result_t *selftest_result(unsigned bit);

/** Last measured SYSCLK in Hz (0 = not measured). */
uint32_t selftest_sysclk_hz(void);

#endif /* APP_SELFTEST_H */
