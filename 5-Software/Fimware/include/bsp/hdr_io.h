/**
 * @file    hdr_io.h
 * @brief   GPIO pins on the J3/J4 push-in terminal blocks: mode (in/out/analog),
 *          pulls, open-drain, value.
 */
#ifndef BSP_HDR_IO_H
#define BSP_HDR_IO_H

#include <stdint.h>
#include <stdbool.h>

#define HDR_IO_COUNT    20u

typedef enum { HDR_MODE_IN = 0, HDR_MODE_OUT, HDR_MODE_ANALOG } hdr_mode_t;
typedef enum { HDR_PULL_NONE = 0, HDR_PULL_UP, HDR_PULL_DOWN } hdr_pull_t;

typedef struct {
    const char *name;       /* "RB0"             */
    const char *hdr;        /* terminal-block pole "J3.3" (JSON key "hdr") */
    const char *an_name;    /* "AN0" or NULL     */
    uint8_t     an;         /* ADC input number (0xFF = none) */
    uint8_t     port;       /* 'B', 'D', 'F', 'G' */
    uint8_t     bit;
} hdr_pin_info_t;

/** Power-up state: J3 AN pins in analog mode, all other J3/J4 I/O pins digital
 *  inputs, no pulls, no open-drain (everything high impedance). */
void hdr_io_init(void);

/** Look up a pin by port name ("RB0"), terminal-block pole ("J3.3") or AN name ("AN0").
 *  Case-insensitive. Returns index 0..19 or -1. */
int  hdr_io_find(const char *name);

const hdr_pin_info_t *hdr_io_info(unsigned idx);

hdr_mode_t hdr_io_mode(unsigned idx);
hdr_pull_t hdr_io_pull(unsigned idx);
bool       hdr_io_od(unsigned idx);

/** Configure a pin. Returns false if the mode is not possible for this pin
 *  (analog on a pin without ADC input, open-drain on a non-output). */
bool hdr_io_config(unsigned idx, hdr_mode_t mode, hdr_pull_t pull, bool od, uint8_t out_value);

/** Drive an output pin (pin must be HDR_MODE_OUT). */
bool hdr_io_write(unsigned idx, uint8_t value);

/** Read the pin level from PORTx (meaningful in in/out mode). */
uint8_t hdr_io_read(unsigned idx);

const char *hdr_mode_name(hdr_mode_t m);
const char *hdr_pull_name(hdr_pull_t p);

#endif /* BSP_HDR_IO_H */
