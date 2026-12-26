/**
 * @file    eeprom_24aa02e48.h
 * @brief   24AA02E48 (U9): factory EUI-48 MAC address and 128-byte user EEPROM.
 *
 * Data sheet DS20002124: EUI-48 node address at 0xFA..0xFF (write protected
 * upper half 0x80..0xFF), user area 0x00..0x7F, 8-byte write pages, 5 ms max
 * write cycle, control code 1010, A0..A2 don't care (device answers 0x50..0x57).
 */
#ifndef DRIVERS_EEPROM_24AA02E48_H
#define DRIVERS_EEPROM_24AA02E48_H

#include <stdint.h>
#include <stdbool.h>

/** Read the EUI-48. Returns true and fills mac[6] if the device answered and
 *  the address is a valid unicast, non-zero, non-FF value. Retries 3 times. */
bool eeprom_read_eui48(uint8_t mac[6]);

/** Read `len` bytes of the user area starting at `addr` (0x00..0x7F). */
bool eeprom_read(uint8_t addr, uint8_t *buf, uint16_t len);

/** Write `len` bytes into the user area (page-split, waits for each write
 *  cycle by ACK polling). Refuses anything outside 0x00..0x7F. */
bool eeprom_write(uint8_t addr, const uint8_t *buf, uint16_t len);

#endif /* DRIVERS_EEPROM_24AA02E48_H */
