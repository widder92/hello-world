/* Zeit: Laufzeit seit dem Start und Datum/Uhrzeit */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t year;
    uint8_t month, day;
    uint8_t hour, minute, second;
} datetime_t;

void time_init(void);

/* Millisekunden bzw. Mikrosekunden seit dem Start des Kernels. */
uint64_t time_ms(void);
uint64_t time_us(void);

/* Aktives Warten - nur für sehr kurze Pausen bei der Hardware-Einrichtung. */
void time_delay_ms(uint32_t ms);
void time_delay_us(uint32_t us);

/* Rechnet TSC-Einheiten (für die CPU-Zeit der Tasks) in Millisekunden um. */
uint64_t time_tsc_to_ms(uint64_t tsc);

void time_now(datetime_t *out);

/* Millisekunden seit dem 1.1.1970, gerechnet aus der Uhr des Rechners (Ortszeit) */
uint64_t time_epoch_ms(void);

/*
 * Wie die Uhr des Rechners zu verstehen ist: in Ortszeit (so stellt Windows
 * sie) oder utc, in Weltzeit (so halten es Linux und Macs) - dann rechnet
 * HelloOS die deutsche Zeit aus, samt Sommerzeit. shift_minutes kommt dazu.
 * Die Uhr des Rechners selbst bleibt, wie sie ist.
 */
void time_set_clock(bool utc, int shift_minutes);
/* Gilt zu diesem Zeitpunkt (Sekunden seit 1970, Weltzeit) die mitteleuropäische Sommerzeit? */
bool time_is_summer(uint64_t utc_seconds);
/* Sekunden seit 1970 als Datum und Uhrzeit */
void time_split(uint64_t seconds, datetime_t *out);
