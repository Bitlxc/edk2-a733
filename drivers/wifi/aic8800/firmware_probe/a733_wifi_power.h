#ifndef A733_WIFI_POWER_H
#define A733_WIFI_POWER_H

#include <stdint.h>

#define WIFI_PMIC_ENABLE 0x21U
#define WIFI_PMIC_BLDO5  0x2EU
#define WIFI_PMIC_CLDO1  0x2FU
#define WIFI_PMIC_1V8    0x0DU
#define WIFI_PMIC_BLDO5_ON (1U << 2)
#define WIFI_PMIC_CLDO1_ON (1U << 3)

/* PL0 (SCL) and PL1 (SDA) are open drain. Low=0 releases the line. */
struct WifiPowerBus {
    void *Context;
    void (*SetLow)(void *, unsigned int pin, int low);
    int (*ReadPin)(void *, unsigned int pin);
    void (*WaitUs)(void *, uint32_t);
};

/* A failed transaction produces no valid value. It always releases both pins. */
int WifiPmicRead(const struct WifiPowerBus *bus, uint8_t reg, uint8_t *value);

#endif
