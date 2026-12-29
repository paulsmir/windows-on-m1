/* Host stand-in for the few kernel names the VHF front end uses (tests only). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define VOID void
#define TRUE 1
#define FALSE 0
#define NTAPI
typedef uint8_t UCHAR, BOOLEAN, *PUCHAR;
typedef char CHAR;
typedef uint16_t USHORT, WCHAR;
typedef uint32_t ULONG, *PULONG;
typedef int32_t LONG, NTSTATUS, *PLONG;
typedef int64_t LONGLONG, LONG64;
typedef uint64_t ULONGLONG, ULONG_PTR, KSPIN_LOCK;
typedef size_t SIZE_T;
typedef void *PVOID, *PDEVICE_OBJECT, *PDRIVER_OBJECT;
typedef const WCHAR *PCWSTR;
typedef union { LONGLONG QuadPart; } PHYSICAL_ADDRESS;
typedef struct { USHORT Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
typedef struct { ULONG Data1; USHORT Data2, Data3; UCHAR Data4[8]; } GUID;
typedef NTSTATUS DRIVER_INITIALIZE(PDRIVER_OBJECT, UNICODE_STRING *);

#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0)
#define STATUS_INVALID_PARAMETER ((NTSTATUS)0xC000000Du)
#define STATUS_DEVICE_NOT_READY ((NTSTATUS)0xC00000A3u)
#define STATUS_DEVICE_BUSY ((NTSTATUS)0x80000011u)
#define STATUS_INVALID_BUFFER_SIZE ((NTSTATUS)0xC0000206u)
#define RtlZeroMemory(p, n) memset((p), 0, (n))
#define RtlCopyMemory(d, s, n) memcpy((d), (s), (n))
#define InterlockedIncrement64(p) (++*(p))
