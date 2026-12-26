#include "agx_win32_inspect.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "agx_win32_backend.h"
#include "agx_win32_kernel.h"
#include "asahi/isa/disasm.h"
#include "util/macros.h"
#include "c11/threads.h"

/* Words of a stream and bytes of a program; more is taken for a wrong address. */
#define MAX_BLOCKS  0x100000u
#define MAX_PROGRAM 0x10000u
#define UNIFORMS    512u /* 16-bit registers */

struct inspection {
   const struct agx_win32_vm *vm;
   agx_win32_cpu_view view;
   void *context;
   uint64_t stream, launch;
};

struct launch {
   uint32_t texture_states, preshader_registers;
   uint16_t uniforms[UNIFORMS];
   bool known[UNIFORMS];
};

static FILE *nowhere;
static once_flag once = ONCE_FLAG_INIT;

static void
open_nowhere(void)
{
#ifdef _WIN32
   nowhere = fopen("NUL", "w");
#else
   nowhere = fopen("/dev/null", "w");
#endif
}

static int
refuse(const struct inspection *in, const char *what, uint64_t value)
{
   fprintf(stderr, "agx_win32: a compute job that could hang the GPU: %s 0x%llx "
                   "(stream 0x%llx, launch at 0x%llx)\n",
           what, (unsigned long long)value, (unsigned long long)in->stream,
           (unsigned long long)in->launch);
   return EINVAL;
}

static bool
mapped(const struct inspection *in, uint64_t va, uint64_t bytes)
{
   uint64_t next = va;
   for (uint32_t i = agx_win32_vm_find(in->vm, va);
        i < in->vm->count && next < va + bytes; ++i) {
      const struct agx_win32_binding *b = &in->vm->items[i];
      if (b->va > next)
         return false;
      next = b->va + b->size;
   }
   return next >= va + bytes;
}

/* Copies up to `bytes`; returns how many are there. */
static uint32_t
fetch(const struct inspection *in, uint64_t va, void *data, uint32_t bytes)
{
   uint32_t done = 0;
   while (done < bytes) {
      const uint32_t i = agx_win32_vm_find(in->vm, va + done);
      if (i == in->vm->count || in->vm->items[i].va > va + done)
         break;
      const struct agx_win32_binding *b = &in->vm->items[i];
      const uint8_t *cpu = in->view(in->context, b->bo);
      if (!cpu)
         break;
      const uint64_t inside = va + done - b->va;
      const uint64_t page = inside % AGX_WIN32_PAGE;
      const uint64_t left = b->single_page ? AGX_WIN32_PAGE - page : b->size - inside;
      const uint32_t size = (uint32_t)MIN2(left, bytes - done);
      memcpy((uint8_t *)data + done, cpu + b->offset + (b->single_page ? page : inside), size);
      done += size;
   }
   return done;
}

/* tex_state_store and sampler_state_store (isa/AGX2.xml): bit 58 tells a constant
 * offset from a 32-bit register, bits 59-63 are the uniform with the address. */
static int
inspect_state_load(const struct inspection *in, const struct launch *launch, uint64_t raw)
{
   const bool texture = (raw & 0xff) == 0xed;
   const uint32_t base = (uint32_t)(raw >> 59) * 4, offset = (uint32_t)(raw >> 26) & 0x7fffffff;
   const uint32_t state = (uint32_t)(raw >> 8) & 0x7f;
   uint64_t address = 0;

   if (texture && state >= launch->texture_states)
      return refuse(in, "a preshader loads a texture state above the declared ones,", state);
   for (unsigned i = 0; i < 4; ++i) {
      if (!launch->known[base + i])
         return refuse(in, "a preshader takes descriptors from an unset uniform", base);
      address |= (uint64_t)launch->uniforms[base + i] << 16 * i;
   }
   if (!(raw & (1ull << 58))) {
      const uint32_t reg = offset & 0x1ff;
      if (reg + 2 > launch->preshader_registers)
         return refuse(in, "a preshader takes a descriptor offset from the undeclared register",
                       reg / 2);
      return 0;
   }
   if (!mapped(in, address + offset, texture ? 24 : 8))
      return refuse(in, "a preshader loads a descriptor from the unmapped address",
                    address + offset);
   return 0;
}

static int
inspect_preshader(const struct inspection *in, const struct launch *launch, uint64_t code)
{
   call_once(&once, open_nowhere);
   if (!nowhere)
      return refuse(in, "no output for the disassembler", 0);
   for (uint32_t at = 0; at < MAX_PROGRAM;) {
      BITSET_WORD words[4] = {0};
      uint64_t raw;
      if (fetch(in, code + at, words, sizeof(words)) < 2)
         return refuse(in, "a preshader leaves the mapped memory at", code + at);
      if ((words[0] & 0xffff) == 0x0088) /* stop */
         return 0;
      const int length = agx2_disassemble_instr(words, nowhere, at, false);
      memcpy(&raw, words, sizeof(raw));
      if (length <= 0)
         return refuse(in, "a preshader with an unknown instruction at", code + at);
      if (((raw & 0xff) == 0xed || (raw & 0xff) == 0xad) && (raw & (1u << 20))) {
         const int error = inspect_state_load(in, launch, raw);
         if (error)
            return error;
      }
      at += (uint32_t)length;
   }
   return refuse(in, "a preshader without an end at", code);
}

/* The control words of genxml/cmdbuf.xml, "USC". */
static int
inspect_pipeline(const struct inspection *in, struct launch *launch, uint64_t pipeline)
{
   for (unsigned words = 0; words < 256; ++words) {
      uint64_t raw = 0;
      const uint32_t there = fetch(in, pipeline, &raw, sizeof(raw));
      const uint32_t first = (uint32_t)(raw >> 8) & 0xff;
      uint32_t size = 8, count;
      uint64_t address;

      if (there < 2)
         return refuse(in, "a pipeline outside the mapped memory,", pipeline);
      switch (raw & 0xff) {
      case 0x1d: /* uniform */
      case 0x3d: /* uniform high */
         count = (uint32_t)(raw >> 20) & 0x3f;
         count = count ? count : 64;
         address = raw >> 26 << 2;
         if (!mapped(in, address, 2 * count))
            return refuse(in, "uniforms at the unmapped address", address);
         {
            const uint32_t start = first + ((raw & 0xff) == 0x3d ? 256 : 0);
            uint16_t values[64];
            if (start + count > UNIFORMS)
               return refuse(in, "uniforms above the last register,", start + count);
            const bool seen = fetch(in, address, values, 2 * count) == 2 * count;
            for (uint32_t i = 0; i < count; ++i) {
               launch->known[start + i] = seen;
               launch->uniforms[start + i] = seen ? values[i] : 0;
            }
         }
         break;
      case 0x9d: /* sampler */
      case 0xdd: /* texture */
         count = (uint32_t)(raw >> 20) & 0x7f;
         address = raw >> 27 << 3;
         if (!mapped(in, address, (uint64_t)count * ((raw & 0xff) == 0xdd ? 24 : 8)))
            return refuse(in, "descriptors at the unmapped address", address);
         break;
      case 0x0d: /* shader */
         address = AGX_WIN32_USC_BASE + (uint32_t)(raw >> 16);
         if (!mapped(in, address, 2))
            return refuse(in, "a shader at the unmapped address", address);
         size = 6;
         break;
      case 0x4d: /* shared */
      case 0x58: /* fragment properties */
      case 0x8d: /* registers */
         size = 4;
         break;
      case 0x88: /* no preshader */
         return 0;
      case 0x38: /* preshader */
         return inspect_preshader(in, launch, AGX_WIN32_USC_BASE + (raw >> 32));
      default:
         return refuse(in, "an unknown pipeline word", raw & 0xff);
      }
      if (there < size)
         return refuse(in, "a pipeline that leaves the mapped memory at", pipeline);
      pipeline += size;
   }
   return refuse(in, "a pipeline without an end at", pipeline);
}

int
agx_win32_inspect_compute(const struct agx_win32_vm *vm, agx_win32_cpu_view view, void *context,
                          uint64_t stream)
{
   struct inspection in = {vm, view, context, stream, 0};

   for (uint32_t blocks = 0; blocks < MAX_BLOCKS; ++blocks) {
      uint32_t words[2] = {0};
      const uint32_t there = fetch(&in, stream, words, sizeof(words));
      in.launch = stream;
      if (there < 4)
         return refuse(&in, "a stream that leaves the mapped memory at", stream);
      switch (words[0] >> 29) {
      case 0: { /* launch */
         static const uint8_t sizes[] = {8 + 12 + 12, 8 + 8 + 12, 8 + 8};
         struct launch launch = {
            .texture_states = 8 * ((words[0] >> 4 & 0x1f) ? (words[0] >> 4 & 0x1f) : 32),
            .preshader_registers = 16 * ((words[0] >> 12 & 0xf) ? (words[0] >> 12 & 0xf) : 16)};
         const uint32_t mode = words[0] >> 27 & 3;
         if (there < 8 || mode > 2)
            return refuse(&in, "an unknown launch", words[0]);
         if (!mapped(&in, stream, sizes[mode]))
            return refuse(&in, "a launch that leaves the mapped memory at", stream);
         if (mode) {
            uint32_t indirect[2];
            fetch(&in, stream + 8, indirect, sizeof(indirect));
            const uint64_t size = (uint64_t)(indirect[0] & 0xff) << 32 | (indirect[1] & ~3u);
            if (!mapped(&in, size, mode == 1 ? 12 : 24))
               return refuse(&in, "a size at the unmapped address", size);
         }
         const int error =
            inspect_pipeline(&in, &launch, AGX_WIN32_USC_BASE + (words[1] & ~0x3fu));
         if (error)
            return error;
         stream += sizes[mode];
         break;
      }
      case 1: /* link */
         if (there < 8)
            return refuse(&in, "a cut link", words[0]);
         if (words[0] & (1u << 28)) { /* the GPU writes that stream and it returns */
            stream += 8;
            break;
         }
         stream = (uint64_t)(words[0] & 0xff) << 32 | words[1];
         break;
      case 2: /* terminate */
         return 0;
      case 3: /* barrier */
         stream += 4;
         break;
      default:
         return refuse(&in, "an unknown stream word", words[0]);
      }
   }
   return refuse(&in, "a stream without an end at", stream);
}
