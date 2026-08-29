#include "apple_agx_device_control.h"

#include <assert.h>

static void expect_zero_tail(const unsigned char *message) {
  unsigned int index;
  for (index = 4u; index < APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE; ++index)
    assert(message[index] == 0u);
}

static void test_exact_g13_v13_5_messages(void) {
  unsigned char init[APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE] = {0};
  unsigned char idle[APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE] = {0};

  assert(AppleAgxDeviceControlEncodeInitG13V13_5(init, sizeof(init)) ==
         AppleAgxDeviceControlResultOk);
  assert(init[0] == 0x1au && init[1] == 0u && init[2] == 0u &&
         init[3] == 0u);
  expect_zero_tail(init);

  assert(AppleAgxDeviceControlEncodeUpdateIdleTimestampG13V13_5(
             idle, sizeof(idle)) == AppleAgxDeviceControlResultOk);
  assert(idle[0] == 0x23u && idle[1] == 0u && idle[2] == 0u &&
         idle[3] == 0u);
  expect_zero_tail(idle);
}

static void test_encoder_is_fail_closed(void) {
  unsigned char message[APPLE_AGX_DEVICE_CONTROL_MESSAGE_SIZE] = {0};

  assert(AppleAgxDeviceControlEncodeInitG13V13_5(0, sizeof(message)) ==
         AppleAgxDeviceControlResultInvalidArgument);
  assert(AppleAgxDeviceControlEncodeInitG13V13_5(
             message, sizeof(message) - 1u) ==
         AppleAgxDeviceControlResultDestinationSize);
  message[9] = 1u;
  assert(AppleAgxDeviceControlEncodeInitG13V13_5(
             message, sizeof(message)) ==
         AppleAgxDeviceControlResultDestinationNotZero);
  assert(message[9] == 1u);
}

static void test_exact_ring_publication_plan(void) {
  APPLE_AGX_DEVICE_CONTROL_PUBLICATION plan;

  assert(AppleAgxDeviceControlPlanPublicationG13V13_5(0u, &plan) ==
         AppleAgxDeviceControlResultOk);
  assert(plan.SlotOffset == 0u);
  assert(plan.NextWritePointer == 1u);
  assert(plan.StateReadPointerOffset == 0u);
  assert(plan.StateWritePointerOffset == 0x20u);
  assert(plan.DoorbellEndpoint == 0x21u);
  assert(plan.DoorbellChannel == 0x11u);
  assert(plan.DoorbellMessage == 0x0083000000000011ULL);

  assert(AppleAgxDeviceControlPlanPublicationG13V13_5(255u, &plan) ==
         AppleAgxDeviceControlResultOk);
  assert(plan.SlotOffset == 255u * 0x30u);
  assert(plan.NextWritePointer == 0u);

  assert(AppleAgxDeviceControlPlanPublicationG13V13_5(256u, &plan) ==
         AppleAgxDeviceControlResultPointer);
  assert(AppleAgxDeviceControlPlanPublicationG13V13_5(0u, 0) ==
         AppleAgxDeviceControlResultInvalidArgument);
}

int main(void) {
  test_exact_g13_v13_5_messages();
  test_encoder_is_fail_closed();
  test_exact_ring_publication_plan();
  return 0;
}

