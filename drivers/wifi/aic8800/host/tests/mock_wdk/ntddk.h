#ifndef A733_TEST_NTDDK_H
#define A733_TEST_NTDDK_H
#include <stddef.h>
#include <assert.h>
#include <stdint.h>
#include <string.h>
#ifndef _In_
#define _In_
#endif
#ifndef _Out_
#define _Out_
#endif
#ifndef _Inout_
#define _Inout_
#endif
#ifndef _Out_writes_bytes_
#define _Out_writes_bytes_(x)
#endif
#ifndef _In_reads_bytes_
#define _In_reads_bytes_(x)
#endif
#ifndef _Out_opt_
#define _Out_opt_
#endif
#ifndef _In_opt_
#define _In_opt_
#endif
#define UNREFERENCED_PARAMETER(x) ((void)(x))
typedef unsigned char UCHAR, BOOLEAN, *PUCHAR, *PBOOLEAN;
typedef unsigned short USHORT;
typedef unsigned long ULONG, *PULONG;
typedef long LONG, NTSTATUS;
typedef size_t SIZE_T;
typedef void VOID;
typedef void *PVOID;
/* Deterministic interleaving tests must never re-enter a held lock. */
typedef ULONG KSPIN_LOCK;
typedef UCHAR KIRQL;
static __inline void KeInitializeSpinLock(KSPIN_LOCK *lock) { *lock = 0; }
static __inline void KeAcquireSpinLockAtDpcLevel(KSPIN_LOCK *lock) { assert(!*lock); *lock = 1; }
static __inline void KeReleaseSpinLockFromDpcLevel(KSPIN_LOCK *lock) { assert(*lock); *lock = 0; }
static __inline void KeAcquireSpinLock(KSPIN_LOCK *lock, KIRQL *oldIrql)
{
    *oldIrql = 0;
    KeAcquireSpinLockAtDpcLevel(lock);
}
static __inline void KeReleaseSpinLock(KSPIN_LOCK *lock, KIRQL oldIrql)
{
    UNREFERENCED_PARAMETER(oldIrql);
    KeReleaseSpinLockFromDpcLevel(lock);
}
typedef struct { long long QuadPart; } PHYSICAL_ADDRESS;
#define RTL_NUMBER_OF(a) (sizeof(a)/sizeof((a)[0]))
#define TRUE 1
#define FALSE 0
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_PENDING ((NTSTATUS)0x103)
#define STATUS_MORE_PROCESSING_REQUIRED ((NTSTATUS)0xC0000016L)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000DL)
#define STATUS_NOT_SUPPORTED ((NTSTATUS)0xC00000BBL)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011L)
#define STATUS_INVALID_DEVICE_STATE ((NTSTATUS)0xC0000184L)
#define STATUS_IO_TIMEOUT ((NTSTATUS)0xC00000B5L)
#define STATUS_CRC_ERROR ((NTSTATUS)0xC000003FL)
#define STATUS_DEVICE_PROTOCOL_ERROR ((NTSTATUS)0xC00000B0L)
#define STATUS_CONNECTION_REFUSED ((NTSTATUS)0xC0000236L)
#define STATUS_IO_DEVICE_ERROR ((NTSTATUS)0xC0000185L)
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define RtlZeroMemory(d,n) memset((d),0,(n))
#define RtlCopyMemory(d,s,n) memcpy((d),(s),(n))
#define KeMemoryBarrier() ((void)0)
#define ReadAcquire(p) (*(p))
static __inline LONG InterlockedCompareExchange(volatile LONG *target, LONG value, LONG comparand)
{
    LONG previous = *target;
    if (previous == comparand) *target = value;
    return previous;
}
static __inline LONG InterlockedExchange(volatile LONG *target, LONG value)
{
    LONG previous = *target;
    *target = value;
    return previous;
}
static __inline LONG InterlockedOr(volatile LONG *target, LONG value)
{
    LONG previous = *target;
    *target = previous | value;
    return previous;
}
static __inline LONG InterlockedIncrement(volatile LONG *target)
{
    return ++*target;
}
ULONG A733TestReadRegister(volatile ULONG *address);
VOID A733TestWriteRegister(volatile ULONG *address, ULONG value);
VOID SdPortWait(ULONG microseconds);
#define READ_REGISTER_ULONG(p) A733TestReadRegister((volatile ULONG *)(p))
#define WRITE_REGISTER_ULONG(p,v) A733TestWriteRegister((volatile ULONG *)(p),(ULONG)(v))
#endif
