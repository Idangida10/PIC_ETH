/**
 * @file    reset.c
 * @brief   Reset cause capture, software reset, watchdog, general exception handler.
 *
 * The exception record lives in a `persistent` RAM variable (not cleared by the
 * C start-up code). It is always accessed through its KSEG1 (uncached) alias so
 * the data reaches RAM before the software reset; the L1 data cache is
 * write-back and would otherwise lose it.
 */
#include <xc.h>
#include <sys/kmem.h>
#include "bsp/reset.h"
#include "bsp/sysclk.h"
#include "board_config.h"

#define EXC_MAGIC   0x45584350UL    /* "EXCP" */

typedef struct {
    uint32_t magic;
    uint32_t code;      /* CP0 Cause.ExcCode */
    uint32_t epc;       /* CP0 EPC           */
    uint32_t check;     /* ~(magic ^ code ^ epc) */
} exc_record_t;

static exc_record_t s_exc __attribute__((persistent));

static reset_cause_t s_cause = RESET_OTHER;
static uint32_t s_exc_code;
static uint32_t s_exc_epc;

static volatile exc_record_t *exc_rec_uncached(void)
{
    return (volatile exc_record_t *)KVA0_TO_KVA1((uint32_t)&s_exc);
}

void reset_capture(void)
{
    uint32_t rcon = RCON;
    volatile exc_record_t *r = exc_rec_uncached();
    bool exc_valid = (r->magic == EXC_MAGIC) &&
                     (r->check == ~(r->magic ^ r->code ^ r->epc));

    if ((rcon & _RCON_POR_MASK) != 0u) {
        s_cause = RESET_POR;
    } else if ((rcon & _RCON_BOR_MASK) != 0u) {
        s_cause = RESET_BOR;
    } else if ((rcon & _RCON_WDTO_MASK) != 0u) {
        s_cause = RESET_WDT;
    } else if ((rcon & _RCON_DMTO_MASK) != 0u) {
        s_cause = RESET_DMT;
    } else if ((rcon & (_RCON_CMR_MASK | _RCON_BCFGERR_MASK | _RCON_BCFGFAIL_MASK)) != 0u) {
        s_cause = RESET_CFG;
    } else if ((rcon & _RCON_SWR_MASK) != 0u) {
        s_cause = exc_valid ? RESET_EXCEPTION : RESET_SW;
    } else if ((rcon & _RCON_EXTR_MASK) != 0u) {
        s_cause = RESET_MCLR;
    } else {
        s_cause = RESET_OTHER;
    }

    if (s_cause == RESET_EXCEPTION) {
        s_exc_code = r->code;
        s_exc_epc  = r->epc;
    }
    r->magic = 0u;                     /* consume the record */
    r->check = 0u;

    /* Clear the status flags so the next reset reports only its own cause. */
    RCONCLR = _RCON_POR_MASK | _RCON_BOR_MASK | _RCON_WDTO_MASK | _RCON_DMTO_MASK |
              _RCON_SWR_MASK | _RCON_EXTR_MASK | _RCON_CMR_MASK |
              _RCON_SLEEP_MASK | _RCON_IDLE_MASK |
              _RCON_BCFGERR_MASK | _RCON_BCFGFAIL_MASK;
}

reset_cause_t reset_cause(void)
{
    return s_cause;
}

const char *reset_cause_name(reset_cause_t c)
{
    static const char *const names[] = {
        "por", "bor", "mclr", "wdt", "sw", "cfg", "dmt", "exception", "other"
    };
    return ((unsigned)c < (sizeof(names) / sizeof(names[0]))) ? names[c] : "other";
}

uint32_t reset_exc_code(void) { return s_exc_code; }
uint32_t reset_exc_epc(void)  { return s_exc_epc; }

void reset_software(void)
{
    (void)sys_unlock();
    RSWRSTSET = _RSWRST_SWRST_MASK;
    (void)RSWRST;                       /* the read triggers the reset */
    for (;;) {
    }
}

/* ------------------------------------------------------------------------ */
/* Watchdog. WDT period comes from DEVCFG1 WDTPS = 1:2048 (~2.048 s, LPRC).  */
/* The clear key is written as a 16-bit store to the upper half of WDTCON.    */
/* ------------------------------------------------------------------------ */
void wdt_kick(void)
{
    volatile uint16_t *key = (volatile uint16_t *)((uint32_t)&WDTCON + 2u);
    *key = 0x5743u;
}

void wdt_start(void)
{
#if FW_WDT_ENABLE
    wdt_kick();
    WDTCONSET = _WDTCON_ON_MASK;
    wdt_kick();
#endif
}

bool wdt_running(void)
{
    return (WDTCON & _WDTCON_ON_MASK) != 0u;
}

/* ------------------------------------------------------------------------ */
/* General exception handler (called by the XC32 start-up exception stub).    */
/* Records cause and EPC, then resets. The status/LED code reports it after   */
/* the reboot ("reset":"exception").                                          */
/* ------------------------------------------------------------------------ */
void __attribute__((nomips16, noreturn)) _general_exception_handler(void)
{
    volatile exc_record_t *r = exc_rec_uncached();
    uint32_t code = (_CP0_GET_CAUSE() & 0x0000007Cu) >> 2;
    uint32_t epc  = _CP0_GET_EPC();

    r->code  = code;
    r->epc   = epc;
    r->magic = EXC_MAGIC;
    r->check = ~(EXC_MAGIC ^ code ^ epc);

    reset_software();
}
