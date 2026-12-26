/**
 * @file    adc.c
 * @brief   ADCHS (12-bit high-speed SAR ADC) driver.
 *
 * DS60001320H section 28:
 *  - 28.1 activation sequence: copy DEVADCx calibration words to ADCxCFG, write
 *    the configuration with ON = 0, set ON, wait BGVRRDY, set ANENx, wait WKRDYx,
 *    set DIGENx. AICPMPEN must be 0 because VDD = 3.3 V (>= 2.5 V).
 *  - Figure 28-2: dedicated ADC0..ADC4 convert AN0..AN4, or their alternates
 *    AN45..AN49 selected by ADCTRGMODE.SHxALT; ADC7 (shared) converts class 2
 *    (AN5..AN11) and class 3 inputs including IVREF (AN43) and IVTEMP (AN44).
 *    There is no ADCDATA45..49: an alternate input's result appears in the
 *    data register of its dedicated ADC (ADCDATA0/3/4).
 *  - Register 28-10 note 2: class 1/2 inputs that are converted by the scan must
 *    select STRIG as trigger source (ADCTRGx = 0b00011).
 *
 * Conversion method: a single-input "scan" started by the global software
 * trigger (ADCCON1.STRGSRC = GSWTRG). The same path works for class 1, 2 and 3
 * inputs. Clocks: TCLK = SYSCLK 200 MHz, TQ = TCLK/2 = 100 MHz,
 * TAD = 4 * TQ = 40 ns (25 MHz, AD50 min 20 ns), sample time 100 TAD = 4 us,
 * so J3 sources up to a few tens of kOhm settle (AD60).
 */
#include <xc.h>
#include <stddef.h>
#include "bsp/adc.h"
#include "bsp/systick.h"

#define ADC_SAMC        98u     /* 98 + 2 = 100 TAD sample time */
#define ADC_DIV         2u      /* TAD = 2 * 2 * TQ             */
#define ADC_CONCLKDIV   1u      /* TQ = 2 * TCLK                */
#define ADC_SELRES_12   3u
#define TRG_STRIG       3u
#define STRG_GSWTRG     1u

#define CORE_TICKS_PER_MS   100000u

static bool s_ready;

/* ADCDATA0..ADCDATA44 are consecutive words from 0xBF84B200 (= &ADCDATA0) */
#define ADCDATA_BASE    0xBF84B200u
static volatile uint32_t *const s_data = (volatile uint32_t *)ADCDATA_BASE;

static bool wait_mask(volatile uint32_t *reg, uint32_t mask, uint32_t timeout_ms)
{
    uint32_t start = core_count();
    while ((*reg & mask) != mask) {
        if ((uint32_t)(core_count() - start) > (timeout_ms * CORE_TICKS_PER_MS)) {
            return false;
        }
    }
    return true;
}

bool adc_init(void)
{
    const uint32_t anen  = _ADCANCON_ANEN0_MASK | _ADCANCON_ANEN1_MASK | _ADCANCON_ANEN2_MASK |
                           _ADCANCON_ANEN3_MASK | _ADCANCON_ANEN4_MASK | _ADCANCON_ANEN7_MASK;
    const uint32_t wkrdy = _ADCANCON_WKRDY0_MASK | _ADCANCON_WKRDY1_MASK | _ADCANCON_WKRDY2_MASK |
                           _ADCANCON_WKRDY3_MASK | _ADCANCON_WKRDY4_MASK | _ADCANCON_WKRDY7_MASK;
    const uint32_t digen = _ADCCON3_DIGEN0_MASK | _ADCCON3_DIGEN1_MASK | _ADCCON3_DIGEN2_MASK |
                           _ADCCON3_DIGEN3_MASK | _ADCCON3_DIGEN4_MASK | _ADCCON3_DIGEN7_MASK;
    const uint32_t timing = (ADC_SELRES_12 << _ADC0TIME_SELRES_POSITION) |
                            (ADC_DIV << _ADC0TIME_ADCDIV_POSITION) |
                            (ADC_SAMC << _ADC0TIME_SAMC_POSITION);

    s_ready = false;

    ADCCON1 = 0u;                       /* module off while configuring */
    ADCCON2 = 0u;
    ADCCON3 = 0u;
    ADCANCON = 0u;

    /* Step 1: factory calibration */
    ADC0CFG = DEVADC0;
    ADC1CFG = DEVADC1;
    ADC2CFG = DEVADC2;
    ADC3CFG = DEVADC3;
    ADC4CFG = DEVADC4;
    ADC7CFG = DEVADC7;

    /* Step 2: configuration (ON = 0). AICPMPEN = 0, integer format, 12-bit ADC7,
     * scan trigger = global software trigger. */
    ADCCON1 = (ADC_SELRES_12 << _ADCCON1_SELRES_POSITION) |
              (STRG_GSWTRG << _ADCCON1_STRGSRC_POSITION);
    ADCCON2 = (ADC_DIV << _ADCCON2_ADCDIV_POSITION) |
              (ADC_SAMC << _ADCCON2_SAMC_POSITION);
    ADCANCON = (0xAu << _ADCANCON_WKUPCLKCNT_POSITION);
    ADCCON3 = (1u << _ADCCON3_ADCSEL_POSITION) |               /* TCLK = SYSCLK   */
              (ADC_CONCLKDIV << _ADCCON3_CONCLKDIV_POSITION) |  /* TQ = TCLK / 2   */
              (0u << _ADCCON3_VREFSEL_POSITION);                /* AVDD / AVSS     */
    ADC0TIME = timing;
    ADC1TIME = timing;
    ADC2TIME = timing;
    ADC3TIME = timing;
    ADC4TIME = timing;
    ADCTRGMODE = 0u;                    /* AN0..AN4 selected, no presync */
    ADCIMCON1 = 0u;                     /* single-ended, unsigned        */
    ADCIMCON2 = 0u;
    ADCIMCON3 = 0u;
    ADCGIRQEN1 = 0u;
    ADCGIRQEN2 = 0u;
    ADCEIEN1 = 0u;
    ADCEIEN2 = 0u;
    ADCCSS1 = 0u;
    ADCCSS2 = 0u;
    ADCTRGSNS = 0u;
    ADCTRG1 = (TRG_STRIG << 0) | (TRG_STRIG << 8) | (TRG_STRIG << 16) | (TRG_STRIG << 24); /* AN0..AN3 */
    ADCTRG2 = (TRG_STRIG << 0) | (TRG_STRIG << 8) | (TRG_STRIG << 16) | (TRG_STRIG << 24); /* AN4..AN7 */
    ADCTRG3 = 0u;                       /* AN8..AN11 not used */

    /* Step 3/4: enable, wait for the band gap and reference */
    ADCCON1 |= _ADCCON1_ON_MASK;            /* ADC SFRs have no SET/CLR registers */
    if (!wait_mask(&ADCCON2, _ADCCON2_BGVRRDY_MASK, 20u)) {
        return false;
    }
    if ((ADCCON2 & _ADCCON2_REFFLT_MASK) != 0u) {
        return false;
    }

    /* Step 5/6: analog circuits on, wait for warm-up */
    ADCANCON |= anen;
    if (!wait_mask(&ADCANCON, wkrdy, 20u)) {
        return false;
    }

    /* Step 7: digital enable */
    ADCCON3 |= digen;
    s_ready = true;
    return true;
}

bool adc_ready(void)
{
    return s_ready;
}

/* Change ADCTRGMODE (alternate input select) with triggers suspended. */
static bool set_trgmode(uint32_t value)
{
    bool ok = true;
    if (ADCTRGMODE == value) {
        return true;
    }
    ADCCON3 |= _ADCCON3_TRGSUSP_MASK;
    ok = wait_mask(&ADCCON3, _ADCCON3_UPDRDY_MASK, 2u);
    ADCTRGMODE = value;
    ADCCON3 &= ~_ADCCON3_TRGSUSP_MASK;
    return ok;
}

/* One conversion of data input `in` (0..44) through a single-input scan. */
static bool convert_once(uint8_t in, uint16_t *raw)
{
    volatile uint32_t *dstat;
    uint32_t bit;

    if (in < 32u) {
        ADCCSS2 = 0u;
        ADCCSS1 = 1u << in;
        dstat = &ADCDSTAT1;
        bit = 1u << in;
    } else {
        ADCCSS1 = 0u;
        ADCCSS2 = 1u << (in - 32u);
        dstat = &ADCDSTAT2;
        bit = 1u << (in - 32u);
    }
    (void)s_data[in];                   /* reading the result clears a stale ARDY */

    ADCCON3 |= _ADCCON3_GSWTRG_MASK;        /* self-clearing */
    if (!wait_mask(dstat, bit, 2u)) {
        return false;
    }
    *raw = (uint16_t)(s_data[in] & 0x0FFFu);
    return true;
}

bool adc_read(uint8_t an, uint8_t samples, uint16_t *raw)
{
    uint8_t in;
    uint32_t trgmode = 0u;
    uint32_t sum = 0u;
    uint8_t i;

    if (!s_ready || (raw == NULL)) {
        return false;
    }
    if ((samples == 0u) || (samples > 64u)) {
        samples = 1u;
    }

    switch (an) {
    case 0u: case 1u: case 2u: case 3u: case 4u:
    case 5u: case 6u: case 7u:
    case ADC_IN_IVREF: case ADC_IN_IVTEMP:
        in = an;
        break;
    case 45u:                           /* ADC0 alternate */
        in = 0u;
        trgmode = (1u << _ADCTRGMODE_SH0ALT_POSITION);
        break;
    case 48u:                           /* ADC3 alternate */
        in = 3u;
        trgmode = (1u << _ADCTRGMODE_SH3ALT_POSITION);
        break;
    case 49u:                           /* ADC4 alternate */
        in = 4u;
        trgmode = (1u << _ADCTRGMODE_SH4ALT_POSITION);
        break;
    default:
        return false;
    }

    if (!set_trgmode(trgmode)) {
        return false;
    }
    for (i = 0u; i < samples; i++) {
        uint16_t v;
        if (!convert_once(in, &v)) {
            (void)set_trgmode(0u);
            return false;
        }
        sum += v;
    }
    (void)set_trgmode(0u);
    ADCCSS1 = 0u;
    ADCCSS2 = 0u;

    *raw = (uint16_t)((sum + (samples / 2u)) / samples);
    return true;
}

uint32_t adc_avdd_mv(void)
{
    uint16_t raw;
    if (!adc_read(ADC_IN_IVREF, 8u, &raw) || (raw == 0u)) {
        return 0u;
    }
    /* raw = IVREF / AVDD * 4095  ->  AVDD = IVREF * 4095 / raw */
    return ((uint32_t)ADC_IVREF_MV * ADC_FULL_SCALE + (raw / 2u)) / raw;
}

uint32_t adc_vref_mv(void)
{
    uint32_t v = adc_avdd_mv();
    return ((v >= 3000u) && (v <= 3600u)) ? v : ADC_VREF_NOM_MV;
}

bool adc_die_temp_dc(int32_t *temp_dc)
{
    uint16_t raw;
    int32_t mv_x10;
    if ((temp_dc == NULL) || !adc_read(ADC_IN_IVTEMP, 16u, &raw)) {
        return false;
    }
    /* V(mV) = raw * Vref / 4095;  T(C) = (V - 700 mV) / 5 mV/C  (0.5 V @ -40 C) */
    mv_x10 = (int32_t)(((uint32_t)raw * adc_vref_mv() * 10u + (ADC_FULL_SCALE / 2u)) / ADC_FULL_SCALE);
    *temp_dc = (mv_x10 - 7000) / 5;      /* tenths of a degree */
    return true;
}
