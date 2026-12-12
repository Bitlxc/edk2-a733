#include "aic_wificx_d0_sequence.h"
#include <cstdio>
#include <cstring>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

enum class Owner { None, Rom, Runtime };

struct Fixture {
    int Session{}, Other{};
    int *Managed{};
    Owner Current{};
    bool Buffers{}, BusOpen{};
    char Calls[16]{};
    unsigned Count{};
    NTSTATUS PrepareStatus{STATUS_SUCCESS};
    NTSTATUS OpenStatus{STATUS_SUCCESS}, CloseStatus{STATUS_SUCCESS};
    NTSTATUS AcquireStatus{STATUS_SUCCESS}, BootStatus{STATUS_SUCCESS}, StartStatus{STATUS_SUCCESS};
    NTSTATUS ControlStatus{STATUS_SUCCESS}, DataStatus{STATUS_SUCCESS};

    void Log(char Event) { Calls[Count++] = Event; }
    void ClearLog() { Count = 0; std::memset(Calls, 0, sizeof(Calls)); }

    NTSTATUS Close()
    {
        Log('X');
        if (!BusOpen || Current != Owner::None) return STATUS_INVALID_DEVICE_STATE;
        if (CloseStatus == STATUS_SUCCESS) BusOpen = false;
        return CloseStatus;
    }

    NTSTATUS Enter()
    {
        return AicWifiCxEnterD0Sequence(Managed, &Session, [&] {
            Log('P');
            Buffers = PrepareStatus == STATUS_SUCCESS;
            return PrepareStatus;
        }, [&] {
            Log('O');
            BusOpen = OpenStatus == STATUS_SUCCESS;
            return OpenStatus;
        }, [&] {
            Log('A');
            if (AcquireStatus == STATUS_SUCCESS) Current = Owner::Rom;
            return AcquireStatus;
        }, [&] {
            Log('B');
            if (BootStatus == STATUS_SUCCESS) Current = Owner::Runtime;
            return BootStatus;
        }, [&] {
            Log('S');
            return StartStatus;
        }, [&] {
            if (Current != Owner::None) Log(Current == Owner::Rom ? 'R' : 'L');
            Current = Owner::None;
        }, [&] { return Close(); }, [&] { Log('F'); Buffers = false; });
    }

    NTSTATUS Exit(int *Target)
    {
        return AicWifiCxExitD0Sequence(Managed, Target, [&] {
            Log('C');
            if (ControlStatus != STATUS_SUCCESS) return ControlStatus;
            Log('D');
            return DataStatus;
        }, [&] {
            Log('L');
            if (Current == Owner::Rom) return false;
            Current = Owner::None;
            return true;
        }, [&] { return Close(); }, [&] { Log('F'); Buffers = false; });
    }
};

int main()
{
    Fixture f;
    f.PrepareStatus = STATUS_INSUFFICIENT_RESOURCES;
    CHECK(f.Enter() == STATUS_INSUFFICIENT_RESOURCES && !f.Managed && !f.Buffers && !std::strcmp(f.Calls, "P"));
    f.ClearLog();
    f.PrepareStatus = STATUS_SUCCESS;
    f.OpenStatus = STATUS_NO_SUCH_DEVICE;
    CHECK(f.Enter() == STATUS_NO_SUCH_DEVICE && !f.Managed && !f.BusOpen && !f.Buffers && !std::strcmp(f.Calls, "POF"));
    f.ClearLog();
    f.OpenStatus = STATUS_SUCCESS;
    f.AcquireStatus = STATUS_NOT_SUPPORTED;
    CHECK(f.Enter() == STATUS_NOT_SUPPORTED && !f.Managed && !f.BusOpen && !f.Buffers && !std::strcmp(f.Calls, "POAXF"));
    f.ClearLog();
    f.AcquireStatus = STATUS_SUCCESS;
    f.BootStatus = STATUS_IO_TIMEOUT;
    CHECK(f.Enter() == STATUS_IO_TIMEOUT && !f.Managed && !f.BusOpen && !f.Buffers && !std::strcmp(f.Calls, "POABRXF"));
    f.ClearLog();
    f.BootStatus = STATUS_SUCCESS;
    f.StartStatus = STATUS_INSUFFICIENT_RESOURCES;
    CHECK(f.Enter() == STATUS_INSUFFICIENT_RESOURCES && !f.Managed && !f.BusOpen && !f.Buffers && !std::strcmp(f.Calls, "POABSLXF"));
    f.ClearLog();
    f.StartStatus = STATUS_PENDING;
    CHECK(f.Enter() == STATUS_DEVICE_PROTOCOL_ERROR && !f.Managed && !f.BusOpen && !f.Buffers && !std::strcmp(f.Calls, "POABSLXF"));
    f.ClearLog();
    f.StartStatus = STATUS_SUCCESS;
    CHECK(f.Enter() == STATUS_SUCCESS && f.Managed == &f.Session && f.BusOpen && f.Buffers && !std::strcmp(f.Calls, "POABS"));
    f.ClearLog();
    CHECK(f.Enter() == STATUS_INVALID_DEVICE_STATE && f.Count == 0);
    CHECK(f.Exit(&f.Other) == STATUS_INVALID_DEVICE_STATE && f.Count == 0);
    f.ControlStatus = STATUS_IO_TIMEOUT;
    CHECK(f.Exit(&f.Session) == STATUS_IO_TIMEOUT && !std::strcmp(f.Calls, "C"));
    CHECK(f.Managed == &f.Session && f.Current == Owner::Runtime && f.BusOpen && f.Buffers);
    f.ClearLog();
    f.ControlStatus = STATUS_SUCCESS;
    f.DataStatus = STATUS_PENDING;
    CHECK(f.Exit(&f.Session) == STATUS_DEVICE_PROTOCOL_ERROR && !std::strcmp(f.Calls, "CD"));
    CHECK(f.Managed == &f.Session && f.Current == Owner::Runtime && f.BusOpen && f.Buffers);
    f.ClearLog();
    f.DataStatus = STATUS_SUCCESS;
    f.CloseStatus = STATUS_DEVICE_BUSY;
    CHECK(f.Exit(&f.Session) == STATUS_DEVICE_BUSY && !std::strcmp(f.Calls, "CDLX"));
    CHECK(f.Managed == &f.Session && f.Current == Owner::None && f.BusOpen && f.Buffers);
    f.ClearLog();
    f.CloseStatus = STATUS_SUCCESS;
    CHECK(f.Exit(&f.Session) == STATUS_SUCCESS && !std::strcmp(f.Calls, "CDLXF"));
    CHECK(!f.Managed && f.Current == Owner::None && !f.BusOpen && !f.Buffers);
    f.ClearLog();
    CHECK(f.Exit(&f.Session) == STATUS_INVALID_DEVICE_STATE && f.Count == 0);
    CHECK(f.Enter() == STATUS_SUCCESS && f.Managed == &f.Session && f.Current == Owner::Runtime &&
          !std::strcmp(f.Calls, "POABS"));
    f.ClearLog();
    CHECK(f.Exit(&f.Session) == STATUS_SUCCESS && !f.Managed && !f.BusOpen && !f.Buffers &&
          !std::strcmp(f.Calls, "CDLXF"));

    Fixture rollback;
    rollback.BootStatus = STATUS_IO_TIMEOUT;
    rollback.CloseStatus = STATUS_DEVICE_BUSY;
    CHECK(rollback.Enter() == STATUS_DEVICE_BUSY && !rollback.Managed && rollback.Current == Owner::None &&
          rollback.BusOpen && rollback.Buffers && !std::strcmp(rollback.Calls, "POABRX"));
    std::puts("WiFiCx D0 sequence mock passed: ordering, clean re-entry, and storage retained on drain/close failure.");
    return 0;
}
