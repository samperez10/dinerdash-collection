#include "startup.h"
#include <limits.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>

#define FIRST_HANDLE 0x100u

// Resolve game paths against the supplied asset directory. Never open the
// host paths of Windows drive names, or follow symlinks outside the mount.
static bool resolve_asset(DD2Process* process, const char* name, char* path) {
    char relative[PATH_MAX];
    if (!process->assets || strlen(name) >= sizeof(relative))
        return false;
    strcpy(relative, name);
    for (char* p = relative; *p; p++)
        if (*p == '\\')
            *p = '/';
    const char* local = relative;
    if (!strncasecmp(local, "c:/dd2/", 7))
        local += 7;
    if (!strncasecmp(local, "./", 2))
        local += 2;
    if (strncasecmp(local, "assets/", 7))
        return false;
    char candidate[PATH_MAX];
    size_t len = strlen(process->assets);
    if (snprintf(candidate, sizeof(candidate), "%s/%s", process->assets, local + 7) >= PATH_MAX)
        return false;
    return realpath(candidate, path) && !strncmp(process->assets, path, len) && path[len] == '/';
}

static uint32_t open_file(DD2Process* process, const char* name, uint32_t access, uint32_t mode) {
    char path[PATH_MAX];
    CpuContext* cpu = &process->cpu;
    FILE* file = NULL;
    bool logging = !strcasecmp(name, "C:\\DD2/logfile.txt") || !strcasecmp(name, "C:\\playground.log");
    if (logging && mode == 2) {
        file = tmpfile();
    } else if (!(access & 0x40000000u) && mode == 3 && resolve_asset(process, name, path)) {
        file = fopen(path, "rb");
    }
    if (getenv("DD2_TRACE_IMPORTS"))
        fprintf(stderr, "open %s: %s\n", name, file ? "ok" : "unavailable");
    if (!file) {
        cpu->last_error = 2;
        return UINT32_MAX;
    }
    for (unsigned i = 0; i < DD2_MAX_FILES; i++) {
        if (!process->files[i]) {
            process->files[i] = file;
            process->is_log[i] = logging;
            cpu->last_error = 0;
            return FIRST_HANDLE + i;
        }
    }
    fclose(file);
    cpu->last_error = 4;
    return UINT32_MAX;
}

bool dd2_file_call(DD2Process* process, const char* name) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    uint32_t index = first - FIRST_HANDLE;
    FILE* file = index < DD2_MAX_FILES ? process->files[index] : NULL;
    if (!strcmp(name, "GetFileAttributesA")) {
        const char* requested = (char*)mem + first;
        char path[PATH_MAX];
        struct stat st;
        if (!strcasecmp(requested, "C:\\DD2"))
            finish(cpu, 1, 16);
        else if (resolve_asset(process, requested, path) && !stat(path, &st))
            finish(cpu, 1, S_ISDIR(st.st_mode) ? 16 : 128);
        else {
            cpu->last_error = 2;
            finish(cpu, 1, UINT32_MAX);
        }
    } else if (!strcmp(name, "DeleteFileA")) {
        // No persistent files exist in the read-only startup fixture.
        cpu->last_error = 2;
        finish(cpu, 1, 0);
    } else if (!strcmp(name, "CreateFileA")) {
        finish(cpu, 7, open_file(process, (char*)mem + first, arg(cpu, 1), arg(cpu, 4)));
    } else if (!strcmp(name, "GetFileType")) {
        finish(cpu, 1, file ? 1 : 0);
    } else if (!strcmp(name, "CloseHandle") && file) {
        process->files[index] = NULL;
        finish(cpu, 1, fclose(file) == 0);
    } else if (!strcmp(name, "ReadFile") || !strcmp(name, "WriteFile")) {
        uint32_t addr = arg(cpu, 1), length = arg(cpu, 2), count = arg(cpu, 3);
        bool writing = name[0] == 'W';
        size_t done = 0;
        if (file && !writing) {
            done = fread(mem + addr, 1, length, file);
            if (!process->is_log[index])
                process->asset_bytes += done;
        } else if (file && process->is_log[index]) {
            done = fwrite(mem + addr, 1, length, file);
            if (getenv("DD2_TRACE_IMPORTS"))
                fwrite(mem + addr, 1, done, stderr);
        }
        if (count)
            mem_wr32(mem, count, done);
        finish(cpu, 5, file && !ferror(file) && (!writing || done == length));
    } else if (!strcmp(name, "SetFilePointer") && file) {
        uint32_t whence = arg(cpu, 3);
        int error = whence > 2 || fseek(file, (int32_t)arg(cpu, 1), whence);
        if (arg(cpu, 2))
            mem_wr32(mem, arg(cpu, 2), 0);
        finish(cpu, 4, error ? UINT32_MAX : (uint32_t)ftell(file));
    } else if (!strcmp(name, "GetFileSize") && file) {
        long position = ftell(file);
        fseek(file, 0, SEEK_END);
        long size = ftell(file);
        fseek(file, position, SEEK_SET);
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), 0);
        finish(cpu, 2, (uint32_t)size);
    } else if (!strcmp(name, "FlushFileBuffers") && file) {
        finish(cpu, 1, !fflush(file));
    } else
        return false;
    return true;
}
