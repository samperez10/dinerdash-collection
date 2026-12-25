#include "startup.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define FIRST_HANDLE 0x100u
#define FIRST_FIND 0x300u

static bool normalize_rel(const char* name, char* out, size_t cap) {
    size_t n = strlen(name);
    if (n >= cap)
        return false;
    for (size_t i = 0; i <= n; i++)
        out[i] = name[i] == '\\' ? '/' : name[i];
    return true;
}

static bool has_dotdot(const char* rel) {
    const char* p = rel;
    while (*p) {
        while (*p == '/')
            p++;
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\0'))
            return true;
        while (*p && *p != '/')
            p++;
    }
    return false;
}

// Extract relative path under "assets/" if the guest path refers to game assets.
static bool extract_asset_rel(const char* name, char* rel_out, size_t cap) {
    char relative[PATH_MAX];
    if (!normalize_rel(name, relative, sizeof(relative)))
        return false;
    const char* local = relative;
    if (!strncasecmp(local, "c:/dd2/", 7) || !strncasecmp(local, "c:/dd3/", 7) ||
        !strncasecmp(local, "c:/dd4/", 7) || !strncasecmp(local, "c:/dd5/", 7) ||
        !strncasecmp(local, "c:/dd6/", 7))
        local += 7;
    if (!strncasecmp(local, "./", 2))
        local += 2;
    if (strncasecmp(local, "assets/", 7))
        return false;
    const char* tail = local + 7;
    while (*tail == '/')
        tail++;
    if (!*tail || has_dotdot(tail) || strlen(tail) >= cap)
        return false;
    strcpy(rel_out, tail);
    return true;
}

// DD4 Gourmet DLC deduplication alias: downloads/restaurant_<slug>/... -> downloads/_default/...
static bool dedup_asset_rel(const char* rel, char* alt_out, size_t cap) {
    if (strncasecmp(rel, "downloads/restaurant_", 21))
        return false;
    const char* slash = strchr(rel + 21, '/');
    if (!slash)
        return false;
    int n = snprintf(alt_out, cap, "downloads/_default%s", slash);
    return n > 0 && (size_t)n < cap;
}

// One-time sorted case-insensitive asset index for POSIX hosts (handles Windows paths
// like "map/dinertown/background.jpg" -> "map/Dinertown/background.jpg" in O(log N) with zero I/O).
typedef struct {
    char* root;
    char** rels;
    size_t count, cap;
} PosixAssetIndex;

static PosixAssetIndex g_posix_idx;

static int cmp_str_ci(const void* a, const void* b) {
    const char* sa = *(const char* const*)a;
    const char* sb = *(const char* const*)b;
    return strcasecmp(sa, sb);
}

static void index_walk(PosixAssetIndex* idx, const char* root, const char* prefix) {
    char dir_path[PATH_MAX];
    if (prefix[0]) {
        if (snprintf(dir_path, sizeof(dir_path), "%s/%s", root, prefix) >= PATH_MAX) return;
    } else {
        if (snprintf(dir_path, sizeof(dir_path), "%s", root) >= PATH_MAX) return;
    }
    DIR* d = opendir(dir_path);
    if (!d) return;
    struct dirent* de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        char rel[PATH_MAX], full[PATH_MAX];
        if (prefix[0]) {
            if (snprintf(rel, sizeof(rel), "%s/%s", prefix, de->d_name) >= PATH_MAX) continue;
        } else {
            if (snprintf(rel, sizeof(rel), "%s", de->d_name) >= PATH_MAX) continue;
        }
        if (snprintf(full, sizeof(full), "%s/%s", root, rel) >= PATH_MAX) continue;
        if (idx->count == idx->cap) {
            size_t ncap = idx->cap ? idx->cap * 2 : 1024;
            char** nrels = (char**)realloc(idx->rels, ncap * sizeof(char*));
            if (!nrels) break;
            idx->rels = nrels;
            idx->cap = ncap;
        }
        idx->rels[idx->count++] = strdup(rel);
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode))
            index_walk(idx, root, rel);
    }
    closedir(d);
}

static void ensure_posix_index(const char* root) {
    if (g_posix_idx.root && !strcmp(g_posix_idx.root, root))
        return;
    for (size_t i = 0; i < g_posix_idx.count; i++)
        free(g_posix_idx.rels[i]);
    free(g_posix_idx.rels);
    free(g_posix_idx.root);
    memset(&g_posix_idx, 0, sizeof(g_posix_idx));
    g_posix_idx.root = strdup(root);
    index_walk(&g_posix_idx, root, "");
    if (g_posix_idx.count > 1)
        qsort(g_posix_idx.rels, g_posix_idx.count, sizeof(char*), cmp_str_ci);
}

static bool resolve_asset_ci(const char* root, const char* rel, char* path) {
    ensure_posix_index(root);
    if (!g_posix_idx.count)
        return false;
    const char* key = rel;
    char** found = (char**)bsearch(&key, g_posix_idx.rels, g_posix_idx.count, sizeof(char*), cmp_str_ci);
    if (!found)
        return false;
    char candidate[PATH_MAX];
    size_t len = strlen(root);
    if (snprintf(candidate, sizeof(candidate), "%s/%s", root, *found) >= PATH_MAX)
        return false;
    return realpath(candidate, path) && !strncmp(root, path, len) && (path[len] == '/' || path[len] == '\0');
}

// Resolve game asset paths against the supplied POSIX asset directory.
static bool resolve_asset_posix_rel(DD2Process* process, const char* rel, char* path) {
    if (!process->assets || !rel || !rel[0])
        return false;
    char candidate[PATH_MAX];
    size_t len = strlen(process->assets);
    if (snprintf(candidate, sizeof(candidate), "%s/%s", process->assets, rel) >= PATH_MAX)
        return false;
    if (realpath(candidate, path) && !strncmp(process->assets, path, len) && path[len] == '/')
        return true;
    return resolve_asset_ci(process->assets, rel, path);
}

static bool resolve_asset_posix(DD2Process* process, const char* name, char* path) {
    char rel[PATH_MAX], alt[PATH_MAX];
    if (!process->assets || !extract_asset_rel(name, rel, sizeof(rel)))
        return false;
    if (resolve_asset_posix_rel(process, rel, path))
        return true;
    if (dedup_asset_rel(rel, alt, sizeof(alt)))
        return resolve_asset_posix_rel(process, alt, path);
    return false;
}

// Resolve writable save paths under C:\DD2Save\ or non-asset paths under C:\DD2\.
static bool resolve_save_path(DD2Process* process, const char* name, char* out, size_t cap) {
    char relative[PATH_MAX];
    if (!process->save_dir || !normalize_rel(name, relative, sizeof(relative)))
        return false;
    const char* local = relative;
    if (!strncasecmp(local, "c:/dd2save", 10) || !strncasecmp(local, "c:/dd3save", 10) ||
        !strncasecmp(local, "c:/dd4save", 10) || !strncasecmp(local, "c:/dd5save", 10) ||
        !strncasecmp(local, "c:/dd6save", 10)) {
        local += 10;
        if (*local == '/')
            local++;
        else if (*local != '\0')
            return false;
    } else if (!strncasecmp(local, "c:/dd2/", 7) || !strncasecmp(local, "c:/dd3/", 7) ||
               !strncasecmp(local, "c:/dd4/", 7) || !strncasecmp(local, "c:/dd5/", 7) ||
               !strncasecmp(local, "c:/dd6/", 7)) {
        local += 7;
        while (*local == '/')
            local++;
        if (!strncasecmp(local, "assets/", 7) || !strcasecmp(local, "assets") ||
            !strcasecmp(local, "logfile.txt") || !strcasecmp(local, "dinerdash2.exe") ||
            !strcasecmp(local, "Diner Dash - Flo On The Go.exe") ||
            !strcasecmp(local, "dinerdash4.exe") || !strcasecmp(local, "Diner Dash 5 - BOOM.exe") ||
            !strcasecmp(local, "Diner Dash-Flo Through Time.exe") ||
            !strcasecmp(local, "pflib.dll"))
            return false;
    } else {
        return false;
    }
    if (has_dotdot(local))
        return false;
    // Trim trailing slashes and lowercase relative save path to match Windows case-insensitivity
    // (DD4 writes under PlayFirst/... and reads back under playfirst/...).
    char clean[PATH_MAX];
    size_t len = 0;
    for (; local[len] && len + 1 < sizeof(clean); len++)
        clean[len] = (char)tolower((unsigned char)local[len]);
    clean[len] = '\0';
    while (len > 0 && clean[len - 1] == '/')
        clean[--len] = '\0';
    if (len == 0)
        return snprintf(out, cap, "%s", process->save_dir) < (int)cap;
    return snprintf(out, cap, "%s/%s", process->save_dir, clean) < (int)cap;
}

static bool mkdir_recursive(const char* path) {
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s", path) >= PATH_MAX)
        return false;
    struct stat st;
    if (stat(tmp, &st) == 0 && S_ISDIR(st.st_mode))
        return true;
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST && errno != EACCES && errno != EROFS)
                return false;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) == 0 || errno == EEXIST)
        return true;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

// Case-insensitive Windows wildcard match (* and ?; *.* matches everything).
static bool match_win_pattern(const char* pat, const char* str) {
    if (!strcmp(pat, "*.*") || !strcmp(pat, "*"))
        return true;
    const char *p = pat, *s = str, *star_p = NULL, *star_s = NULL;
    while (*s) {
        if (*p == '*') {
            star_p = p++;
            star_s = s;
        } else if (*p == '?' || tolower((unsigned char)*p) == tolower((unsigned char)*s)) {
            p++;
            s++;
        } else if (star_p) {
            p = star_p + 1;
            s = ++star_s;
        } else {
            return false;
        }
    }
    while (*p == '*')
        p++;
    return *p == '\0';
}

static char g_log_sentinel;

static void fill_find_data_raw(uint8_t* mem, uint32_t addr, const char* entry_name, bool is_dir, uint64_t fsize) {
    memset(mem + addr, 0, 320);
    mem_wr32(mem, addr + 0, is_dir ? 0x10u : 0x80u);
    mem_wr32(mem, addr + 28, (uint32_t)(fsize >> 32));
    mem_wr32(mem, addr + 32, (uint32_t)(fsize & 0xffffffffu));
    size_t n = strlen(entry_name);
    if (n > 259)
        n = 259;
    memcpy(mem + addr + 44, entry_name, n);
    mem[addr + 44 + n] = '\0';
}

static bool find_next_raw(DD2Process* process, DD2Find* f, char* out_name, size_t out_cap,
                          bool* out_is_dir, uint64_t* out_size) {
    if (!f->active || !f->dirp)
        return false;
    if (f->is_asset_custom) {
        if (!process->asset_ops || !process->asset_ops->readdir)
            return false;
        char entry_name[260];
        bool is_dir = false;
        while (process->asset_ops->readdir(f->dirp, entry_name, sizeof(entry_name), &is_dir)) {
            if (!strcmp(entry_name, ".") || !strcmp(entry_name, ".."))
                continue;
            if (match_win_pattern(f->pattern, entry_name)) {
                snprintf(out_name, out_cap, "%s", entry_name);
                if (out_is_dir) *out_is_dir = is_dir;
                if (out_size) *out_size = 0;
                return true;
            }
        }
        return false;
    }
    struct dirent* de;
    while ((de = readdir((DIR*)f->dirp)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        if (match_win_pattern(f->pattern, de->d_name)) {
            char full[PATH_MAX];
            struct stat st;
            bool is_dir = false;
            uint64_t fsize = 0;
            if (snprintf(full, sizeof(full), "%s/%s", f->dir, de->d_name) < PATH_MAX && stat(full, &st) == 0) {
                is_dir = S_ISDIR(st.st_mode);
                fsize = (uint64_t)st.st_size;
            }
            snprintf(out_name, out_cap, "%s", de->d_name);
            if (out_is_dir) *out_is_dir = is_dir;
            if (out_size) *out_size = fsize;
            return true;
        }
    }
    return false;
}

static bool find_next_entry(DD2Process* process, DD2Find* f, uint8_t* mem, uint32_t out_addr) {
    char entry_name[260];
    bool is_dir = false;
    uint64_t fsize = 0;
    if (!find_next_raw(process, f, entry_name, sizeof(entry_name), &is_dir, &fsize))
        return false;
    fill_find_data_raw(mem, out_addr, entry_name, is_dir, fsize);
    return true;
}

static uint32_t open_file(DD2Process* process, const char* name, uint32_t access, uint32_t mode) {
    char path[PATH_MAX];
    char rel[PATH_MAX];
    CpuContext* cpu = &process->cpu;
    void* handle = NULL;
    DD2FileKind kind = DD2_FILE_NONE;

    // Reserve a handle slot BEFORE opening/truncating any file on disk so a full
    // handle table can never truncate prefs.dat to 0 bytes via fopen(..., "w+b").
    unsigned slot = DD2_MAX_FILES;
    for (unsigned i = 0; i < DD2_MAX_FILES; i++) {
        if (!process->files[i]) {
            slot = i;
            break;
        }
    }
    if (slot == DD2_MAX_FILES) {
        cpu->last_error = 4; // ERROR_TOO_MANY_OPEN_FILES
        return UINT32_MAX;
    }

    bool logging = !strcasecmp(name, "C:\\DD2/logfile.txt") || !strcasecmp(name, "C:\\playground.log") ||
                   !strcasecmp(name, "C:\\DD2\\logfile.txt") || !strcasecmp(name, "C:\\DD3/logfile.txt") ||
                   !strcasecmp(name, "C:\\DD3\\logfile.txt") || !strcasecmp(name, "C:\\DD4/logfile.txt") ||
                   !strcasecmp(name, "C:\\DD4\\logfile.txt") || !strcasecmp(name, "C:\\DD5/logfile.txt") ||
                   !strcasecmp(name, "C:\\DD5\\logfile.txt") || !strcasecmp(name, "C:\\DD6/logfile.txt") ||
                   !strcasecmp(name, "C:\\DD6\\logfile.txt");
    if (logging && (mode == 2 || mode == 4)) {
        handle = &g_log_sentinel;
        kind = DD2_FILE_LOG;
    } else if (resolve_save_path(process, name, path, sizeof(path))) {
        bool want_write = (access & 0x40000000u) != 0;
        const char* fmode = NULL;
        struct stat st;
        bool exists = stat(path, &st) == 0;
        if (mode == 1) { // CREATE_NEW
            if (!exists)
                fmode = "w+b";
        } else if (mode == 2) { // CREATE_ALWAYS
            fmode = "w+b";
        } else if (mode == 3) { // OPEN_EXISTING
            if (exists)
                fmode = want_write ? "r+b" : "rb";
        } else if (mode == 4) { // OPEN_ALWAYS
            fmode = exists ? (want_write ? "r+b" : "rb") : "w+b";
        } else if (mode == 5) { // TRUNCATE_EXISTING
            if (exists)
                fmode = "w+b";
        }
        if (fmode) {
            if (fmode[0] == 'w') {
                char parent[PATH_MAX];
                snprintf(parent, sizeof(parent), "%s", path);
                char* slash = strrchr(parent, '/');
                if (slash && slash != parent) {
                    *slash = '\0';
                    mkdir_recursive(parent);
                }
            }
            handle = fopen(path, fmode);
            if (handle)
                kind = DD2_FILE_SAVE;
        }
    } else if (!(access & 0x40000000u) && (mode == 3 || mode == 4)) {
        if (process->asset_ops && extract_asset_rel(name, rel, sizeof(rel))) {
            handle = process->asset_ops->open(process->asset_ops->userdata, rel);
            if (!handle) {
                char alt[PATH_MAX];
                if (dedup_asset_rel(rel, alt, sizeof(alt)))
                    handle = process->asset_ops->open(process->asset_ops->userdata, alt);
            }
            if (handle)
                kind = DD2_FILE_ASSET_CUSTOM;
        } else if (resolve_asset_posix(process, name, path)) {
            handle = fopen(path, "rb");
            if (handle)
                kind = DD2_FILE_ASSET_STDIO;
        }
    }

    if (getenv("DD2_TRACE_IMPORTS"))
        fprintf(stderr, "open %s (acc=%x mode=%u): %s\n", name, access, mode, handle ? "ok" : "unavailable");
    if (!handle) {
        cpu->last_error = 2;
        return UINT32_MAX;
    }
    process->files[slot] = handle;
    process->file_kind[slot] = kind;
    if (kind == DD2_FILE_ASSET_STDIO || kind == DD2_FILE_ASSET_CUSTOM) {
        char lower[256];
        size_t n = strlen(name);
        if (n >= sizeof(lower))
            n = sizeof(lower) - 1;
        for (size_t k = 0; k < n; k++)
            lower[k] = (char)tolower((unsigned char)(name[k] == '\\' ? '/' : name[k]));
        lower[n] = '\0';
        process->last_asset_is_cursor = strstr(lower, "cursor/") != NULL;
        process->last_asset_is_grab_cursor = strstr(lower, "cursor/grab") != NULL;
        process->last_asset_is_textfield = strstr(lower, "textfield") != NULL;
    }
    cpu->last_error = 0;
    return FIRST_HANDLE + slot;
}

void dd2_files_close_all(DD2Process* process) {
    for (unsigned i = 0; i < DD2_MAX_FILES; i++) {
        if (!process->files[i])
            continue;
        if (process->file_kind[i] == DD2_FILE_ASSET_CUSTOM && process->asset_ops)
            process->asset_ops->close(process->files[i]);
        else if (process->file_kind[i] != DD2_FILE_LOG)
            fclose((FILE*)process->files[i]);
        process->files[i] = NULL;
        process->file_kind[i] = DD2_FILE_NONE;
    }
    for (unsigned i = 0; i < DD2_MAX_FINDS; i++) {
        if (process->finds[i].active && process->finds[i].dirp) {
            if (process->finds[i].is_asset_custom && process->asset_ops && process->asset_ops->closedir)
                process->asset_ops->closedir(process->finds[i].dirp);
            else if (!process->finds[i].is_asset_custom)
                closedir((DIR*)process->finds[i].dirp);
            process->finds[i].dirp = NULL;
            process->finds[i].active = false;
            process->finds[i].is_asset_custom = false;
        }
    }
}

uint32_t dd2_open_file_path(DD2Process* process, const char* name, uint32_t access, uint32_t mode) {
    return open_file(process, name, access, mode);
}

uint32_t dd2_get_file_attrs_path(DD2Process* process, const char* requested) {
    char path[PATH_MAX], rel[PATH_MAX], alt[PATH_MAX];
    struct stat st;
    if (!strcasecmp(requested, "C:\\DD2") || !strcasecmp(requested, "C:\\DD2\\") ||
        !strcasecmp(requested, "C:\\DD2\\assets") || !strcasecmp(requested, "C:\\DD3") ||
        !strcasecmp(requested, "C:\\DD3\\") || !strcasecmp(requested, "C:\\DD3\\assets") ||
        !strcasecmp(requested, "C:\\DD4") || !strcasecmp(requested, "C:\\DD4\\") ||
        !strcasecmp(requested, "C:\\DD4\\assets") || !strcasecmp(requested, "C:\\DD5") ||
        !strcasecmp(requested, "C:\\DD5\\") || !strcasecmp(requested, "C:\\DD5\\assets") ||
        !strcasecmp(requested, "C:\\DD6") || !strcasecmp(requested, "C:\\DD6\\") ||
        !strcasecmp(requested, "C:\\DD6\\assets") ||
        !strcasecmp(requested, "assets")) {
        return 16u;
    }
    if (resolve_save_path(process, requested, path, sizeof(path)) && !stat(path, &st))
        return S_ISDIR(st.st_mode) ? 16u : 128u;
    if (process->asset_ops && extract_asset_rel(requested, rel, sizeof(rel))) {
        int st_res = process->asset_ops->stat(process->asset_ops->userdata, rel);
        if (!st_res && dedup_asset_rel(rel, alt, sizeof(alt)))
            st_res = process->asset_ops->stat(process->asset_ops->userdata, alt);
        if (st_res == 2) return 16u;
        if (st_res == 1) return 128u;
        process->cpu.last_error = 2;
        return UINT32_MAX;
    }
    if (resolve_asset_posix(process, requested, path) && !stat(path, &st))
        return S_ISDIR(st.st_mode) ? 16u : 128u;
    process->cpu.last_error = 2;
    return UINT32_MAX;
}

bool dd2_create_dir_path(DD2Process* process, const char* requested) {
    char path[PATH_MAX];
    bool ok = resolve_save_path(process, requested, path, sizeof(path)) && mkdir_recursive(path);
    process->cpu.last_error = ok ? 0 : 3;
    return ok;
}

bool dd2_delete_file_path(DD2Process* process, const char* requested) {
    char path[PATH_MAX];
    bool ok = resolve_save_path(process, requested, path, sizeof(path)) && unlink(path) == 0;
    process->cpu.last_error = ok ? 0 : 2;
    return ok;
}

uint32_t dd2_find_first_path(DD2Process* process, const char* req, char* out_name, size_t out_cap,
                             bool* out_is_dir, uint64_t* out_size) {
    char path[PATH_MAX], rel[PATH_MAX], alt[PATH_MAX];
    const char* pat = "*";
    void* dirp = NULL;
    bool is_asset_custom = false;

    if (resolve_save_path(process, req, path, sizeof(path))) {
        char* slash = strrchr(path, '/');
        if (slash) {
            *slash = '\0';
            pat = slash + 1;
            dirp = opendir(path);
        }
    } else if (extract_asset_rel(req, rel, sizeof(rel))) {
        char dir_rel[PATH_MAX];
        char* slash = strrchr(rel, '/');
        if (slash) {
            size_t dlen = (size_t)(slash - rel);
            memcpy(dir_rel, rel, dlen);
            dir_rel[dlen] = '\0';
            pat = slash + 1;
        } else {
            dir_rel[0] = '\0';
            pat = rel;
        }
        if (process->asset_ops && process->asset_ops->opendir) {
            dirp = process->asset_ops->opendir(process->asset_ops->userdata, dir_rel);
            if (!dirp && dedup_asset_rel(dir_rel, alt, sizeof(alt))) {
                dirp = process->asset_ops->opendir(process->asset_ops->userdata, alt);
                if (dirp) snprintf(dir_rel, sizeof(dir_rel), "%s", alt);
            }
            if (dirp) {
                is_asset_custom = true;
                snprintf(path, sizeof(path), "%s", dir_rel);
            }
        } else if (process->assets) {
            char candidate[PATH_MAX];
            const char* try_dirs[2] = {dir_rel, NULL};
            if (dedup_asset_rel(dir_rel, alt, sizeof(alt)))
                try_dirs[1] = alt;
            for (int t = 0; t < 2 && !dirp && try_dirs[t]; t++) {
                int n = try_dirs[t][0]
                            ? snprintf(candidate, sizeof(candidate), "%s/%s", process->assets, try_dirs[t])
                            : snprintf(candidate, sizeof(candidate), "%s", process->assets);
                bool ok = (n > 0 && n < PATH_MAX && realpath(candidate, path) != NULL);
                if (!ok && try_dirs[t][0])
                    ok = resolve_asset_ci(process->assets, try_dirs[t], path);
                if (ok) {
                    size_t base_len = strlen(process->assets);
                    if (!strncmp(process->assets, path, base_len) &&
                        (path[base_len] == '/' || path[base_len] == '\0')) {
                        dirp = opendir(path);
                    }
                }
            }
        }
    }
    if (!dirp) {
        process->cpu.last_error = 2;
        return UINT32_MAX;
    }
    for (unsigned i = 0; i < DD2_MAX_FINDS; i++) {
        if (!process->finds[i].active) {
            DD2Find* f = &process->finds[i];
            f->active = true;
            f->is_asset_custom = is_asset_custom;
            f->dirp = dirp;
            snprintf(f->dir, sizeof(f->dir), "%s", path);
            snprintf(f->pattern, sizeof(f->pattern), "%s", pat);
            if (find_next_raw(process, f, out_name, out_cap, out_is_dir, out_size)) {
                process->cpu.last_error = 0;
                return FIRST_FIND + i;
            }
            if (is_asset_custom && process->asset_ops && process->asset_ops->closedir)
                process->asset_ops->closedir(dirp);
            else if (!is_asset_custom)
                closedir((DIR*)dirp);
            f->dirp = NULL;
            f->active = false;
            f->is_asset_custom = false;
            process->cpu.last_error = 2;
            return UINT32_MAX;
        }
    }
    if (is_asset_custom && process->asset_ops && process->asset_ops->closedir)
        process->asset_ops->closedir(dirp);
    else if (!is_asset_custom)
        closedir((DIR*)dirp);
    process->cpu.last_error = 4;
    return UINT32_MAX;
}

bool dd2_find_next_path(DD2Process* process, uint32_t handle, char* out_name, size_t out_cap,
                        bool* out_is_dir, uint64_t* out_size) {
    uint32_t fi = handle - FIRST_FIND;
    bool ok = fi < DD2_MAX_FINDS && find_next_raw(process, &process->finds[fi], out_name, out_cap, out_is_dir, out_size);
    process->cpu.last_error = ok ? 0 : 18;
    return ok;
}

bool dd2_file_call(DD2Process* process, const char* name) {
    CpuContext* cpu = &process->cpu;
    uint8_t* mem = cpu->mem;
    uint32_t first = arg(cpu, 0);
    uint32_t index = first - FIRST_HANDLE;
    void* handle = index < DD2_MAX_FILES ? process->files[index] : NULL;
    DD2FileKind kind = index < DD2_MAX_FILES ? process->file_kind[index] : DD2_FILE_NONE;

    if (!strcmp(name, "GetFileAttributesA")) {
        const char* requested = (char*)mem + first;
        char path[PATH_MAX], rel[PATH_MAX], alt[PATH_MAX];
        struct stat st;
        if (!strcasecmp(requested, "C:\\DD2") || !strcasecmp(requested, "C:\\DD2\\") ||
            !strcasecmp(requested, "C:\\DD2\\assets") || !strcasecmp(requested, "C:\\DD3") ||
            !strcasecmp(requested, "C:\\DD3\\") || !strcasecmp(requested, "C:\\DD3\\assets") ||
            !strcasecmp(requested, "C:\\DD4") || !strcasecmp(requested, "C:\\DD4\\") ||
            !strcasecmp(requested, "C:\\DD4\\assets") || !strcasecmp(requested, "C:\\DD5") ||
            !strcasecmp(requested, "C:\\DD5\\") || !strcasecmp(requested, "C:\\DD5\\assets") ||
            !strcasecmp(requested, "C:\\DD6") || !strcasecmp(requested, "C:\\DD6\\") ||
            !strcasecmp(requested, "C:\\DD6\\assets") ||
            !strcasecmp(requested, "assets")) {
            finish(cpu, 1, 16);
        } else if (resolve_save_path(process, requested, path, sizeof(path)) && !stat(path, &st)) {
            finish(cpu, 1, S_ISDIR(st.st_mode) ? 16 : 128);
        } else if (process->asset_ops && extract_asset_rel(requested, rel, sizeof(rel))) {
            int st_res = process->asset_ops->stat(process->asset_ops->userdata, rel);
            if (!st_res && dedup_asset_rel(rel, alt, sizeof(alt)))
                st_res = process->asset_ops->stat(process->asset_ops->userdata, alt);
            if (st_res == 2)
                finish(cpu, 1, 16);
            else if (st_res == 1)
                finish(cpu, 1, 128);
            else {
                cpu->last_error = 2;
                finish(cpu, 1, UINT32_MAX);
            }
        } else if (resolve_asset_posix(process, requested, path) && !stat(path, &st)) {
            finish(cpu, 1, S_ISDIR(st.st_mode) ? 16 : 128);
        } else {
            cpu->last_error = 2;
            finish(cpu, 1, UINT32_MAX);
        }
    } else if (!strcmp(name, "SetFileAttributesA")) {
        finish(cpu, 2, 1);
    } else if (!strcmp(name, "CreateDirectoryA")) {
        char path[PATH_MAX];
        const char* requested = (char*)mem + first;
        bool ok = resolve_save_path(process, requested, path, sizeof(path)) && mkdir_recursive(path);
        cpu->last_error = ok ? 0 : 3;
        finish(cpu, 2, ok);
    } else if (!strcmp(name, "DeleteFileA")) {
        char path[PATH_MAX];
        const char* requested = (char*)mem + first;
        bool ok = resolve_save_path(process, requested, path, sizeof(path)) && unlink(path) == 0;
        cpu->last_error = ok ? 0 : 2;
        finish(cpu, 1, ok);
    } else if (!strcmp(name, "MoveFileA")) {
        char src[PATH_MAX], dst[PATH_MAX];
        bool ok = resolve_save_path(process, (char*)mem + first, src, sizeof(src)) &&
                  resolve_save_path(process, (char*)mem + arg(cpu, 1), dst, sizeof(dst)) &&
                  rename(src, dst) == 0;
        cpu->last_error = ok ? 0 : 2;
        finish(cpu, 2, ok);
    } else if (!strcmp(name, "CopyFileA")) {
        char src[PATH_MAX], dst[PATH_MAX];
        bool ok = false;
        if (resolve_save_path(process, (char*)mem + first, src, sizeof(src)) &&
            resolve_save_path(process, (char*)mem + arg(cpu, 1), dst, sizeof(dst))) {
            FILE* in = fopen(src, "rb");
            FILE* out = in ? fopen(dst, "wb") : NULL;
            if (in && out) {
                uint8_t buf[4096];
                size_t n;
                ok = true;
                while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
                    if (fwrite(buf, 1, n, out) != n) {
                        ok = false;
                        break;
                    }
                }
            }
            if (in)
                fclose(in);
            if (out)
                fclose(out);
        }
        cpu->last_error = ok ? 0 : 2;
        finish(cpu, 3, ok);
    } else if (!strcmp(name, "GetFullPathNameA")) {
        const char* src = (char*)mem + first;
        uint32_t cap = arg(cpu, 1), dst = arg(cpu, 2), part = arg(cpu, 3);
        uint32_t len = (uint32_t)strlen(src);
        if (cap > len) {
            memcpy(mem + dst, src, len + 1);
            if (part) {
                const char* slash = strrchr(src, '\\');
                const char* slash2 = strrchr(src, '/');
                if (slash2 > slash)
                    slash = slash2;
                mem_wr32(mem, part, slash ? dst + (uint32_t)(slash - src + 1) : dst);
            }
        }
        finish(cpu, 4, len + (cap <= len));
    } else if (!strcmp(name, "FindFirstFileA")) {
        const char* req = (char*)mem + first;
        uint32_t out_addr = arg(cpu, 1);
        if (getenv("DD2_TRACE_IMPORTS"))
            fprintf(stderr, "search: %s\n", req);
        char path[PATH_MAX], rel[PATH_MAX];
        const char* pat = "*";
        void* dirp = NULL;
        bool is_asset_custom = false;

        if (resolve_save_path(process, req, path, sizeof(path))) {
            char* slash = strrchr(path, '/');
            if (slash) {
                *slash = '\0';
                pat = slash + 1;
                dirp = opendir(path);
            }
        } else if (extract_asset_rel(req, rel, sizeof(rel))) {
            char dir_rel[PATH_MAX];
            char* slash = strrchr(rel, '/');
            if (slash) {
                size_t dlen = (size_t)(slash - rel);
                memcpy(dir_rel, rel, dlen);
                dir_rel[dlen] = '\0';
                pat = slash + 1;
            } else {
                dir_rel[0] = '\0';
                pat = rel;
            }
            if (process->asset_ops && process->asset_ops->opendir) {
                char alt[PATH_MAX];
                dirp = process->asset_ops->opendir(process->asset_ops->userdata, dir_rel);
                if (!dirp && dedup_asset_rel(dir_rel, alt, sizeof(alt))) {
                    dirp = process->asset_ops->opendir(process->asset_ops->userdata, alt);
                    if (dirp) snprintf(dir_rel, sizeof(dir_rel), "%s", alt);
                }
                if (dirp) {
                    is_asset_custom = true;
                    snprintf(path, sizeof(path), "%s", dir_rel);
                }
            } else if (process->assets) {
                char candidate[PATH_MAX];
                int n = dir_rel[0]
                            ? snprintf(candidate, sizeof(candidate), "%s/%s", process->assets, dir_rel)
                            : snprintf(candidate, sizeof(candidate), "%s", process->assets);
                if (n > 0 && n < PATH_MAX && realpath(candidate, path)) {
                    size_t base_len = strlen(process->assets);
                    if (!strncmp(process->assets, path, base_len) &&
                        (path[base_len] == '/' || path[base_len] == '\0')) {
                        dirp = opendir(path);
                    }
                }
            }
        }
        if (!dirp) {
            cpu->last_error = 2;
            finish(cpu, 2, UINT32_MAX);
            return true;
        }
        for (unsigned i = 0; i < DD2_MAX_FINDS; i++) {
            if (!process->finds[i].active) {
                DD2Find* f = &process->finds[i];
                f->active = true;
                f->is_asset_custom = is_asset_custom;
                f->dirp = dirp;
                snprintf(f->dir, sizeof(f->dir), "%s", path);
                snprintf(f->pattern, sizeof(f->pattern), "%s", pat);
                if (find_next_entry(process, f, mem, out_addr)) {
                    cpu->last_error = 0;
                    finish(cpu, 2, FIRST_FIND + i);
                    return true;
                }
                if (is_asset_custom && process->asset_ops && process->asset_ops->closedir)
                    process->asset_ops->closedir(dirp);
                else if (!is_asset_custom)
                    closedir((DIR*)dirp);
                f->dirp = NULL;
                f->active = false;
                f->is_asset_custom = false;
                cpu->last_error = 2;
                finish(cpu, 2, UINT32_MAX);
                return true;
            }
        }
        if (is_asset_custom && process->asset_ops && process->asset_ops->closedir)
            process->asset_ops->closedir(dirp);
        else if (!is_asset_custom)
            closedir((DIR*)dirp);
        cpu->last_error = 4;
        finish(cpu, 2, UINT32_MAX);
    } else if (!strcmp(name, "FindNextFileA")) {
        uint32_t fi = first - FIRST_FIND;
        bool ok = fi < DD2_MAX_FINDS && find_next_entry(process, &process->finds[fi], mem, arg(cpu, 1));
        cpu->last_error = ok ? 0 : 18; // ERROR_NO_MORE_FILES
        finish(cpu, 2, ok);
    } else if (!strcmp(name, "FindClose")) {
        uint32_t fi = first - FIRST_FIND;
        if (fi < DD2_MAX_FINDS && process->finds[fi].active) {
            if (process->finds[fi].dirp) {
                if (process->finds[fi].is_asset_custom && process->asset_ops && process->asset_ops->closedir)
                    process->asset_ops->closedir(process->finds[fi].dirp);
                else if (!process->finds[fi].is_asset_custom)
                    closedir((DIR*)process->finds[fi].dirp);
            }
            process->finds[fi].dirp = NULL;
            process->finds[fi].active = false;
            process->finds[fi].is_asset_custom = false;
            finish(cpu, 1, 1);
        } else {
            finish(cpu, 1, 0);
        }
    } else if (!strcmp(name, "CreateFileA")) {
        finish(cpu, 7, open_file(process, (char*)mem + first, arg(cpu, 1), arg(cpu, 4)));
    } else if (!strcmp(name, "GetFileType")) {
        finish(cpu, 1, handle ? 1 : 0);
    } else if (!strcmp(name, "CloseHandle") && handle) {
        process->files[index] = NULL;
        process->file_kind[index] = DD2_FILE_NONE;
        if (kind == DD2_FILE_LOG) {
            finish(cpu, 1, 1);
        } else if (kind == DD2_FILE_ASSET_CUSTOM) {
            process->asset_ops->close(handle);
            finish(cpu, 1, 1);
        } else {
            if (kind == DD2_FILE_SAVE)
                fflush((FILE*)handle);
            finish(cpu, 1, fclose((FILE*)handle) == 0);
        }
    } else if (!strcmp(name, "ReadFile") || !strcmp(name, "WriteFile")) {
        uint32_t addr = arg(cpu, 1), length = arg(cpu, 2), count = arg(cpu, 3);
        bool writing = name[0] == 'W';
        size_t done = 0;
        bool ok = false;
        if (handle && !writing) {
            if (kind == DD2_FILE_LOG) {
                done = 0;
                ok = true;
            } else if (kind == DD2_FILE_ASSET_CUSTOM) {
                done = process->asset_ops->read(handle, mem + addr, length);
                process->asset_bytes += done;
                ok = true;
            } else {
                done = fread(mem + addr, 1, length, (FILE*)handle);
                if (kind == DD2_FILE_ASSET_STDIO)
                    process->asset_bytes += done;
                ok = !ferror((FILE*)handle);
            }
        } else if (handle && writing && kind == DD2_FILE_LOG) {
            done = length;
            if (getenv("DD2_TRACE_IMPORTS"))
                fwrite(mem + addr, 1, done, stderr);
            ok = true;
        } else if (handle && writing && kind == DD2_FILE_SAVE) {
            done = fwrite(mem + addr, 1, length, (FILE*)handle);
            fflush((FILE*)handle);
            ok = !ferror((FILE*)handle) && done == length;
        }
        if (count)
            mem_wr32(mem, count, (uint32_t)done);
        finish(cpu, 5, ok);
    } else if (!strcmp(name, "SetFilePointer") && handle) {
        uint32_t whence = arg(cpu, 3);
        int32_t dist = (int32_t)arg(cpu, 1);
        int64_t pos = -1;
        if (kind == DD2_FILE_LOG) {
            pos = 0;
        } else if (whence <= 2) {
            if (kind == DD2_FILE_ASSET_CUSTOM) {
                pos = process->asset_ops->seek(handle, dist, (int)whence);
            } else if (fseek((FILE*)handle, dist, (int)whence) == 0) {
                pos = ftell((FILE*)handle);
            }
        }
        if (arg(cpu, 2))
            mem_wr32(mem, arg(cpu, 2), 0);
        finish(cpu, 4, pos < 0 ? UINT32_MAX : (uint32_t)pos);
    } else if (!strcmp(name, "SetEndOfFile") && handle && kind == DD2_FILE_SAVE) {
        FILE* f = (FILE*)handle;
        fflush(f);
        long pos = ftell(f);
        bool ok = pos >= 0 && ftruncate(fileno(f), pos) == 0;
        finish(cpu, 1, ok);
    } else if (!strcmp(name, "GetFileSize") && handle) {
        int64_t size = 0;
        if (kind == DD2_FILE_LOG) {
            size = 0;
        } else if (kind == DD2_FILE_ASSET_CUSTOM) {
            size = process->asset_ops->size(handle);
        } else {
            FILE* f = (FILE*)handle;
            long position = ftell(f);
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            fseek(f, position, SEEK_SET);
        }
        if (arg(cpu, 1))
            mem_wr32(mem, arg(cpu, 1), 0);
        finish(cpu, 2, (uint32_t)size);
    } else if (!strcmp(name, "FlushFileBuffers") && handle) {
        if (kind == DD2_FILE_LOG || kind == DD2_FILE_ASSET_CUSTOM)
            finish(cpu, 1, 1);
        else
            finish(cpu, 1, !fflush((FILE*)handle));
    } else
        return false;
    return true;
}
