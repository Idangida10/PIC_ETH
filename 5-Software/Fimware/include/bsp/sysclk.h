/**
 * @file    sysclk.h
 * @brief   System start-up: peripheral bus clocks, flash wait states, cache,
 *          interrupt controller mode, peripheral module disable, unlock helpers.
 */
#ifndef BSP_SYSCLK_H
#define BSP_SYSCLK_H

#include <stdint.h>
#include <stdbool.h>

/** Configure PBCLKx dividers, PRECON (wait states + prefetch), KSEG0 cache
 *  mode, multi-vector interrupts and disable unused modules (CAN; USB only when
 *  FW_USB_ENABLE = 0). */
void sys_init(void);

/** System unlock sequence (SYSKEY). Disables interrupts; returns the previous
 *  interrupt state for sys_lock(). */
uint32_t sys_unlock(void);

/** Re-lock SYSKEY and restore the interrupt state returned by sys_unlock(). */
void sys_lock(uint32_t int_state);

/** true if the CPU currently runs from the SPLL and no clock fail was seen. */
bool sys_clock_ok(void);

/** Current oscillator selection (OSCCON.COSC). 1 = SPLL. */
uint32_t sys_clock_source(void);

/** Enable global interrupts (multi-vector mode). */
void sys_irq_enable(void);

#endif /* BSP_SYSCLK_H */
