/**
 * @file    i2c5.h
 * @brief   Polled I2C master on I2C5 (RF4 SDA5 pin 41, RF5 SCL5 pin 42).
 *          The bus is shared by the 24AA02E48 and J3 terminal-block poles 14/15.
 */
#ifndef DRIVERS_I2C5_H
#define DRIVERS_I2C5_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    I2C_OK = 0,
    I2C_NACK,       /* address or data byte not acknowledged */
    I2C_ERROR       /* time-out, bus collision, stuck bus     */
} i2c_result_t;

void i2c5_init(void);

/** Write `wlen` bytes then (repeated start) read `rlen` bytes. Either length
 *  may be 0 (both 0 = address probe). */
i2c_result_t i2c5_xfer(uint8_t addr7, const uint8_t *wbuf, uint16_t wlen,
                       uint8_t *rbuf, uint16_t rlen);

/** true if a device acknowledges its address. */
bool i2c5_probe(uint8_t addr7);

/** Free a stuck bus: 9 clocks + STOP with the module off, then re-init. */
void i2c5_bus_recover(void);

#endif /* DRIVERS_I2C5_H */
