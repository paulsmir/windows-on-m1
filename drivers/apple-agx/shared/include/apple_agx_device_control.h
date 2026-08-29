#ifndef APPLE_AGX_DEVICE_CONTROL_H
#define APPLE_AGX_DEVICE_CONTROL_H

#include "apple_agx_rtkit.h"
#include "j313_agx_g2.generated.h"

/*
 * Exact J313 G13/V13_5 device-control contract mirrored from m1n1:
 * DeviceControlMsg is 0x30 bytes, the ring has 0x100 entries, channel state
 * stores READ_PTR at 0x00 and WRITE_PTR at 0x20, and channel 0x11 is kicked
 * through endpoint 0x21 after the write pointer is advanced.
 */
#define APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE 0x30u
#define APPLE_AGX_DEVICE_CONTROL_ENTRY_COUNT 0x100u
#define APPLE_AGX_DEVICE_CONTROL_STATE_READ_POINTER_OFFSET 0x00u
#define APPLE_AGX_DEVICE_CONTROL_STATE_WRITE_POINTER_OFFSET 0x20u
#define APPLE_AGX_DEVICE_CONTROL_DOORBELL_ENDPOINT 0x21u
#define APPLE_AGX_DEVICE_CONTROL_DOORBELL_CHANNEL 0x11u

typedef enum _APPLE_AGX_DEVICE_CONTROL_RESULT {
  AppleAgxDeviceControlResultOk = 0,
  AppleAgxDeviceControlResultInvalidArgument,
  AppleAgxDeviceControlResultUnsupportedVersion,
  AppleAgxDeviceControlResultDestinationSize,
  AppleAgxDeviceControlResultDestinationNotZero,
  AppleAgxDeviceControlResultPointer,
} APPLE_AGX_DEVICE_CONTROL_RESULT;

typedef struct _APPLE_AGX_DEVICE_CONTROL_PUBLICATION {
  unsigned int SlotOffset;
  unsigned int NextWritePointer;
  unsigned int StateReadPointerOffset;
  unsigned int StateWritePointerOffset;
  unsigned int DoorbellEndpoint;
  unsigned int DoorbellChannel;
  unsigned long long DoorbellMessage;
} APPLE_AGX_DEVICE_CONTROL_PUBLICATION;

APPLE_AGX_DEVICE_CONTROL_RESULT AppleAgxDeviceControlEncodeInitG13V13_5(
    unsigned char *Destination, unsigned int DestinationSize);
APPLE_AGX_DEVICE_CONTROL_RESULT
AppleAgxDeviceControlEncodeUpdateIdleTimestampG13V13_5(
    unsigned char *Destination, unsigned int DestinationSize);
APPLE_AGX_DEVICE_CONTROL_RESULT
AppleAgxDeviceControlPlanPublicationG13V13_5(
    unsigned int CurrentWritePointer,
    APPLE_AGX_DEVICE_CONTROL_PUBLICATION *Publication);

#endif /* APPLE_AGX_DEVICE_CONTROL_H */

