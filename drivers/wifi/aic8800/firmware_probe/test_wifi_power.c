#include "a733_wifi_power.h"
#include <assert.h>
#include <stddef.h>
#include <stdio.h>

struct Mock {
    unsigned int clocks, samples, starts, stops, delays;
    unsigned int sent;
    int low[2];
    int stuckClock, stuckData, nack;
};

static void SetLow(void *context, unsigned int pin, int low)
{
    struct Mock *mock = context;
    if (pin == 1 && !mock->low[0] && mock->low[1] != low) {
        if (low) ++mock->starts;
        else ++mock->stops;
    }
    if (pin == 0 && mock->low[0] && !low) ++mock->clocks;
    mock->low[pin] = low;
}

static int ReadPin(void *context, unsigned int pin)
{
    struct Mock *mock = context;
    unsigned int bit;
    if (pin == 0) return !mock->stuckClock && !mock->low[0];
    if (mock->stuckData) return 0;
    if (mock->clocks == 0 || mock->clocks == 19 || mock->clocks == 38) return !mock->low[1];
    bit = ++mock->samples;
    if (bit <= 27) {
        if (bit % 9 == 0) return mock->nack == (int)(bit / 9);
        mock->sent = (mock->sent << 1) | (unsigned int)!mock->low[1];
    } else if (bit <= 35) {
        assert(!mock->low[1]);
        return (0xBEU >> (35 - bit)) & 1U;
    }
    return !mock->low[1];
}

static void Wait(void *context, uint32_t us)
{
    struct Mock *mock = context;
    assert(us == 10);
    ++mock->delays;
}

int main(void)
{
    struct Mock mock = {0};
    const struct WifiPowerBus bus = { &mock, SetLow, ReadPin, Wait };
    uint8_t value = 0;
    assert(WifiPmicRead(&bus, WIFI_PMIC_ENABLE, &value));
    assert(value == 0xBE && mock.sent == 0x6C216D && mock.samples == 36);
    assert(mock.starts == 2 && mock.stops == 1 && !mock.low[0] && !mock.low[1]);

    for (int nack = 1; nack <= 3; ++nack) {
        mock = (struct Mock){ .nack = nack };
        value = 0xA5;
        assert(!WifiPmicRead(&bus, WIFI_PMIC_ENABLE, &value));
        assert(value == 0xA5 && mock.stops == 1 && !mock.low[0] && !mock.low[1]);
    }
    mock = (struct Mock){ .stuckClock = 1 };
    assert(!WifiPmicRead(&bus, WIFI_PMIC_BLDO5, &value));
    assert(mock.delays == 21 && mock.starts == 0 && !mock.low[0] && !mock.low[1]);
    mock = (struct Mock){ .stuckData = 1 };
    assert(!WifiPmicRead(&bus, WIFI_PMIC_CLDO1, &value));
    assert(mock.starts == 0 && !mock.low[0] && !mock.low[1]);
    mock = (struct Mock){0};
    assert(!WifiPmicRead(&bus, 0x15, &value) && mock.delays == 0);
    puts("AXP8191 read mock: register selection, repeated START, data, NACK, STOP and stuck-bus handling passed");
    return 0;
}
