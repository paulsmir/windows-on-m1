#include "agx_win32_judge.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

#include "agx_win32_submit.h"
#include "apple_agx_g4_builder.h"
#include "apple_agx_render_template_rebase.h"

struct agx_win32_judge {
   APPLE_AGX_EXP208_RELOCATION_OBJECT
      objects[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
   uint8_t arena[];
};

struct view {
   const struct agx_win32_vm *vm;
   const struct agx_win32_scene *scene;
   const struct agx_win32_job *job;
};

/* The mappings are in the page tables of the GPU already (prove), so what this
 * layer has recorded is what the KMD sees. */
static int
access(void *context, unsigned long long va, unsigned bytes, int write,
       APPLE_AGX_G4_ACCESS_KIND kind, unsigned ordinal)
{
   const struct view *view = context;
   uint64_t next = va;

   if (kind == AppleAgxG4AccessProcess)
      return write && ordinal < APPLE_AGX_G4_PROCESS_RANGE_COUNT &&
             va == view->scene->ranges[ordinal].Va &&
             bytes == view->scene->ranges[ordinal].Bytes &&
             va >= APPLE_AGX_G4_PRIVATE_VA_BASE &&
             bytes <= APPLE_AGX_G4_PRIVATE_VA_BYTES &&
             va - APPLE_AGX_G4_PRIVATE_VA_BASE <= APPLE_AGX_G4_PRIVATE_VA_BYTES - bytes;
   if (kind == AppleAgxG4AccessCpuEnvelope)
      return !write && va == view->job->command_va && bytes == view->job->command_size;

   for (uint32_t i = agx_win32_vm_find(view->vm, va);
        i < view->vm->count && next < va + bytes; ++i) {
      const struct agx_win32_binding *b = &view->vm->items[i];
      if (b->va > next || (write && !b->write))
         return 0;
      next = b->va + b->size;
   }
   return next >= va + bytes;
}

int
agx_win32_judge_render(struct agx_win32_judge **judge, const struct agx_win32_vm *vm,
                       const struct agx_win32_scene *scene, const struct agx_win32_job *job)
{
   struct view context = {vm, scene, job};
   APPLE_AGX_G4_SUBMIT_VIEW view;
   APPLE_AGX_G4_FAILURE failure;
   APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
   const uint32_t bytes = AppleAgxRenderTemplateBytes();
   const uint32_t count = APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT;
   unsigned step = 0;

   const int result = AppleAgxG4ParseSubmitComputeFlagsEx(
      job->private_data, job->private_size, job->private_size, job->command_va,
      job->command_size, AGX_WIN32_PREEMPT_BYTES, 0, access, &context, &view, &failure);
   if (result != AppleAgxG4ParseOk) {
      fprintf(stderr, "agx_win32: the KMD would refuse the render: parse %d access %u.%u.%u "
                      "at 0x%llx, 0x%x bytes, write %u\n",
              result, failure.Subsite, failure.Kind, failure.Ordinal, failure.Va, failure.Bytes,
              failure.Write);
      return EINVAL;
   }

   if (!*judge)
      *judge = malloc(sizeof(**judge) + bytes);
   if (!*judge)
      return ENOMEM;
   /* The addresses only have to be possible ones: nothing reads this job. */
   const uint64_t physical = 0x800000000ull, va = 0x1503800000ull;
   if (!AppleAgxRenderTemplateMaterialize((*judge)->arena, bytes, &roots) ||
       !AppleAgxRenderTemplateBuildRelocationObjectsRebased((*judge)->arena, bytes, physical, va,
                                                            va, bytes, (*judge)->objects, count,
                                                            &roots) ||
       !AppleAgxG4BuildTa3dEx(&view, (*judge)->arena, bytes, 1, (*judge)->objects, count,
                              &step)) {
      fprintf(stderr, "agx_win32: the KMD could not build the render: step %u "
                      "(apple_agx_g4_builder.h)\n", step);
      return EINVAL;
   }
   return 0;
}

void
agx_win32_judge_destroy(struct agx_win32_judge *judge)
{
   free(judge);
}
