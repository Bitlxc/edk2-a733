#pragma once

#include <ntddk.h>

// D0 callbacks are serialized by the device. These functions own the order
// of operations. Open rolls back its own partial failures; close is called
// only after successful open and when no worker can borrow the interface.
template<class Run, class Prepare, class Open, class Acquire, class Boot, class Start, class Leave, class Close, class Release>
NTSTATUS AicWifiCxEnterD0Sequence(Run *&Managed, Run *Session, Prepare prepare, Open open, Acquire acquire,
                                 Boot boot, Start start, Leave leave, Close close, Release release)
{
    if (Managed || !Session) return STATUS_INVALID_DEVICE_STATE;
    const auto prepared = prepare();
    if (prepared != STATUS_SUCCESS)
        return NT_SUCCESS(prepared) ? STATUS_DEVICE_PROTOCOL_ERROR : prepared;
    const auto opened = open();
    if (opened != STATUS_SUCCESS) {
        release();
        return NT_SUCCESS(opened) ? STATUS_DEVICE_PROTOCOL_ERROR : opened;
    }

    auto status = acquire();
    if (status == STATUS_SUCCESS) status = boot();
    if (status == STATUS_SUCCESS) status = start();
    if (status == STATUS_SUCCESS) {
        Managed = Session;
        return STATUS_SUCCESS;
    }
    leave();
    const auto closed = close();
    if (closed != STATUS_SUCCESS) return NT_SUCCESS(closed) ? STATUS_DEVICE_PROTOCOL_ERROR : closed;
    release();
    return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;
}

template<class Run, class Drain, class Leave, class Close, class Release>
NTSTATUS AicWifiCxExitD0Sequence(Run *&Managed, Run *Session, Drain drain, Leave leave, Close close, Release release)
{
    if (!Session || Managed != Session) return STATUS_INVALID_DEVICE_STATE;
    const auto status = drain();
    if (status != STATUS_SUCCESS) return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;
    if (!leave()) return STATUS_INVALID_DEVICE_STATE;
    const auto closed = close();
    if (closed != STATUS_SUCCESS) return NT_SUCCESS(closed) ? STATUS_DEVICE_PROTOCOL_ERROR : closed;
    release();
    Managed = nullptr;
    return STATUS_SUCCESS;
}
