#ifndef MONO_IPC_PIPE_H
#define MONO_IPC_PIPE_H

#include <stdint.h>

struct pipe;
struct pipe *pipe_create(void);
int pipe_read(struct pipe *p, void *dst, uint32_t len);
int pipe_write(struct pipe *p, const void *src, uint32_t len);
void pipe_close(struct pipe *p, int write_end);

#endif
