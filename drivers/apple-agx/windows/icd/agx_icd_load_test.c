/* Loads an OpenGL ICD by full path, as opengl32.dll does, and asks for the 19
 * driver exports. Prints for each architecture which DLL answers: through the
 * ARM64X forwarder AppleAgxOpenGL64.dll it must be AppleAgxOpenGLX64.dll in an
 * x64 process and AppleAgxOpenGLArm64.dll in an ARM64 one. No driver export is
 * called: no context, no GPU work.
 * Usage: agx_icd_load_test.exe <full path of the ICD> <expected file name> */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static const char *const names[] = {
  "DrvCopyContext", "DrvCreateContext", "DrvCreateLayerContext", "DrvDeleteContext",
  "DrvDescribeLayerPlane", "DrvDescribePixelFormat", "DrvGetLayerPaletteEntries",
  "DrvGetProcAddress", "DrvPresentBuffers", "DrvRealizeLayerPalette", "DrvReleaseContext",
  "DrvSetCallbackProcs", "DrvSetContext", "DrvSetLayerPaletteEntries", "DrvSetPixelFormat",
  "DrvShareLists", "DrvSwapBuffers", "DrvSwapLayerBuffers", "DrvValidateVersion"};

int main(int argc, char **argv) {
  if (argc != 3) return 2;
  HMODULE icd = LoadLibraryA(argv[1]);
  if (!icd) { printf("ICD_LOAD_FAIL error %lu\n", GetLastError()); return 1; }
  unsigned wrong = 0;
  for (unsigned i = 0; i < ARRAYSIZE(names); ++i) {
    char path[MAX_PATH] = "";
    FARPROC entry = GetProcAddress(icd, names[i]);
    HMODULE owner = NULL;
    if (entry && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)entry, &owner))
      GetModuleFileNameA(owner, path, MAX_PATH);
    const char *file = strrchr(path, '\\');
    if (!file || _stricmp(file + 1, argv[2])) {
      printf("WRONG %s: %s\n", names[i], entry ? path : "absent");
      ++wrong;
    } else if (!i) {
      printf("ANSWERS %s\n", path);
    }
  }
  printf("%s pointer %u bit, %u exports, %u wrong\n", wrong ? "ICD_LOAD_FAIL" : "ICD_LOAD_PASS",
         (unsigned)sizeof(void *) * 8u, (unsigned)ARRAYSIZE(names), wrong);
  return wrong ? 1 : 0;
}
