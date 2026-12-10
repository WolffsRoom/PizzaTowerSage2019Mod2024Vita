#ifndef _BS_GL_VERTEX_LAYOUT_H_
#define _BS_GL_VERTEX_LAYOUT_H_

#include <stdint.h>

/* Keep this ABI compact on every platform.  VitaGL consumes the color as four
 * normalized unsigned bytes; using four floats changes the stride from 24 to
 * 36 bytes and has produced corrupted atlas coordinates in the programmable
 * pipeline. */
typedef struct {
    float x, y, z;
    float u, v;
    uint8_t r, g, b, a;
} Vertex;

#endif /* _BS_GL_VERTEX_LAYOUT_H_ */
