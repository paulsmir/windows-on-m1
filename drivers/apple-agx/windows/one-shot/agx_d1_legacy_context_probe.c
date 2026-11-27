/* B23 D1 admission probe (architect order 2026-11-27, own experiment ID): does dxgkrnl admit a LegacyMode (non-virtual-
 * addressing) device and a non-virtual context on our GpuMmu adapter? Variant A: D3DKMTCreateDevice with LegacyMode=1, then
 * D3DKMTCreateContext on node 0 with a well-formed Win32 context blob (render_win32_transport.h ADMISSION_WIN32_CONTEXT_CREATE).
 * Variant B (control): the same without LegacyMode. One variant per run (argument A or B; none = usage, refused). Prints the
 * NTSTATUS values and the returned list sizes; after a successful CreateContext it prints AGX_D1_<v>_READY and holds the
 * context for HOLD_MS (stated in the output) so the bench can read the KMD context-input receipt
 * (AdmissionRecordGpuvaG3ContextInput -> Wom1G3ContextInput, one registry value overwritten by every CreateContext) while
 * this context is the last writer; then destroys everything. No allocation, no Render, no submit, no retry.
 * The receipt is corroboration only (Flags with VirtualAddressing clear, PrivDataSize = this blob's size as a fingerprint
 * against a DWM writer); "receipt not attributable" is a stated outcome. Bench order: B first, then A.
 * First line: the adapter; any non-AGX adapter is refused (EXP3024). Verdict: a variant-A context with a non-zero patch
 * location list (the non-VA shape the KMD returns, callbacks.c) = OPEN; a refusal = CLOSED (status named). On a driver with
 * the B23 fix, variant A must be refused by our KMD. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <string.h>
#include <dxgi.h>
#include <d3dkmthk.h>

#define AGX_VENDOR_ID 0x4c505041u
#define WIN32_CONTEXT_MAGIC 0x43574157u /* "WAWC", render_win32_transport.h */
#define WIN32_CONTEXT_VERSION 1u
#define HOLD_MS 8000u /* the bench reads the receipt during this window */
typedef struct { UINT32 Magic; UINT16 Version; UINT16 Bytes; UINT32 Generation; UINT32 Reserved; } WIN32_CONTEXT_CREATE;

static int find_agx(LUID *luid) {
  IDXGIFactory1 *f = NULL;
  IDXGIAdapter1 *a = NULL;
  int found = 0;
  if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) { puts("AGX_D1_ADAPTER none (CreateDXGIFactory1 failed)"); return 0; }
  printf("AGX_D1_ADAPTER");
  for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
    DXGI_ADAPTER_DESC1 d;
    if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d))) {
      printf(" [%u \"%ls\" vendor=0x%04x device=0x%04x%s]", i, d.Description, d.VendorId, d.DeviceId,
             d.VendorId == AGX_VENDOR_ID ? " AGX" : "");
      if (!found && d.VendorId == AGX_VENDOR_ID) { *luid = d.AdapterLuid; found = 1; }
    }
    IDXGIAdapter1_Release(a);
  }
  printf(" agx=%d\n", found);
  IDXGIFactory1_Release(f);
  return found;
}

/* one variant: open, create device (LegacyMode = legacy), create context on node 0 with the blob, destroy everything */
static void variant(const char *name, LUID luid, UINT legacy) {
  D3DKMT_OPENADAPTERFROMLUID open = {0};
  D3DKMT_CREATEDEVICE dev = {0};
  D3DKMT_CREATECONTEXT ctx = {0};
  WIN32_CONTEXT_CREATE blob = {WIN32_CONTEXT_MAGIC, WIN32_CONTEXT_VERSION, (UINT16)sizeof(WIN32_CONTEXT_CREATE), 1u, 0u};
  NTSTATUS so, sd = (NTSTATUS)-1, sc = (NTSTATUS)-1;
  open.AdapterLuid = luid;
  so = D3DKMTOpenAdapterFromLuid(&open);
  if (so == 0) {
    dev.hAdapter = open.hAdapter;
    dev.Flags.LegacyMode = legacy;
    sd = D3DKMTCreateDevice(&dev);
    if (sd == 0) {
      ctx.hDevice = dev.hDevice;
      ctx.NodeOrdinal = 0;
      ctx.EngineAffinity = 0;
      ctx.pPrivateDriverData = &blob;
      ctx.PrivateDriverDataSize = sizeof(blob);
      ctx.ClientHint = D3DKMT_CLIENTHINT_DX12;
      sc = D3DKMTCreateContext(&ctx);
    }
  }
  if (sc == 0) {
    printf("AGX_D1_%s_READY legacy=%u blob_bytes=%u hold_ms=%u (read the KMD context-input receipt now: expect PrivDataSize=%u)\n",
           name, legacy, (unsigned)sizeof(blob), HOLD_MS, (unsigned)sizeof(blob));
    fflush(stdout);
    Sleep(HOLD_MS);
  }
  printf("AGX_D1_%s legacy=%u open=0x%08lx create_device=0x%08lx create_context=0x%08lx alloc_list=%u patch_list=%u cmdbuf=%u\n",
         name, legacy, (unsigned long)so, (unsigned long)sd, (unsigned long)sc, ctx.AllocationListSize,
         ctx.PatchLocationListSize, ctx.CommandBufferSize);
  if (sc == 0) {
    D3DKMT_DESTROYCONTEXT dc = {0};
    dc.hContext = ctx.hContext;
    printf("AGX_D1_%s destroy_context=0x%08lx\n", name, (unsigned long)D3DKMTDestroyContext(&dc));
  }
  if (sd == 0) {
    D3DKMT_DESTROYDEVICE dd = {0};
    dd.hDevice = dev.hDevice;
    printf("AGX_D1_%s destroy_device=0x%08lx\n", name, (unsigned long)D3DKMTDestroyDevice(&dd));
  }
  if (so == 0) {
    D3DKMT_CLOSEADAPTER ca = {0};
    ca.hAdapter = open.hAdapter;
    D3DKMTCloseAdapter(&ca);
  }
  if (!legacy)
    printf("AGX_D1_CONTROL %s (an ordinary context's status and list sizes on this driver)\n", sc == 0 ? "created" : "refused");
  if (legacy)
    printf("AGX_D1_VERDICT_BASIS primary = create_context status + patch_list above; the KMD receipt read during READY is "
           "corroboration (VirtualAddressing clear, PrivDataSize=%u), or 'receipt not attributable'\n", (unsigned)sizeof(blob));
  if (legacy)
    printf("AGX_D1_VERDICT %s\n", sc == 0 ? (ctx.PatchLocationListSize ? "OPEN (non-VA context admitted: patch list returned)"
                                                                      : "ADMITTED_AS_VA (context created without a patch list)")
                                         : "CLOSED (variant A refused; status above)");
}

int main(int argc, char **argv) {
  LUID luid;
  if (argc != 2 || (strcmp(argv[1], "A") && strcmp(argv[1], "B"))) {
    puts("usage: agx_d1_legacy_context_probe A|B   (A = LegacyMode device, B = control; one variant per run; bench order B then A)");
    return 2;
  }
  if (!find_agx(&luid)) { puts("AGX adapter not found"); return 2; }
  variant(argv[1], luid, argv[1][0] == 'A' ? 1u : 0u);
  puts("AGX_D1_DONE");
  return 0;
}
