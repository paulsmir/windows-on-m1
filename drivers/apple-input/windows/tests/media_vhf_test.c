/*
 * Runs vhf_keyboard.c and vhf_frontend.c on the host against a scripted VHF:
 * descriptor fallback, refused media reports, stop with a media key held.
 */
#include <stdio.h>
#include <stdlib.h>
#include "apple_input_device.h"

static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

/* ---- scripted VHF and framework ---- */
static AI_DEVICE_CONTEXT ctx;
static uint8_t hardware[512];
static size_t hardware_length;
static int create_fail, start_fail;             /* fail while extended */
static int refuse;                              /* refuse this many submits */
static int live, creates, deletes, held_lock;
static size_t published;
static uint8_t log_reports[64][16];
static int log_count, deleted_at;
static LONGLONG timer_due;
static ULONG media_state = 0xFFFFFFFFu;

PDEVICE_OBJECT WdfDeviceWdmGetDeviceObject(WDFDEVICE d) { return d; }
NTSTATUS WdfWaitLockAcquire(WDFWAITLOCK l, LONGLONG *t) { (void)l; (void)t; CHECK(!held_lock); held_lock = 1; return 0; }
VOID WdfWaitLockRelease(WDFWAITLOCK l) { (void)l; CHECK(held_lock); held_lock = 0; }
BOOLEAN WdfTimerStart(WDFTIMER t, LONGLONG due) { (void)t; timer_due = due; return FALSE; }
BOOLEAN WdfTimerStop(WDFTIMER t, BOOLEAN w) { (void)t; CHECK(!(w && held_lock)); timer_due = 0; return TRUE; }
void *WdfTimerGetParentObject(WDFTIMER t) { (void)t; return &ctx; }
PAI_DEVICE_CONTEXT AiGetDeviceContext(WDFDEVICE d) { (void)d; return &ctx; }
NTSTATUS VhfCreate(VHF_CONFIG *c, VHFHANDLE *h)
{
    creates++;
    published = c->ReportDescriptorLength;
    if (create_fail && published > hardware_length)
        return STATUS_INVALID_PARAMETER;
    live++;
    *h = &live;
    return 0;
}
NTSTATUS VhfStart(VHFHANDLE h)
{
    (void)h;
    return start_fail && published > hardware_length ? STATUS_INVALID_BUFFER_SIZE : 0;
}
VOID VhfDelete(VHFHANDLE h, BOOLEAN w) { (void)h; CHECK(w); live--; deletes++; deleted_at = log_count; }
NTSTATUS VhfReadReportSubmit(VHFHANDLE h, PHID_XFER_PACKET p)
{
    CHECK(h && live == 1);
    if (refuse) { refuse--; return STATUS_DEVICE_BUSY; }
    memcpy(log_reports[log_count++ % 64], p->reportBuffer, p->reportBufferLen);
    return 0;
}
VOID AiMediaRecordState(PAI_DEVICE_CONTEXT c, ULONG v) { (void)c; media_state = v; }
NTSTATUS AiTrackpadVhfStart(PAI_DEVICE_CONTEXT c) { (void)c; return 0; }
NTSTATUS AiTrackpadVhfSubmit(PAI_DEVICE_CONTEXT c, const UCHAR *r, SIZE_T n) { (void)c; (void)r; (void)n; return 0; }
VOID AiTrackpadVhfStop(PAI_DEVICE_CONTEXT c) { (void)c; }

/* ---- helpers ---- */
static void begin(void)
{
    memset(&ctx, 0, sizeof(ctx));
    ctx.Device = &ctx;
    ctx.FrontendLock = &ctx;
    ctx.PublishKeyboard = TRUE;
    ctx.MediaKeys = TRUE;
    ctx.Descriptors.keyboard.valid = true;
    ctx.Descriptors.keyboard.device = 1;
    ctx.Descriptors.keyboard.length = (uint16_t)hardware_length;
    memcpy(ctx.Descriptors.keyboard.bytes, hardware, hardware_length);
    CHECK(ai_hid_input_contract_parse(hardware, hardware_length, &ctx.KeyboardInputContract) == AI_OK);
    create_fail = start_fail = refuse = live = creates = deletes = held_lock = log_count = 0;
    deleted_at = -1;
    timer_due = 0;
    media_state = 0xFFFFFFFFu;
}
static const UCHAR *key(int fn, uint8_t usage)
{
    static UCHAR out[AI_HOTKEY_MAX_REPORT];
    UCHAR in[10] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    in[3] = usage;
    in[9] = (UCHAR)(fn ? 2 : 0);
    if (AiKeyboardFilterMedia(&ctx, in, sizeof(in), out) == in)
        memcpy(out, in, sizeof(in));
    return out;
}
static bool last(unsigned usage)
{
    const uint8_t *r = log_reports[(log_count - 1) % 64];
    return log_count > 0 && r[0] == ctx.MediaMap.report_id && r[1] == (usage & 0xFF) && r[2] == usage >> 8;
}
static void tick(void)
{
    CHECK(timer_due < 0);
    timer_due = 0;
    AiMediaRetryTimer(&ctx);
}

/* ---- tests ---- */
static void test_normal(void)
{
    begin();
    CHECK(NT_SUCCESS(AiVhfFrontendStart(&ctx)));
    CHECK(creates == 1 && published == hardware_length + AI_MEDIA_COLLECTION_SIZE && media_state == 1);
    key(1, 0x43);
    CHECK(log_count == 1 && last(0xE2));
    key(1, 0);
    CHECK(log_count == 2 && last(0) && timer_due == 0);
    AiVhfFrontendStop(&ctx);
    CHECK(log_count == 2 && live == 0);
    begin();
    ctx.MediaKeys = FALSE;
    CHECK(NT_SUCCESS(AiVhfFrontendStart(&ctx)));
    CHECK(published == hardware_length && media_state == 0);
}
static void test_descriptor_fallback(int at_start)
{
    begin();
    if (at_start) start_fail = 1; else create_fail = 1;
    CHECK(NT_SUCCESS(AiVhfFrontendStart(&ctx)));
    CHECK(creates == 2 && live == 1 && published == hardware_length);
    CHECK(deletes == at_start);
    CHECK(ctx.KeyboardVhfState == AiVhfRunning && !ctx.MediaMap.valid);
    CHECK(media_state == (ULONG)(at_start ? STATUS_INVALID_BUFFER_SIZE : STATUS_INVALID_PARAMETER));
    CHECK(key(1, 0x43)[3] == 0x43 && log_count == 0);   /* plain F10 again */
}
static void test_refused_press(void)
{
    begin();
    AiVhfFrontendStart(&ctx);
    refuse = 1;
    key(1, 0x45);
    CHECK(log_count == 0 && timer_due < 0);
    CHECK(ctx.Diagnostics.KeyboardVhfSubmissionFailureCount == 1);
    key(1, 0x45);                                       /* next keyboard report */
    CHECK(log_count == 1 && last(0xE9));
    key(0, 0);
    CHECK(log_count == 2 && last(0));
    /* a refused press is replaced by its release */
    refuse = 1;
    key(1, 0x45);
    key(1, 0);
    CHECK(log_count == 3 && last(0));
    if (timer_due) tick();
    CHECK(log_count == 3 && timer_due == 0);
}
static void test_refused_release(void)
{
    int i;
    begin();
    AiVhfFrontendStart(&ctx);
    key(1, 0x45);
    refuse = 200;
    key(1, 0);                                          /* the last report */
    CHECK(log_count == 1);
    for (i = 0; i < 199; i++) tick();
    CHECK(log_count == 1 && timer_due <= -10000000);    /* slower, never given up */
    CHECK(ctx.Diagnostics.KeyboardVhfSubmissionFailureCount == 200);
    tick();
    CHECK(log_count == 2 && last(0) && timer_due == 0);
}
static void test_stop_with_key_held(void)
{
    begin();
    AiVhfFrontendStart(&ctx);
    key(1, 0x45);
    AiVhfFrontendStop(&ctx);
    CHECK(log_count == 2 && log_reports[1][1] == 0 && log_reports[1][2] == 0);
    CHECK(log_reports[1][0] == log_reports[0][0] && deleted_at == 2);
    CHECK(live == 0 && timer_due == 0);
    AiMediaRetryTimer(&ctx);                            /* a late timer */
    CHECK(log_count == 2 && timer_due == 0);
    /* release still refused when the device stops */
    AiVhfFrontendStart(&ctx);
    key(1, 0x45);
    refuse = 1;
    key(1, 0);
    AiVhfFrontendStop(&ctx);
    CHECK(log_count == 4 && log_reports[3][1] == 0 && timer_due == 0);
    AiVhfFrontendStart(&ctx);
    key(1, 0x45);                                       /* still held after restart */
    CHECK(log_count == 5 && last(0xE9));
    key(0, 0);
    CHECK(log_count == 6 && last(0));
}

int main(int argc, char **argv)
{
    FILE *f = argc == 2 ? fopen(argv[1], "rb") : NULL;
    if (!f) return 2;
    hardware_length = fread(hardware, 1, sizeof(hardware), f);
    fclose(f);
    test_normal();
    test_descriptor_fallback(0);
    test_descriptor_fallback(1);
    test_refused_press();
    test_refused_release();
    test_stop_with_key_held();
    if (failures) { fprintf(stderr, "media_vhf_test: %d failure(s)\n", failures); return 1; }
    printf("media_vhf_test: ok\n");
    return 0;
}
