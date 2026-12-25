#include "startup.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <wctype.h>

static inline uint32_t cfg_exe_base(const DD2Process* p) {
    return p->cfg.custom_cfg ? p->cfg.exe_image_base : 0x00400000u;
}
static inline uint32_t cfg_dll_base(const DD2Process* p) {
    return p->cfg.custom_cfg ? p->cfg.dll_image_base : 0x10000000u;
}
static inline const char* cfg_exe_name(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.exe_name) ? p->cfg.exe_name : "dinerdash2.exe";
}
static inline const char* cfg_exe_path(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.exe_path) ? p->cfg.exe_path : "C:\\DD2\\dinerdash2.exe";
}
static inline const char* cfg_virtual_dir(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.virtual_dir) ? p->cfg.virtual_dir : "C:\\DD2";
}
static inline const char* cfg_virtual_save_dir(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.virtual_save_dir) ? p->cfg.virtual_save_dir : "C:\\DD2Save";
}
static inline uint32_t cfg_version_ms(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.version_ms) ? p->cfg.version_ms : 0x00010000u;
}
static inline uint32_t cfg_version_ls(const DD2Process* p) {
    return (p->cfg.custom_cfg && p->cfg.version_ls) ? p->cfg.version_ls : 0x000000e4u;
}

uint32_t dd2_now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint32_t)((uint64_t)now.tv_sec * 1000u + (uint64_t)now.tv_nsec / 1000000u);
}

// Recycle guest addresses without putting host pointers in translated memory.
// Each 16-byte header stores the requested size, capacity class, free-list link
// and owning heap. A zero owner indicates a free block.
static uint32_t allocate(DD2Process* p, uint32_t owner, uint32_t bytes) {
    const uint32_t end = 0x0ec00000u;
    if (bytes > (1u << 26))
        return 0;
    unsigned bin = 4;
    while ((1u << bin) < bytes)
        ++bin;
    uint32_t capacity = 1u << bin;
    uint8_t* mem = p->cpu.mem;
    uint32_t base = p->free_blocks[bin];
    if (base) {
        p->free_blocks[bin] = mem_rd32(mem, base + 8);
        memset(mem + base + 16, 0, bytes);
    } else {
        base = p->heap_next;
        if (base >= end - 16 || capacity > end - base - 16) {
            if (getenv("DD2_TRACE_HEAP"))
                fprintf(stderr, "HeapAlloc OOM: req=%u cap=%u heap_next=%x\n", bytes, capacity, p->heap_next);
            return 0;
        }
        p->heap_next = base + 16 + capacity;
        mem_wr32(mem, base + 4, bin);
    }
    mem_wr32(mem, base, bytes);
    mem_wr32(mem, base + 12, owner);
    return base + 16;
}

static bool heap_valid(DD2Process* p, uint32_t owner, uint32_t ptr) {
    return owner && !(ptr & 15) && ptr >= 0x01000010 && ptr < p->heap_next &&
           mem_rd32(p->cpu.mem, ptr - 4) == owner && mem_rd32(p->cpu.mem, ptr - 12) <= 26;
}

static bool release_block(DD2Process* p, uint32_t owner, uint32_t ptr) {
    if (!ptr)
        return true;
    if (!heap_valid(p, owner, ptr))
        return false;
    uint8_t* mem = p->cpu.mem;
    unsigned bin = mem_rd32(mem, ptr - 12);
    mem_wr32(mem, ptr - 4, 0);
    mem_wr32(mem, ptr - 8, p->free_blocks[bin]);
    p->free_blocks[bin] = ptr - 16;
    return true;
}

uint32_t dd2_heap_alloc(DD2Process* p, uint32_t owner, uint32_t bytes) {
    return allocate(p, owner, bytes);
}

bool dd2_heap_free(DD2Process* p, uint32_t owner, uint32_t ptr) {
    return release_block(p, owner, ptr);
}

static uint32_t resize_block(DD2Process* p, uint32_t owner, uint32_t flags, uint32_t src, uint32_t bytes) {
    uint8_t* mem = p->cpu.mem;
    if (!heap_valid(p, owner, src))
        return 0;
    uint32_t old = mem_rd32(mem, src - 16);
    if (bytes <= (1u << mem_rd32(mem, src - 12))) {
        if (bytes > old && (flags & 8))
            memset(mem + src + old, 0, bytes - old);
        mem_wr32(mem, src - 16, bytes);
        return src;
    }
    if (flags & 16)
        return 0;
    uint32_t dst = allocate(p, owner, bytes);
    if (dst) {
        memcpy(mem + dst, mem + src, old);
        release_block(p, owner, src);
    }
    return dst;
}

// Windows-1252 differs from Latin-1 only in the 0x80..0x9f range.
static const uint16_t cp1252[32] = {0x20ac, 0x81,   0x201a, 0x192,  0x201e, 0x2026, 0x2020, 0x2021,
                                    0x2c6,  0x2030, 0x160,  0x2039, 0x152,  0x8d,   0x17d,  0x8f,
                                    0x90,   0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
                                    0x2dc,  0x2122, 0x161,  0x203a, 0x153,  0x9d,   0x17e,  0x178};

static uint8_t narrow(uint16_t ch) {
    if (ch < 128 || (ch >= 160 && ch < 256))
        return (uint8_t)ch;
    for (int i = 0; i < 32; ++i)
        if (cp1252[i] == ch)
            return 128 + i;
    return '?';
}

static void kernel32(DD2Process* process, const char* name, uint32_t slot) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    if (dd2_file_call(process, name))
        return;
    if (!strcmp(name, "GetSystemDirectoryA") || !strcmp(name, "GetWindowsDirectoryA") ||
        !strcmp(name, "GetCurrentDirectoryA")) {
        const char* path = cfg_virtual_dir(process);
        uint32_t dst = arg(cpu, 1), capacity = first;
        if (strcmp(name, "GetCurrentDirectoryA")) {
            path = name[3] == 'S' ? "C:\\Windows\\System32" : "C:\\Windows";
            dst = first;
            capacity = arg(cpu, 1);
        }
        uint32_t size = (uint32_t)strlen(path);
        if (capacity > size)
            memcpy(mem + dst, path, size + 1);
        finish(cpu, 2, size + (capacity <= size));
    } else if (!strcmp(name, "GetShortPathNameA")) {
        uint32_t size = (uint32_t)strlen((char*)mem + first);
        uint32_t capacity = arg(cpu, 2);
        if (capacity > size)
            memmove(mem + arg(cpu, 1), mem + first, size + 1);
        finish(cpu, 3, size + (capacity <= size));
    } else if (!strcmp(name, "SetCurrentDirectoryA")) {
        const char* path = (const char*)mem + first;
        const char* vdir = cfg_virtual_dir(process);
        size_t vlen = strlen(vdir);
        bool valid = !strcasecmp(path, vdir) ||
                     (!strncasecmp(path, vdir, vlen) && (path[vlen] == '\\' || path[vlen] == '/') && path[vlen + 1] == '\0') ||
                     !strcmp(path, ".");
        if (!valid)
            cpu->last_error = 3;
        finish(cpu, 1, valid);
    } else if (!strcmp(name, "CreateMutexA")) {
        // Private, single-instance process.
        cpu->last_error = 0;
        finish(cpu, 3, 0x40000000u + ++process->mutex_count);
    } else if (!strcmp(name, "CreateEventA")) {
        cpu->last_error = 0;
        finish(cpu, 4, 0x40000000u + ++process->mutex_count);
    } else if (!strcmp(name, "ReleaseMutex") || !strcmp(name, "CloseHandle")) {
        finish(cpu, 1, (first > 0x40000000u && first <= 0x40000000u + process->mutex_count) ||
                           (first >= 0x4100u && first < 0x4100u + process->worker_count));
    } else if (!strcmp(name, "GetTimeZoneInformation")) {
        memset(mem + first, 0, 172);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "CreateThread")) {
        // Record workers without spawning concurrent guest threads.
        uint32_t i = process->worker_count;
        if (i >= 2 || arg(cpu, 4))
            recomp_unimplemented(cpu, slot, "unexpected worker");
        process->workers[i].entry = arg(cpu, 2);
        process->workers[i].argument = arg(cpu, 3);
        process->worker_count++;
        if (arg(cpu, 5))
            mem_wr32(mem, arg(cpu, 5), i + 2);
        finish(cpu, 6, 0x4100 + i);
    } else if (!strcmp(name, "SetThreadPriority")) {
        finish(cpu, 2, first - 0x4100 < process->worker_count);
    } else if (!strcmp(name, "GetExitCodeThread")) {
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), 0);
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "Sleep")) {
        uint32_t ms = first;
        if (process->sleep_ms_cap && ms > process->sleep_ms_cap)
            ms = process->sleep_ms_cap;
        if (ms > 0 && process->sleep_ms_cap != UINT32_MAX) {
            struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
            nanosleep(&ts, NULL);
        }
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "LoadLibraryA")) {
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "load: %s\n", mem + first);
        cpu->last_error = 126;
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "FreeLibrary")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "OutputDebugStringA")) {
        if (getenv("DD2_TRACE_IMPORTS") || getenv("DD2_TRACE_DEBUG"))
            fprintf(stderr, "guest: %.512s\n", mem + first);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "WaitForSingleObject")) {
        if ((first <= 0x40000000u || first > 0x40000000u + process->mutex_count) &&
            !(first >= 0x4100u && first < 0x4100u + process->worker_count))
            recomp_unimplemented(cpu, slot, "wait on unknown handle");
        finish(cpu, 2, 0);
    } else if (!strcmp(name, "InterlockedExchange")) {
        uint32_t old = mem_rd32(mem, first);
        mem_wr32(mem, first, arg(cpu, 1));
        finish(cpu, 2, old);
    } else if (!strcmp(name, "GetVersionExA")) {
        uint32_t size = mem_rd32(mem, first);
        if (size != 148 && size != 156) {
            finish(cpu, 1, 0);
            return;
        }
        memset(mem + first + 4, 0, size - 4);
        mem_wr32(mem, first + 4, 5);
        mem_wr32(mem, first + 8, 1);
        mem_wr32(mem, first + 12, 2600);
        mem_wr32(mem, first + 16, 2);
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "HeapCreate")) {
        finish(cpu, 3, ++process->heaps);
    } else if (!strcmp(name, "HeapDestroy")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "HeapAlloc")) {
        finish(cpu, 3, allocate(process, first, arg(cpu, 2)));
    } else if (!strcmp(name, "HeapSize")) {
        finish(cpu, 3,
               heap_valid(process, first, arg(cpu, 2)) ? mem_rd32(mem, arg(cpu, 2) - 16) : UINT32_MAX);
    } else if (!strcmp(name, "HeapReAlloc")) {
        finish(cpu, 4, resize_block(process, first, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3)));
    } else if (!strcmp(name, "HeapFree")) {
        finish(cpu, 3, release_block(process, first, arg(cpu, 2)));
    } else if (!strcmp(name, "GlobalAlloc")) {
        finish(cpu, 2, allocate(process, 0x7fff0001u, arg(cpu, 1)));
    } else if (!strcmp(name, "GlobalLock")) {
        finish(cpu, 1, first);
    } else if (!strcmp(name, "GlobalUnlock")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "VirtualAlloc")) {
        finish(cpu, 4, allocate(process, 0x7fff0002u, arg(cpu, 1)));
    } else if (!strcmp(name, "VirtualFree")) {
        finish(cpu, 3, release_block(process, 0x7fff0002u, first));
    } else if (!strcmp(name, "InitializeCriticalSection") || !strcmp(name, "DeleteCriticalSection") ||
               !strcmp(name, "EnterCriticalSection") || !strcmp(name, "LeaveCriticalSection")) {
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "TlsAlloc")) {
        uint32_t index = 0;
        while (index < 64 && (process->tls_used & (UINT64_C(1) << index)))
            ++index;
        if (index < 64)
            process->tls_used |= UINT64_C(1) << index;
        finish(cpu, 0, index == 64 ? UINT32_MAX : index);
    } else if (!strcmp(name, "TlsGetValue")) {
        cpu->last_error = first < 64 ? 0 : 87;
        finish(cpu, 1, first < 64 ? process->tls[first] : 0);
    } else if (!strcmp(name, "TlsSetValue")) {
        if (first < 64)
            process->tls[first] = arg(cpu, 1);
        finish(cpu, 2, first < 64);
    } else if (!strcmp(name, "TlsFree")) {
        if (first < 64) {
            process->tls_used &= ~(UINT64_C(1) << first);
            process->tls[first] = 0;
        }
        finish(cpu, 1, first < 64);
    } else if (!strcmp(name, "GetSystemTimeAsFileTime")) {
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        mem_wr64(mem, first, ((uint64_t)now.tv_sec + UINT64_C(11644473600)) * 10000000 + (uint64_t)now.tv_nsec / 100);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "GetTickCount") || !strcmp(name, "QueryPerformanceCounter")) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t micros =
            (uint64_t)now.tv_sec * 1000000 + (uint64_t)now.tv_nsec / 1000 + process->time_offset_ms * 1000u;
        if (name[0] == 'G')
            finish(cpu, 0, (uint32_t)(micros / 1000));
        else {
            mem_wr64(mem, first, micros);
            finish(cpu, 1, 1);
        }
    } else if (!strcmp(name, "GetCurrentThreadId") || !strcmp(name, "GetCurrentProcessId")) {
        finish(cpu, 0, 1);
    } else if (!strcmp(name, "GetCurrentProcess")) {
        finish(cpu, 0, UINT32_MAX);
    } else if (!strcmp(name, "GetLastError")) {
        finish(cpu, 0, cpu->last_error);
    } else if (!strcmp(name, "SetLastError")) {
        cpu->last_error = first;
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "GetACP")) {
        finish(cpu, 0, 1252);
    } else if (!strcmp(name, "GetOEMCP")) {
        finish(cpu, 0, 437);
    } else if (!strcmp(name, "GetUserDefaultLCID")) {
        finish(cpu, 0, 0x0409);
    } else if (!strcmp(name, "IsValidLocale") || !strcmp(name, "IsValidCodePage")) {
        finish(cpu, name[7] == 'L' ? 2 : 1, 1);
    } else if (!strcmp(name, "GetLocaleInfoA")) {
        const char* val = "0";
        uint32_t lctype = arg(cpu, 1) & 0xffffu;
        if (lctype == 0x1004)
            val = "1252";
        else if (lctype == 0x000e)
            val = ".";
        else if (lctype == 0x000f)
            val = ",";
        uint32_t dst = arg(cpu, 2), cap = arg(cpu, 3);
        uint32_t len = (uint32_t)strlen(val) + 1;
        if (cap >= len && dst)
            memcpy(mem + dst, val, len);
        finish(cpu, 4, len);
    } else if (!strcmp(name, "GetDateFormatA") || !strcmp(name, "GetTimeFormatA")) {
        const char* val = name[3] == 'D' ? "1/1/2006" : "12:00:00";
        uint32_t dst = arg(cpu, 4), cap = arg(cpu, 5);
        uint32_t len = (uint32_t)strlen(val) + 1;
        if (cap >= len && dst)
            memcpy(mem + dst, val, len);
        finish(cpu, 6, len);
    } else if (!strcmp(name, "CompareStringA")) {
        uint32_t flags = arg(cpu, 1);
        const char* s1 = (const char*)mem + arg(cpu, 2);
        int32_t c1 = (int32_t)arg(cpu, 3);
        const char* s2 = (const char*)mem + arg(cpu, 4);
        int32_t c2 = (int32_t)arg(cpu, 5);
        size_t n1 = c1 < 0 ? strlen(s1) : (size_t)c1;
        size_t n2 = c2 < 0 ? strlen(s2) : (size_t)c2;
        size_t n = n1 < n2 ? n1 : n2;
        int cmp = 0;
        for (size_t i = 0; i < n; i++) {
            unsigned char a = (unsigned char)s1[i], b = (unsigned char)s2[i];
            if (flags & 1u) {
                a = (unsigned char)tolower(a);
                b = (unsigned char)tolower(b);
            }
            if (a != b) {
                cmp = a < b ? -1 : 1;
                break;
            }
        }
        if (!cmp && n1 != n2)
            cmp = n1 < n2 ? -1 : 1;
        finish(cpu, 6, cmp < 0 ? 1u : cmp == 0 ? 2u : 3u);
    } else if (!strcmp(name, "CompareStringW")) {
        uint32_t flags = arg(cpu, 1);
        uint32_t p1 = arg(cpu, 2), p2 = arg(cpu, 4);
        int32_t c1 = (int32_t)arg(cpu, 3), c2 = (int32_t)arg(cpu, 5);
        size_t n1 = 0, n2 = 0;
        if (c1 < 0)
            while (mem_rd16(mem, p1 + 2 * n1))
                n1++;
        else
            n1 = (size_t)c1;
        if (c2 < 0)
            while (mem_rd16(mem, p2 + 2 * n2))
                n2++;
        else
            n2 = (size_t)c2;
        size_t n = n1 < n2 ? n1 : n2;
        int cmp = 0;
        for (size_t i = 0; i < n; i++) {
            uint16_t a = mem_rd16(mem, p1 + 2 * i), b = mem_rd16(mem, p2 + 2 * i);
            if (flags & 1u) {
                a = (uint16_t)towlower(a);
                b = (uint16_t)towlower(b);
            }
            if (a != b) {
                cmp = a < b ? -1 : 1;
                break;
            }
        }
        if (!cmp && n1 != n2)
            cmp = n1 < n2 ? -1 : 1;
        finish(cpu, 6, cmp < 0 ? 1u : cmp == 0 ? 2u : 3u);
    } else if (!strcmp(name, "GetCPInfo")) {
        uint32_t info = arg(cpu, 1);
        memset(mem + info, 0, 20);
        mem_wr32(mem, info, 1);
        mem[info + 4] = '?';
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "LCMapStringW")) {
        uint32_t flags = arg(cpu, 1), src = arg(cpu, 2), count = arg(cpu, 3);
        uint32_t dst = arg(cpu, 4), capacity = arg(cpu, 5);
        if (count == UINT32_MAX) {
            count = 0;
            while (mem_rd16(mem, src + 2 * count))
                ++count;
            ++count;
        }
        if (capacity && capacity < count) {
            cpu->last_error = 122;
            count = 0;
        }
        for (uint32_t i = 0; capacity && i < count; ++i) {
            uint16_t ch = mem_rd16(mem, src + 2 * i);
            if (flags & 0x100)
                ch = (uint16_t)towlower(ch);
            if (flags & 0x200)
                ch = (uint16_t)towupper(ch);
            mem_wr16(mem, dst + 2 * i, ch);
        }
        finish(cpu, 6, count);
    } else if (!strcmp(name, "LCMapStringA")) {
        uint32_t flags = arg(cpu, 1), src = arg(cpu, 2), count = arg(cpu, 3);
        uint32_t dst = arg(cpu, 4), capacity = arg(cpu, 5);
        if (count == UINT32_MAX) {
            count = (uint32_t)strlen((char*)mem + src) + 1;
        }
        if (capacity && capacity < count) {
            cpu->last_error = 122;
            count = 0;
        }
        for (uint32_t i = 0; capacity && i < count; ++i) {
            uint8_t ch = mem[src + i];
            if (flags & 0x100)
                ch = (uint8_t)tolower(ch);
            if (flags & 0x200)
                ch = (uint8_t)toupper(ch);
            mem[dst + i] = ch;
        }
        finish(cpu, 6, count);
    } else if (!strcmp(name, "GetStringTypeW")) {
        uint32_t src = arg(cpu, 1), count = arg(cpu, 2), dest = arg(cpu, 3);
        if (count == UINT32_MAX) {
            count = 0;
            while (mem_rd16(mem, src + 2 * count))
                ++count;
            ++count;
        }
        for (uint32_t i = 0; i < count; ++i) {
            uint16_t ch = mem_rd16(mem, src + 2 * i);
            uint16_t flags = 0;
            if (ch >= 'A' && ch <= 'Z')
                flags |= 0x101;
            if (ch >= 'a' && ch <= 'z')
                flags |= 0x102;
            if (ch >= '0' && ch <= '9')
                flags |= 0x004;
            if ((ch >= 9 && ch <= 13) || ch == 32)
                flags |= 0x008;
            if (ch < 32 || ch == 127)
                flags |= 0x020;
            if (ch == 9 || ch == 32)
                flags |= 0x040;
            if ((flags & 4) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F'))
                flags |= 0x080;
            if (!flags && ch < 127)
                flags |= 0x010;
            mem_wr16(mem, dest + 2 * i, flags);
        }
        finish(cpu, 4, 1);
    } else if (!strcmp(name, "WideCharToMultiByte") || !strcmp(name, "MultiByteToWideChar")) {
        int wide = name[0] == 'W';
        uint32_t src = arg(cpu, 2), count = arg(cpu, 3);
        uint32_t dest = arg(cpu, 4), capacity = arg(cpu, 5);
        if (count == UINT32_MAX) {
            count = 0;
            while (wide ? mem_rd16(mem, src + 2 * count) : mem[src + count])
                ++count;
            ++count;
        }
        if (capacity && capacity < count) {
            cpu->last_error = 122;
            count = 0;
        }
        for (uint32_t i = 0; capacity && i < count; ++i) {
            uint16_t ch = wide ? mem_rd16(mem, src + 2 * i) : mem[src + i];
            if (!wide && ch >= 128 && ch < 160)
                ch = cp1252[ch - 128];
            if (wide)
                mem[dest + i] = narrow(ch);
            else
                mem_wr16(mem, dest + 2 * i, ch);
        }
        finish(cpu, wide ? 8 : 6, count);
    } else if (!strcmp(name, "lstrcpyA")) {
        uint32_t dst = first, src = arg(cpu, 1);
        if (dst && src)
            strcpy((char*)mem + dst, (const char*)mem + src);
        finish(cpu, 2, dst);
    } else if (!strcmp(name, "lstrcpynA")) {
        uint32_t dst = first, src = arg(cpu, 1);
        int32_t maxc = (int32_t)arg(cpu, 2);
        if (maxc > 0) {
            int32_t i = 0;
            for (; i + 1 < maxc && mem[src + i]; i++)
                mem[dst + i] = mem[src + i];
            mem[dst + i] = '\0';
        }
        finish(cpu, 3, dst);
    } else if (!strcmp(name, "GetCommandLineA")) {
        finish(cpu, 0, 0x60000);
    } else if (!strcmp(name, "GetStartupInfoA")) {
        memset(mem + first, 0, 68);
        mem_wr32(mem, first, 68);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "GetEnvironmentStringsW") || !strcmp(name, "GetEnvironmentStrings")) {
        finish(cpu, 0, 0x61000);
    } else if (!strcmp(name, "FreeEnvironmentStringsW") || !strcmp(name, "FreeEnvironmentStringsA")) {
        finish(cpu, 1, 1);
    } else if (!strcmp(name, "GetStdHandle")) {
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "SetHandleCount")) {
        finish(cpu, 1, first);
    } else if (!strcmp(name, "GetModuleFileNameA")) {
        uint32_t dll_base = cfg_dll_base(process);
        const char* path = (dll_base && first == dll_base) ? "C:\\DD2\\pflib.dll" : cfg_exe_path(process);
        uint32_t size = arg(cpu, 2);
        uint32_t count = strlen(path) < size ? (uint32_t)strlen(path) : size;
        memcpy(mem + arg(cpu, 1), path, count + (count < size));
        finish(cpu, 3, count);
    } else if (!strcmp(name, "GetModuleHandleA")) {
        const char* module = (const char*)mem + first;
        uint32_t handle = 0;
        if (!first || !strcasecmp(module, cfg_exe_name(process)))
            handle = cfg_exe_base(process);
        else if (cfg_dll_base(process) && !strcasecmp(module, "pflib.dll"))
            handle = cfg_dll_base(process);
        else if (!strcasecmp(module, "kernel32.dll"))
            handle = 0x70000000;
        finish(cpu, 1, handle);
    } else if (!strcmp(name, "GetProcAddress")) {
        // The XP CRT uses its statically imported TLS functions when FLS is absent.
        cpu->last_error = 127;
        finish(cpu, 2, 0);
    } else if (!strcmp(name, "SetUnhandledExceptionFilter")) {
        uint32_t previous = process->unhandled_filter;
        process->unhandled_filter = first;
        finish(cpu, 1, previous);
    } else if (!strcmp(name, "IsBadReadPtr") || !strcmp(name, "IsBadWritePtr") || !strcmp(name, "IsBadCodePtr")) {
        finish(cpu, strcmp(name, "IsBadCodePtr") ? 2 : 1, first == 0);
    } else if (!strcmp(name, "GetDriveTypeA")) {
        finish(cpu, 1, 3); // DRIVE_FIXED
    } else if (!strcmp(name, "WritePrivateProfileStringA")) {
        finish(cpu, 4, 1);
    } else if (!strcmp(name, "ExitProcess")) {
        process->quit_posted = true;
        if (process->cfg.custom_cfg && process->cfg.abort_to_main)
            process->cfg.abort_to_main(process, 1);
        else if (process->exit_jump)
            longjmp(*process->exit_jump, 1);
        finish(cpu, 1, 0);
    } else {
        recomp_unimplemented(cpu, slot, name);
    }
}

void recomp_import_call(CpuContext* cpu, uint32_t slot, const char* dll, const char* name) {
    DD2Process* process = (DD2Process*)cpu;
    if (getenv("DD2_TRACE_IMPORTS"))
        fprintf(stderr, "%08x %s!%s\n", mem_rd32(cpu->mem, cpu->esp), dll, name);
    if (process->cfg.custom_cfg && process->cfg.custom_import_call &&
        process->cfg.custom_import_call(process, slot, dll, name)) {
        return;
    }
    if (!strcasecmp(dll, "ddraw.dll") && !strcmp(name, "DirectDrawCreateEx")) {
        dd2_create_display(process);
    } else if (!strcasecmp(dll, "ddraw.dll") && !strcmp(name, "DirectDrawEnumerateExA")) {
        finish(cpu, 3, 0);
    } else if (!strcasecmp(dll, "dsound.dll") && !strcmp(name, "ord_1")) {
        dd2_audio_create(process);
    } else if (!strcasecmp(dll, "ole32.dll") && !strcmp(name, "CoInitialize")) {
        finish(cpu, 1, 0);
    } else if (!strcasecmp(dll, "ole32.dll") && !strcmp(name, "CoCreateGuid")) {
        static const uint8_t guid[16] = {0x34, 0x43, 0x19, 0x51, 0x0d, 0x20, 0xb2, 0x41,
                                         0x8a, 0x37, 0xa0, 0xff, 0x80, 0x93, 0xaf, 0x62};
        memcpy(cpu->mem + arg(cpu, 0), guid, sizeof(guid));
        finish(cpu, 1, 0);
    } else if (!strcasecmp(dll, "shell32.dll") && !strcmp(name, "SHGetSpecialFolderPathA")) {
        const char* path = cfg_virtual_save_dir(process);
        uint32_t dst = arg(cpu, 1);
        if (process->save_dir && dst) {
            memcpy(cpu->mem + dst, path, strlen(path) + 1);
            finish(cpu, 4, 1);
        } else {
            finish(cpu, 4, 0);
        }
    } else if (!strcasecmp(dll, "shell32.dll") && !strcmp(name, "ShellExecuteA")) {
        // Safe offline no-op for "Get More Diner Dash!" / external URLs.
        finish(cpu, 6, 33);
    } else if (!strcasecmp(dll, "advapi32.dll")) {
        if (!strcmp(name, "RegOpenKeyExA"))
            finish(cpu, 5, 2); // ERROR_FILE_NOT_FOUND
        else if (!strcmp(name, "RegSetValueExA"))
            finish(cpu, 6, 0);
        else if (!strcmp(name, "RegFlushKey") || !strcmp(name, "RegCloseKey"))
            finish(cpu, 1, 0);
        else
            recomp_unimplemented(cpu, slot, name);
    } else if (!strcasecmp(dll, "wininet.dll")) {
        // Offline mode: fail InternetOpen / requests cleanly so local high scores work.
        cpu->last_error = 12007;
        if (!strcmp(name, "InternetOpenA") || !strcmp(name, "HttpOpenRequestA") || !strcmp(name, "HttpQueryInfoA"))
            finish(cpu, !strcmp(name, "HttpOpenRequestA") ? 8 : 5, 0);
        else if (!strcmp(name, "InternetConnectA"))
            finish(cpu, 8, 0);
        else if (!strcmp(name, "InternetOpenUrlA"))
            finish(cpu, 6, 0);
        else if (!strcmp(name, "InternetCloseHandle"))
            finish(cpu, 1, 1);
        else if (!strcmp(name, "InternetReadFile") || !strcmp(name, "InternetQueryDataAvailable") ||
                 !strcmp(name, "InternetSetOptionA") || !strcmp(name, "InternetQueryOptionA") ||
                 !strcmp(name, "HttpAddRequestHeadersA") || !strcmp(name, "InternetCrackUrlA"))
            finish(cpu, 4, 0);
        else if (!strcmp(name, "HttpSendRequestA"))
            finish(cpu, 5, 0);
        else
            recomp_unimplemented(cpu, slot, name);
    } else if (!strcasecmp(dll, "gdi32.dll") && !strcmp(name, "GetDeviceCaps")) {
        uint32_t result = 0;
        switch (arg(cpu, 1)) {
        case 8:
            result = 800;
            break;
        case 10:
            result = 600;
            break;
        case 12:
            result = 32;
            break;
        case 14:
            result = 1;
            break;
        case 24:
            result = UINT32_MAX;
            break; // NUMCOLORS for true color
        case 88:
        case 90:
            result = 96;
            break;
        }
        finish(cpu, 2, result);
    } else if (!strcasecmp(dll, "user32.dll")) {
        dd2_user32(process, slot, name);
    } else if (!strcasecmp(dll, "gdi32.dll") && !strcmp(name, "GetStockObject")) {
        finish(cpu, 1, 0x6000 + arg(cpu, 0));
    } else if (!strcasecmp(dll, "version.dll")) {
        if (!strcmp(name, "GetFileVersionInfoSizeA")) {
            if (arg(cpu, 1))
                mem_wr32(cpu->mem, arg(cpu, 1), 0);
            finish(cpu, 2, 64);
        } else if (!strcmp(name, "GetFileVersionInfoA")) {
            uint32_t len = arg(cpu, 2), dst = arg(cpu, 3);
            if (len >= 52 && dst) {
                uint32_t vms = cfg_version_ms(process);
                uint32_t vls = cfg_version_ls(process);
                memset(cpu->mem + dst, 0, 52);
                mem_wr32(cpu->mem, dst + 0, 0xfeef04bdu);
                mem_wr32(cpu->mem, dst + 4, 0x00010000u);
                mem_wr32(cpu->mem, dst + 8, vms);
                mem_wr32(cpu->mem, dst + 12, vls);
                mem_wr32(cpu->mem, dst + 16, vms);
                mem_wr32(cpu->mem, dst + 20, vls);
                finish(cpu, 4, 1);
            } else {
                finish(cpu, 4, 0);
            }
        } else if (!strcmp(name, "VerQueryValueA")) {
            uint32_t block = arg(cpu, 0);
            const char* sub = (const char*)cpu->mem + arg(cpu, 1);
            uint32_t out_ptr = arg(cpu, 2), out_len = arg(cpu, 3);
            if (!strcmp(sub, "\\")) {
                if (out_ptr)
                    mem_wr32(cpu->mem, out_ptr, block);
                if (out_len)
                    mem_wr32(cpu->mem, out_len, 52);
                finish(cpu, 4, 1);
            } else {
                if (out_ptr)
                    mem_wr32(cpu->mem, out_ptr, 0);
                if (out_len)
                    mem_wr32(cpu->mem, out_len, 0);
                finish(cpu, 4, 0);
            }
        } else {
            recomp_unimplemented(cpu, slot, name);
        }
    } else if (!strcasecmp(dll, "winmm.dll") && !strcmp(name, "timeGetTime")) {
        kernel32(process, "GetTickCount", slot);
    } else if (!strcasecmp(dll, "kernel32.dll")) {
        kernel32(process, name, slot);
    } else {
        recomp_unimplemented(cpu, slot, name);
    }
}
