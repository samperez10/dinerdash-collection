#include "recomp_runtime.h"
#include "dd2_images.h"

void dd2_exe_dispatch(CpuContext*, uint32_t);
void dd2_dll_dispatch(CpuContext*, uint32_t);

void recomp_dispatch(CpuContext* ctx, uint32_t va) {
    if (va - DD2_EXE_IMAGE_BASE < DD2_EXE_IMAGE_SIZE)
        dd2_exe_dispatch(ctx, va);
    else if (va - DD2_DLL_IMAGE_BASE < DD2_DLL_IMAGE_SIZE)
        dd2_dll_dispatch(ctx, va);
    else
        recomp_dispatch_external(ctx, va);
}
