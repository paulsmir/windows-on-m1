#include "agx_win32_inspect.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "agx_win32_backend.h"
#include "agx_win32_kernel.h"
#include "asahi/isa/disasm.h"
#include "drm-uapi/asahi_drm.h"
#include "util/bitscan.h"
#include "util/macros.h"
#include "c11/threads.h"

/* Words of a stream and bytes of a program; more is taken for a wrong address. */
#define MAX_BLOCKS  0x100000u
#define MAX_PROGRAM 0x10000u
#define UNIFORMS    512u /* 16-bit registers */

struct inspection {
   struct agx_win32_inspector by;
   const char *kind, *place;
   uint64_t stream, at; /* what is being read, for the message */
   bool hidden; /* the last fetch met memory that the CPU does not see */
   bool doubted;
};

enum knowledge { UNSET, HIDDEN, KNOWN };

/* What one program may use, and the uniforms that its pipeline sets. */
struct launch {
   uint32_t texture_states, preshader_registers;
   uint16_t uniforms[UNIFORMS];
   uint8_t known[UNIFORMS]; /* enum knowledge */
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

static void
say(const struct inspection *in, const char *verdict, const char *what, uint64_t value)
{
   fprintf(stderr, "agx_win32: a %s job %s: %s 0x%llx (stream 0x%llx, %s at 0x%llx)\n",
           in->kind, verdict, what, (unsigned long long)value, (unsigned long long)in->stream,
           in->place, (unsigned long long)in->at);
}

static int
refuse(const struct inspection *in, const char *what, uint64_t value)
{
   say(in, "that could hang the GPU", what, value);
   return EINVAL;
}

/* The first one of a job is enough. */
static int
doubt(struct inspection *in, const char *what, uint64_t value)
{
   if (!in->doubted)
      say(in, "that is not checked", what, value);
   in->doubted = true;
   return 0;
}

/* For what memory says: wrong only when the memory is seen and nothing can still
 * change it. */
static int
wrong(struct inspection *in, const char *what, uint64_t value)
{
   const bool hidden = in->hidden;
   in->hidden = false;
   if (hidden)
      return doubt(in, "the CPU does not see", value);
   return in->by.settled ? refuse(in, what, value) : doubt(in, what, value);
}

static bool
mapped(const struct inspection *in, uint64_t va, uint64_t bytes)
{
   uint64_t next = va;
   for (uint32_t i = agx_win32_vm_find(in->by.vm, va);
        i < in->by.vm->count && next < va + bytes; ++i) {
      const struct agx_win32_binding *b = &in->by.vm->items[i];
      if (b->va > next)
         return false;
      next = b->va + b->size;
   }
   return next >= va + bytes;
}

/* Copies up to `bytes`; returns how many are there. */
static uint32_t
fetch(struct inspection *in, uint64_t va, void *data, uint32_t bytes)
{
   uint32_t done = 0;
   in->hidden = false;
   while (done < bytes) {
      const uint32_t i = agx_win32_vm_find(in->by.vm, va + done);
      if (i == in->by.vm->count || in->by.vm->items[i].va > va + done)
         break;
      const struct agx_win32_binding *b = &in->by.vm->items[i];
      const uint8_t *cpu = in->by.view(in->by.context, b->bo);
      if (!cpu) {
         in->hidden = true;
         break;
      }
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
inspect_state_load(struct inspection *in, const struct launch *launch, uint64_t raw)
{
   const bool texture = (raw & 0xff) == 0xed;
   const uint32_t base = (uint32_t)(raw >> 59) * 4, offset = (uint32_t)(raw >> 26) & 0x7fffffff;
   const uint32_t state = (uint32_t)(raw >> 8) & 0x7f;
   uint64_t address = 0;
   bool hidden = false;

   if (texture && state >= launch->texture_states)
      return refuse(in, "a preshader loads a texture state above the declared ones,", state);
   for (unsigned i = 0; i < 4; ++i) {
      if (launch->known[base + i] == UNSET)
         return refuse(in, "a preshader takes descriptors from an unset uniform", base);
      hidden |= launch->known[base + i] == HIDDEN;
      address |= (uint64_t)launch->uniforms[base + i] << 16 * i;
   }
   if (!(raw & (1ull << 58))) {
      const uint32_t reg = offset & 0x1ff;
      if (reg + 2 > launch->preshader_registers)
         return refuse(in, "a preshader takes a descriptor offset from the undeclared register",
                       reg / 2);
      return 0;
   }
   if (hidden)
      return doubt(in, "the CPU does not see the uniform with descriptors", base);
   if (!mapped(in, address + offset, texture ? 24 : 8))
      return wrong(in, "a preshader loads a descriptor from the unmapped address",
                   address + offset);
   return 0;
}

static int
inspect_preshader(struct inspection *in, const struct launch *launch, uint64_t code)
{
   call_once(&once, open_nowhere);
   if (!nowhere)
      return doubt(in, "no output for the disassembler", 0);
   for (uint32_t at = 0; at < MAX_PROGRAM;) {
      BITSET_WORD words[4] = {0};
      uint64_t raw;
      if (fetch(in, code + at, words, sizeof(words)) < 2)
         return wrong(in, "a preshader leaves the mapped memory at", code + at);
      if ((words[0] & 0xffff) == 0x0088) /* stop */
         return 0;
      const int length = agx2_disassemble_instr(words, nowhere, at, false);
      memcpy(&raw, words, sizeof(raw));
      if (length <= 0)
         return doubt(in, "a preshader with an unknown instruction at", code + at);
      if (((raw & 0xff) == 0xed || (raw & 0xff) == 0xad) && (raw & (1u << 20))) {
         const int error = inspect_state_load(in, launch, raw);
         if (error)
            return error;
      }
      at += (uint32_t)length;
   }
   return doubt(in, "a preshader without an end at", code);
}

/* The control words of genxml/cmdbuf.xml, "USC". `counts` is its "Counts", the first
 * word of a shader in a stream; 0 stands for the most. */
static int
inspect_pipeline(struct inspection *in, uint32_t counts, uint64_t pipeline)
{
   struct launch launch = {
      .texture_states = 8 * ((counts >> 4 & 0x1f) ? (counts >> 4 & 0x1f) : 32),
      .preshader_registers = 16 * ((counts >> 12 & 0xf) ? (counts >> 12 & 0xf) : 16)};
   for (unsigned words = 0; words < 256; ++words) {
      uint64_t raw = 0;
      const uint32_t there = fetch(in, pipeline, &raw, sizeof(raw));
      const uint32_t first = (uint32_t)(raw >> 8) & 0xff;
      uint32_t size = 8, count;
      uint64_t address;

      if (there < 2)
         return wrong(in, "a pipeline outside the mapped memory,", pipeline);
      switch (raw & 0xff) {
      case 0x1d: /* uniform */
      case 0x3d: /* uniform high */
         count = (uint32_t)(raw >> 20) & 0x3f;
         count = count ? count : 64;
         address = raw >> 26 << 2;
         if (!mapped(in, address, 2 * count))
            return wrong(in, "uniforms at the unmapped address", address);
         {
            const uint32_t start = first + ((raw & 0xff) == 0x3d ? 256 : 0);
            uint16_t values[64];
            if (start + count > UNIFORMS)
               return refuse(in, "uniforms above the last register,", start + count);
            const bool seen = fetch(in, address, values, 2 * count) == 2 * count;
            for (uint32_t i = 0; i < count; ++i) {
               launch.known[start + i] = seen ? KNOWN : HIDDEN;
               launch.uniforms[start + i] = seen ? values[i] : 0;
            }
         }
         break;
      case 0x9d: /* sampler */
      case 0xdd: /* texture */
         count = (uint32_t)(raw >> 20) & 0x7f;
         address = raw >> 27 << 3;
         if (!mapped(in, address, (uint64_t)count * ((raw & 0xff) == 0xdd ? 24 : 8)))
            return wrong(in, "descriptors at the unmapped address", address);
         break;
      case 0x0d: /* shader */
         address = AGX_WIN32_USC_BASE + (uint32_t)(raw >> 16);
         if (!mapped(in, address, 2))
            return wrong(in, "a shader at the unmapped address", address);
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
         return inspect_preshader(in, &launch, AGX_WIN32_USC_BASE + (raw >> 32));
      default:
         return wrong(in, "an unknown pipeline word", raw & 0xff);
      }
      if (there < size)
         return wrong(in, "a pipeline that leaves the mapped memory at", pipeline);
      pipeline += size;
   }
   return wrong(in, "a pipeline without an end at", pipeline);
}

/* The rest of a stream that ends in memory which cannot be judged is not judged. */
static int
end(const struct inspection *in, int error)
{
   return error ? error : in->doubted ? EAGAIN : 0;
}

int
agx_win32_inspect_compute(const struct agx_win32_inspector *inspector, uint64_t stream)
{
   struct inspection in = {.by = *inspector, .kind = "compute", .place = "launch",
                           .stream = stream};

   for (uint32_t blocks = 0; blocks < MAX_BLOCKS; ++blocks) {
      uint32_t words[2] = {0};
      const uint32_t there = fetch(&in, stream, words, sizeof(words));
      in.at = stream;
      if (there < 4)
         return end(&in, wrong(&in, "a stream that leaves the mapped memory at", stream));
      switch (words[0] >> 29) {
      case 0: { /* launch */
         static const uint8_t sizes[] = {8 + 12 + 12, 8 + 8 + 12, 8 + 8};
         const uint32_t mode = words[0] >> 27 & 3;
         int error = 0;
         if (there < 8 || mode > 2)
            return end(&in, wrong(&in, "an unknown launch", words[0]));
         if (!mapped(&in, stream, sizes[mode]))
            return end(&in, wrong(&in, "a launch that leaves the mapped memory at", stream));
         if (mode) {
            uint32_t indirect[2];
            if (fetch(&in, stream + 8, indirect, sizeof(indirect)) < sizeof(indirect))
               return end(&in, wrong(&in, "a launch that leaves the mapped memory at", stream));
            const uint64_t size = (uint64_t)(indirect[0] & 0xff) << 32 | (indirect[1] & ~3u);
            if (!mapped(&in, size, mode == 1 ? 12 : 24))
               error = wrong(&in, "a size at the unmapped address", size);
         }
         if (!error)
            error = inspect_pipeline(&in, words[0], AGX_WIN32_USC_BASE + (words[1] & ~0x3fu));
         if (error)
            return error;
         in.by.settled = false; /* this launch may write what the next one reads */
         stream += sizes[mode];
         break;
      }
      case 1: /* link */
         if (there < 8)
            return end(&in, wrong(&in, "a cut link", words[0]));
         if (words[0] & (1u << 28)) { /* the GPU writes that stream and it returns */
            doubt(&in, "a stream that returns, at", (uint64_t)(words[0] & 0xff) << 32 | words[1]);
            in.by.settled = false;
            stream += 8;
            break;
         }
         stream = (uint64_t)(words[0] & 0xff) << 32 | words[1];
         break;
      case 2: /* terminate */
         return end(&in, 0);
      case 3: /* barrier */
         stream += 4;
         break;
      default:
         return end(&in, wrong(&in, "an unknown stream word", words[0]));
      }
   }
   return end(&in, wrong(&in, "a stream without an end at", stream));
}

/* A PPP state update: the words that its header names, in the order of
 * agxdecode_record (lib/decode.c). Only the fragment shader has addresses. */
static int
inspect_ppp(struct inspection *in, uint64_t record, uint32_t words)
{
   uint32_t header, shader[4];

   if (!words)
      return doubt(in, "a state record without a size at", record);
   if (!mapped(in, record, 4ull * words) || fetch(in, record, &header, 4) < 4)
      return wrong(in, "a state record at the unmapped address", record);
   const uint32_t views = (header >> 12 & 0xf) + 1;
   uint32_t at = 1 + util_bitcount(header & 0x1ff);
   at += header & (1u << 10) ? 2 * views : 0;
   at += header & (1u << 11) ? 1 + 6 * views : 0;
   at += util_bitcount(header & 0x6f0000);
   const uint32_t rest = (header & (1u << 23) ? 4 : 0) + util_bitcount(header & 0xf000000) +
                         (header & (1u << 28) ? 2 : 0);
   if ((header & 0xe0100200) || at + rest != words)
      return wrong(in, "a state record with an unknown header at", record);
   if (!(header & (1u << 23)))
      return 0;
   if (fetch(in, record + 4 * at, shader, sizeof(shader)) < sizeof(shader))
      return wrong(in, "a state record at the unmapped address", record);
   const uint64_t bindings = AGX_WIN32_USC_BASE + (shader[2] & ~3u);
   if ((shader[2] & ~3u) && !mapped(in, bindings, 4 + 4 * (shader[0] >> 16 & 0x7f))) {
      const int error = wrong(in, "coefficient bindings at the unmapped address", bindings);
      if (error)
         return error;
   }
   return inspect_pipeline(in, shader[0], AGX_WIN32_USC_BASE + (shader[1] & ~0x3fu));
}

/* The vertex stream, "VDM" in genxml/cmdbuf.xml. */
static int
inspect_vdm(struct inspection *in, uint64_t stream)
{
   uint32_t counts = 0; /* of the vertex shader; stays until it is set again */

   for (uint32_t blocks = 0; blocks < MAX_BLOCKS; ++blocks) {
      uint32_t words[10] = {0}; /* the longest block */
      const uint32_t there = fetch(in, stream, words, sizeof(words));
      uint32_t size = 1;
      uint64_t address;
      int error = 0;

      in->at = stream;
      if (there < 4)
         return wrong(in, "a stream that leaves the mapped memory at", stream);
      switch (words[0] >> 29) {
      case 0: /* PPP state */
         size = 2;
         if (there >= 4 * size)
            error = inspect_ppp(in, (uint64_t)(words[0] & 0xff) << 32 | words[1],
                                words[0] >> 8 & 0xff);
         break;
      case 1: /* barrier */
         if (words[0] & (1u << 27))
            return wrong(in, "a return without a call at", stream);
         break;
      case 2: { /* VDM state */
         uint32_t at = 1 + (words[0] & 1);
         size = 1 + util_bitcount(words[0] & 0xbf);
         if (words[0] & 0x1fffff40)
            return wrong(in, "an unknown stream word", words[0]);
         if (there < 4 * size)
            break;
         if (words[0] & 2)
            counts = words[at++];
         if (words[0] & 4)
            error = inspect_pipeline(in, counts, AGX_WIN32_USC_BASE + (words[at] & ~0x3fu));
         if (!(words[0] & 0x80))
            size = ALIGN_POT(size, 2);
         break;
      }
      case 3: { /* index list */
         const uint32_t have = words[0];
         uint32_t at = 1 + !!(have & (1u << 21)) + util_bitcount(have & (7u << 22));
         size = at + (have & (1u << 26) ? 2 : 0) + !!(have & (1u << 20));
         if (have & (1u << 25 | 1u << 27 | 1u << 28))
            return doubt(in, "an unknown draw word", have);
         if (there < 4 * size)
            break;
         if (have & (1u << 26)) {
            address = (uint64_t)(words[at] & 0xff) << 32 | (words[at + 1] & ~3u);
            if (!mapped(in, address, have & (1u << 21) ? 20 : 16))
               error = wrong(in, "a draw with its sizes at the unmapped address", address);
         }
         if (!error && (have & (1u << 21)) && (have & (1u << 20)) && words[size - 1]) {
            address = (uint64_t)(have & 0xff) << 32 | words[1];
            if (!mapped(in, address, 1))
               error = wrong(in, "indices at the unmapped address", address);
         }
         break;
      }
      case 4: /* link */
         size = 2;
         if (there < 4 * size)
            break;
         address = (uint64_t)(words[0] & 0xff) << 32 | words[1];
         if (words[0] & (1u << 28)) {
            doubt(in, "a stream that returns, at", address);
            in->by.settled = false;
            break;
         }
         stream = address;
         continue;
      case 6: /* terminate */
         return 0;
      case 5: /* tessellate: its length is not certain (genxml/cmdbuf.xml) */
         return doubt(in, "a hardware tessellation", words[0]);
      default:
         return wrong(in, "an unknown stream word", words[0]);
      }
      if (error)
         return error;
      if (there < 4 * size)
         return wrong(in, "a block that leaves the mapped memory at", stream);
      stream += 4 * size;
   }
   return wrong(in, "a stream without an end at", stream);
}

int
agx_win32_inspect_render(const struct agx_win32_inspector *inspector,
                         const struct drm_asahi_cmd_render *render)
{
   struct inspection in = {.by = *inspector, .kind = "render",
                           .stream = render->vdm_ctrl_stream_base};
   /* the programs that load and store the tile memory */
   const struct {
      const char *place;
      struct drm_asahi_bg_eot program;
   } programs[] = {{"load program", render->bg}, {"store program", render->eot},
                   {"partial load program", render->partial_bg},
                   {"partial store program", render->partial_eot}};

   for (unsigned i = 0; i < ARRAY_SIZE(programs); ++i) {
      const uint32_t usc = programs[i].program.usc & ~0x7u;
      in.place = programs[i].place;
      in.at = AGX_WIN32_USC_BASE + usc;
      const int error = usc ? inspect_pipeline(&in, programs[i].program.rsrc_spec, in.at) : 0;
      if (error)
         return error;
   }
   in.place = "block";
   return end(&in, inspect_vdm(&in, in.stream));
}
