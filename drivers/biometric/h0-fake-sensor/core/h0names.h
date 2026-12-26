/* h0names.h - names shared by the sensor, the engine adapter and h0ctl. */
#ifndef H0NAMES_H
#define H0NAMES_H

#define H0_HARDWARE_ID L"Root\\H0FakeSensor"
/* One auto-reset event per finger. Created by the sensor; only SYSTEM and administrators may set it. */
#define H0_TOUCH_EVENT_FORMAT L"Global\\H0FakeSensorTouch%u"
#define H0_LOG_SENSOR L"H0FakeSensor"
#define H0_LOG_ENGINE L"H0FakeEngine"

/* {56725C54-8A8F-41FB-BE26-DFF31F35659C}: the vendor data format of our samples */
#define H0_FORMAT_GUID \
    { 0x56725c54, 0x8a8f, 0x41fb, { 0xbe, 0x26, 0xdf, 0xf3, 0x1f, 0x35, 0x65, 0x9c } }
/* {B37D304D-B4B0-492E-AE21-10671DFB3A19}: the engine adapter */
#define H0_ENGINE_GUID \
    { 0xb37d304d, 0xb4b0, 0x492e, { 0xae, 0x21, 0x10, 0x67, 0x1d, 0xfb, 0x3a, 0x19 } }

#endif
