#include "a733_wifi_power.h"

#define SCL 0U
#define SDA 1U
#define AXP8191_WRITE 0x6CU
#define AXP8191_READ  0x6DU
#define HALF_US 10U
#define STRETCH_POLLS 20U

static void Delay(const struct WifiPowerBus *bus)
{
    bus->WaitUs(bus->Context, HALF_US);
}

static void Pin(const struct WifiPowerBus *bus, unsigned int pin, int low)
{
    bus->SetLow(bus->Context, pin, low);
}

static int RaiseClock(const struct WifiPowerBus *bus)
{
    unsigned int i;
    Pin(bus, SCL, 0);
    for (i = 0; i < STRETCH_POLLS; ++i) {
        Delay(bus);
        if (bus->ReadPin(bus->Context, SCL)) return 1;
    }
    return 0;
}

static int Start(const struct WifiPowerBus *bus)
{
    Pin(bus, SDA, 0);
    Delay(bus);
    if (!RaiseClock(bus) || !bus->ReadPin(bus->Context, SDA)) return 0;
    Pin(bus, SDA, 1);
    Delay(bus);
    Pin(bus, SCL, 1);
    return 1;
}

static int Stop(const struct WifiPowerBus *bus)
{
    int clockHigh;
    Pin(bus, SCL, 1);
    Pin(bus, SDA, 1);
    Delay(bus);
    clockHigh = RaiseClock(bus);
    Pin(bus, SDA, 0);
    Delay(bus);
    return clockHigh && bus->ReadPin(bus->Context, SDA);
}

/* One data or ACK bit. The caller sets SDA before raising SCL. */
static int Bit(const struct WifiPowerBus *bus, int driveLow, int *sample)
{
    Pin(bus, SDA, driveLow);
    Delay(bus);
    if (!RaiseClock(bus)) return 0;
    *sample = bus->ReadPin(bus->Context, SDA);
    Pin(bus, SCL, 1);
    return 1;
}

static int Send(const struct WifiPowerBus *bus, uint8_t value)
{
    unsigned int mask;
    int sample;
    for (mask = 0x80U; mask != 0; mask >>= 1) {
        if (!Bit(bus, (value & mask) == 0, &sample)) return 0;
        if ((value & mask) != 0 && !sample) return 0;
    }
    return Bit(bus, 0, &sample) && !sample;
}

int WifiPmicRead(const struct WifiPowerBus *bus, uint8_t reg, uint8_t *value)
{
    unsigned int i;
    int ok, sample;
    uint8_t result = 0;

    if (reg != WIFI_PMIC_ENABLE && reg != WIFI_PMIC_BLDO5 && reg != WIFI_PMIC_CLDO1) return 0;
    if (!Start(bus)) return 0; /* Busy bus. Both pins were released by Start. */
    ok = Send(bus, AXP8191_WRITE) && Send(bus, reg) && Start(bus) && Send(bus, AXP8191_READ);
    for (i = 0; ok && i < 8; ++i) {
        ok = Bit(bus, 0, &sample);
        if (ok) result = (uint8_t)((result << 1) | (unsigned int)sample);
    }
    if (ok) ok = Bit(bus, 0, &sample) && sample; /* End the single-byte read with NACK. */
    if (!Stop(bus) || !ok) return 0;
    *value = result;
    return 1;
}
