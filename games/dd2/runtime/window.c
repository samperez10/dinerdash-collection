#include "startup.h"
#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>

enum { WINDOW = 0x5001, MENU = 0x5002 };

bool dd2_post_msg(DD2Process* process, uint32_t message, uint32_t wparam, uint32_t lparam, int32_t x, int32_t y) {
    if (process->msg_count >= DD2_MSG_CAP)
        return false;
    DD2Msg* m = &process->msgs[process->msg_tail];
    m->hwnd = WINDOW;
    m->message = message;
    m->wparam = wparam;
    m->lparam = lparam;
    m->time = dd2_now_ms();
    m->x = x;
    m->y = y;
    process->msg_tail = (process->msg_tail + 1) % DD2_MSG_CAP;
    process->msg_count++;
    return true;
}

void dd2_post_mouse_move(DD2Process* process, int32_t x, int32_t y) {
    uint32_t lp = ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint16_t)(int16_t)x;
    dd2_post_msg(process, 0x0200, process->mouse_buttons, lp, x, y);
}

void dd2_post_mouse_button(DD2Process* process, int button, bool down, int32_t x, int32_t y) {
    uint32_t mask = button == 0 ? 1u : button == 1 ? 2u : 0x10u;
    if (down)
        process->mouse_buttons |= mask;
    else
        process->mouse_buttons &= ~mask;
    uint32_t msg = button == 0 ? (down ? 0x0201u : 0x0202u)
                               : (down ? 0x0204u : 0x0205u);
    uint32_t lp = ((uint32_t)(uint16_t)(int16_t)y << 16) | (uint16_t)(int16_t)x;
    dd2_post_msg(process, msg, process->mouse_buttons, lp, x, y);
}

void dd2_post_key(DD2Process* process, uint32_t vk, bool down) {
    if (vk < 256)
        process->key_state[vk] = down ? 0x80u : 0u;
    dd2_post_msg(process, down ? 0x0100u : 0x0101u, vk, down ? 1u : 0xc0000001u, process->mouse_x, process->mouse_y);
}

void dd2_post_char(DD2Process* process, uint32_t ch) {
    dd2_post_msg(process, 0x0102u, ch, 1u, process->mouse_x, process->mouse_y);
}

void dd2_post_quit(DD2Process* process, uint32_t code) {
    process->quit_posted = true;
    dd2_post_msg(process, 0x0012u, code, 0, process->mouse_x, process->mouse_y);
}

static bool pop_matching_msg(DD2Process* process, uint32_t min_msg, uint32_t max_msg, bool remove, DD2Msg* out) {
    for (uint32_t i = 0; i < process->msg_count; i++) {
        uint32_t idx = (process->msg_head + i) % DD2_MSG_CAP;
        DD2Msg* m = &process->msgs[idx];
        if ((min_msg || max_msg) && (m->message < min_msg || m->message > max_msg))
            continue;
        *out = *m;
        if (remove) {
            for (uint32_t j = i; j + 1 < process->msg_count; j++) {
                uint32_t cur = (process->msg_head + j) % DD2_MSG_CAP;
                uint32_t next = (process->msg_head + j + 1) % DD2_MSG_CAP;
                process->msgs[cur] = process->msgs[next];
            }
            process->msg_count--;
            process->msg_tail = (process->msg_head + process->msg_count) % DD2_MSG_CAP;
        }
        return true;
    }
    return false;
}

static uint32_t call_wndproc(DD2Process* process, uint32_t hwnd, uint32_t msg, uint32_t wp, uint32_t lp) {
    if (!process->window_proc)
        return 0;
    CpuContext* cpu = &process->cpu;
    CpuContext saved = *cpu;
    push32(cpu, lp);
    push32(cpu, wp);
    push32(cpu, msg);
    push32(cpu, hwnd);
    push32(cpu, 0);
    recomp_dispatch(cpu, process->window_proc);
    if (cpu->esp != saved.esp)
        recomp_unimplemented(cpu, process->window_proc, "WndProc stack imbalance");
    uint32_t ret = cpu->eax;
    *cpu = saved;
    return ret;
}

// Minimal Win32 wsprintfA (cdecl: caller cleans stack).
static uint32_t do_wsprintf(DD2Process* process) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    char* dst = (char*)mem + arg(cpu, 0);
    const char* fmt = (const char*)mem + arg(cpu, 1);
    char* out = dst;
    unsigned ai = 2;
    while (*fmt) {
        if (*fmt != '%') {
            *out++ = *fmt++;
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            *out++ = *fmt++;
            continue;
        }
        char spec[32];
        size_t si = 0;
        spec[si++] = '%';
        while (*fmt && strchr("-+ #0", *fmt) && si < sizeof(spec) - 4)
            spec[si++] = *fmt++;
        while (*fmt && isdigit((unsigned char)*fmt) && si < sizeof(spec) - 4)
            spec[si++] = *fmt++;
        if (*fmt == '.' && si < sizeof(spec) - 4) {
            spec[si++] = *fmt++;
            while (*fmt && isdigit((unsigned char)*fmt) && si < sizeof(spec) - 4)
                spec[si++] = *fmt++;
        }
        if (*fmt == 'l' || *fmt == 'h')
            fmt++;
        char conv = *fmt ? *fmt++ : '\0';
        if (!conv)
            break;
        spec[si++] = conv;
        spec[si] = '\0';
        uint32_t val = arg(cpu, ai++);
        if (conv == 's') {
            const char* s = val ? (const char*)mem + val : "(null)";
            out += sprintf(out, spec, s);
        } else if (conv == 'd' || conv == 'i') {
            out += sprintf(out, spec, (int32_t)val);
        } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'p') {
            if (conv == 'p')
                spec[si - 1] = 'X';
            out += sprintf(out, spec, val);
        } else if (conv == 'c') {
            out += sprintf(out, spec, (int)(val & 0xff));
        }
    }
    *out = '\0';
    return (uint32_t)(out - dst);
}

void dd2_user32(DD2Process* process, uint32_t slot, const char* name) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    if (!strcmp(name, "LoadIconA") || !strcmp(name, "LoadCursorA")) {
        finish(cpu, 2, arg(cpu, 1));
    } else if (!strcmp(name, "RegisterClassA")) {
        process->window_proc = mem_rd32(mem, first + 4);
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "UnregisterClassA")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "CreateWindowExA")) {
        uint32_t exe_base = process->cfg.custom_cfg ? process->cfg.exe_image_base : 0x00400000u;
        if (!process->window_proc || arg(cpu, 10) != exe_base)
            recomp_unimplemented(cpu, slot, "invalid window registration");
        process->window_style = arg(cpu, 3);
        process->width = arg(cpu, 6);
        process->height = arg(cpu, 7);
        process->window_created = true;
        process->mouse_x = (int32_t)(process->width / 2);
        process->mouse_y = (int32_t)(process->height / 2);
        finish(cpu, 12, WINDOW);
    } else if (!strcmp(name, "DestroyWindow")) {
        process->window_created = false;
        finish(cpu, 1, 1);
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
        fprintf(stderr, "PFLib message: %.256s\n", mem + arg(cpu, 1));
        recomp_unimplemented(cpu, slot, name);
    } else if (!strcmp(name, "SetActiveWindow") || !strcmp(name, "SetFocus") ||
               !strcmp(name, "SetForegroundWindow") || !strcmp(name, "SetCursor") ||
               !strcmp(name, "SetCapture") || !strcmp(name, "IsWindowVisible")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "ReleaseCapture")) {
        finish(cpu, 0, 1);
    } else if (!strcmp(name, "TrackMouseEvent")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "ShowWindow")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "GetMenu")) {
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "SetWindowTextA")) {
        snprintf(process->title, sizeof(process->title), "%s", mem + arg(cpu, 1));
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "GetDC")) {
        finish(cpu, 1, 0x7001);
    } else if (!strcmp(name, "ReleaseDC")) {
        finish(cpu, 2, arg(cpu, 1) == 0x7001);
    } else if (!strcmp(name, "BeginPaint")) {
        uint32_t ps = arg(cpu, 1);
        memset(mem + ps, 0, 64);
        mem_wr32(mem, ps, 0x7001);
        finish(cpu, 2, 0x7001);
    } else if (!strcmp(name, "EndPaint")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "InvalidateRect")) {
        finish(cpu, 3, 1);
    } else if (!strcmp(name, "GetClientRect") || !strcmp(name, "GetWindowRect")) {
        uint32_t rect = arg(cpu, 1);
        mem_wr64(mem, rect, 0);
        mem_wr32(mem, rect + 8, process->width);
        mem_wr32(mem, rect + 12, process->height);
        finish(cpu, 2, first == WINDOW);
    } else if (!strcmp(name, "SetWindowPos")) {
        if (!(arg(cpu, 6) & 1)) {
            process->width = arg(cpu, 4);
            process->height = arg(cpu, 5);
        }
        finish(cpu, 7, 1);
    } else if (!strcmp(name, "MoveWindow")) {
        process->width = arg(cpu, 3);
        process->height = arg(cpu, 4);
        finish(cpu, 6, 1);
    } else if (!strcmp(name, "AdjustWindowRectEx")) {
        finish(cpu, 4, 1);
    } else if (!strcmp(name, "SetRect")) {
        for (int i = 0; i < 4; i++)
            mem_wr32(mem, first + 4 * i, arg(cpu, i + 1));
        finish(cpu, 5, 1);
    } else if (!strcmp(name, "OffsetRect")) {
        for (int i = 0; i < 4; i++) {
            uint32_t at = first + 4 * i;
            mem_wr32(mem, at, mem_rd32(mem, at) + arg(cpu, 1 + (i & 1)));
        }
        finish(cpu, 3, 1);
    } else if (!strcmp(name, "CopyRect")) {
        memmove(mem + first, mem + arg(cpu, 1), 16);
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "IntersectRect")) {
        uint32_t r1 = arg(cpu, 1), r2 = arg(cpu, 2);
        int32_t l = (int32_t)mem_rd32(mem, r1) > (int32_t)mem_rd32(mem, r2) ? (int32_t)mem_rd32(mem, r1)
                                                                            : (int32_t)mem_rd32(mem, r2);
        int32_t t = (int32_t)mem_rd32(mem, r1 + 4) > (int32_t)mem_rd32(mem, r2 + 4)
                        ? (int32_t)mem_rd32(mem, r1 + 4)
                        : (int32_t)mem_rd32(mem, r2 + 4);
        int32_t r = (int32_t)mem_rd32(mem, r1 + 8) < (int32_t)mem_rd32(mem, r2 + 8)
                        ? (int32_t)mem_rd32(mem, r1 + 8)
                        : (int32_t)mem_rd32(mem, r2 + 8);
        int32_t b = (int32_t)mem_rd32(mem, r1 + 12) < (int32_t)mem_rd32(mem, r2 + 12)
                        ? (int32_t)mem_rd32(mem, r1 + 12)
                        : (int32_t)mem_rd32(mem, r2 + 12);
        if (l < r && t < b) {
            mem_wr32(mem, first, (uint32_t)l);
            mem_wr32(mem, first + 4, (uint32_t)t);
            mem_wr32(mem, first + 8, (uint32_t)r);
            mem_wr32(mem, first + 12, (uint32_t)b);
            finish(cpu, 3, 1);
        } else {
            memset(mem + first, 0, 16);
            finish(cpu, 3, 0);
        }
    } else if (!strcmp(name, "ClientToScreen") || !strcmp(name, "ScreenToClient")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "PeekMessageA")) {
        uint32_t lpmsg = first;
        uint32_t min_msg = arg(cpu, 2), max_msg = arg(cpu, 3), remove_flag = arg(cpu, 4);
        DD2Msg m;
        if (pop_matching_msg(process, min_msg, max_msg, (remove_flag & 1u) != 0, &m)) {
            // Update cursor position before returning mouse messages so PFLib's GetCursorPos sees it.
            if (m.message >= 0x0200u && m.message <= 0x020au) {
                process->mouse_x = m.x;
                process->mouse_y = m.y;
            }
            mem_wr32(mem, lpmsg + 0, m.hwnd);
            mem_wr32(mem, lpmsg + 4, m.message);
            mem_wr32(mem, lpmsg + 8, m.wparam);
            mem_wr32(mem, lpmsg + 12, m.lparam);
            mem_wr32(mem, lpmsg + 16, m.time);
            mem_wr32(mem, lpmsg + 20, (uint32_t)m.x);
            mem_wr32(mem, lpmsg + 24, (uint32_t)m.y);
            finish(cpu, 5, 1);
        } else {
            dd2_audio_tick(process);
            if (process->cfg.custom_cfg && process->cfg.tick_workers)
                process->cfg.tick_workers(process);
            finish(cpu, 5, 0);
        }
    } else if (!strcmp(name, "TranslateMessage")) {
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "DispatchMessageA")) {
        uint32_t lpmsg = first;
        uint32_t hwnd = mem_rd32(mem, lpmsg + 0);
        uint32_t message = mem_rd32(mem, lpmsg + 4);
        uint32_t wparam = mem_rd32(mem, lpmsg + 8);
        uint32_t lparam = mem_rd32(mem, lpmsg + 12);
        uint32_t ret = call_wndproc(process, hwnd, message, wparam, lparam);
        finish(cpu, 1, ret);
    } else if (!strcmp(name, "PostMessageA")) {
        bool ok = dd2_post_msg(process, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3), process->mouse_x, process->mouse_y);
        finish(cpu, 4, ok);
    } else if (!strcmp(name, "PostQuitMessage")) {
        dd2_post_quit(process, first);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "DefWindowProcA")) {
        finish(cpu, 4, 0);
    } else if (!strcmp(name, "GetKeyState")) {
        uint32_t vk = first & 0xffu;
        uint32_t val = (process->key_state[vk] & 0x80u) ? 0x8000u : 0u;
        finish(cpu, 1, val);
    } else if (!strcmp(name, "SetClassLongA")) {
        if ((int32_t)arg(cpu, 1) != -12)
            recomp_unimplemented(cpu, slot, "class attribute");
        finish(cpu, 3, 0);
    } else if (!strcmp(name, "GetForegroundWindow") || !strcmp(name, "GetActiveWindow")) {
        finish(cpu, 0, process->window_created ? WINDOW : 0);
    } else if (!strcmp(name, "GetCursorPos")) {
        mem_wr32(mem, first, (uint32_t)process->mouse_x);
        mem_wr32(mem, first + 4, (uint32_t)process->mouse_y);
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "GetWindow")) {
        finish(cpu, 2, arg(cpu, 1) < 2 ? WINDOW : 0);
    } else if (!strcmp(name, "FindWindowA")) {
        finish(cpu, 2, 0);
    } else if (!strcmp(name, "MsgWaitForMultipleObjects")) {
        dd2_audio_tick(process);
        if (process->cfg.custom_cfg && process->cfg.tick_workers)
            process->cfg.tick_workers(process);
        dd2_idle(process);
        finish(cpu, 5, process->msg_count ? 0u : 258u);
    } else if (!strcmp(name, "SystemParametersInfoA")) {
        finish(cpu, 4, 0);
    } else if (!strcmp(name, "wsprintfA")) {
        // cdecl: caller cleans arguments
        finish(cpu, 0, do_wsprintf(process));
    } else if (!strcmp(name, "IsClipboardFormatAvailable") || !strcmp(name, "OpenClipboard") ||
               !strcmp(name, "GetClipboardData")) {
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "CloseClipboard") || !strcmp(name, "EmptyClipboard")) {
        finish(cpu, 0, 1);
    } else if (!strcmp(name, "SetClipboardData")) {
        finish(cpu, 2, 0);
    } else if (!strcmp(name, "IsWindow")) {
        finish(cpu, 1, first == WINDOW && process->window_created);
    } else if (!strcmp(name, "SetParent")) {
        finish(cpu, 2, 0);
    } else if (!strcmp(name, "DrawTextA")) {
        finish(cpu, 5, 16);
    } else {
        recomp_unimplemented(cpu, slot, name);
    }
}
