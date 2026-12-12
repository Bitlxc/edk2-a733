#pragma once

// All transitions and queries are serialized by the device spin lock.
// Data is entered only after the parked worker exists and both WiFiCx
// notifications have been submitted. No transition gives SDIO back to control.
struct AIC_WIFICX_D0_GATE {
    enum class OWNER { Closed, Control, Data } Owner;

    bool AcceptsControl() const { return Owner == OWNER::Control; }

    bool CommitData()
    {
        if (!AcceptsControl()) return false;
        Owner = OWNER::Data;
        return true;
    }

    bool Close()
    {
        const bool signalData = Owner == OWNER::Data;
        Owner = OWNER::Closed;
        return signalData;
    }
};
