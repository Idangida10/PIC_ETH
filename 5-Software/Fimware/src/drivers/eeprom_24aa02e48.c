/**
 * @file    eeprom_24aa02e48.c
 * @brief   24AA02E48 EUI-48 / EEPROM driver on I2C5.
 */
#include <string.h>
#include "drivers/eeprom_24aa02e48.h"
#include "drivers/i2c5.h"
#include "bsp/systick.h"
#include "bsp/reset.h"
#include "board_config.h"

static bool eui48_valid(const uint8_t mac[6])
{
    bool all0 = true;
    bool allf = true;
    unsigned i;
    for (i = 0u; i < 6u; i++) {
        if (mac[i] != 0x00u) { all0 = false; }
        if (mac[i] != 0xFFu) { allf = false; }
    }
    /* Factory EUI-48s are globally administered unicast addresses. */
    return !all0 && !allf && ((mac[0] & 0x01u) == 0u);
}

bool eeprom_read_eui48(uint8_t mac[6])
{
    uint8_t buf[6];
    unsigned attempt;

    for (attempt = 0u; attempt < 3u; attempt++) {
        if (eeprom_read(EEPROM_EUI48_ADDR, buf, 6u) && eui48_valid(buf)) {
            memcpy(mac, buf, 6u);
            return true;
        }
        delay_ms(2u);
    }
    return false;
}

bool eeprom_read(uint8_t addr, uint8_t *buf, uint16_t len)
{
    if ((buf == NULL) || (len == 0u) || ((uint16_t)addr + len > 256u)) {
        return false;
    }
    return i2c5_xfer(EEPROM_I2C_ADDR, &addr, 1u, buf, len) == I2C_OK;
}

/* ACK polling: the device NACKs its address while the write cycle runs. */
static bool wait_write_done(void)
{
    uint32_t start = systick_ms();
    do {
        if (i2c5_probe(EEPROM_I2C_ADDR)) {
            return true;
        }
        delay_us(200u);
    } while (!systick_elapsed(start, EEPROM_WRITE_MS * 4u));
    return false;
}

bool eeprom_write(uint8_t addr, const uint8_t *buf, uint16_t len)
{
    uint8_t frame[1u + EEPROM_PAGE_SIZE];

    if ((buf == NULL) || (len == 0u) || ((uint16_t)addr + len > EEPROM_USER_SIZE)) {
        return false;
    }
    while (len > 0u) {
        uint16_t room = (uint16_t)(EEPROM_PAGE_SIZE - (addr % EEPROM_PAGE_SIZE));
        uint16_t n = (len < room) ? len : room;

        frame[0] = addr;
        memcpy(&frame[1], buf, n);
        if (i2c5_xfer(EEPROM_I2C_ADDR, frame, (uint16_t)(n + 1u), NULL, 0u) != I2C_OK) {
            return false;
        }
        wdt_kick();
        if (!wait_write_done()) {
            return false;
        }
        addr = (uint8_t)(addr + n);
        buf += n;
        len = (uint16_t)(len - n);
    }
    return true;
}
