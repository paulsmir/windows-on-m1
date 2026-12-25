#include "agx_win32_kernel.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string.h>
#include "util/mesa-blake3.h"

/* Shader caches are keyed by this value, so it must change with the code.
 * The link time stamp and image size are not enough for reproducible links;
 * the executable sections are hashed too. They carry no base relocations on
 * arm64 and x64, so the value does not depend on the load address. */
bool
agx_win32_module_identity(uint8_t identity[32])
{
   HMODULE module = NULL;
   if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCWSTR)(uintptr_t)&agx_win32_module_identity,
                           &module))
      return false;

   const uint8_t *base = (const uint8_t *)module;
   const IMAGE_DOS_HEADER *dos = (const IMAGE_DOS_HEADER *)base;
   if (dos->e_magic != IMAGE_DOS_SIGNATURE)
      return false;
   const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(base + dos->e_lfanew);
   if (nt->Signature != IMAGE_NT_SIGNATURE)
      return false;

   blake3_hasher hasher;
   _mesa_blake3_init(&hasher);
   _mesa_blake3_update(&hasher, &nt->FileHeader.TimeDateStamp,
                       sizeof(nt->FileHeader.TimeDateStamp));
   _mesa_blake3_update(&hasher, &nt->OptionalHeader.SizeOfImage,
                       sizeof(nt->OptionalHeader.SizeOfImage));

   const IMAGE_SECTION_HEADER *section = IMAGE_FIRST_SECTION(nt);
   for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
      if (section[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)
         _mesa_blake3_update(&hasher, base + section[i].VirtualAddress,
                             section[i].Misc.VirtualSize);
   }

   blake3_hash hash;
   _mesa_blake3_final(&hasher, hash);
   memcpy(identity, hash, 32);
   return true;
}
