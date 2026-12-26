/**
 * @file    adc.h
 * @brief   12-bit ADCHS driver: J3 AN inputs, die temperature, AVDD check.
 */
#ifndef BSP_ADC_H
#define BSP_ADC_H

#include <stdint.h>
#include <stdbool.h>

#define ADC_IN_IVREF    43u     /* internal 1.2 V band-gap (D305: 1.194..1.206 V) */
#define ADC_IN_IVTEMP   44u     /* internal temperature sensor                  */
#define ADC_FULL_SCALE  4095u
#define ADC_IVREF_MV    1200u
#define ADC_VREF_NOM_MV 3300u

/** Power-up sequence of DS60001320H section 28.1. Returns true when the band
 *  gap / reference is ready and every SAR core has warmed up. */
bool adc_init(void);
bool adc_ready(void);

/** Convert one analog input. `an` = 0..7, 43, 44, 45, 48 or 49.
 *  `samples` conversions (1..64) are averaged. Returns false on time-out or an
 *  unsupported input. */
bool adc_read(uint8_t an, uint8_t samples, uint16_t *raw);

/** AVDD in mV estimated from the internal band-gap, 0 if not available. */
uint32_t adc_avdd_mv(void);

/** Reference used for mV conversions: measured AVDD if within 3.0..3.6 V,
 *  else the nominal 3300 mV. */
uint32_t adc_vref_mv(void);

/** Die temperature in tenths of a degree C (Table 37-41: 0.5 V at -40 C,
 *  +5 mV/C, about +-5 C). Returns false if the ADC is not available. */
bool adc_die_temp_dc(int32_t *temp_dc);

/** Raw value to millivolts with the given reference. */
static inline uint32_t adc_raw_to_mv(uint16_t raw, uint32_t vref_mv)
{
    return ((uint32_t)raw * vref_mv + (ADC_FULL_SCALE / 2u)) / ADC_FULL_SCALE;
}

#endif /* BSP_ADC_H */
