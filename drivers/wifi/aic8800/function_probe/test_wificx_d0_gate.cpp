#include "aic_wificx_d0_gate.h"
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main()
{
    using OWNER = AIC_WIFICX_D0_GATE::OWNER;
    AIC_WIFICX_D0_GATE gate{};
    CHECK(!gate.AcceptsControl() && !gate.CommitData() && !gate.Close());

    // Stop and commit both use the production spin lock. Enumerate their two
    // possible orders and verify the effects each lock holder is permitted.
    for (unsigned stopFirst = 0; stopFirst != 2; ++stopFirst) {
        gate.Owner = OWNER::Control;
        CHECK(gate.AcceptsControl());
        bool release = false, signal = false;
        if (stopFirst) {
            signal = gate.Close();
            release = gate.CommitData();
        } else {
            release = gate.CommitData();
            CHECK(!gate.AcceptsControl() && !gate.CommitData());
            signal = gate.Close();
        }
        CHECK(release == !stopFirst && signal == release);
        CHECK(!gate.AcceptsControl() && !gate.CommitData() && !gate.Close());
    }

    // Failure after preparing the parked worker does not commit the data
    // transition. The outer join path (not this gate) wakes and joins it.
    gate.Owner = OWNER::Control;
    CHECK(!gate.Close());
    CHECK(!gate.CommitData());
    std::puts("WiFiCx D0 ownership gate mock passed (both commit/stop orders and repeated close).");
    return 0;
}
