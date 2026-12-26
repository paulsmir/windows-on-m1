/* SPDX-License-Identifier: MIT */
/*
 * Portable DCP core: shared basics.
 *
 * Everything in drivers/apple-dcp/core is plain C without operating system
 * calls, register addresses or machine names.  Bytes that come from the
 * coprocessor or from a monitor are untrusted: every length and offset is
 * checked before use, and values are read once.
 */
#ifndef DCP_BASE_H
#define DCP_BASE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum DCP_STATUS {
  DcpOk = 0,
  DcpEmpty,       /* nothing to read */
  DcpFull,        /* no space now, try again after the peer has read */
  DcpBusy,        /* another call is outstanding on this channel */
  DcpTooSmall,    /* the caller's buffer is too small */
  DcpInvalid,     /* malformed or out-of-range data from the peer */
  DcpUnsupported, /* well formed, but not a version or type we know */
} DCP_STATUS;

static inline uint16_t DcpGet16(const uint8_t *p) {
  return (uint16_t)(p[0] | ((unsigned)p[1] << 8));
}

static inline uint32_t DcpGet32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static inline uint64_t DcpGet64(const uint8_t *p) {
  return (uint64_t)DcpGet32(p) | ((uint64_t)DcpGet32(p + 4) << 32);
}

static inline void DcpPut16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}

static inline void DcpPut32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static inline void DcpPut64(uint8_t *p, uint64_t v) {
  DcpPut32(p, (uint32_t)v);
  DcpPut32(p + 4, (uint32_t)(v >> 32));
}

/*
 * Index words in memory shared with the coprocessor: one aligned access, with
 * a barrier that also orders against a non-CPU observer (outer shareable).
 */
#if defined(_MSC_VER)
#include <intrin.h>
#if defined(_M_ARM64)
#define DCP_BARRIER() __dmb(_ARM64_BARRIER_OSH)
#else
#define DCP_BARRIER() _ReadWriteBarrier()
#endif
#elif defined(__aarch64__)
#define DCP_BARRIER() __asm__ __volatile__("dmb osh" : : : "memory")
#else
#define DCP_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

static inline uint32_t DcpSharedRead32(const uint8_t *p) {
  uint32_t v = *(const volatile uint32_t *)(const void *)p;
  DCP_BARRIER();
  return v;
}

static inline void DcpSharedWrite32(uint8_t *p, uint32_t v) {
  DCP_BARRIER();
  *(volatile uint32_t *)(void *)p = v;
}

#endif
