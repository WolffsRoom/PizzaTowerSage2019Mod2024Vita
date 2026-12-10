#ifndef PIZZA_OPTIONAL_ALLOCATION_H
#define PIZZA_OPTIONAL_ALLOCATION_H
#include <stdbool.h>
#include <stddef.h>
typedef void* (*PizzaOptionalAllocator)(size_t);
typedef bool (*PizzaOptionalReclaimer)(void*);
static inline void* PizzaOptionalAllocation_allocate(size_t bytes,
        PizzaOptionalAllocator allocate, PizzaOptionalReclaimer reclaim, void* context) {
    if (!bytes || !allocate) return NULL;
    void* result = allocate(bytes);
    while (!result && reclaim && reclaim(context)) result = allocate(bytes);
    return result;
}
#endif
