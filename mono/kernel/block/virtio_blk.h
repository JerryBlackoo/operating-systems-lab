#ifndef MONO_VIRTIO_BLK_H
#define MONO_VIRTIO_BLK_H

#include "block/block.h"

struct block_device *virtio_blk_init(void);
#ifdef MONO_VERIFY
void virtio_blk_selftest(void);
int virtio_blk_fixture_ok(void);
#endif

#endif
