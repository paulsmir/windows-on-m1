#include "agx_win32_vm.h"

#include <assert.h>
#include <stdlib.h>
#include <string.h>

bool
agx_win32_vm_reserve(struct agx_win32_vm *vm)
{
   /* One set adds at most two entries: itself and the tail of a split one. */
   if (vm->capacity - vm->count >= 2)
      return true;

   uint32_t capacity = vm->capacity ? vm->capacity * 2 : 64;
   void *items = realloc(vm->items, capacity * sizeof(*vm->items));
   if (!items)
      return false;
   vm->items = items;
   vm->capacity = capacity;
   return true;
}

uint32_t
agx_win32_vm_find(const struct agx_win32_vm *vm, uint64_t va)
{
   uint32_t low = 0, high = vm->count;
   while (low < high) {
      uint32_t middle = low + (high - low) / 2;
      if (vm->items[middle].va + vm->items[middle].size > va)
         high = middle;
      else
         low = middle + 1;
   }
   return low;
}

void
agx_win32_vm_set(struct agx_win32_vm *vm, uint64_t va, uint64_t size,
                 const struct agx_win32_binding *binding)
{
   const uint64_t end = va + size;
   struct agx_win32_binding insert[3];
   uint32_t inserted = 0;
   uint32_t first = agx_win32_vm_find(vm, va), last = first;

   while (last < vm->count && vm->items[last].va < end)
      ++last;

   if (first < last && vm->items[first].va < va) {
      insert[inserted] = vm->items[first];
      insert[inserted++].size = va - vm->items[first].va;
   }
   if (binding)
      insert[inserted++] = *binding;
   if (first < last) {
      struct agx_win32_binding tail = vm->items[last - 1];
      uint64_t tail_end = tail.va + tail.size;
      if (tail_end > end) {
         if (!tail.single_page)
            tail.offset += end - tail.va;
         tail.va = end;
         tail.size = tail_end - end;
         insert[inserted++] = tail;
      }
   }

   assert(vm->count - (last - first) + inserted <= vm->capacity);
   memmove(vm->items + first + inserted, vm->items + last,
           (vm->count - last) * sizeof(*vm->items));
   memcpy(vm->items + first, insert, inserted * sizeof(*insert));
   vm->count += inserted - (last - first);
}

void
agx_win32_vm_finish(struct agx_win32_vm *vm)
{
   free(vm->items);
   *vm = (struct agx_win32_vm){0};
}
