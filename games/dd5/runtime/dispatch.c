#include "recomp_runtime.h"
#include "dd5_images.h"
#include "pg50.h"

void dd5_exe_dispatch(CpuContext*, uint32_t);

void recomp_dispatch(CpuContext* ctx, uint32_t va) {
    if (va - DD5_EXE_IMAGE_BASE < DD5_EXE_IMAGE_SIZE) {
        dd5_exe_dispatch(ctx, va);
    } else if (!pg50_dispatch_external((DD2Process*)ctx, va)) {
        recomp_dispatch_external(ctx, va);
    }
}
