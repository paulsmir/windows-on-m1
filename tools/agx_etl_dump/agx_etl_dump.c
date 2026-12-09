/* T5 (gpu-line-etw-provider-plan.md): dump the AppleAgx events of an ETL.
 *
 * Learn names WPA, not tracerpt, as the TraceLogging viewer, so the K1
 * decoder reads this text instead (tools/agx_etw_frame_budget.py, format
 * "AGX_ETL_DUMP 1"):
 *   EVENT {<provider guid>} <event name> pid=<n> <Field>=<value> ...
 * one line per event of AppleAgx.Kmd / AppleAgx.Umd, array fields as
 * Name[i]=value, values decimal. Only the integer field types the two
 * providers write (UINT32/UINT64, also as HEX) are decoded; any other type
 * makes the dump fail (exit 3) rather than guess.
 *
 * Documented APIs only: OpenTraceW/ProcessTrace (PROCESS_TRACE_MODE_EVENT_
 * RECORD), TdhGetEventInformation, TdhGetPropertySize/TdhGetProperty.
 * TraceLogging events decode with DecodingSourceTlg: the event name is at
 * TaskNameOffset (tdh.h), also at EventNameOffset on Windows 10 1709+.
 *
 * T6 records one ETL per provider (one logman session each: the proven
 * "-p {GUID}" form; Learn leaves the -pf line format unstated), so several
 * ETLs are opened and ProcessTrace merges them in time order.
 * Build (builder, x64 Developer prompt):
 *   cl /nologo /W4 /WX /O2 agx_etl_dump.c tdh.lib advapi32.lib
 * Usage: agx_etl_dump.exe dump.txt kmd.etl [umd.etl ...]
 * Exit: 0 ok, 1 usage/open failure, 3 an undecodable AppleAgx event. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntrace.h>
#include <evntcons.h>
#include <tdh.h>
#include <stdio.h>
#include <stdlib.h>

/* tools/agx_etw_schema.py KMD_PROVIDER_GUID / UMD_PROVIDER_GUID */
static const GUID AgxKmdProvider = {0x16ed8006, 0x3c68, 0x5e2f,
    {0xb2, 0xd9, 0xd8, 0x72, 0x95, 0x37, 0x1a, 0x1b}};
static const GUID AgxUmdProvider = {0x860e899e, 0xfc8e, 0x53c7,
    {0xd0, 0xd9, 0x18, 0xe1, 0x0d, 0x6d, 0x87, 0xbe}};

static FILE *Out;
static unsigned long long Events, Failures;

static int PrintValue(PEVENT_RECORD record, PCWSTR name, ULONG index,
                      BOOL array, USHORT inType) {
  PROPERTY_DATA_DESCRIPTOR d;
  ULONG size = 0;
  BYTE buffer[8] = {0};
  unsigned long long value;
  ZeroMemory(&d, sizeof(d));
  d.PropertyName = (ULONGLONG)(ULONG_PTR)name;
  d.ArrayIndex = array ? index : ULONG_MAX;
  if (TdhGetPropertySize(record, 0, NULL, 1, &d, &size) != ERROR_SUCCESS)
    return 0;
  if ((inType == TDH_INTYPE_UINT32 || inType == TDH_INTYPE_HEXINT32) ? size != 4u
      : (inType == TDH_INTYPE_UINT64 || inType == TDH_INTYPE_HEXINT64) ? size != 8u
      : 1)
    return 0;
  if (TdhGetProperty(record, 0, NULL, 1, &d, size, buffer) != ERROR_SUCCESS)
    return 0;
  value = size == 4u ? *(const ULONG *)buffer : *(const ULONGLONG *)buffer;
  if (array)
    fprintf(Out, " %ls[%lu]=%llu", name, index, value);
  else
    fprintf(Out, " %ls=%llu", name, value);
  return 1;
}

static VOID WINAPI OnEvent(PEVENT_RECORD record) {
  const GUID *p = &record->EventHeader.ProviderId;
  PTRACE_EVENT_INFO info;
  ULONG size = 0, i, j;
  PCWSTR name;
  if (!IsEqualGUID(p, &AgxKmdProvider) && !IsEqualGUID(p, &AgxUmdProvider))
    return;
  if (TdhGetEventInformation(record, 0, NULL, NULL, &size) !=
      ERROR_INSUFFICIENT_BUFFER) {
    ++Failures;
    return;
  }
  info = (PTRACE_EVENT_INFO)malloc(size);
  if (info == NULL ||
      TdhGetEventInformation(record, 0, NULL, info, &size) != ERROR_SUCCESS) {
    free(info);
    ++Failures;
    return;
  }
  name = info->EventNameOffset ? (PCWSTR)((PBYTE)info + info->EventNameOffset)
       : info->TaskNameOffset ? (PCWSTR)((PBYTE)info + info->TaskNameOffset)
       : L"?";
  fprintf(Out, "EVENT {%08lx-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x} %ls pid=%lu",
          p->Data1, p->Data2, p->Data3, p->Data4[0], p->Data4[1], p->Data4[2],
          p->Data4[3], p->Data4[4], p->Data4[5], p->Data4[6], p->Data4[7], name,
          record->EventHeader.ProcessId);
  for (i = 0; i < info->TopLevelPropertyCount; ++i) {
    const EVENT_PROPERTY_INFO *prop = &info->EventPropertyInfoArray[i];
    PCWSTR field = (PCWSTR)((PBYTE)info + prop->NameOffset);
    BOOL array = (prop->Flags & (PropertyParamCount | PropertyParamFixedCount)) != 0 ||
                 prop->count > 1u;
    if ((prop->Flags & PropertyStruct) != 0 || (prop->Flags & PropertyParamCount) != 0) {
      ++Failures; /* the providers write fixed arrays of scalars only */
      continue;
    }
    for (j = 0; j < (array ? prop->count : 1u); ++j)
      if (!PrintValue(record, field, j, array, prop->nonStructType.InType))
        ++Failures;
  }
  fputc('\n', Out);
  ++Events;
  free(info);
}

#define AGX_ETL_MAX 8

int wmain(int argc, wchar_t **argv) {
  EVENT_TRACE_LOGFILEW log[AGX_ETL_MAX];
  TRACEHANDLE handle[AGX_ETL_MAX];
  ULONG status, count, i, lost = 0;
  if (argc < 3 || argc - 2 > AGX_ETL_MAX) {
    fwprintf(stderr, L"usage: agx_etl_dump dump.txt kmd.etl [umd.etl ...]\n");
    return 1;
  }
  count = (ULONG)(argc - 2);
  if (_wfopen_s(&Out, argv[1], L"w") != 0 || Out == NULL) {
    fwprintf(stderr, L"agx_etl_dump: cannot write %ls\n", argv[1]);
    return 1;
  }
  fprintf(Out, "AGX_ETL_DUMP 1\n");
  for (i = 0; i < count; ++i) {
    ZeroMemory(&log[i], sizeof(log[i]));
    log[i].LogFileName = argv[2 + i];
    log[i].ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD;
    log[i].EventRecordCallback = OnEvent;
    handle[i] = OpenTraceW(&log[i]);
    if (handle[i] == INVALID_PROCESSTRACE_HANDLE) {
      fwprintf(stderr, L"agx_etl_dump: OpenTraceW %ls %lu\n", argv[2 + i], GetLastError());
      while (i--)
        CloseTrace(handle[i]);
      fclose(Out);
      return 1;
    }
  }
  status = ProcessTrace(handle, count, NULL, NULL);
  for (i = 0; i < count; ++i) {
    lost += log[i].EventsLost;
    CloseTrace(handle[i]);
  }
  fclose(Out);
  fwprintf(stderr, L"agx_etl_dump: events=%llu failures=%llu status=%lu lost=%lu\n",
           Events, Failures, status, lost);
  if (status != ERROR_SUCCESS)
    return 1;
  return Failures ? 3 : 0;
}
