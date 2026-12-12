#pragma once

#include "aic_netcx_data_path.h"

// One round on the future adapter's exclusive passive SDIO scheduler.
// Both queue handles must remain referenced until the scheduler is joined.
// Report Result.Phase to the link-state owner; it does not indicate WLAN.
_IRQL_requires_(PASSIVE_LEVEL)
NTSTATUS AicNetCxServiceSdioQueues(NETPACKETQUEUE Rx, NETPACKETQUEUE Tx, AIC_D80_RUNTIME_D0 *Run,
                                 ULONGLONG RxDeadline, ULONGLONG TxTimeout, AIC_D80_READ_CLOCK Clock,
                                 AIC_D80_GET_RX_MDL GetRxMdl, AIC_D80_GET_RX_MDL GetTxMdl,
                                 PRKEVENT Stop, void *ClockContext, void *MdlContext, AIC_NETCX_DATA_RESULT *Result);
