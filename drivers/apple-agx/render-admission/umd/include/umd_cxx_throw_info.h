/* Receipt-only decode of an MSVC C++ throw (exception code 0xE06D7363) for
 * the UMD's vectored C++-throw receipt. Pure C, no Windows headers, so the
 * host suite can compile it (tests/test_umd_cxx_throw_info.py).
 *
 * Record contract (Microsoft Learn, EXCEPTION_RECORD: NumberParameters is the
 * number of defined ExceptionInformation elements; Raymond Chen, "Decoding the
 * parameters of a thrown C++ exception (0xE06D7363)", The Old New Thing,
 * 2010-07-30): parameter 0 is the EH magic (0x19930520), 1 the thrown
 * object, 2 the throw information, 3 (64-bit only) the HINSTANCE of the
 * throwing module. Throw-information walk: the DWORD at +0x0C of the throw
 * information, then the DWORD at +4 twice, then skip two pointer-sized
 * fields (8 on 32-bit, 16 on 64-bit) to the decorated class name. On 64-bit
 * every link is an offset from parameter 3; on 32-bit it is the address
 * itself (base 0).
 *
 * A rethrow (`throw;`) raises the same code and magic with the thrown object
 * and the throw information both NULL (MSVC vcruntime frame.cpp treats a NULL
 * pThrowInfo as a rethrow). Portal 2 x86 crashed in the receipt on exactly
 * that record (PORTAL2-DIAG-2026-12-16): the walk read address 0xC. */
#ifndef ADMISSION_UMD_CXX_THROW_INFO_H
#define ADMISSION_UMD_CXX_THROW_INFO_H

#include <stdint.h>

#define ADMISSION_UMD_CXX_EXCEPTION_CODE 0xE06D7363u
#define ADMISSION_UMD_CXX_EH_MAGIC 0x19930520u
#define ADMISSION_UMD_CXX_NAME_OFFSET_32 8u
#define ADMISSION_UMD_CXX_NAME_OFFSET_64 16u

/* Decision only, no dereference. Returns 1 and the throw information and
 * link base when the record carries a walkable throw; 0 for any other
 * record: another code or magic, a short record, a rethrow (info 0), or on a
 * 64-bit layout a missing or NULL image base. Param3 is read by the caller
 * from the fixed-size ExceptionInformation array and only used here when
 * Count says it is defined. */
static inline int AdmissionUmdCxxThrowWalkable(uint32_t Code, uint32_t Count,
                                               uintptr_t Magic, uintptr_t Info,
                                               uintptr_t Param3,
                                               int ImageRelative,
                                               uintptr_t *OutInfo,
                                               uintptr_t *OutBase) {
  *OutInfo = 0u;
  *OutBase = 0u;
  if (Code != ADMISSION_UMD_CXX_EXCEPTION_CODE ||
      Magic != ADMISSION_UMD_CXX_EH_MAGIC)
    return 0;
  if (Count < (ImageRelative ? 4u : 3u) || Info == 0u) return 0;
  if (ImageRelative && Param3 == 0u) return 0;
  *OutInfo = Info;
  *OutBase = ImageRelative ? Param3 : 0u;
  return 1;
}

/* The walk. Dereferences: the caller must have passed the decision above and
 * must call this from a non-inlined helper inside __try. Every link is
 * checked for zero before it is followed. Returns the class name with a
 * ".?A?" prefix skipped, or NULL. */
static inline const char *AdmissionUmdCxxThrowTypeName(uintptr_t Info,
                                                       uintptr_t Base,
                                                       uint32_t NameOffset) {
  uint32_t link;
  uintptr_t types, type;
  const char *name;
  if (Info == 0u) return 0;
  link = *(const uint32_t *)(Info + 12u); /* pCatchableTypeArray */
  if (link == 0u) return 0;
  types = Base + link;
  if (*(const int32_t *)types < 1) return 0; /* nCatchableTypes */
  link = *(const uint32_t *)(types + 4u); /* arrayOfCatchableTypes[0] */
  if (link == 0u) return 0;
  type = Base + link;
  link = *(const uint32_t *)(type + 4u); /* pType (TypeDescriptor) */
  if (link == 0u) return 0;
  name = (const char *)(Base + link + NameOffset);
  if (name[0] == '.' && name[1] == '?' && name[2] == 'A' && name[3] != 0)
    name += 4;
  return name;
}

#endif
