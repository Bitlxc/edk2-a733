#include "aic_wificx_scan_d0.h"
#include "aic_wificx_assoc.h"
#include "aic_wificx_d0_gate.h"
#include "aic_wificx_d0_sequence.h"
#include "aic_sdio_buffers.h"
#include "aic_u02_assets.h"
#include <ndis/status.h>

static_assert(OID_WDI_TASK_CONNECT == AIC_WIFICX_OID_CONNECT);

struct AIC_SCAN_WORKER_CONFIG {
    AIC_D80_RUNTIME_D0 *Run;
    AIC_WIFICX_SCAN_D0_CONFIG Settings;
};

struct AIC_WIFICX_SCAN_DEVICE {
    static constexpr ULONG Depth = 8;
    struct ENTRY { WIFIREQUEST Request; ULONGLONG ReceivedMs; } Pending[Depth];
    KSPIN_LOCK Lock;
    KEVENT Wake;
    ULONG Head, Count;
    AIC_WIFICX_D0_GATE Gate;
    HANDLE Thread;
    WDFDEVICE Device;
    bool CapabilitiesPublished;
    AIC_WIFICX_BAND_MAP PublishedBands[2];
    AIC_WIFICX_QUERY_WLAN_D0 QueryWlanD0;
    AIC_D80_RUNTIME_D0 *ManagedRuntime;
    AIC_D80_ROM_D0 Rom;
    AIC_D80_RUNTIME_D0 Runtime;
    AIC_SDIO_PROBE_CONTEXT Bus;
    AIC_SDIO_BUFFERS Buffers;
    AIC_SCAN_WORKER_CONFIG Worker;
    AIC_WIFICX_SCAN_REQUEST Task;
    WIFIREQUEST ConnectStart;
    WDFMEMORY ConnectCompletion;
    WDFMEMORY LinkLoss;
};

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(AIC_WIFICX_SCAN_DEVICE, AicGetScanDevice)

static EVT_WIFI_DEVICE_SEND_COMMAND EnqueueScan;
static KSTART_ROUTINE ScanThread;

static ULONGLONG ScanClock(void *) { return KeQueryInterruptTime() / 10000ULL; }

static bool ControlOpen(AIC_WIFICX_SCAN_DEVICE *Scan)
{
    KIRQL irql;
    KeAcquireSpinLock(&Scan->Lock, &irql);
    const bool open = Scan->Gate.AcceptsControl();
    KeReleaseSpinLock(&Scan->Lock, irql);
    return open;
}

void EnqueueScan(WDFDEVICE Device, WIFIREQUEST Request)
{
    const ULONGLONG received = ScanClock(nullptr);
    const UINT16 id = WifiRequestGetMessageId(Request);
    if (id != WDI_TASK_SCAN && id != WDI_TASK_CONNECT && id != WDI_ABORT_TASK) {
        WifiRequestComplete(Request, STATUS_NOT_SUPPORTED, 0);
        return;
    }
    const auto scan = AicGetScanDevice(Device);
    KIRQL irql;
    KeAcquireSpinLock(&scan->Lock, &irql);
    NTSTATUS status = STATUS_DEVICE_NOT_READY;
    if (scan->Gate.AcceptsControl()) {
        // Keep one slot available for cancellation under scan request pressure.
        const ULONG limit = id == WDI_ABORT_TASK ? scan->Depth : scan->Depth - 1;
        status = STATUS_DEVICE_BUSY;
        if (scan->Count < limit) {
            scan->Pending[(scan->Head + scan->Count++) % scan->Depth] = {Request, received};
            KeSetEvent(&scan->Wake, IO_NO_INCREMENT, FALSE);
            status = STATUS_PENDING;
        }
    }
    KeReleaseSpinLock(&scan->Lock, irql);
    if (status != STATUS_PENDING) WifiRequestComplete(Request, status, 0);
}

static void FinishConnect(AIC_WIFICX_SCAN_DEVICE *Scan, NTSTATUS Status)
{
    const auto start = Scan->ConnectStart;
    const auto completion = Scan->ConnectCompletion;
    Scan->ConnectStart = nullptr;
    Scan->ConnectCompletion = nullptr;
    if (start) WifiRequestComplete(start, Status, 0);
    else {
        const auto header = static_cast<WDI_MESSAGE_HEADER *>(WdfMemoryGetBuffer(completion, nullptr));
        header->Reserved = 0;
        header->Status = Status == STATUS_SUCCESS ? NDIS_STATUS_SUCCESS :
                         Status == STATUS_CANCELLED ? NDIS_STATUS_REQUEST_ABORTED : NDIS_STATUS_FAILURE;
        WifiDeviceReceiveIndication(Scan->Device, WDI_TASK_CONNECT, completion);
    }
    WdfObjectDelete(completion);
}

static void AdmitConnect(AIC_WIFICX_SCAN_DEVICE *Scan, WIFIREQUEST Request, ULONGLONG ReceivedMs)
{
    const auto &cfg = Scan->Worker.Settings;
    if (!cfg.ApproveOpenTx || !cfg.ResolveAssociationPhy || !cfg.Data.Adapter ||
        Scan->ConnectCompletion || Scan->Task.Completion) {
        WifiRequestComplete(Request, STATUS_INVALID_DEVICE_STATE, 0);
        return;
    }
    UINT input = 0, output = 0;
    const auto buffer = static_cast<const uint8_t *>(WifiRequestGetInOutBuffer(Request, &input, &output));
    if (!buffer || input < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }
    constexpr UINT replyBytes = sizeof(WDI_MESSAGE_HEADER) + 8;
    if (output < replyBytes) {
        WifiRequestSetBytesNeeded(Request, replyBytes);
        WifiRequestComplete(Request, STATUS_BUFFER_OVERFLOW, 0);
        return;
    }
    WDFMEMORY completion;
    PVOID header;
    auto status = WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'cDiA',
                                  sizeof(WDI_MESSAGE_HEADER), &completion, &header);
    if (NT_SUCCESS(status)) {
        status = AicWifiCxEnterScannedOpenConnect(Scan->Worker.Run, &Scan->Task.Scan, buffer, input,
            cfg.StationPort, cfg.ApproveOpenTx, cfg.Context, ReceivedMs, ScanClock(nullptr));
        if (status == STATUS_SUCCESS) {
            RtlCopyMemory(header, buffer, sizeof(WDI_MESSAGE_HEADER));
            Scan->ConnectStart = Request;
            Scan->ConnectCompletion = completion;
            return;
        }
        WdfObjectDelete(completion);
    }
    WifiRequestComplete(Request, status, 0);
}

struct CONNECT_ROUND { AIC_WIFICX_SCAN_DEVICE *Scan; NTSTATUS Report; bool Reported; };

static PMDL ConnectGetRx(void *Context, ULONG Bytes)
{
    return AicSdioBorrowRxMdl(&static_cast<CONNECT_ROUND *>(Context)->Scan->Buffers, Bytes);
}

static PMDL ScanGetRx(void *Context, ULONG Bytes)
{
    return AicSdioBorrowRxMdl(&static_cast<AIC_WIFICX_SCAN_DEVICE *>(Context)->Buffers, Bytes);
}

static uint32_t ScanLinkQuality(void *Context, int16_t Rssi)
{
    const auto &cfg = static_cast<AIC_WIFICX_SCAN_DEVICE *>(Context)->Worker.Settings;
    return cfg.LinkQuality(cfg.Context, Rssi);
}

// Control arms this slot before releasing SDIO. The data worker consumes
// it on link loss; D0 exit can consume it only after joining both threads.
static void PublishLinkLoss(AIC_WIFICX_SCAN_DEVICE *Scan)
{
    const auto message = Scan->LinkLoss;
    if (!message) return;
    Scan->LinkLoss = nullptr;
    WifiDeviceReceiveIndication(Scan->Device, WDI_INDICATION_DISASSOCIATION, message);
    WdfObjectDelete(message);
}

static void ReportLinkLoss(void *Context, const AIC_NETCX_DATA_RESULT *Result)
{
    const auto scan = static_cast<AIC_WIFICX_SCAN_DEVICE *>(Context);
    PublishLinkLoss(scan);
    const auto &data = scan->Worker.Settings.Data;
    if (data.LinkLost) data.LinkLost(data.LinkLostContext, Result);
}

static void ReportAssociation(void *Context, const AIC_D80_OPEN_LINK *Link)
{
    const auto round = static_cast<CONNECT_ROUND *>(Context);
    const auto scan = round->Scan;
    const auto &cfg = scan->Worker.Settings;
    if (scan->ConnectStart || round->Reported) return;
    round->Reported = true;
    if (!ControlOpen(scan)) {
        round->Report = STATUS_CANCELLED;
        return;
    }
    const auto header = static_cast<const WDI_MESSAGE_HEADER *>(WdfMemoryGetBuffer(scan->ConnectCompletion, nullptr));
    const auto target = &scan->Worker.Run->ConnectTarget;
    const auto phy = Link->StatusCode == 0 ? cfg.ResolveAssociationPhy(cfg.Context, target, Link) : WDI_PHY_TYPE_UNKNOWN;
    WDFMEMORY loss = nullptr;
    if (Link->StatusCode == 0) {
        uint8_t check[AicWifiCxAssocMessageBytes];
        if (!AicWifiCxAdvertisesPhy(scan->PublishedBands, target->Channel.Band, phy) ||
            !AicWifiCxEncodeAssociation(cfg.StationPort, header->IhvSpecificId, target, Link, phy, check, sizeof(check))) {
            round->Report = STATUS_DEVICE_PROTOCOL_ERROR;
            return;
        }
        PVOID bytes;
        round->Report = WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'lDiA',
                                       AicWifiCxDisassocMessageBytes, &loss, &bytes);
        if (round->Report != STATUS_SUCCESS) return;
        if (!AicWifiCxEncodeDisassociation(cfg.StationPort, header->IhvSpecificId, target->Bssid,
                                           static_cast<uint8_t *>(bytes), AicWifiCxDisassocMessageBytes)) {
            WdfObjectDelete(loss);
            round->Report = STATUS_DEVICE_PROTOCOL_ERROR;
            return;
        }
        auto data = cfg.Data;
        data.Run = scan->Worker.Run;
        data.GetRxMdl = AicSdioBorrowRxMdl;
        data.GetTxMdl = AicSdioBorrowTxMdl;
        data.MdlContext = &scan->Buffers;
        data.LinkLost = ReportLinkLoss;
        data.LinkLostContext = scan;
        round->Report = AicWifiCxPrepareStationData(data.Adapter, &data);
        if (round->Report != STATUS_SUCCESS) {
            WdfObjectDelete(loss);
            return;
        }
    }
    if (!ControlOpen(scan)) {
        if (loss) WdfObjectDelete(loss);
        round->Report = STATUS_CANCELLED;
        return;
    }
    round->Report = AicWifiCxPublishAssociation(scan->Device, cfg.StationPort, header->IhvSpecificId, target, Link, phy);
    if (loss) {
        if (round->Report == STATUS_SUCCESS) scan->LinkLoss = loss;
        else WdfObjectDelete(loss);
    }
}

static void ServiceConnect(AIC_WIFICX_SCAN_DEVICE *Scan)
{
    const auto &cfg = Scan->Worker.Settings;
    CONNECT_ROUND round = {Scan, STATUS_UNSUCCESSFUL, false};
    AIC_D80_IO_RESULT io;
    auto status = AicSdioD80OpenConnectStep(Scan->Worker.Run, AicSdioBorrowTxMdl(&Scan->Buffers, AIC_D80_SDIO_BLOCK_SIZE), ScanClock, ConnectGetRx,
                                            ReportAssociation, &round, &io);
    if (Scan->Worker.Run->ConnectPhase != AicD80ConnectNeedTx &&
        Scan->Worker.Run->ConnectPhase != AicD80ConnectIdle)
        AicWifiCxScanClearOpenTargets(&Scan->Task.Scan);
    if (status == STATUS_PENDING) {
        if (Scan->ConnectStart && Scan->Worker.Run->ConnectPhase == AicD80ConnectAwaitCfm) {
            const auto request = Scan->ConnectStart;
            Scan->ConnectStart = nullptr;
            const uint8_t started[] = {WDI_TLV_STATUS, 0, 4, 0, 0, 0, 0, 0};
            auto buffer = static_cast<uint8_t *>(WifiRequestGetInOutBuffer(request, nullptr, nullptr));
            RtlZeroMemory(buffer + 2, 6);
            RtlCopyMemory(buffer + sizeof(WDI_MESSAGE_HEADER), started, sizeof(started));
            WifiRequestComplete(request, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER) + sizeof(started));
        }
        return;
    }
    if ((round.Reported && round.Report != STATUS_SUCCESS) || (status == STATUS_SUCCESS && !round.Reported)) {
        status = round.Report;
        Scan->Worker.Run->ConnectPhase = AicD80ConnectFailed;
    }
    if (!ControlOpen(Scan)) {
        status = STATUS_CANCELLED;
        Scan->Worker.Run->ConnectPhase = AicD80ConnectFailed;
    }
    FinishConnect(Scan, status);
    if (status == STATUS_SUCCESS) {
        // Serialize the one-way release against D0 exit. A stop that already
        // closed admission leaves the data worker parked for the join path.
        KIRQL irql;
        KeAcquireSpinLock(&Scan->Lock, &irql);
        if (Scan->Gate.CommitData()) {
            KeSetEvent(&Scan->Wake, IO_NO_INCREMENT, FALSE);
            AicWifiCxReleaseStationData(cfg.Data.Adapter);
        }
        KeReleaseSpinLock(&Scan->Lock, irql);
    }
}

static bool AbortConnect(AIC_WIFICX_SCAN_DEVICE *Scan, WIFIREQUEST Request)
{
    UINT input = 0, output = 0;
    const auto buffer = static_cast<uint8_t *>(WifiRequestGetInOutBuffer(Request, &input, &output));
    if (!buffer || input < sizeof(WDI_MESSAGE_HEADER)) return false;
    AIC_WIFICX_ABORT abort;
    if (AicWifiCxDecodeAbort(buffer + sizeof(WDI_MESSAGE_HEADER), input - sizeof(WDI_MESSAGE_HEADER),
                             AIC_WIFICX_OID_CONNECT, &abort) != STATUS_SUCCESS) return false;
    if (output < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestSetBytesNeeded(Request, sizeof(WDI_MESSAGE_HEADER));
        WifiRequestComplete(Request, STATUS_BUFFER_OVERFLOW, 0);
        return true;
    }
    WDI_MESSAGE_HEADER answer;
    RtlCopyMemory(&answer, buffer, sizeof(answer));
    const auto pending = Scan->ConnectCompletion ?
        static_cast<const WDI_MESSAGE_HEADER *>(WdfMemoryGetBuffer(Scan->ConnectCompletion, nullptr)) : nullptr;
    const bool match = pending && abort.TransactionId == pending->TransactionId && abort.PortId == pending->PortId;
    const bool cancelled = match && AicSdioD80OpenConnectCancel(Scan->Worker.Run) == STATUS_CANCELLED;
    answer.Reserved = 0;
    answer.Status = cancelled ? NDIS_STATUS_SUCCESS : NDIS_STATUS_FAILURE;
    RtlCopyMemory(buffer, &answer, sizeof(answer));
    WifiRequestComplete(Request, STATUS_SUCCESS, sizeof(answer));
    if (cancelled) FinishConnect(Scan, STATUS_CANCELLED);
    return true;
}

void ScanThread(void *Context)
{
    KeLeaveCriticalRegion();
    const auto scan = static_cast<AIC_WIFICX_SCAN_DEVICE *>(Context);
    const auto &cfg = scan->Worker.Settings;
    KeWaitForSingleObject(&scan->Wake, Executive, KernelMode, FALSE, nullptr);
    LARGE_INTEGER pollInterval;
    pollInterval.QuadPart = -100000; // 10 ms, only while a scan is active.
    for (;;) {
        KIRQL irql;
        KeAcquireSpinLock(&scan->Lock, &irql);
        const bool open = scan->Gate.AcceptsControl();
        AIC_WIFICX_SCAN_DEVICE::ENTRY command = {};
        if (scan->Count != 0) {
            command = scan->Pending[scan->Head];
            scan->Head = (scan->Head + 1) % scan->Depth;
            --scan->Count;
        }
        if (scan->Count == 0) KeClearEvent(&scan->Wake);
        KeReleaseSpinLock(&scan->Lock, irql);

        if (!open) {
            if (!command.Request) break;
            WifiRequestComplete(command.Request, STATUS_CANCELLED, 0);
            continue;
        }
        if (command.Request) {
            const auto id = WifiRequestGetMessageId(command.Request);
            if (id == WDI_TASK_CONNECT) AdmitConnect(scan, command.Request, command.ReceivedMs);
            else if (id != WDI_ABORT_TASK || !AbortConnect(scan, command.Request)) {
                if (scan->ConnectCompletion || scan->Worker.Run->ConnectPhase != AicD80ConnectIdle)
                    WifiRequestComplete(command.Request, STATUS_INVALID_DEVICE_STATE, 0);
                else AicWifiCxDispatchScanRequest(&scan->Task, scan->Device, cfg.StationPort, scan->Worker.Run,
                                                  command.Request, command.ReceivedMs, cfg.Storage, cfg.Capacity);
            }
        }
        if (!ControlOpen(scan)) continue;
        if (scan->ConnectCompletion) ServiceConnect(scan);
        else if (scan->Task.Completion) {
            AIC_D80_IO_RESULT io;
            const auto tx = AicSdioBorrowTxMdl(&scan->Buffers, AIC_D80_SDIO_BLOCK_SIZE);
            AicWifiCxServiceScanRequest(&scan->Task, tx, ScanClock, ScanGetRx, ScanLinkQuality, scan, &io);
        }
        // Recheck the gate without waiting after service: a handoff or a
        // concurrent stop can close it while an SDIO request is in flight.
        KeAcquireSpinLock(&scan->Lock, &irql);
        const bool wait = scan->Gate.AcceptsControl() && scan->Count == 0;
        KeReleaseSpinLock(&scan->Lock, irql);
        if (wait) KeWaitForSingleObject(&scan->Wake, Executive, KernelMode, FALSE,
                                         (scan->Task.Completion || scan->ConnectCompletion) ? &pollInterval : nullptr);
    }
    AicWifiCxDiscardScanRequest(&scan->Task);
    if (scan->ConnectCompletion) {
        scan->Worker.Run->ConnectPhase = AicD80ConnectFailed;
        FinishConnect(scan, STATUS_CANCELLED);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

NTSTATUS AicWifiCxInitializeScanDevice(WDFDEVICE Device, WIFI_DEVICE_CONFIG *Config)
{
    if (!Device || !Config || Config->Size != sizeof(*Config)) return STATUS_INVALID_PARAMETER;
    WDF_OBJECT_ATTRIBUTES attributes;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attributes, AIC_WIFICX_SCAN_DEVICE);
    const NTSTATUS status = WdfObjectAllocateContext(Device, &attributes, nullptr);
    if (status != STATUS_SUCCESS) return status;
    const auto scan = AicGetScanDevice(Device);
    KeInitializeSpinLock(&scan->Lock);
    KeInitializeEvent(&scan->Wake, NotificationEvent, FALSE);
    scan->Device = Device;
    auto config = *Config;
    config.SendCommand = EnqueueScan;
    return WifiDeviceInitialize(Device, &config);
}

NTSTATUS AicWifiCxPrepareScanDevice(WDFDEVICE Device, const AIC_WIFICX_CAP_PROFILE &Profile)
{
    if (!Device) return STATUS_INVALID_PARAMETER;
    const auto scan = AicGetScanDevice(Device);
    if (!scan || scan->Worker.Run || scan->CapabilitiesPublished) return STATUS_INVALID_DEVICE_STATE;
    const auto status = AicWifiCxPublishCapabilities(Device, Profile, scan->PublishedBands);
    scan->CapabilitiesPublished = status == STATUS_SUCCESS;
    return status;
}

NTSTATUS AicWifiCxReleaseScanDevice(WDFDEVICE Device)
{
    if (!Device) return STATUS_INVALID_PARAMETER;
    const auto scan = AicGetScanDevice(Device);
    if (!scan || scan->Worker.Run || scan->ManagedRuntime || scan->Thread || scan->Bus.IsOpen ||
        scan->Bus.StartupOwner || scan->Rom.Probe || scan->Runtime.Probe) return STATUS_INVALID_DEVICE_STATE;
    scan->CapabilitiesPublished = false;
    scan->PublishedBands[0] = {};
    scan->PublishedBands[1] = {};
    return STATUS_SUCCESS;
}

static bool ValidScanConfig(const AIC_WIFICX_SCAN_D0_CONFIG *Config)
{
    return Config && Config->LinkQuality &&
        !Config->Data.Run &&
        Config->Storage && Config->Capacity > AIC_WIFICX_SCAN_HEADER_BYTES && Config->Capacity <= UINT32_MAX;
}

static NTSTATUS AicWifiCxStartScanD0(WDFDEVICE Device, const AIC_WIFICX_SCAN_D0_CONFIG *Config)
{
    if (!Device || !ValidScanConfig(Config)) return STATUS_INVALID_PARAMETER;
    const auto scan = AicGetScanDevice(Device);
    if (!scan || scan->Thread || scan->Worker.Run || !scan->CapabilitiesPublished ||
        scan->Runtime.ScanPhase != AicD80ScanIdle || scan->Runtime.ConnectPhase != AicD80ConnectIdle ||
        scan->Runtime.Lmac.Phase != AicD80LmacStaConfirmed ||
        !AicWifiCxMatchesLmacChannels(scan->PublishedBands, scan->Runtime.Lmac.Profile)) return STATUS_INVALID_DEVICE_STATE;
    scan->Worker = {&scan->Runtime, *Config};
    // Keep admission closed until thread creation succeeds. The initial wait
    // keeps the new thread alive until the request gate opens or stop signals.
    KeClearEvent(&scan->Wake);
    OBJECT_ATTRIBUTES attributes;
    InitializeObjectAttributes(&attributes, nullptr, OBJ_KERNEL_HANDLE, nullptr, nullptr);
    HANDLE thread = nullptr;
    const NTSTATUS status = PsCreateSystemThread(&thread, SYNCHRONIZE, &attributes, nullptr, nullptr, ScanThread, scan);
    if (!NT_SUCCESS(status)) {
        scan->Worker = {};
        return status;
    }
    scan->Thread = thread;
    KIRQL irql;
    KeAcquireSpinLock(&scan->Lock, &irql);
    scan->Gate.Owner = AIC_WIFICX_D0_GATE::OWNER::Control;
    KeSetEvent(&scan->Wake, IO_NO_INCREMENT, FALSE);
    KeReleaseSpinLock(&scan->Lock, irql);
    return STATUS_SUCCESS;
}

static NTSTATUS AicWifiCxStopScanD0(WDFDEVICE Device)
{
    if (!Device) return STATUS_INVALID_PARAMETER;
    const auto scan = AicGetScanDevice(Device);
    if (!scan) return STATUS_INVALID_DEVICE_STATE;
    if (scan->Thread) {
        KIRQL irql;
        KeAcquireSpinLock(&scan->Lock, &irql);
        if (scan->Gate.Close()) AicWifiCxSignalStationDataStop(scan->Worker.Settings.Data.Adapter);
        KeSetEvent(&scan->Wake, IO_NO_INCREMENT, FALSE);
        KeReleaseSpinLock(&scan->Lock, irql);
        PVOID thread = nullptr;
        auto status = ObReferenceObjectByHandle(scan->Thread, SYNCHRONIZE, *PsThreadType, KernelMode, &thread, nullptr);
        if (!NT_SUCCESS(status)) return status;
        status = KeWaitForSingleObject(thread, Executive, KernelMode, FALSE, nullptr);
        ObDereferenceObject(thread);
        if (status != STATUS_SUCCESS) return status;
        status = ZwClose(scan->Thread);
        if (status != STATUS_SUCCESS) return status;
        scan->Thread = nullptr;
    }
    if (scan->Worker.Settings.Data.Adapter) {
        const auto status = AicWifiCxStopStationData(scan->Worker.Settings.Data.Adapter);
        if (status != STATUS_SUCCESS) return status;
    }
    // If WiFiCx saw the association but the worker did not see a disconnect,
    // retire that OS state now. This does not claim the device was reset.
    PublishLinkLoss(scan);
    scan->Worker = {};
    return STATUS_SUCCESS;
}

static ULONGLONG StartupClock(void *) { return KeQueryInterruptTime() / 10ULL; }

static void ReleaseD0Storage(AIC_WIFICX_SCAN_DEVICE *Scan)
{
    RtlZeroMemory(&Scan->Runtime, sizeof(Scan->Runtime));
    AicSdioReleaseBuffers(&Scan->Buffers);
}

static NTSTATUS AicWifiCxEnterWlanD0(WDFDEVICE Device, const AIC_WIFICX_WLAN_D0_CONFIG *Config,
                                    AIC_D80_IO_RESULT *LastIo)
{
    if (!LastIo) return STATUS_INVALID_PARAMETER;
    *LastIo = {};
    if (!Device || !Config || !ValidScanConfig(&Config->Scan) ||
        !Config->Settings || !Config->Lmac ||
        !Config->RomDeadlineUs ||
        Config->RuntimeDeadlineUs < Config->RomDeadlineUs || Config->LmacDeadlineUs < Config->RuntimeDeadlineUs)
        return STATUS_INVALID_PARAMETER;

    const auto scan = AicGetScanDevice(Device);
    const auto &cfg = *Config;
    if (!scan || scan->ManagedRuntime || scan->Thread || scan->Worker.Run || !scan->CapabilitiesPublished ||
        scan->Rom.Probe || scan->Runtime.Probe || scan->Bus.IsOpen || scan->Bus.StartupOwner)
        return STATUS_INVALID_DEVICE_STATE;
    const auto rom = &scan->Rom;
    const auto run = &scan->Runtime;
    if (!cfg.ConfigureF0 || cfg.F0PadSetup != AicD80RomF0PadNotRequired) return STATUS_NOT_SUPPORTED;
    if (!AicWifiCxMatchesLmacChannels(scan->PublishedBands, *cfg.Lmac)) return STATUS_NOT_SUPPORTED;
    if (StartupClock(nullptr) >= cfg.RomDeadlineUs) return STATUS_IO_TIMEOUT;

    return AicWifiCxEnterD0Sequence(scan->ManagedRuntime, run, [&] {
        return AicSdioPrepareBuffers(&scan->Buffers);
    }, [&] {
        AIC_SDIO_PROBE_RESULT identity{};
        const auto status = AicSdioD80OpenManaged(&scan->Bus, WdfDeviceWdmGetPhysicalDevice(Device),
                                                   WdfDeviceWdmGetAttachedDevice(Device), &identity);
        if (status != STATUS_SUCCESS) {
            DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
                       "AicD80Wlan: managed F1 open failed (status=0x%08lX stage=%u)\n",
                       static_cast<ULONG>(status), static_cast<ULONG>(identity.Stage));
        }
        return status;
    }, [&] {
        return AicSdioD80RomEnter(rom, &scan->Bus, cfg.ConfigureF0, cfg.F0Context,
                                  cfg.F0PadSetup, &AicD80EmbeddedU02, cfg.Settings, cfg.RomDeadlineUs);
    }, [&] {
        for (;;) {
            ULONG minimumDelayUs = 0;
            const auto status = AicSdioD80PollStartup(rom, run, cfg.Power, cfg.RuntimeDeadlineUs, cfg.Lmac,
                cfg.LmacDeadlineUs, StartupClock, AicSdioBorrowTxMdl, AicSdioBorrowRxMdl,
                &scan->Buffers, &minimumDelayUs, LastIo);
            if (status != STATUS_PENDING) return status;
            if (minimumDelayUs || !LastIo->BytesTransferred) {
                LARGE_INTEGER interval;
                interval.QuadPart = -10LL * (minimumDelayUs ? minimumDelayUs : 1000U);
                const auto delay = KeDelayExecutionThread(KernelMode, FALSE, &interval);
                if (delay != STATUS_SUCCESS) return delay;
            }
        }
    }, [&] { return AicWifiCxStartScanD0(Device, &cfg.Scan); }, [&] {
        if (run->Probe) AicSdioD80RuntimeLeave(run);
        else if (rom->Probe) AicSdioD80RomLeave(rom);
    }, [&] {
        return AicSdioProbeClose(&scan->Bus);
    }, [&] { ReleaseD0Storage(scan); });
}

static NTSTATUS AicWifiCxExitWlanD0(WDFDEVICE Device)
{
    const auto scan = AicGetScanDevice(Device);
    if (!scan) return STATUS_INVALID_DEVICE_STATE;
    return AicWifiCxExitD0Sequence(scan->ManagedRuntime, &scan->Runtime,
        [&] { return AicWifiCxStopScanD0(Device); }, [&] {
            return !scan->Runtime.Probe || AicSdioD80RuntimeLeave(&scan->Runtime);
        }, [&] { return AicSdioProbeClose(&scan->Bus); },
        [&] { ReleaseD0Storage(scan); });
}

static EVT_WDF_DEVICE_D0_ENTRY WlanD0Entry;
static EVT_WDF_DEVICE_D0_EXIT WlanD0Exit;

NTSTATUS WlanD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
    const auto scan = AicGetScanDevice(Device);
    if (!scan || !scan->QueryWlanD0 || !scan->CapabilitiesPublished ||
        scan->ManagedRuntime || scan->Thread || scan->Worker.Run || scan->Bus.IsOpen || scan->Bus.StartupOwner ||
        scan->Rom.Probe || scan->Runtime.Probe)
        return STATUS_INVALID_DEVICE_STATE;

    AIC_WIFICX_WLAN_D0_CONFIG config{};
    const auto status = scan->QueryWlanD0(Device, PreviousState, &config);
    if (status != STATUS_SUCCESS) return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;

    AIC_D80_IO_RESULT lastIo{};
    const auto entered = AicWifiCxEnterWlanD0(Device, &config, &lastIo);
    if (entered != STATUS_SUCCESS)
        DbgPrintEx(DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL,
            "AicD80Wlan: D0 entry failed (status=0x%08lX stage=%u arg=0x%08lX R5=0x%08lX len=%u)\n",
            static_cast<ULONG>(entered), static_cast<ULONG>(lastIo.Stage), lastIo.Argument,
            lastIo.LastR5, static_cast<ULONG>(lastIo.ResponseLength));
    return entered;
}

NTSTATUS WlanD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
    UNREFERENCED_PARAMETER(TargetState);
    const auto scan = AicGetScanDevice(Device);
    if (!scan || !scan->ManagedRuntime) return STATUS_INVALID_DEVICE_STATE;
    return AicWifiCxExitWlanD0(Device);
}

NTSTATUS AicWifiCxSetWlanD0Callbacks(WDF_PNPPOWER_EVENT_CALLBACKS *Callbacks)
{
    if (!Callbacks || Callbacks->Size != sizeof(*Callbacks)) return STATUS_INVALID_PARAMETER;
    if (Callbacks->EvtDeviceD0Entry || Callbacks->EvtDeviceD0Exit) return STATUS_INVALID_DEVICE_STATE;
    Callbacks->EvtDeviceD0Entry = WlanD0Entry;
    Callbacks->EvtDeviceD0Exit = WlanD0Exit;
    return STATUS_SUCCESS;
}

NTSTATUS AicWifiCxSetWlanD0Provider(WDFDEVICE Device, AIC_WIFICX_QUERY_WLAN_D0 Query)
{
    if (!Device || !Query) return STATUS_INVALID_PARAMETER;
    const auto scan = AicGetScanDevice(Device);
    if (!scan || scan->QueryWlanD0 || scan->ManagedRuntime || scan->Thread || scan->Worker.Run)
        return STATUS_INVALID_DEVICE_STATE;
    scan->QueryWlanD0 = Query;
    return STATUS_SUCCESS;
}

NTSTATUS AicWifiCxCreateWlanDevice(PWDFDEVICE_INIT DeviceInit, PWDF_OBJECT_ATTRIBUTES Attributes,
                                   const WDF_PNPPOWER_EVENT_CALLBACKS *PlatformCallbacks,
                                   const WIFI_DEVICE_CONFIG *WifiConfig, AIC_WIFICX_QUERY_WLAN_D0 Query,
                                   WDFDEVICE *Device)
{
    if (!Device) return STATUS_INVALID_PARAMETER;
    *Device = nullptr;
    if (!DeviceInit || !PlatformCallbacks || PlatformCallbacks->Size != sizeof(*PlatformCallbacks) ||
        !PlatformCallbacks->EvtDevicePrepareHardware || !PlatformCallbacks->EvtDeviceReleaseHardware ||
        !WifiConfig || WifiConfig->Size != sizeof(*WifiConfig) || !WifiConfig->WdiVersion ||
        !WifiConfig->CreateAdapter || !Query) return STATUS_INVALID_PARAMETER;

    auto callbacks = *PlatformCallbacks;
    auto status = AicWifiCxSetWlanD0Callbacks(&callbacks);
    if (status != STATUS_SUCCESS) return status;
    status = NetDeviceInitConfig(DeviceInit);
    if (status != STATUS_SUCCESS) return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;
    status = WifiDeviceInitConfig(DeviceInit);
    if (status != STATUS_SUCCESS) return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;

    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &callbacks);
    WDFDEVICE device = nullptr;
    status = WdfDeviceCreate(&DeviceInit, Attributes, &device);
    if (status != STATUS_SUCCESS) return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;

    auto wifi = *WifiConfig;
    status = AicWifiCxInitializeScanDevice(device, &wifi);
    if (status != STATUS_SUCCESS) return NT_SUCCESS(status) ? STATUS_DEVICE_PROTOCOL_ERROR : status;
    status = AicWifiCxSetWlanD0Provider(device, Query);
    if (status != STATUS_SUCCESS) return status;
    *Device = device;
    return STATUS_SUCCESS;
}
