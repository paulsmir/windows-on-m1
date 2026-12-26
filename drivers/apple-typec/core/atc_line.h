/* SPDX-License-Identifier: MIT */
/*
 * The interrupt pin that the port controllers share.  It is level triggered
 * and stays active until every controller was asked over a slow bus, so it is
 * masked in between.  Another controller, one that this driver must not touch,
 * may hold it for ever; then the ports are read once per second instead.
 *
 * A port is a member from before its controller may use the pin until after it
 * may no longer.  Else the others would find a pin that nobody explains.
 *
 * Serialized by the interrupt's lock.  The caller changes the pin.
 */
#ifndef ATC_LINE_H
#define ATC_LINE_H

#include <stdbool.h>
#include <stdint.h>

#define ATC_LINE_FOREIGN_LIMIT 1000u /* calls in a row that are not this pin's */
#define ATC_LINE_EMPTY_LIMIT 8u      /* times in a row nobody had an event */
#define ATC_LINE_POLL 1000000u       /* microseconds */

typedef struct ATC_LINE {
  uint32_t Members; /* one bit per port */
  uint32_t Waiting; /* have not looked yet; the pin is masked */
  bool Found;
  uint32_t Foreign, Empty;
  bool Broken; /* masked until the next start */
} ATC_LINE;

typedef enum ATC_LINE_ACTION {
  AtcLineNothing = 0,
  AtcLineMask,
  AtcLineUnmask,
} ATC_LINE_ACTION;

static inline ATC_LINE_ACTION AtcLineJoin(ATC_LINE *line, uint32_t member) {
  bool first = line->Members == 0;

  if (first) {
    line->Waiting = line->Foreign = line->Empty = 0;
    line->Found = line->Broken = false;
  }
  line->Members |= member;
  return first ? AtcLineUnmask : AtcLineNothing;
}

/* The line fired; ours: the status bit of the pin was set.  Mask: also clear
 * that bit, then wake all members. */
static inline ATC_LINE_ACTION AtcLineFired(ATC_LINE *line, bool ours) {
  if (line->Members == 0)
    return AtcLineNothing;
  if (!ours) {
    if (!line->Broken && ++line->Foreign >= ATC_LINE_FOREIGN_LIMIT) {
      line->Broken = true;
      return AtcLineMask;
    }
    return AtcLineNothing;
  }
  line->Foreign = 0;
  line->Waiting = line->Members;
  line->Found = false;
  return AtcLineMask;
}

/* A member has asked its controller.  event: it had something. */
static inline ATC_LINE_ACTION AtcLineAsked(ATC_LINE *line, uint32_t member,
                                           bool event) {
  if ((line->Waiting & member) == 0)
    return AtcLineNothing;
  line->Waiting &= ~member;
  line->Found = line->Found || event;
  if (line->Waiting != 0)
    return AtcLineNothing;
  line->Empty = line->Found ? 0 : line->Empty + 1u;
  if (line->Empty >= ATC_LINE_EMPTY_LIMIT)
    line->Broken = true;
  return line->Broken ? AtcLineNothing : AtcLineUnmask;
}

/* Mask when the last one leaves. */
static inline ATC_LINE_ACTION AtcLineLeave(ATC_LINE *line, uint32_t member) {
  ATC_LINE_ACTION action = AtcLineAsked(line, member, true);

  line->Members &= ~member;
  return line->Members == 0 ? AtcLineMask : action;
}

/* Must the members look by themselves? */
static inline bool AtcLinePoll(const ATC_LINE *line) {
  return line->Broken || line->Waiting != 0;
}

#endif
