// FFmpeg's Bink decoder (bink_native.cpp) is built from the SDK's FFmpeg
// sources without their per-CPU assembly, which the SDK's FFmpeg build does
// not have either: these architecture hooks keep the plain C versions.
#include "libavcodec/blockdsp.h"
#include "libavcodec/hpeldsp.h"

void ff_blockdsp_init_x86(BlockDSPContext *c, AVCodecContext *avctx) { (void)c; (void)avctx; }
void ff_hpeldsp_init_x86(HpelDSPContext *c, int flags) { (void)c; (void)flags; }
void ff_hpeldsp_init_aarch64(HpelDSPContext *c, int flags) { (void)c; (void)flags; }
