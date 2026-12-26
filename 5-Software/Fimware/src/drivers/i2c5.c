/**
 * @file    i2c5.c
 * @brief   Polled I2C master on I2C5, 100 kHz.
 *
 * Baud rate: DS60001320H Table 37-xx (I2C host timing, IM10/IM11):
 *   TLO = THI = TPBCLK2 * (BRG + 2)  ->  BRG = PBCLK2 / (2 * FSCL) - 2 = 498.
 * External 4k7 pull-ups R53/R54 to +3V3.
 */
#include <xc.h>
#include <stddef.h>
#include "drivers/i2c5.h"
#include "bsp/systick.h"
#include "board_config.h"

#define SDA_BIT             (1u << 4)       /* RF4 */
#define SCL_BIT             (1u << 5)       /* RF5 */
#define I2C_BRG_VALUE       ((PBCLK_HZ / (2UL * I2C_BUS_HZ)) - 2UL)
#define I2C_TIMEOUT_TICKS   (CORE_TIMER_HZ / 1000UL * 5UL)  /* 5 ms per step */

static bool wait_clear(volatile uint32_t *reg, uint32_t mask)
{
    uint32_t start = core_count();
    while ((*reg & mask) != 0u) {
        if ((uint32_t)(core_count() - start) > I2C_TIMEOUT_TICKS) {
            return false;
        }
    }
    return true;
}

static bool wait_set(volatile uint32_t *reg, uint32_t mask)
{
    uint32_t start = core_count();
    while ((*reg & mask) == 0u) {
        if ((uint32_t)(core_count() - start) > I2C_TIMEOUT_TICKS) {
            return false;
        }
    }
    return true;
}

void i2c5_init(void)
{
    I2C5CON = 0u;
    I2C5STAT = 0u;
    I2C5BRG = (uint32_t)I2C_BRG_VALUE;
    /* DISSLW = 1: slew-rate control off (100 kHz standard mode). */
    I2C5CON = _I2C5CON_DISSLW_MASK;
    I2C5CONSET = _I2C5CON_ON_MASK;
}

static bool bus_idle_wait(void)
{
    /* SEN, RSEN, PEN, RCEN, ACKEN all clear and no transmit in progress */
    if (!wait_clear(&I2C5CON, _I2C5CON_SEN_MASK | _I2C5CON_RSEN_MASK | _I2C5CON_PEN_MASK |
                              _I2C5CON_RCEN_MASK | _I2C5CON_ACKEN_MASK)) {
        return false;
    }
    return wait_clear(&I2C5STAT, _I2C5STAT_TRSTAT_MASK);
}

static bool do_start(bool repeated)
{
    I2C5STATCLR = _I2C5STAT_BCL_MASK | _I2C5STAT_IWCOL_MASK;
    I2C5CONSET = repeated ? _I2C5CON_RSEN_MASK : _I2C5CON_SEN_MASK;
    if (!wait_clear(&I2C5CON, repeated ? _I2C5CON_RSEN_MASK : _I2C5CON_SEN_MASK)) {
        return false;
    }
    return (I2C5STAT & _I2C5STAT_BCL_MASK) == 0u;
}

static void do_stop(void)
{
    I2C5CONSET = _I2C5CON_PEN_MASK;
    (void)wait_clear(&I2C5CON, _I2C5CON_PEN_MASK);
}

/* Returns I2C_OK (ACK), I2C_NACK or I2C_ERROR */
static i2c_result_t put_byte(uint8_t b)
{
    I2C5TRN = b;
    if ((I2C5STAT & _I2C5STAT_IWCOL_MASK) != 0u) {
        return I2C_ERROR;
    }
    if (!wait_clear(&I2C5STAT, _I2C5STAT_TBF_MASK) ||
        !wait_clear(&I2C5STAT, _I2C5STAT_TRSTAT_MASK)) {
        return I2C_ERROR;
    }
    if ((I2C5STAT & _I2C5STAT_BCL_MASK) != 0u) {
        return I2C_ERROR;
    }
    return ((I2C5STAT & _I2C5STAT_ACKSTAT_MASK) != 0u) ? I2C_NACK : I2C_OK;
}

static bool get_byte(uint8_t *b, bool last)
{
    I2C5CONSET = _I2C5CON_RCEN_MASK;
    if (!wait_set(&I2C5STAT, _I2C5STAT_RBF_MASK)) {
        return false;
    }
    *b = (uint8_t)I2C5RCV;
    if (last) {
        I2C5CONSET = _I2C5CON_ACKDT_MASK;   /* NACK the last byte */
    } else {
        I2C5CONCLR = _I2C5CON_ACKDT_MASK;   /* ACK */
    }
    I2C5CONSET = _I2C5CON_ACKEN_MASK;
    return wait_clear(&I2C5CON, _I2C5CON_ACKEN_MASK);
}

i2c_result_t i2c5_xfer(uint8_t addr7, const uint8_t *wbuf, uint16_t wlen,
                       uint8_t *rbuf, uint16_t rlen)
{
    i2c_result_t res = I2C_OK;
    uint16_t i;

    if (!bus_idle_wait()) {
        i2c5_bus_recover();
        if (!bus_idle_wait()) {
            return I2C_ERROR;
        }
    }

    if (!do_start(false)) {
        i2c5_bus_recover();
        return I2C_ERROR;
    }

    if ((wlen > 0u) || (rlen == 0u)) {
        res = put_byte((uint8_t)(addr7 << 1));
        for (i = 0u; (res == I2C_OK) && (i < wlen); i++) {
            res = put_byte(wbuf[i]);
        }
        if ((res == I2C_OK) && (rlen > 0u)) {
            if (!do_start(true)) {
                res = I2C_ERROR;
            }
        }
    }

    if ((res == I2C_OK) && (rlen > 0u)) {
        res = put_byte((uint8_t)((addr7 << 1) | 1u));
        for (i = 0u; (res == I2C_OK) && (i < rlen); i++) {
            if (!get_byte(&rbuf[i], i == (uint16_t)(rlen - 1u))) {
                res = I2C_ERROR;
            }
        }
    }

    if (res == I2C_ERROR) {
        i2c5_bus_recover();
    } else {
        do_stop();
    }
    return res;
}

bool i2c5_probe(uint8_t addr7)
{
    return i2c5_xfer(addr7, NULL, 0u, NULL, 0u) == I2C_OK;
}

void i2c5_bus_recover(void)
{
    unsigned i;

    I2C5CONCLR = _I2C5CON_ON_MASK;

    /* Open-drain style bit-bang: "1" = input (pulled up), "0" = output low. */
    LATFCLR  = SDA_BIT | SCL_BIT;
    TRISFSET = SDA_BIT | SCL_BIT;
    delay_us(10u);

    for (i = 0u; i < 9u; i++) {
        if ((PORTF & SDA_BIT) != 0u) {
            break;                      /* slave released SDA */
        }
        TRISFCLR = SCL_BIT;             /* SCL low  */
        delay_us(5u);
        TRISFSET = SCL_BIT;             /* SCL high */
        delay_us(5u);
    }

    /* STOP: SCL low, SDA low, SCL high, SDA high */
    TRISFCLR = SCL_BIT;
    delay_us(5u);
    TRISFCLR = SDA_BIT;
    delay_us(5u);
    TRISFSET = SCL_BIT;
    delay_us(5u);
    TRISFSET = SDA_BIT;
    delay_us(10u);

    i2c5_init();
}
