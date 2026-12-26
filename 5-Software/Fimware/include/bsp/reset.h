/**
 * @file    reset.h
 * @brief   Reset cause, software reset, watchdog and CPU exception record.
 */
#ifndef BSP_RESET_H
#define BSP_RESET_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    RESET_POR = 0,      /* power-on                         */
    RESET_BOR,          /* brown-out                        */
    RESET_MCLR,         /* MCLR pin (SW1 / programmer)      */
    RESET_WDT,          /* watchdog time-out                */
    RESET_SW,           /* software reset (reboot command)  */
    RESET_CFG,          /* configuration mismatch / boot cfg */
    RESET_DMT,          /* deadman timer                    */
    RESET_EXCEPTION,    /* CPU exception (software reset by the handler) */
    RESET_OTHER
} reset_cause_t;

/** Read and clear RCON, read the persistent exception record. Call first. */
void reset_capture(void);

reset_cause_t reset_cause(void);
const char   *reset_cause_name(reset_cause_t c);

/** Exception details if reset_cause() == RESET_EXCEPTION. */
uint32_t reset_exc_code(void);
uint32_t reset_exc_epc(void);

/** Software reset (never returns). */
void reset_software(void) __attribute__((noreturn));

/** Watchdog: enable (if FW_WDT_ENABLE) and clear. */
void wdt_start(void);
void wdt_kick(void);
bool wdt_running(void);

#endif /* BSP_RESET_H */
