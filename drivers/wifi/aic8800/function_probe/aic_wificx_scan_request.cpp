#include "aic_wificx_scan_request.h"
#include <ndis/status.h>

static_assert(sizeof(WDI_MESSAGE_HEADER) == AIC_WIFICX_SCAN_HEADER_BYTES);
static_assert(WDI_TLV_STATUS == 1);
static_assert(OID_WDI_TASK_SCAN == AIC_WIFICX_OID_SCAN);

static NDIS_STATUS ScanStatus(NTSTATUS Status)
{
    switch (Status) {
    case STATUS_SUCCESS: return NDIS_STATUS_SUCCESS;
    case STATUS_CANCELLED: return NDIS_STATUS_REQUEST_ABORTED;
    case STATUS_INSUFFICIENT_RESOURCES: return NDIS_STATUS_RESOURCES;
    default: return NDIS_STATUS_FAILURE;
    }
}

static void ReplyStarted(WIFIREQUEST Request)
{
    auto buffer = static_cast<uint8_t *>(WifiRequestGetInOutBuffer(Request, nullptr, nullptr));
    const uint8_t started[] = {WDI_TLV_STATUS, 0, 4, 0, 0, 0, 0, 0};
    // The header is unchanged except for the operation status and reserved field.
    RtlZeroMemory(buffer + 2, 6);
    RtlCopyMemory(buffer + sizeof(WDI_MESSAGE_HEADER), started, sizeof(started));
    WifiRequestComplete(Request, STATUS_SUCCESS, sizeof(WDI_MESSAGE_HEADER) + sizeof(started));
}

static void FinishRequest(AIC_WIFICX_SCAN_REQUEST *Task)
{
    const auto start = Task->PendingStart;
    const auto memory = Task->Completion;
    const auto device = Task->Device;
    auto bytes = static_cast<uint8_t *>(WdfMemoryGetBuffer(memory, nullptr));
    const NTSTATUS terminal = Task->LostResults ? STATUS_INSUFFICIENT_RESOURCES : Task->Scan.CompletionStatus;
    if (terminal != STATUS_SUCCESS) AicWifiCxScanClearOpenTargets(&Task->Scan);
    const size_t taken = AicWifiCxScanTakeCompletion(&Task->Scan, bytes, sizeof(WDI_MESSAGE_HEADER));
    Task->PendingStart = nullptr;
    Task->Completion = nullptr;
    Task->Storage = nullptr;
    Task->Device = nullptr;
    if (start) {
        WifiRequestComplete(start, terminal, 0);
    } else if (taken != 0) {
        const NDIS_STATUS status = ScanStatus(terminal);
        RtlCopyMemory(bytes + FIELD_OFFSET(WDI_MESSAGE_HEADER, Status), &status, sizeof(status));
        // WiFiCx takes the original command ID for a solicited task completion.
        WifiDeviceReceiveIndication(device, WDI_TASK_SCAN, memory);
    }
    WdfObjectDelete(memory);
}

void AicWifiCxDispatchScanRequest(AIC_WIFICX_SCAN_REQUEST *Task, WDFDEVICE Device, uint16_t StationPort,
                                  AIC_D80_RUNTIME_D0 *Run, WIFIREQUEST Request, ULONGLONG ReceivedMs,
                                  uint8_t *Storage, size_t Capacity)
{
    const auto message = WifiRequestGetMessageId(Request);
    if (message != WDI_TASK_SCAN && message != WDI_ABORT_TASK) {
        WifiRequestComplete(Request, STATUS_NOT_SUPPORTED, 0);
        return;
    }
    UINT input = 0, output = 0;
    auto buffer = static_cast<uint8_t *>(WifiRequestGetInOutBuffer(Request, &input, &output));
    if (!buffer || input < sizeof(WDI_MESSAGE_HEADER)) {
        WifiRequestComplete(Request, STATUS_INVALID_PARAMETER, 0);
        return;
    }
    WDI_MESSAGE_HEADER header;
    RtlCopyMemory(&header, buffer, sizeof(header));
    if (message == WDI_ABORT_TASK) {
        if (output < sizeof(header)) {
            WifiRequestSetBytesNeeded(Request, sizeof(header));
            WifiRequestComplete(Request, STATUS_BUFFER_OVERFLOW, 0);
            return;
        }
        AIC_WIFICX_ABORT abort;
        NTSTATUS status = AicWifiCxDecodeAbort(buffer + sizeof(header), input - sizeof(header),
                                               AIC_WIFICX_OID_SCAN, &abort);
        if (status == STATUS_SUCCESS) {
            status = AicWifiCxScanCancel(&Task->Scan, abort.PortId, abort.TransactionId);
            if (status == STATUS_PENDING || status == STATUS_CANCELLED) status = STATUS_SUCCESS;
        }
        header.Status = ScanStatus(status);
        header.Reserved = 0;
        RtlCopyMemory(buffer, &header, sizeof(header));
        WifiRequestComplete(Request, STATUS_SUCCESS, sizeof(header));
        if (Task->Scan.CompletionReady) FinishRequest(Task);
        return;
    }
    if (header.PortId != StationPort || !Run || Task->Completion) {
        WifiRequestComplete(Request, STATUS_INVALID_DEVICE_STATE, 0);
        return;
    }
    constexpr UINT replyBytes = sizeof(WDI_MESSAGE_HEADER) + 8;
    if (output < replyBytes) {
        WifiRequestSetBytesNeeded(Request, replyBytes);
        WifiRequestComplete(Request, STATUS_BUFFER_OVERFLOW, 0);
        return;
    }
    WDFMEMORY completion;
    NTSTATUS status = WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'sDiA',
                                      sizeof(WDI_MESSAGE_HEADER), &completion, nullptr);
    if (NT_SUCCESS(status)) {
        status = AicWifiCxScanEnterRequest(&Task->Scan, Run, buffer, input, ReceivedMs, Storage, Capacity);
        if (status == STATUS_SUCCESS) {
            Task->Device = Device;
            Task->PendingStart = Request;
            Task->Completion = completion;
            Task->Storage = Storage;
            Task->LostResults = false;
            return;
        }
        WdfObjectDelete(completion);
    }
    WifiRequestComplete(Request, status, 0);
}

NTSTATUS AicWifiCxServiceScanRequest(AIC_WIFICX_SCAN_REQUEST *Task, PMDL TxMdl, AIC_D80_READ_CLOCK Clock,
                                    AIC_D80_GET_RX_MDL GetRxMdl, AIC_WIFICX_LINK_QUALITY LinkQuality,
                                    void *Context, AIC_D80_IO_RESULT *Io)
{
    if (!Task->Completion || !Task->Scan.Run) return STATUS_NO_MORE_ENTRIES;
    size_t bytes;
    const auto run = Task->Scan.Run;
    const NTSTATUS status = AicWifiCxScanStep(&Task->Scan, TxMdl, Clock, GetRxMdl, LinkQuality, Context, Io, &bytes);
    if (Task->PendingStart && run->ScanPhase == AicD80ScanAwaitRx) {
        const auto request = Task->PendingStart;
        Task->PendingStart = nullptr;
        ReplyStarted(request);
    }
    if (!Task->PendingStart && bytes && !Task->LostResults) {
        WDFMEMORY data;
        PVOID dest;
        if (NT_SUCCESS(WdfMemoryCreate(WDF_NO_OBJECT_ATTRIBUTES, NonPagedPoolNx, 'sDiA', bytes, &data, &dest))) {
            RtlCopyMemory(dest, Task->Storage, bytes);
            WifiDeviceReceiveIndication(Task->Device, WDI_INDICATION_BSS_ENTRY_LIST, data);
            WdfObjectDelete(data);
        } else {
            Task->LostResults = true;
        }
    }
    if (Task->Scan.CompletionReady) FinishRequest(Task);
    return status;
}

void AicWifiCxDiscardScanRequest(AIC_WIFICX_SCAN_REQUEST *Task)
{
    AicWifiCxScanClearOpenTargets(&Task->Scan);
    if (!Task->Completion) return;
    if (Task->Scan.Run) {
        Task->Scan.Run->ScanPhase = AicD80ScanFailed;
        Task->Scan.Run = nullptr;
        (void)AicWifiCxBssBatchFinish(&Task->Scan.Batch, 0, nullptr);
    }
    Task->LostResults = false;
    Task->Scan.CompletionReady = TRUE;
    Task->Scan.CompletionStatus = STATUS_CANCELLED;
    FinishRequest(Task);
}
