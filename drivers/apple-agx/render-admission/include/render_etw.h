#ifndef APPLE_AGX_RENDER_ETW_H
#define APPLE_AGX_RENDER_ETW_H

/* T1 (gpu-line-etw-provider-plan.md): the KMD's TraceLogging provider.
 *
 * Name "AppleAgx.Kmd"; its GUID is the ETW name hash of the name (the
 * EventSource/TraceLogging convention, the same algorithm that gives the
 * "MyProvider" example GUID in TraceLoggingProvider.h), so a session can
 * enable it by GUID or as *AppleAgx.Kmd. tools/agx_etw_schema.py holds the
 * same text; tests/test_etw_provider_contract.py recomputes the hash.
 *
 * Contract (winsdk26100 TraceLoggingProvider.h, Learn "TraceLogging for
 * kernel-mode drivers", nf-wdm-etwwritetransfer):
 * - register/unregister are _IRQL_requires_max_(PASSIVE_LEVEL): DriverEntry
 *   registers, DxgkDdiUnload and a failed DxgkInitialize unregister;
 * - a failed registration is ignored: writes and the unregister of an
 *   unregistered handle are no-ops;
 * - events are written at PASSIVE only, from nonpaged payloads; nothing in
 *   the ISR/DPC call closure calls into this file (the contract test walks
 *   that closure).
 * TraceLoggingProvider.h is included only by etw_windows.c, so host tests of
 * the other sources need no ETW stubs. */
#define ADMISSION_ETW_PROVIDER_NAME "AppleAgx.Kmd"
#define ADMISSION_ETW_PROVIDER_GUID_TEXT "16ed8006-3c68-5e2f-b2d9-d87295371a1b"
/* Every event: level VERBOSE, keyword JobTiming (Learn: always a non-zero
 * level and keyword). */
#define ADMISSION_ETW_LEVEL 5u
#define ADMISSION_ETW_KEYWORD_JOB_TIMING 0x1ull

void AdmissionEtwRegister(void);
void AdmissionEtwUnregister(void);
/* 1 while a session enables level ADMISSION_ETW_LEVEL, keyword JobTiming. */
int AdmissionEtwJobTimingEnabled(void);

#endif
