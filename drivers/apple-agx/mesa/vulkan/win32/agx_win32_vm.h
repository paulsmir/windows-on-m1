/* The bindings of one GPU address space: which bytes of which BO are mapped at
 * which address. DRM lets a new binding replace an old one and removes a BO's
 * bindings when the BO is closed; WDDM does neither for a mapping inside a
 * reserved range, so this table finds the pieces to unmap. Pure C, no locks. */
#ifndef AGX_WIN32_VM_H
#define AGX_WIN32_VM_H

#include <stdbool.h>
#include <stdint.h>

struct agx_win32_binding {
   uint64_t va, size, offset;
   uint32_t bo;      /* handle, never 0 */
   bool write;
   bool single_page; /* one BO page repeated over the whole range */
   uint64_t token;   /* the KMD's proof that this run is in its page tables */
};

struct agx_win32_vm {
   struct agx_win32_binding *items; /* sorted, no overlaps */
   uint32_t count, capacity;
};

/* Makes room so that the next agx_win32_vm_set cannot fail. */
bool agx_win32_vm_reserve(struct agx_win32_vm *vm);

/* Replaces the contents of [va, va + size): with `binding`, or with nothing
 * when it is NULL. Needs agx_win32_vm_reserve before it. */
void agx_win32_vm_set(struct agx_win32_vm *vm, uint64_t va, uint64_t size,
                      const struct agx_win32_binding *binding);

/* The first binding that ends above va (count when there is none). */
uint32_t agx_win32_vm_find(const struct agx_win32_vm *vm, uint64_t va);

void agx_win32_vm_finish(struct agx_win32_vm *vm);

#endif
