#ifndef PIZZA_BATCH_UPLOAD_H
#define PIZZA_BATCH_UPLOAD_H
#include <stddef.h>
/* Size of the orphaned upload store; independent of CPU batch capacity. */
static inline size_t PizzaBatchUpload_bytes(size_t vertexCount, size_t vertexSize) {
    return vertexCount * vertexSize;
}
#endif
