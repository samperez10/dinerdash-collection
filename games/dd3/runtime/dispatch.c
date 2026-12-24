#include "recomp_runtime.h"
#include "dd3_images.h"

void dd3_exe_dispatch(CpuContext*, uint32_t);

void recomp_dispatch(CpuContext* ctx, uint32_t va) {
    if (va - DD3_EXE_IMAGE_BASE < DD3_EXE_IMAGE_SIZE)
        dd3_exe_dispatch(ctx, va);
    else
        recomp_dispatch_external(ctx, va);
}
