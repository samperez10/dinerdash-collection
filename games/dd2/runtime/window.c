#include "startup.h"
#include "dd2_images.h"

enum { WINDOW = 0x5001, MENU = 0x5002 };

void dd2_user32(DD2Process* process, uint32_t slot, const char* name) {
    CpuContext* cpu = &process->cpu;
    uint32_t first = arg(cpu, 0);
    if (!strcmp(name, "LoadIconA") || !strcmp(name, "LoadCursorA")) {
        finish(cpu, 2, arg(cpu, 1));
    } else if (!strcmp(name, "RegisterClassA")) {
        process->window_proc = mem_rd32(cpu->mem, first + 4);
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "CreateWindowExA")) {
        if (!process->window_proc || arg(cpu, 10) != DD2_EXE_IMAGE_BASE)
            recomp_unimplemented(cpu, slot, "invalid window registration");
        process->window_style = arg(cpu, 3);
        process->width = arg(cpu, 6);
        process->height = arg(cpu, 7);
        process->window_created = true;
        finish(cpu, 12, WINDOW);
    } else if (!strcmp(name, "GetSystemMenu")) {
        finish(cpu, 2, MENU);
    } else if (!strcmp(name, "SetMenuItemInfoA")) {
        finish(cpu, 4, first == MENU);
    } else if (!strcmp(name, "SetWindowLongA") || !strcmp(name, "GetWindowLongA")) {
        int32_t index = (int32_t)arg(cpu, 1);
        uint32_t* field = index == -16 ? &process->window_style : &process->user_data;
        uint32_t old = *field;
        if (name[0] == 'S')
            *field = arg(cpu, 2);
        finish(cpu, name[0] == 'S' ? 3 : 2, old);
    } else if (!strcmp(name, "GetSystemMetrics")) {
        finish(cpu, 1, first == 0 ? 800 : first == 1 ? 600 : 0);
    } else if (!strcmp(name, "MessageBoxA")) {
        fprintf(stderr, "PFLib message: %.256s\n", cpu->mem + arg(cpu, 1));
        recomp_unimplemented(cpu, slot, name);
    } else if (!strcmp(name, "SetActiveWindow") || !strcmp(name, "SetFocus") ||
               !strcmp(name, "SetForegroundWindow") || !strcmp(name, "SetCursor")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "ShowWindow")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "GetMenu")) {
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "SetWindowTextA")) {
        snprintf(process->title, sizeof(process->title), "%s", cpu->mem + arg(cpu, 1));
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "GetDC")) {
        finish(cpu, 1, 0x7001);
    } else if (!strcmp(name, "ReleaseDC")) {
        finish(cpu, 2, arg(cpu, 1) == 0x7001);
    } else if (!strcmp(name, "InvalidateRect")) {
        finish(cpu, 3, 1);
    } else if (!strcmp(name, "GetClientRect") || !strcmp(name, "GetWindowRect")) {
        uint32_t rect = arg(cpu, 1);
        mem_wr64(cpu->mem, rect, 0);
        mem_wr32(cpu->mem, rect + 8, process->width);
        mem_wr32(cpu->mem, rect + 12, process->height);
        finish(cpu, 2, first == WINDOW);
    } else if (!strcmp(name, "SetWindowPos")) {
        if (!(arg(cpu, 6) & 1)) {
            process->width = arg(cpu, 4);
            process->height = arg(cpu, 5);
        }
        finish(cpu, 7, 1);
    } else if (!strcmp(name, "AdjustWindowRectEx")) {
        finish(cpu, 4, 1);
    } else if (!strcmp(name, "SetRect")) {
        for (int i = 0; i < 4; i++)
            mem_wr32(cpu->mem, first + 4 * i, arg(cpu, i + 1));
        finish(cpu, 5, 1);
    } else if (!strcmp(name, "OffsetRect")) {
        for (int i = 0; i < 4; i++) {
            uint32_t at = first + 4 * i;
            mem_wr32(cpu->mem, at, mem_rd32(cpu->mem, at) + arg(cpu, 1 + (i & 1)));
        }
        finish(cpu, 3, 1);
    } else if (!strcmp(name, "CopyRect")) {
        memmove(cpu->mem + first, cpu->mem + arg(cpu, 1), 16);
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "ClientToScreen")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "PeekMessageA")) {
        finish(cpu, 5, 0);
    } else if (!strcmp(name, "SetClassLongA")) {
        if ((int32_t)arg(cpu, 1) != -12)
            recomp_unimplemented(cpu, slot, "class attribute");
        finish(cpu, 3, 0);
    } else if (!strcmp(name, "GetForegroundWindow") || !strcmp(name, "GetActiveWindow")) {
        finish(cpu, 0, process->window_created ? WINDOW : 0);
    } else if (!strcmp(name, "GetCursorPos")) {
        mem_wr32(cpu->mem, first, process->width / 2);
        mem_wr32(cpu->mem, first + 4, process->height / 2);
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "GetWindow")) {
        finish(cpu, 2, arg(cpu, 1) < 2 ? WINDOW : 0);
    } else if (!strcmp(name, "MsgWaitForMultipleObjects")) {
        finish(cpu, 5, 258); // WAIT_TIMEOUT
    } else {
        recomp_unimplemented(cpu, slot, name);
    }
}
