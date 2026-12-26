/**
 * @file    hdr_io.c
 * @brief   J3 / J4 terminal-block GPIO driver (J3 GPIO A, J4 GPIO B).
 *
 * Port register blocks on PIC32MZ EF are 0x100 apart and identical in layout
 * (DS60001320H section 12, Tables 12-3..12-16):
 *   +0x00 ANSEL, +0x10 TRIS, +0x20 PORT, +0x30 LAT, +0x40 ODC, +0x50 CNPU, +0x60 CNPD,
 * each followed by CLR (+4), SET (+8), INV (+C). Ports D and F have no ANSEL
 * register on 64-pin parts, so ANSEL is only touched for ports B and G.
 */
#include <xc.h>
#include <stddef.h>
#include <ctype.h>
#include "bsp/hdr_io.h"

typedef struct {
    volatile uint32_t ansel, anselclr, anselset, anselinv;
    volatile uint32_t tris,  trisclr,  trisset,  trisinv;
    volatile uint32_t port,  portclr,  portset,  portinv;
    volatile uint32_t lat,   latclr,   latset,   latinv;
    volatile uint32_t odc,   odcclr,   odcset,   odcinv;
    volatile uint32_t cnpu,  cnpuclr,  cnpuset,  cnpuinv;
    volatile uint32_t cnpd,  cnpdclr,  cnpdset,  cnpdinv;
} port_regs_t;

#define AN_NONE 0xFFu

static const hdr_pin_info_t k_pins[HDR_IO_COUNT] = {
    /* J3 GPIO A */
    { "RB0",  "J3.3",  "AN0",  0u,  'B', 0u  },
    { "RB1",  "J3.4",  "AN1",  1u,  'B', 1u  },
    { "RB2",  "J3.5",  "AN2",  2u,  'B', 2u  },
    { "RB3",  "J3.6",  "AN3",  3u,  'B', 3u  },
    { "RB4",  "J3.7",  "AN4",  4u,  'B', 4u  },
    { "RB5",  "J3.8",  "AN45", 45u, 'B', 5u  },
    { "RB8",  "J3.9",  "AN48", 48u, 'B', 8u  },
    { "RB9",  "J3.10", "AN49", 49u, 'B', 9u  },
    { "RB10", "J3.11", "AN5",  5u,  'B', 10u },
    { "RB11", "J3.12", "AN6",  6u,  'B', 11u },
    { "RB12", "J3.13", "AN7",  7u,  'B', 12u },
    /* J4 GPIO B (RG6..RG9 have analog functions AN14..AN11 but are used digital) */
    { "RG6",  "J4.3",  NULL, AN_NONE, 'G', 6u  },
    { "RG7",  "J4.4",  NULL, AN_NONE, 'G', 7u  },
    { "RG8",  "J4.5",  NULL, AN_NONE, 'G', 8u  },
    { "RG9",  "J4.6",  NULL, AN_NONE, 'G', 9u  },
    { "RD9",  "J4.7",  NULL, AN_NONE, 'D', 9u  },
    { "RD10", "J4.8",  NULL, AN_NONE, 'D', 10u },
    { "RD2",  "J4.9",  NULL, AN_NONE, 'D', 2u  },
    { "RD3",  "J4.10", NULL, AN_NONE, 'D', 3u  },
    { "RF3",  "J4.16", NULL, AN_NONE, 'F', 3u  },
};

typedef struct {
    hdr_mode_t mode;
    hdr_pull_t pull;
    bool       od;
} pin_state_t;

static pin_state_t s_state[HDR_IO_COUNT];

/* Port register block base addresses (DS60001320H Tables 12-3..12-16; same
 * values as &ANSELB, &TRISD - 0x10, &TRISF - 0x10 and &ANSELG in the device
 * header). Ports D and F have no ANSEL register on 64-pin devices. */
#define PORTB_BASE  0xBF860100u
#define PORTD_BASE  0xBF860300u
#define PORTF_BASE  0xBF860500u
#define PORTG_BASE  0xBF860600u

static port_regs_t *regs_of(uint8_t port)
{
    switch (port) {
    case 'B': return (port_regs_t *)PORTB_BASE;
    case 'D': return (port_regs_t *)PORTD_BASE;
    case 'F': return (port_regs_t *)PORTF_BASE;
    default:  return (port_regs_t *)PORTG_BASE;
    }
}

static bool has_ansel(uint8_t port)
{
    return (port == 'B') || (port == 'G');
}

static bool str_ieq(const char *a, const char *b)
{
    while ((*a != '\0') && (*b != '\0')) {
        if (toupper((unsigned char)*a) != toupper((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return (*a == '\0') && (*b == '\0');
}

void hdr_io_init(void)
{
    unsigned i;
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        hdr_mode_t m = (k_pins[i].an != AN_NONE) ? HDR_MODE_ANALOG : HDR_MODE_IN;
        (void)hdr_io_config(i, m, HDR_PULL_NONE, false, 0u);
    }
}

int hdr_io_find(const char *name)
{
    unsigned i;
    if (name == NULL) {
        return -1;
    }
    for (i = 0u; i < HDR_IO_COUNT; i++) {
        if (str_ieq(name, k_pins[i].name) || str_ieq(name, k_pins[i].hdr) ||
            ((k_pins[i].an_name != NULL) && str_ieq(name, k_pins[i].an_name))) {
            return (int)i;
        }
    }
    return -1;
}

const hdr_pin_info_t *hdr_io_info(unsigned idx)
{
    return (idx < HDR_IO_COUNT) ? &k_pins[idx] : NULL;
}

hdr_mode_t hdr_io_mode(unsigned idx) { return s_state[idx].mode; }
hdr_pull_t hdr_io_pull(unsigned idx) { return s_state[idx].pull; }
bool       hdr_io_od(unsigned idx)   { return s_state[idx].od; }

bool hdr_io_config(unsigned idx, hdr_mode_t mode, hdr_pull_t pull, bool od, uint8_t out_value)
{
    const hdr_pin_info_t *p;
    port_regs_t *r;
    uint32_t m;

    if (idx >= HDR_IO_COUNT) {
        return false;
    }
    p = &k_pins[idx];
    if ((mode == HDR_MODE_ANALOG) && (p->an == AN_NONE)) {
        return false;
    }
    if (od && (mode != HDR_MODE_OUT)) {
        return false;
    }
    r = regs_of(p->port);
    m = 1u << p->bit;

    /* Go through a safe input state first so no glitch drives the pin. */
    r->trisset = m;

    /* Pulls (analog mode: no pulls, they would load the measured signal). */
    r->cnpuclr = m;
    r->cnpdclr = m;
    if (mode != HDR_MODE_ANALOG) {
        if (pull == HDR_PULL_UP) {
            r->cnpuset = m;
        } else if (pull == HDR_PULL_DOWN) {
            r->cnpdset = m;
        }
    } else {
        pull = HDR_PULL_NONE;
    }

    if (od) {
        r->odcset = m;
    } else {
        r->odcclr = m;
    }

    if (has_ansel(p->port)) {
        if (mode == HDR_MODE_ANALOG) {
            r->anselset = m;
        } else {
            r->anselclr = m;
        }
    }

    if (mode == HDR_MODE_OUT) {
        if (out_value != 0u) {
            r->latset = m;
        } else {
            r->latclr = m;
        }
        r->trisclr = m;
    }

    s_state[idx].mode = mode;
    s_state[idx].pull = pull;
    s_state[idx].od   = od;
    return true;
}

bool hdr_io_write(unsigned idx, uint8_t value)
{
    port_regs_t *r;
    uint32_t m;

    if ((idx >= HDR_IO_COUNT) || (s_state[idx].mode != HDR_MODE_OUT)) {
        return false;
    }
    r = regs_of(k_pins[idx].port);
    m = 1u << k_pins[idx].bit;
    if (value != 0u) {
        r->latset = m;
    } else {
        r->latclr = m;
    }
    return true;
}

uint8_t hdr_io_read(unsigned idx)
{
    port_regs_t *r;
    if (idx >= HDR_IO_COUNT) {
        return 0u;
    }
    r = regs_of(k_pins[idx].port);
    return ((r->port & (1u << k_pins[idx].bit)) != 0u) ? 1u : 0u;
}

const char *hdr_mode_name(hdr_mode_t m)
{
    switch (m) {
    case HDR_MODE_OUT:    return "out";
    case HDR_MODE_ANALOG: return "analog";
    default:              return "in";
    }
}

const char *hdr_pull_name(hdr_pull_t p)
{
    switch (p) {
    case HDR_PULL_UP:   return "up";
    case HDR_PULL_DOWN: return "down";
    default:            return "none";
    }
}
