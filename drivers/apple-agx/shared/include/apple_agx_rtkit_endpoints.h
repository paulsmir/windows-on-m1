#ifndef APPLE_AGX_RTKIT_ENDPOINTS_H
#define APPLE_AGX_RTKIT_ENDPOINTS_H

/* RTKit system endpoints and message types: one table for the boot (which
 * endpoints are started), the orderly stop wait and the runtime drain (what
 * is answered). Sources: Asahi Linux drivers/soc/apple/rtkit.c
 * (APPLE_RTKIT_EP_*, APPLE_RTKIT_SYSLOG_TYPE GENMASK_ULL(59, 52),
 * APPLE_RTKIT_OSLOG_TYPE GENMASK_ULL(63, 56), APPLE_RTKIT_BUFFER_REQUEST 1,
 * APPLE_RTKIT_SYSLOG_LOG 5, APPLE_RTKIT_SYSLOG_INIT 8,
 * APPLE_RTKIT_CRASHLOG_CRASH 1, ioreport 0x8 / 0xc echoed) and m1n1
 * src/rtkit.c:25-31 (RTKIT_EP_*, incl. TRACEKIT 0xa), 630-634, 702-705. */
#define APPLE_AGX_RTKIT_EP_MANAGEMENT 0x0u
#define APPLE_AGX_RTKIT_EP_CRASHLOG 0x1u
#define APPLE_AGX_RTKIT_EP_SYSLOG 0x2u
#define APPLE_AGX_RTKIT_EP_DEBUG 0x3u
#define APPLE_AGX_RTKIT_EP_IOREPORT 0x4u
#define APPLE_AGX_RTKIT_EP_OSLOG 0x8u
#define APPLE_AGX_RTKIT_EP_TRACEKIT 0xau
/* The system endpoints the boot starts when advertised (StandardASC). */
#define APPLE_AGX_RTKIT_SYSTEM_ENDPOINTS_STARTED                                    \
  ((1u << APPLE_AGX_RTKIT_EP_CRASHLOG) | (1u << APPLE_AGX_RTKIT_EP_SYSLOG) |       \
   (1u << APPLE_AGX_RTKIT_EP_DEBUG) | (1u << APPLE_AGX_RTKIT_EP_IOREPORT) |        \
   (1u << APPLE_AGX_RTKIT_EP_OSLOG) | (1u << APPLE_AGX_RTKIT_EP_TRACEKIT))
#define APPLE_AGX_RTKIT_SYSTEM_TYPE(payload) ((unsigned int)(((payload) >> 52) & 0xffu))
#define APPLE_AGX_RTKIT_OSLOG_MSG_TYPE(payload) ((unsigned int)(((payload) >> 56) & 0xffu))
#define APPLE_AGX_RTKIT_TYPE_BUFFER_REQUEST 1u
#define APPLE_AGX_RTKIT_TYPE_CRASHLOG_CRASH 1u
#define APPLE_AGX_RTKIT_TYPE_SYSLOG_LOG 5u
#define APPLE_AGX_RTKIT_TYPE_SYSLOG_INIT 8u
#define APPLE_AGX_RTKIT_TYPE_IOREPORT_ACK_A 0x8u
#define APPLE_AGX_RTKIT_TYPE_IOREPORT_ACK_B 0xcu

typedef enum _APPLE_AGX_RTKIT_SYSTEM_ACTION {
  AppleAgxRtkitSystemNotSystem = 0, /* management or an application endpoint */
  AppleAgxRtkitSystemEcho,          /* reply with the same message on its endpoint */
  AppleAgxRtkitSystemSkipBuffer,    /* buffer request: no buffer to grant on this path */
  AppleAgxRtkitSystemSkipOther,     /* no reply in either reference, or unknown type */
  AppleAgxRtkitSystemCrashlog,      /* any crashlog-endpoint message: the caller decides */
} APPLE_AGX_RTKIT_SYSTEM_ACTION;

static __inline APPLE_AGX_RTKIT_SYSTEM_ACTION AppleAgxRtkitSystemClassify(
    unsigned int Endpoint, unsigned long long Payload) {
  const unsigned int type = APPLE_AGX_RTKIT_SYSTEM_TYPE(Payload);
  if (Endpoint >= 16u || ((1u << Endpoint) & APPLE_AGX_RTKIT_SYSTEM_ENDPOINTS_STARTED) == 0u)
    return AppleAgxRtkitSystemNotSystem;
  if (Endpoint == APPLE_AGX_RTKIT_EP_CRASHLOG) return AppleAgxRtkitSystemCrashlog;
  if (Endpoint == APPLE_AGX_RTKIT_EP_SYSLOG && type == APPLE_AGX_RTKIT_TYPE_SYSLOG_LOG)
    return AppleAgxRtkitSystemEcho;
  if (Endpoint == APPLE_AGX_RTKIT_EP_IOREPORT &&
      (type == APPLE_AGX_RTKIT_TYPE_IOREPORT_ACK_A || type == APPLE_AGX_RTKIT_TYPE_IOREPORT_ACK_B))
    return AppleAgxRtkitSystemEcho;
  if ((Endpoint == APPLE_AGX_RTKIT_EP_SYSLOG || Endpoint == APPLE_AGX_RTKIT_EP_IOREPORT) &&
      type == APPLE_AGX_RTKIT_TYPE_BUFFER_REQUEST)
    return AppleAgxRtkitSystemSkipBuffer;
  if (Endpoint == APPLE_AGX_RTKIT_EP_OSLOG &&
      APPLE_AGX_RTKIT_OSLOG_MSG_TYPE(Payload) == APPLE_AGX_RTKIT_TYPE_BUFFER_REQUEST)
    return AppleAgxRtkitSystemSkipBuffer;
  return AppleAgxRtkitSystemSkipOther;
}

#endif
