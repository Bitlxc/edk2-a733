#include "aic_wificx_assoc.h"
#include "aic_wificx_caps.h"

namespace {
constexpr uint16_t ParamsBytes = 48;
constexpr uint16_t ResultBytes = 4 + 6 + 4 + ParamsBytes + 4 + 4;
static_assert(sizeof(WDI_MESSAGE_HEADER) == 16);
static_assert(AicWifiCxAssocMessageBytes == sizeof(WDI_MESSAGE_HEADER) + 4 + ResultBytes);

void Put16(uint8_t *&p, uint16_t value)
{
    *p++ = static_cast<uint8_t>(value);
    *p++ = static_cast<uint8_t>(value >> 8);
}

void Put32(uint8_t *&p, uint32_t value)
{
    Put16(p, static_cast<uint16_t>(value));
    Put16(p, static_cast<uint16_t>(value >> 16));
}

void PutTlv(uint8_t *&p, uint16_t type, uint16_t size)
{
    Put16(p, type);
    Put16(p, size);
}

}

size_t AicWifiCxEncodeAssociation(uint16_t Port, uint32_t IhvId,
                                  const AIC_D80_OPEN_TARGET *Target, const AIC_D80_OPEN_LINK *Link,
                                  WDI_PHY_TYPE Phy, uint8_t *Buffer, size_t Capacity)
{
    if (Port == WDI_PORT_ID_ADAPTER || !Target || !Link || !Buffer || Capacity < AicWifiCxAssocMessageBytes ||
        !AicD80IsUnicastMac(Target->Bssid) || !AicD80ValidateScanChannels(&Target->Channel, 1)) return 0;
    const bool succeeded = Link->StatusCode == 0;
    if (succeeded ? (!AicWifiCxPhyFitsBand(Target->Channel.Band, Phy) || Link->Qos > 1) :
                    (Phy != WDI_PHY_TYPE_UNKNOWN)) return 0;

    auto p = Buffer;
    Put16(p, Port);
    Put16(p, 0);
    Put32(p, 0); // The association outcome belongs inside the TLV.
    Put32(p, WDI_TRANSACTION_ID_UNSOLICIT);
    Put32(p, IhvId);
    PutTlv(p, WDI_TLV_ASSOCIATION_RESULT, ResultBytes);
    PutTlv(p, WDI_TLV_BSSID, 6);
    for (const auto octet : Target->Bssid) *p++ = octet;
    PutTlv(p, WDI_TLV_ASSOCIATION_RESULT_PARAMETERS, ParamsBytes);
    Put32(p, succeeded ? WDI_ASSOC_STATUS_SUCCESS : WDI_ASSOC_STATUS_FAILURE);
    Put32(p, Link->StatusCode); // Firmware does not distinguish auth and assoc rejection here.
    *p++ = 0; // Fresh association, not reassociation.
    Put32(p, succeeded ? WDI_AUTH_ALGO_80211_OPEN : 0);
    Put32(p, WDI_CIPHER_ALGO_NONE);
    Put32(p, WDI_CIPHER_ALGO_NONE);
    Put32(p, WDI_CIPHER_ALGO_NONE);
    *p++ = 0; // No ISO L2 bridging claim.
    *p++ = 0; // No separate port authorization performed.
    *p++ = succeeded ? Link->Qos : 0;
    Put32(p, WDI_DS_UNKNOWN);
    Put32(p, 0); // No association comeback time available.
    Put32(p, !succeeded ? WDI_BAND_ID_UNKNOWN :
        Target->Channel.Band == 0 ? WDI_BAND_ID_2400 : WDI_BAND_ID_5000);
    Put32(p, 0); // No additional IHV status.
    Put32(p, WDI_DISABLE_DATA_PATH_OFFLOADS_SCENARIO_NONE);
    PutTlv(p, WDI_TLV_PHY_TYPE_LIST, 4);
    Put32(p, Phy);
    return static_cast<size_t>(p - Buffer);
}

size_t AicWifiCxEncodeDisassociation(uint16_t Port, uint32_t IhvId, const uint8_t *Bssid,
                                     uint8_t *Buffer, size_t Capacity)
{
    if (Port == WDI_PORT_ID_ADAPTER || !Bssid || !Buffer || Capacity < AicWifiCxDisassocMessageBytes ||
        !AicD80IsUnicastMac(Bssid)) return 0;
    auto p = Buffer;
    Put16(p, Port);
    Put16(p, 0);
    Put32(p, 0);
    Put32(p, WDI_TRANSACTION_ID_UNSOLICIT);
    Put32(p, IhvId);
    PutTlv(p, WDI_TLV_DISASSOCIATION_INDICATION_PARAMETERS, 10);
    for (unsigned i = 0; i < 6; ++i) *p++ = Bssid[i];
    Put32(p, WDI_ASSOC_STATUS_DISASSOCIATE_UNABLE_TO_MAINTAIN);
    return static_cast<size_t>(p - Buffer);
}
