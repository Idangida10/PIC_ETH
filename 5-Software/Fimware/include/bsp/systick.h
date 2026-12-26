/**
 * @file    systick.h
 * @brief   1 ms system tick from the MIPS core timer (CP0 Count/Compare).
 */
#ifndef BSP_SYSTICK_H
#define BSP_SYSTICK_H

#include <stdint.h>
#include <stdbool.h>

void     systick_init(void);

/** Milliseconds since start-up (wraps after 49.7 days; use differences). */
uint32_t systick_ms(void);

/** Whole seconds since start-up (does not wrap in practice). */
uint32_t systick_uptime_s(void);

/** true once `period_ms` has elapsed since *t; then *t advances by period_ms. */
bool     systick_every(uint32_t *t, uint32_t period_ms);

/** true if `ms` have elapsed since `start`. */
static inline bool systick_elapsed(uint32_t start, uint32_t ms)
{
    return (uint32_t)(systick_ms() - start) >= ms;
}

/** Busy-wait helpers on the core timer (100 MHz). Interrupts may stay enabled. */
void     delay_us(uint32_t us);
void     delay_ms(uint32_t ms);

/** Raw core timer count (SYSCLK/2). */
uint32_t core_count(void);

#endif /* BSP_SYSTICK_H */
