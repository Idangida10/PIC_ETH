/**
 * @file    config_store.h
 * @brief   Persistent board settings in the 24AA02E48 user EEPROM (0x00..0x7F).
 *
 * Layout (version 1, big-endian, 56 bytes from address 0x00):
 *   0x00 'P' 'E'          magic
 *   0x02 version (1)
 *   0x03 length of the record (0x34)
 *   0x04 ip_mode (0 = DHCP, 1 = static)
 *   0x05..0x07 reserved (0)
 *   0x08 static IP, 0x0C mask, 0x10 gateway (4 bytes each)
 *   0x14 host name, 32 bytes, NUL terminated (max 31 chars)
 *   0x34 CRC-16/CCITT-FALSE over 0x00..0x33
 *   0x36..0x37 padding (0xFF)
 */
#ifndef APP_CONFIG_STORE_H
#define APP_CONFIG_STORE_H

#include <stdint.h>
#include <stdbool.h>

#define CFG_NAME_MAX    31u

typedef struct {
    bool     valid;                 /* loaded from EEPROM (false = defaults)    */
    bool     use_static;
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    char     name[CFG_NAME_MAX + 1u];
} board_cfg_t;

/** Defaults: DHCP, static fields 0.0.0.0, name "pic-eth-xxxxxx" (MAC). */
void config_defaults(board_cfg_t *c, const uint8_t mac[6]);

/** Load from EEPROM; on a blank/corrupt record the defaults are returned and
 *  c->valid is false. Returns false only if the EEPROM did not answer. */
bool config_load(board_cfg_t *c, const uint8_t mac[6]);

bool config_save(board_cfg_t *c);

/** Invalidate the stored record (factory defaults at the next load). */
bool config_erase(void);

/** 1..31 chars of [A-Za-z0-9-], no leading/trailing '-'. */
bool config_name_valid(const char *name);

#endif /* APP_CONFIG_STORE_H */
