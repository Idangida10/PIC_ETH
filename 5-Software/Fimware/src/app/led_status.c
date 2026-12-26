/**
 * @file    led_status.c
 * @brief   LED pattern generator (see led_status.h for the codes).
 */
#include <string.h>
#include "app/led_status.h"
#include "bsp/board.h"
#include "bsp/systick.h"
#include "net/net.h"

#define BLINK_ON_MS         200u
#define BLINK_OFF_MS        300u
#define CODE_PAUSE_MS       1500u
#define ACTIVITY_MS         30u

static led_mode_t s_mode[2];
static uint32_t   s_faults;             /* bit n = fault code n active */
static uint32_t   s_identify_until;
static bool       s_identify;
static uint32_t   s_activity_until;
static bool       s_activity;
static bool       s_force_on;

void led_status_init(void)
{
    s_mode[0] = LEDM_AUTO;
    s_mode[1] = LEDM_AUTO;
    s_faults = 0u;
    s_identify = false;
    s_activity = false;
    s_force_on = false;
}

void led_status_set_mode(uint8_t led, led_mode_t mode)
{
    if ((led >= 1u) && (led <= 2u)) {
        s_mode[led - 1u] = mode;
    }
}

led_mode_t led_status_get_mode(uint8_t led)
{
    return ((led >= 1u) && (led <= 2u)) ? s_mode[led - 1u] : LEDM_AUTO;
}

const char *led_mode_name(led_mode_t m)
{
    switch (m) {
    case LEDM_ON:    return "on";
    case LEDM_OFF:   return "off";
    case LEDM_BLINK: return "blink";
    default:         return "auto";
    }
}

bool led_mode_parse(const char *s, led_mode_t *m)
{
    if (strcmp(s, "auto") == 0)  { *m = LEDM_AUTO;  return true; }
    if (strcmp(s, "on") == 0)    { *m = LEDM_ON;    return true; }
    if (strcmp(s, "off") == 0)   { *m = LEDM_OFF;   return true; }
    if (strcmp(s, "blink") == 0) { *m = LEDM_BLINK; return true; }
    return false;
}

void led_status_set_fault(uint8_t code, bool active)
{
    if ((code == 0u) || (code > 31u)) {
        return;
    }
    if (active) {
        s_faults |= (1u << code);
    } else {
        s_faults &= ~(1u << code);
    }
}

uint8_t led_status_fault_code(void)
{
    uint8_t c;
    for (c = 1u; c < 32u; c++) {
        if ((s_faults & (1u << c)) != 0u) {
            return c;
        }
    }
    return 0u;
}

void led_status_identify(uint32_t seconds)
{
    s_identify = true;
    s_identify_until = systick_ms() + seconds * 1000u;
}

void led_status_activity(void)
{
    s_activity = true;
    s_activity_until = systick_ms() + ACTIVITY_MS;
}

void led_status_force_on(bool on)
{
    s_force_on = on;
}

/* Fault code pattern: `code` blinks then a pause. */
static bool code_pattern(uint8_t code, uint32_t now)
{
    uint32_t period = (uint32_t)code * (BLINK_ON_MS + BLINK_OFF_MS) + CODE_PAUSE_MS;
    uint32_t t = now % period;
    uint32_t slot = t / (BLINK_ON_MS + BLINK_OFF_MS);
    if (slot >= code) {
        return false;
    }
    return (t % (BLINK_ON_MS + BLINK_OFF_MS)) < BLINK_ON_MS;
}

static bool auto_green(uint32_t now)
{
    if (!g_netif.link) {
        return (now % 2000u) < 100u;            /* no link: short flash */
    }
    if (g_netif.ip == 0u) {
        return (now % 250u) < 125u;             /* waiting for an address: 4 Hz */
    }
    return (now % 1000u) < 500u;                /* running: 1 Hz */
}

static bool auto_yellow(uint32_t now)
{
    uint8_t code = led_status_fault_code();
    if (code != 0u) {
        return code_pattern(code, now);
    }
    return s_activity;
}

void led_status_task(void)
{
    uint32_t now = systick_ms();
    bool g;
    bool y;

    if (s_activity && ((int32_t)(now - s_activity_until) >= 0)) {
        s_activity = false;
    }
    if (s_identify && ((int32_t)(now - s_identify_until) >= 0)) {
        s_identify = false;
    }

    if (s_force_on) {
        led_set(LED_GREEN, true);
        led_set(LED_YELLOW, true);
        return;
    }
    if (s_identify) {
        bool phase = (now % 250u) < 125u;
        led_set(LED_GREEN, phase);
        led_set(LED_YELLOW, !phase);
        return;
    }

    switch (s_mode[0]) {
    case LEDM_ON:    g = true;  break;
    case LEDM_OFF:   g = false; break;
    case LEDM_BLINK: g = (now % 500u) < 250u; break;
    default:         g = auto_green(now); break;
    }
    switch (s_mode[1]) {
    case LEDM_ON:    y = true;  break;
    case LEDM_OFF:   y = false; break;
    case LEDM_BLINK: y = (now % 500u) < 250u; break;
    default:         y = auto_yellow(now); break;
    }
    led_set(LED_GREEN, g);
    led_set(LED_YELLOW, y);
}
