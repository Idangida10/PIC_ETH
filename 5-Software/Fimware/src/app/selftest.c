/**
 * @file    selftest.c
 * @brief   Board self-test.
 *
 * Clock check: Timer1 counts the 32.768 kHz SOSC (T1CON.TCS = 1, synchronous,
 * DS60001320H Figure 13-1); the core timer (SYSCLK/2) is counted over 3277 SOSC
 * periods (100 ms). Both crystals are +-50 ppm, so a +-1 % window only catches
 * real faults (wrong PLL, fail-safe switch to FRC, dead crystal).
 */
#include <xc.h>
#include <stdio.h>
#include <string.h>
#include "app/selftest.h"
#include "app/app.h"
#include "app/led_status.h"
#include "bsp/sysclk.h"
#include "bsp/systick.h"
#include "bsp/adc.h"
#include "drivers/eeprom_24aa02e48.h"
#include "drivers/lan8742a.h"
#include "drivers/usb_cdc.h"
#include "board_config.h"

#define SOSC_GATE_TICKS     3277u           /* ~100 ms of SOSC */
#define SOSC_WAIT_MAX_MS    3000u           /* SOSC start-up limit after reset */
#define CLK_TOL_PPM         10000u          /* +-1 % */

static st_result_t s_res[ST_COUNT] = {
    { "clock",      false, false, false, "" },
    { "sosc",       false, false, false, "" },
    { "eeprom_mac", false, false, false, "" },
    { "phy_id",     false, false, false, "" },
    { "link",       true,  false, false, "" },
    { "adc_vref",   false, false, false, "" },
    { "temp",       false, false, false, "" },
    { "config",     true,  false, false, "" },
    { "usb",        true,  false, false, "" },
};
static uint32_t s_sysclk_hz;

static bool sosc_ready(void)
{
    return (CLKSTAT & _CLKSTAT_SOSCRDY_MASK) != 0u;
}

/* Measure SYSCLK against SOSC. Returns false if the SOSC does not count. */
static bool measure_sysclk(uint32_t *hz)
{
    uint16_t t0;
    uint16_t t1;
    uint32_t c0;
    uint32_t c1;
    uint32_t start;
    bool ok = true;

    T1CON = 0u;
    TMR1 = 0u;
    PR1 = 0xFFFFu;
    T1CON = _T1CON_TCS_MASK | _T1CON_TSYNC_MASK;    /* SOSC, synchronised, 1:1 */
    T1CONSET = _T1CON_ON_MASK;

    /* align to an SOSC edge (period 30.5 us; allow 2 ms) */
    start = core_count();
    t0 = (uint16_t)TMR1;
    while ((uint16_t)TMR1 == t0) {
        if ((uint32_t)(core_count() - start) > (CORE_TIMER_HZ / 500UL)) {
            ok = false;
            break;
        }
    }
    if (ok) {
        t0 = (uint16_t)TMR1;
        c0 = core_count();
        do {
            t1 = (uint16_t)TMR1;
            c1 = core_count();
            if ((uint32_t)(c1 - c0) > (CORE_TIMER_HZ / 4UL)) {  /* > 250 ms: SOSC stalled */
                ok = false;
                break;
            }
        } while ((uint16_t)(t1 - t0) < SOSC_GATE_TICKS);
        if (ok) {
            uint64_t core_hz = ((uint64_t)(c1 - c0) * SOSC_HZ) / (uint16_t)(t1 - t0);
            *hz = (uint32_t)(core_hz * 2u);
        }
    }
    T1CON = 0u;
    return ok;
}

static void finish_clock_tests(bool sosc_up)
{
    st_result_t *clk = &s_res[ST_CLOCK];
    st_result_t *so  = &s_res[ST_SOSC];
    bool spll = sys_clock_ok();
    uint32_t hz = 0u;

    clk->pending = false;
    so->pending = false;

    if (sosc_up && measure_sysclk(&hz)) {
        uint32_t lo = (uint32_t)(((uint64_t)SYS_CLK_HZ * (1000000u - CLK_TOL_PPM)) / 1000000u);
        uint32_t hi = (uint32_t)(((uint64_t)SYS_CLK_HZ * (1000000u + CLK_TOL_PPM)) / 1000000u);
        s_sysclk_hz = hz;
        so->pass = true;
        (void)snprintf(so->detail, sizeof(so->detail), "32768 Hz running");
        clk->pass = spll && (hz >= lo) && (hz <= hi);
        (void)snprintf(clk->detail, sizeof(clk->detail), "sysclk %lu.%02lu MHz%s",
                       (unsigned long)(hz / 1000000u), (unsigned long)((hz / 10000u) % 100u),
                       spll ? "" : ", not on SPLL");
    } else {
        s_sysclk_hz = 0u;
        so->pass = false;
        (void)snprintf(so->detail, sizeof(so->detail), "SOSC not running");
        clk->pass = spll;
        (void)snprintf(clk->detail, sizeof(clk->detail), "%s, not measured",
                       spll ? "on SPLL" : "not on SPLL / clock fail");
    }
    led_status_set_fault(FAULT_CLOCK, !(clk->pass && so->pass));
}

/* Informational tests follow the live state (link, stored settings). */
static void refresh_info(void)
{
    st_result_t *r = &s_res[ST_LINK];
    bool link = phy_info()->link;
    if (link != r->pass || r->detail[0] == '\0') {
        r->pass = link;
        if (link) {
            (void)snprintf(r->detail, sizeof(r->detail), "%s Mbit/s %s duplex",
                           phy_info()->speed100 ? "100" : "10", phy_info()->full_duplex ? "full" : "half");
        } else {
            (void)snprintf(r->detail, sizeof(r->detail), "no link");
        }
    }
    r = &s_res[ST_CONFIG];
    r->pass = app_config()->valid;
    (void)snprintf(r->detail, sizeof(r->detail), "%s", r->pass ? "stored settings" : "defaults in use");

    {
        usb_cdc_state_t u;
        usb_cdc_get_state(&u);
        r = &s_res[ST_USB];
        if (!u.enabled) {
            r->pass = true;
            (void)snprintf(r->detail, sizeof(r->detail), "disabled in this build");
        } else if (!u.clock_ok) {
            r->pass = false;
            (void)snprintf(r->detail, sizeof(r->detail), "soft reset time-out (USB clock?)");
        } else {
            r->pass = true;
            (void)snprintf(r->detail, sizeof(r->detail), "clock ok, %s",
                           !u.vbus ? "no VBUS (no host)" :
                           !u.configured ? "VBUS, not configured" :
                           u.dtr ? "configured, port open" : "configured, port closed");
        }
    }
}

void selftest_run(void)
{
    uint8_t mac[6];
    uint16_t id1 = 0u;
    uint16_t id2 = 0u;
    uint32_t avdd;
    int32_t t_dc;
    st_result_t *r;

    /* 0/1 clock + SOSC */
    if (sosc_ready()) {
        finish_clock_tests(true);
    } else if (systick_ms() >= SOSC_WAIT_MAX_MS) {
        finish_clock_tests(false);
    } else {
        s_res[ST_CLOCK].pending = true;
        s_res[ST_SOSC].pending = true;
        s_res[ST_CLOCK].pass = sys_clock_ok();
        s_res[ST_SOSC].pass = true;     /* provisional until the SOSC is up */
        (void)snprintf(s_res[ST_CLOCK].detail, sizeof(s_res[0].detail), "waiting for SOSC");
        (void)snprintf(s_res[ST_SOSC].detail, sizeof(s_res[0].detail), "starting");
    }

    /* 2 EEPROM MAC */
    r = &s_res[ST_EEPROM_MAC];
    r->pass = eeprom_read_eui48(mac);
    if (r->pass) {
        (void)snprintf(r->detail, sizeof(r->detail), "%02x:%02x:%02x:%02x:%02x:%02x",
                       mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    } else {
        (void)snprintf(r->detail, sizeof(r->detail), "24AA02E48 not readable");
    }
    led_status_set_fault(FAULT_EEPROM_MAC, !r->pass);

    /* 3 PHY ID */
    r = &s_res[ST_PHY_ID];
    r->pass = phy_info()->present && phy_check_id(&id1, &id2);
    (void)snprintf(r->detail, sizeof(r->detail), "addr %u id %04x:%04x",
                   (unsigned)phy_info()->addr, (unsigned)id1, (unsigned)id2);
    led_status_set_fault(FAULT_PHY, !r->pass);

    /* 4 link (info): refreshed on every read, see refresh_info() */

    /* 5 ADC / AVDD */
    r = &s_res[ST_ADC_VREF];
    avdd = adc_ready() ? adc_avdd_mv() : 0u;
    r->pass = (avdd >= 3000u) && (avdd <= 3600u);
    if (adc_ready()) {
        (void)snprintf(r->detail, sizeof(r->detail), "AVDD %lu mV", (unsigned long)avdd);
    } else {
        (void)snprintf(r->detail, sizeof(r->detail), "ADC not ready");
    }

    /* 6 die temperature */
    r = &s_res[ST_TEMP];
    t_dc = 0;
    r->pass = adc_die_temp_dc(&t_dc) && (t_dc >= -400) && (t_dc <= 1250);
    if (adc_ready()) {
        long a = (t_dc < 0) ? -(long)t_dc : (long)t_dc;
        (void)snprintf(r->detail, sizeof(r->detail), "%s%ld.%ld C", (t_dc < 0) ? "-" : "", a / 10, a % 10);
    } else {
        (void)snprintf(r->detail, sizeof(r->detail), "ADC not ready");
    }
    led_status_set_fault(FAULT_ADC, !(s_res[ST_ADC_VREF].pass && r->pass));

    /* 7 configuration (info): refreshed on every read */
}

void selftest_task(void)
{
    if (!s_res[ST_CLOCK].pending) {
        return;
    }
    if (sosc_ready()) {
        finish_clock_tests(true);
    } else if (systick_ms() >= SOSC_WAIT_MAX_MS) {
        finish_clock_tests(false);
    } else {
        /* keep waiting */
    }
}

uint32_t selftest_fail_mask(void)
{
    uint32_t m = 0u;
    unsigned i;
    refresh_info();
    for (i = 0u; i < ST_COUNT; i++) {
        if (!s_res[i].pass) {
            m |= (1u << i);
        }
    }
    return m;
}

bool selftest_pass(void)
{
    unsigned i;
    for (i = 0u; i < ST_COUNT; i++) {
        if (!s_res[i].info && !s_res[i].pass) {
            return false;
        }
    }
    return true;
}

const st_result_t *selftest_result(unsigned bit)
{
    refresh_info();
    return (bit < ST_COUNT) ? &s_res[bit] : NULL;
}

uint32_t selftest_sysclk_hz(void)
{
    return s_sysclk_hz;
}
