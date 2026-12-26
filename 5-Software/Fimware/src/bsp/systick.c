/**
 * @file    systick.c
 * @brief   1 kHz tick from the CP0 core timer (Count increments at SYSCLK/2).
 */
#include <xc.h>
#include <sys/attribs.h>
#include "bsp/systick.h"
#include "board_config.h"

#define TICKS_PER_MS    (CORE_TIMER_HZ / 1000UL)
#define TICKS_PER_US    (CORE_TIMER_HZ / 1000000UL)

static volatile uint32_t s_ms;
static volatile uint32_t s_sec;
static volatile uint32_t s_ms_in_sec;

void systick_init(void)
{
    s_ms = 0u;
    s_sec = 0u;
    s_ms_in_sec = 0u;

    IEC0CLR = _IEC0_CTIE_MASK;
    _CP0_SET_COMPARE(_CP0_GET_COUNT() + TICKS_PER_MS);
    IPC0CLR = _IPC0_CTIP_MASK | _IPC0_CTIS_MASK;
    IPC0SET = (2u << _IPC0_CTIP_POSITION);       /* priority 2, sub-priority 0 */
    IFS0CLR = _IFS0_CTIF_MASK;
    IEC0SET = _IEC0_CTIE_MASK;
}

void __ISR(_CORE_TIMER_VECTOR, IPL2SRS) core_timer_isr(void)
{
    uint32_t cmp = _CP0_GET_COMPARE();

    /* Advance in whole milliseconds; catch up if the ISR was delayed. */
    do {
        cmp += TICKS_PER_MS;
        s_ms++;
        if (++s_ms_in_sec >= 1000u) {
            s_ms_in_sec = 0u;
            s_sec++;
        }
    } while ((int32_t)(cmp - _CP0_GET_COUNT()) <= 0);

    _CP0_SET_COMPARE(cmp);          /* also clears the core timer request */
    IFS0CLR = _IFS0_CTIF_MASK;
}

uint32_t systick_ms(void)
{
    return s_ms;
}

uint32_t systick_uptime_s(void)
{
    return s_sec;
}

bool systick_every(uint32_t *t, uint32_t period_ms)
{
    uint32_t now = s_ms;
    if ((uint32_t)(now - *t) >= period_ms) {
        *t += period_ms;
        if ((uint32_t)(now - *t) >= period_ms) {   /* fell far behind: resync */
            *t = now;
        }
        return true;
    }
    return false;
}

uint32_t core_count(void)
{
    return _CP0_GET_COUNT();
}

void delay_us(uint32_t us)
{
    uint32_t start = _CP0_GET_COUNT();
    uint32_t ticks = us * TICKS_PER_US;
    while ((uint32_t)(_CP0_GET_COUNT() - start) < ticks) {
    }
}

void delay_ms(uint32_t ms)
{
    while (ms-- != 0u) {
        delay_us(1000u);
    }
}
