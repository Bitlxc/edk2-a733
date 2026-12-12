#ifndef AIC_SDIO_CIS_H
#define AIC_SDIO_CIS_H

/* SDIO Simplified Specification 3.00: function-zero CIS window and tuples.
 * Keep reads bounded even if the card supplies a malformed tuple chain. */
#define AIC_SDIO_CIS_START 0x01000U
#define AIC_SDIO_CIS_END   0x18000U
#define AIC_SDIO_CIS_SPAN  4096U
#define AIC_SDIO_CIS_ITEMS 96U
#define AIC_SDIO_CIS_NULL  0x00U
#define AIC_SDIO_CIS_MANFID 0x20U
#define AIC_SDIO_CIS_TERMINATOR 0xFFU
#define AIC8800D80_FN1_ID  0xC8A10082U
#define AIC8800D80_FN2_ID  0xC8A10182U

/* Return zero for a failed byte read, leaving the transport status to the caller. */
typedef int (*AIC_SDIO_CIS_READ)(void *Context, unsigned int Address, unsigned char *Value);

typedef enum _AIC_SDIO_CIS_STATUS {
    AicCisFound,
    AicCisAbsent,
    AicCisInvalid,
    AicCisReadFailed
} AIC_SDIO_CIS_STATUS;

static __inline AIC_SDIO_CIS_STATUS
AicSdioFindManfid(AIC_SDIO_CIS_READ Read, void *Context, unsigned int Address, unsigned int *Id)
{
    unsigned int limit, item, index;
    unsigned char code, length, byte;
    unsigned int data = 0;

    *Id = 0;
    if (Address < AIC_SDIO_CIS_START || Address >= AIC_SDIO_CIS_END) return AicCisInvalid;
    limit = Address + AIC_SDIO_CIS_SPAN;
    if (limit > AIC_SDIO_CIS_END) limit = AIC_SDIO_CIS_END;

    for (item = 0; item < AIC_SDIO_CIS_ITEMS && Address < limit; ++item) {
        if (!Read(Context, Address++, &code)) return AicCisReadFailed;
        if (code == AIC_SDIO_CIS_TERMINATOR) return AicCisAbsent;
        if (code == AIC_SDIO_CIS_NULL) continue;
        if (Address == limit) return AicCisInvalid;
        if (!Read(Context, Address++, &length)) return AicCisReadFailed;
        if (length == AIC_SDIO_CIS_TERMINATOR) {
            return code == AIC_SDIO_CIS_MANFID ? AicCisInvalid : AicCisAbsent;
        }
        if (length > limit - Address) return AicCisInvalid;
        if (code == AIC_SDIO_CIS_MANFID) {
            if (length < 4) return AicCisInvalid;
            for (index = 0; index < 4; ++index) {
                if (!Read(Context, Address + index, &byte)) return AicCisReadFailed;
                data |= (unsigned int)byte << (8 * index);
            }
            *Id = (data << 16) | (data >> 16);
            return AicCisFound;
        }
        Address += length;
    }
    return AicCisInvalid;
}

#endif
