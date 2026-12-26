/*
 * h0log.h - one line per event into the Application log. The source is not registered, so the viewer
 * says that a description is missing; the line itself is shown. It survives a restart, which is what
 * the test needs. No line holds a SID, an account or template bytes.
 */
#ifndef H0LOG_H
#define H0LOG_H

#include <windows.h>
#include <stdarg.h>
#include <strsafe.h>

static __inline void H0Log(PCWSTR source, WORD type, PCWSTR format, ...)
{
#ifdef H0_NO_LOG /* the build machine's test program */
    UNREFERENCED_PARAMETER(source);
    UNREFERENCED_PARAMETER(type);
    UNREFERENCED_PARAMETER(format);
#else
    WCHAR text[256];
    PCWSTR lines[1] = { text };
    HANDLE log;
    va_list args;

    va_start(args, format);
    (void)StringCchVPrintfW(text, ARRAYSIZE(text), format, args); /* truncation is fine */
    va_end(args);
    log = RegisterEventSourceW(NULL, source);
    if (log != NULL) {
        (void)ReportEventW(log, type, 0, 1, NULL, 1, 0, lines, NULL);
        (void)DeregisterEventSource(log);
    }
#endif
}

#endif
