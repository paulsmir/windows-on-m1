/* Would the KMD run this render? Its envelope parser and its builder of the
 * firmware job, compiled into the driver from the same sources, answer before
 * Windows sees the job: the KMD asks the builder only when the job starts, and
 * then a refusal is a failed job. The KMD still decides for itself. */
#ifndef AGX_WIN32_JUDGE_H
#define AGX_WIN32_JUDGE_H

#include "agx_win32_backend.h"
#include "agx_win32_vm.h"

struct agx_win32_judge; /* the memory for one firmware job */

/* 0, EINVAL when the KMD would refuse, or ENOMEM. *judge is NULL at first. */
int agx_win32_judge_render(struct agx_win32_judge **judge, const struct agx_win32_vm *vm,
                           const struct agx_win32_scene *scene,
                           const struct agx_win32_job *job);
void agx_win32_judge_destroy(struct agx_win32_judge *judge);

#endif
