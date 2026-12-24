#include "startup.h"
#include "dd2_images.h"
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <wctype.h>
#include <time.h>

// Recycle guest addresses without putting host pointers in translated memory.
// Each 16-byte header stores the requested size, capacity class, free-list link
// and owning heap. A zero owner indicates a free block.
static uint32_t allocate(DD2Process* p, uint32_t owner, uint32_t bytes) {
    const uint32_t end = 0x08000000;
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
        if (base >= end - 16 || capacity > end - base - 16)
            return 0;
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
        const char* path = "C:\\DD2";
        uint32_t dst = arg(cpu, 1), capacity = first;
        if (strcmp(name, "GetCurrentDirectoryA")) {
            path = name[3] == 'S' ? "C:\\Windows\\System32" : "C:\\Windows";
            dst = first;
            capacity = arg(cpu, 1);
        }
        uint32_t size = strlen(path);
        if (capacity > size)
            memcpy(mem + dst, path, size + 1);
        finish(cpu, 2, size + (capacity <= size));
    } else if (!strcmp(name, "GetShortPathNameA")) {
        uint32_t size = strlen((char*)mem + first);
        uint32_t capacity = arg(cpu, 2);
        if (capacity > size)
            memmove(mem + arg(cpu, 1), mem + first, size + 1);
        finish(cpu, 3, size + (capacity <= size));
    } else if (!strcmp(name, "SetCurrentDirectoryA")) {
        const char* path = (const char*)mem + first;
        bool valid = !strcasecmp(path, "C:\\DD2") || !strcasecmp(path, "C:\\DD2\\") || !strcmp(path, ".");
        if (!valid)
            cpu->last_error = 3;
        finish(cpu, 1, valid);
    } else if (!strcmp(name, "CreateMutexA")) {
        // Private, single-instance test process.
        cpu->last_error = 0;
        finish(cpu, 3, 0x4000 + ++process->mutex_count);
    } else if (!strcmp(name, "ReleaseMutex") || !strcmp(name, "CloseHandle")) {
        finish(cpu, 1, first > 0x4000 && first <= 0x4000 + process->mutex_count);
    } else if (!strcmp(name, "GetTimeZoneInformation")) {
        memset(mem + first, 0, 172);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "CreateThread")) {
        // The headless startup fixture records workers without running their event loops.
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
    } else if (!strcmp(name, "FindFirstFileA")) {
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "search: %s\n", mem + first);
        cpu->last_error = 2;
        finish(cpu, 2, UINT32_MAX);
    } else if (!strcmp(name, "LoadLibraryA")) {
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "load: %s\n", mem + first);
        cpu->last_error = 126;
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "OutputDebugStringA")) {
        if (getenv("DD2_TRACE_IMPORTS") || getenv("DD2_TRACE_DEBUG"))
            fprintf(stderr, "guest: %.512s\n", mem + first);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "WaitForSingleObject")) {
        if (first <= 0x4000 || first > 0x4000 + process->mutex_count)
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
    } else if (!strcmp(name, "HeapAlloc")) {
        finish(cpu, 3, allocate(process, first, arg(cpu, 2)));
    } else if (!strcmp(name, "HeapSize")) {
        finish(cpu, 3,
               heap_valid(process, first, arg(cpu, 2)) ? mem_rd32(mem, arg(cpu, 2) - 16) : UINT32_MAX);
    } else if (!strcmp(name, "HeapReAlloc")) {
        finish(cpu, 4, resize_block(process, first, arg(cpu, 1), arg(cpu, 2), arg(cpu, 3)));
    } else if (!strcmp(name, "HeapFree")) {
        finish(cpu, 3, release_block(process, first, arg(cpu, 2)));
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
        mem_wr64(mem, first, (now.tv_sec + UINT64_C(11644473600)) * 10000000 + now.tv_nsec / 100);
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "GetTickCount") || !strcmp(name, "QueryPerformanceCounter")) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        uint64_t micros = (uint64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
        if (name[0] == 'G')
            finish(cpu, 0, (uint32_t)(micros / 1000));
        else {
            mem_wr64(mem, first, micros);
            finish(cpu, 1, 1);
        }
    } else if (!strcmp(name, "GetCurrentThreadId") || !strcmp(name, "GetCurrentProcessId")) {
        finish(cpu, 0, 1);
    } else if (!strcmp(name, "GetLastError")) {
        finish(cpu, 0, cpu->last_error);
    } else if (!strcmp(name, "SetLastError")) {
        cpu->last_error = first;
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "GetACP")) {
        finish(cpu, 0, 1252);
    } else if (!strcmp(name, "GetOEMCP")) {
        finish(cpu, 0, 437);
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
                ch = towlower(ch);
            if (flags & 0x200)
                ch = towupper(ch);
            mem_wr16(mem, dst + 2 * i, ch);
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
        const char* path = first == DD2_DLL_IMAGE_BASE ? "C:\\DD2\\pflib.dll" : "C:\\DD2\\dinerdash2.exe";
        uint32_t size = arg(cpu, 2);
        uint32_t count = strlen(path) < size ? strlen(path) : size;
        memcpy(mem + arg(cpu, 1), path, count + (count < size));
        finish(cpu, 3, count);
    } else if (!strcmp(name, "GetModuleHandleA")) {
        const char* module = (const char*)mem + first;
        uint32_t handle = 0;
        if (!first || !strcasecmp(module, "dinerdash2.exe"))
            handle = DD2_EXE_IMAGE_BASE;
        else if (!strcasecmp(module, "pflib.dll"))
            handle = DD2_DLL_IMAGE_BASE;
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
    } else {
        recomp_unimplemented(cpu, slot, name);
    }
}

void recomp_import_call(CpuContext* cpu, uint32_t slot, const char* dll, const char* name) {
    if (getenv("DD2_TRACE_IMPORTS"))
        fprintf(stderr, "%08x %s!%s\n", mem_rd32(cpu->mem, cpu->esp), dll, name);
    if (!strcasecmp(dll, "ddraw.dll") && !strcmp(name, "DirectDrawCreateEx")) {
        dd2_create_display((DD2Process*)cpu);
    } else if (!strcasecmp(dll, "dsound.dll") && !strcmp(name, "ord_1")) {
        // DirectSoundCreate on the headless test host: DSERR_NODRIVER.
        mem_wr32(cpu->mem, arg(cpu, 1), 0);
        finish(cpu, 3, 0x88780078u);
    } else if (!strcasecmp(dll, "ole32.dll") && !strcmp(name, "CoInitialize")) {
        finish(cpu, 1, 0);
    } else if (!strcasecmp(dll, "ole32.dll") && !strcmp(name, "CoCreateGuid")) {
        static const uint8_t guid[16] = {0x34, 0x43, 0x19, 0x51, 0x0d, 0x20, 0xb2, 0x41,
                                         0x8a, 0x37, 0xa0, 0xff, 0x80, 0x93, 0xaf, 0x62};
        memcpy(cpu->mem + arg(cpu, 0), guid, sizeof(guid));
        finish(cpu, 1, 0);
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
    } else if (!strcasecmp(dll, "user32.dll"))
        dd2_user32((DD2Process*)cpu, slot, name);
    else if (!strcasecmp(dll, "gdi32.dll") && !strcmp(name, "GetStockObject"))
        finish(cpu, 1, 0x6000 + arg(cpu, 0));
    else if (!strcasecmp(dll, "version.dll") && !strcmp(name, "GetFileVersionInfoSizeA")) {
        if (arg(cpu, 1))
            mem_wr32(cpu->mem, arg(cpu, 1), 0);
        cpu->last_error = 1812;
        finish(cpu, 2, 0);
    } else if (!strcasecmp(dll, "winmm.dll") && !strcmp(name, "timeGetTime"))
        kernel32((DD2Process*)cpu, "GetTickCount", slot);
    else if (!strcasecmp(dll, "kernel32.dll"))
        kernel32((DD2Process*)cpu, name, slot);
    else
        recomp_unimplemented(cpu, slot, name);
}
