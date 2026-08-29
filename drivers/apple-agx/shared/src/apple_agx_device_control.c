#include "apple_agx_device_control.h"

#define APPLE_AGX_DEVICE_CONTROL_INIT_TYPE 0x1au
#define APPLE_AGX_DEVICE_CONTROL_UPDATE_IDLE_TIMESTAMP_TYPE 0x23u

static unsigned char AppleAgxDeviceControlDestinationIsZero(
    const unsigned char *Destination, unsigned int DestinationSize) {
  unsigned int index;
  for (index = 0u; index < DestinationSize; ++index) {
    if (Destination[index] != 0u)
      return 0u;
  }
  return 1u;
}

static APPLE_AGX_DEVICE_CONTROL_RESULT AppleAgxDeviceControlEncode(
    unsigned int Type, unsigned char *Destination,
    unsigned int DestinationSize) {
  if (Destination == 0)
    return AppleAgxDeviceControlResultInvalidArgument;
  if (DestinationSize != APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE)
    return AppleAgxDeviceControlResultDestinationSize;
  if (AppleAgxDeviceControlDestinationIsZero(Destination,
                                              DestinationSize) == 0u)
    return AppleAgxDeviceControlResultDestinationNotZero;
  if (J313_AGX_G2_DEVCTRL_RING_SIZE !=
          APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE *
              APPLE_AGX_DEVICE_CONTROL_ENTRY_COUNT ||
      J313_AGX_G2_CHANNEL_STATE_STRIDE != 0x30u)
    return AppleAgxDeviceControlResultUnsupportedVersion;

  Destination[0] = (unsigned char)(Type & 0xffu);
  Destination[1] = (unsigned char)((Type >> 8u) & 0xffu);
  Destination[2] = (unsigned char)((Type >> 16u) & 0xffu);
  Destination[3] = (unsigned char)((Type >> 24u) & 0xffu);
  return AppleAgxDeviceControlResultOk;
}

APPLE_AGX_DEVICE_CONTROL_RESULT AppleAgxDeviceControlEncodeInitG13V13_5(
    unsigned char *Destination, unsigned int DestinationSize) {
  return AppleAgxDeviceControlEncode(APPLE_AGX_DEVICE_CONTROL_INIT_TYPE,
                                     Destination, DestinationSize);
}

APPLE_AGX_DEVICE_CONTROL_RESULT
AppleAgxDeviceControlEncodeUpdateIdleTimestampG13V13_5(
    unsigned char *Destination, unsigned int DestinationSize) {
  return AppleAgxDeviceControlEncode(
      APPLE_AGX_DEVICE_CONTROL_UPDATE_IDLE_TIMESTAMP_TYPE, Destination,
      DestinationSize);
}

APPLE_AGX_DEVICE_CONTROL_RESULT
AppleAgxDeviceControlPlanPublicationG13V13_5(
    unsigned int CurrentWritePointer,
    APPLE_AGX_DEVICE_CONTROL_PUBLICATION *Publication) {
  unsigned long long doorbell;

  if (Publication == 0)
    return AppleAgxDeviceControlResultInvalidArgument;
  if (CurrentWritePointer >= APPLE_AGX_DEVICE_CONTROL_ENTRY_COUNT)
    return AppleAgxDeviceControlResultPointer;
  if (J313_AGX_G2_DEVCTRL_RING_SIZE !=
          APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE *
              APPLE_AGX_DEVICE_CONTROL_ENTRY_COUNT ||
      J313_AGX_G2_CHANNEL_STATE_STRIDE != 0x30u)
    return AppleAgxDeviceControlResultUnsupportedVersion;

  doorbell =
      AppleAgxRtkitDoorbell(APPLE_AGX_DEVICE_CONTROL_DOORBELL_CHANNEL);
  if (doorbell == APPLE_AGX_RTKIT_INVALID_MESSAGE)
    return AppleAgxDeviceControlResultUnsupportedVersion;

  Publication->SlotOffset =
      CurrentWritePointer * APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE;
  Publication->NextWritePointer =
      (CurrentWritePointer + 1u) % APPLE_AGX_DEVICE_CONTROL_ENTRY_COUNT;
  Publication->StateReadPointerOffset =
      APPLE_AGX_DEVICE_CONTROL_STATE_READ_POINTER_OFFSET;
  Publication->StateWritePointerOffset =
      APPLE_AGX_DEVICE_CONTROL_STATE_WRITE_POINTER_OFFSET;
  Publication->DoorbellEndpoint =
      APPLE_AGX_DEVICE_CONTROL_DOORBELL_ENDPOINT;
  Publication->DoorbellChannel =
      APPLE_AGX_DEVICE_CONTROL_DOORBELL_CHANNEL;
  Publication->DoorbellMessage = doorbell;
  return AppleAgxDeviceControlResultOk;
}

