#include "overlay_file_system.h"
#include "pak_archive.h"
#include "utils.h"
#include "stb_ds.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define overlayMkdir(path) _mkdir(path)
#define overlayRmdir(path) _rmdir(path)
#else
#include <unistd.h>
#include <dirent.h>
#define overlayMkdir(path) mkdir((path), 0777)
#define overlayRmdir(path) rmdir(path)
#endif

#if defined(_MSC_VER) && !defined(S_ISDIR)
#define S_ISDIR(mode) (((mode) & S_IFMT) == S_IFDIR)
#endif

// ===[ Helpers ]===

// Replaces all backslashes (\) with forward slashes (/) in a path string. (dealing with windows paths)
static inline char* normalizePath(const char* path) {
    if (path == nullptr) return nullptr;
    char* normalized = safeStrdup(path);
    for (int i = 0; normalized[i] != '\0'; i++) {
        if (normalized[i] == '\\') {
            normalized[i] = '/';
        }
    }
    return normalized;
}

static bool isAbsolute(const char* path) {
    return path != nullptr && path[0] == '/';
}

// Joins basePath (assumed to end with '/') with a relative path. Absolute inputs pass through as-is.
// Returns a heap-allocated string the caller must free.
static char* joinPath(const char* basePath, const char* normalizedPath) {
    if (isAbsolute(normalizedPath)) {
        // Absolute paths are passed through verbatim.
        return safeStrdup(normalizedPath);
    }
    size_t baseLen = strlen(basePath);
    size_t relLen = strlen(normalizedPath);
    char* full = (char *)safeMalloc(baseLen + relLen + 1);
    memcpy(full, basePath, baseLen);
    memcpy(full + baseLen, normalizedPath, relLen);
    full[baseLen + relLen] = '\0';
    return full;
}

static bool pathExists(const char* fullPath) {
    struct stat st;
    return stat(fullPath, &st) == 0;
}

// Returns a heap-allocated full path for reads. Absolute inputs pass through as-is.
// For relative inputs, savePath wins if the file exists there, else bundlePath.
static char* resolveForRead(OverlayFileSystem* ofs, const char* relativePath) {
    char* normalized = normalizePath(relativePath);
    if (isAbsolute(normalized)) return normalized;

    // Check if the path is already resolved
    if (strncmp(normalized, ofs->savePath, strlen(ofs->savePath)) == 0) return normalized;
    if (strncmp(normalized, ofs->bundlePath, strlen(ofs->bundlePath)) == 0) return normalized;
    if (ofs->modPath != nullptr && strncmp(normalized, ofs->modPath, strlen(ofs->modPath)) == 0) return normalized;

    if (ofs->modPath != nullptr) {
        char* modFull = joinPath(ofs->modPath, normalized);
        if (pathExists(modFull)) {
            free(normalized);
            return modFull;
        }
        free(modFull);
    }
    char* saveFull = joinPath(ofs->savePath, normalized);
    if (pathExists(saveFull)) {
        free(normalized);
        return saveFull;
    }
    free(saveFull);
    char* bundleFull = joinPath(ofs->bundlePath, normalized);
    free(normalized);
    return bundleFull;
}

// Returns a heap-allocated full path for writes. Absolute inputs pass through as-is.
// For relative inputs, it will always be the save path.
static char* resolveForWrite(OverlayFileSystem* ofs, const char* relativePath) {
    char* normalized = normalizePath(relativePath);
    if (isAbsolute(normalized)) return normalized;

    // Check if the path is already resolved
    if (strncmp(normalized, ofs->savePath, strlen(ofs->savePath)) == 0) return normalized;
    if (strncmp(normalized, ofs->bundlePath, strlen(ofs->bundlePath)) == 0) return normalized;
    if (ofs->modPath != nullptr && strncmp(normalized, ofs->modPath, strlen(ofs->modPath)) == 0) return normalized;

    char* full = joinPath(ofs->savePath, normalized);
    free(normalized);
    return full;
}

// mkdir -p for the parent directory of fullPath. Used so writes to nested save paths work without the caller having to pre-create the directory tree.
static void ensureParentDir(const char* fullPath) {
    char buf[1024];
    size_t len = strlen(fullPath);
    if (len >= sizeof(buf)) return;
    memcpy(buf, fullPath, len + 1);
    char* lastSlash = strrchr(buf, '/');
    if (lastSlash == nullptr || lastSlash == buf) return;
    *lastSlash = '\0';
    // Walk forward, creating each component.
    for (size_t i = 1; len > i; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            overlayMkdir(buf);
            buf[i] = '/';
        }
    }
    overlayMkdir(buf);
}

// ===[ Vtable Implementations ]===

// Resolves a path in the "working_directory" convention (That is, it uses the bundle folder when resolving)
static char* overlayResolvePath(FileSystem* fs, const char* relativePath) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    char* normalized = normalizePath(relativePath);
    if (isAbsolute(normalized)) return normalized;

    // Check if the path is already resolved
    if (strncmp(normalized, ofs->savePath, strlen(ofs->savePath)) == 0) return normalized;
    if (strncmp(normalized, ofs->bundlePath, strlen(ofs->bundlePath)) == 0) return normalized;

    char* full = nullptr;
    if (ofs->modPath != nullptr) {
        char* candidate = joinPath(ofs->modPath, normalized);
        if (pathExists(candidate)) full = candidate;
        else free(candidate);
    }
    if (full == nullptr) full = joinPath(ofs->bundlePath, normalized);
    free(normalized);
    return full;
}

static void overlayInvalidateExistsCache(OverlayFileSystem* ofs) {
    if (ofs == nullptr || ofs->existsCache == nullptr) return;
    ptrdiff_t n = shlen(ofs->existsCache);
    for (ptrdiff_t i = 0; i < n; ++i) {
        free(ofs->existsCache[i].key);
    }
    shfree(ofs->existsCache);
    ofs->existsCache = nullptr;
}

static bool overlayFileExists(FileSystem* fs, const char* relativePath) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    if (relativePath != nullptr && ofs->existsCache != nullptr) {
        ptrdiff_t idx = shgeti(ofs->existsCache, relativePath);
        if (idx >= 0) {
            return ofs->existsCache[idx].value;
        }
    }
    char* fullPath = resolveForRead(ofs, relativePath);
    bool exists = pathExists(fullPath);
    free(fullPath);
    if (!exists) {
        exists = PakVfs_findAnyPath(relativePath, nullptr, nullptr, nullptr);
    }
    if (relativePath != nullptr && shlen(ofs->existsCache) < 512) {
        shput(ofs->existsCache, safeStrdup(relativePath), exists);
    }
    return exists;
}

static char* overlayReadFileText(FileSystem* fs, const char* relativePath) {
    char* fullPath = resolveForRead((OverlayFileSystem*) fs, relativePath);
    FILE* f = fopen(fullPath, "rb");
    free(fullPath);
    if (f == nullptr) {
        return (char*)PakVfs_readFileAnyPath(relativePath, nullptr);
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    char* content = (char *)safeMalloc((size_t) size + 1);
    size_t bytesRead = fread(content, 1, (size_t) size, f);
    content[bytesRead] = '\0';
    fclose(f);
    return content;
}

static bool overlayWriteFileText(FileSystem* fs, const char* relativePath, const char* contents) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    overlayInvalidateExistsCache(ofs);
    char* fullPath = resolveForWrite(ofs, relativePath);
    ensureParentDir(fullPath);
    FILE* f = fopen(fullPath, "wb");
    free(fullPath);
    if (f == nullptr) return false;

    size_t len = strlen(contents);
    size_t written = fwrite(contents, 1, len, f);
    fclose(f);
    return written == len;
}

static bool overlayDeleteFile(FileSystem* fs, const char* relativePath) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    overlayInvalidateExistsCache(ofs);
    char* fullPath = resolveForWrite(ofs, relativePath);
    int result = remove(fullPath);
    free(fullPath);
    return result == 0;
}

static bool overlayReadFileBinary(FileSystem* fs, const char* relativePath, uint8_t** outData, int32_t* outSize) {
    char* fullPath = resolveForRead((OverlayFileSystem*) fs, relativePath);
    FILE* f = fopen(fullPath, "rb");
    free(fullPath);
    if (f == nullptr) {
        size_t pakSize = 0;
        uint8_t* pakData = PakVfs_readFileAnyPath(relativePath, &pakSize);
        if (pakData == nullptr) return false;
        *outData = pakData;
        *outSize = (int32_t)pakSize;
        return true;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t* data = (uint8_t *)safeMalloc((size_t) size);
    size_t bytesRead = fread(data, 1, (size_t) size, f);
    fclose(f);

    *outData = data;
    *outSize = (int32_t) bytesRead;
    return true;
}

static bool overlayWriteFileBinary(FileSystem* fs, const char* relativePath, const uint8_t* data, int32_t size) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    overlayInvalidateExistsCache(ofs);
    char* fullPath = resolveForWrite(ofs, relativePath);
    ensureParentDir(fullPath);
    FILE* f = fopen(fullPath, "wb");
    free(fullPath);
    if (f == nullptr) return false;

    size_t written = fwrite(data, 1, (size_t) size, f);
    fclose(f);
    return written == (size_t) size;
}

// ===[ Streaming Binary I/O ]===
// Handle wraps the FILE* plus the resolved on-disk path

typedef struct {
    FILE* fp;
    char* fullPath; // already-resolved absolute path used at open time
    size_t baseOffset;
    size_t sliceSize;
    bool isPakSlice;
} OverlayBinaryHandle;

static OverlayBinaryHandle* overlayBinaryHandleNew(FILE* fp, char* fullPathTaken) {
    OverlayBinaryHandle* h = (OverlayBinaryHandle *)safeCalloc(1, sizeof(OverlayBinaryHandle));
    h->fp = fp;
    h->fullPath = fullPathTaken; // takes ownership
    return h;
}

static void* overlayBinaryOpen(FileSystem* fs, const char* relativePath, int32_t mode) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    if (mode == GML_FILE_BIN_READ) {
        char* path = resolveForRead(ofs, relativePath);
        FILE* f = fopen(path, "rb");
        if (f == nullptr) {
            free(path);
            const char* pakPath = nullptr;
            uint64_t pakOff = 0, pakSize = 0;
            if (PakVfs_findAnyPath(relativePath, &pakPath, &pakOff, &pakSize)) {
                f = fopen(pakPath, "rb");
                if (f != nullptr) {
                    fseek(f, (long)pakOff, SEEK_SET);
                    OverlayBinaryHandle* h = overlayBinaryHandleNew(f, safeStrdup(pakPath));
                    h->baseOffset = (size_t)pakOff;
                    h->sliceSize = (size_t)pakSize;
                    h->isPakSlice = true;
                    return h;
                }
            }
            return nullptr;
        }
        return overlayBinaryHandleNew(f, path);
    }
    if (mode == GML_FILE_BIN_WRITE) {
        overlayInvalidateExistsCache(ofs);
        char* path = resolveForWrite(ofs, relativePath);
        ensureParentDir(path);
        FILE* f = fopen(path, "wb");
        if (f == nullptr) { free(path); return nullptr; }
        return overlayBinaryHandleNew(f, path);
    }
    // GML_FILE_BIN_READWRITE: preserve existing contents
    overlayInvalidateExistsCache(ofs);
    char* readPath = resolveForRead(ofs, relativePath);
    FILE* f = fopen(readPath, "r+b");
    if (f != nullptr) return overlayBinaryHandleNew(f, readPath);
    free(readPath);
    char* writePath = resolveForWrite(ofs, relativePath);
    ensureParentDir(writePath);
    f = fopen(writePath, "w+b");
    if (f == nullptr) { free(writePath); return nullptr; }
    return overlayBinaryHandleNew(f, writePath);
}

static void overlayBinaryClose(MAYBE_UNUSED FileSystem* fs, void* handle) {
    if (handle == nullptr) return;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    if (h->fp != nullptr) fclose(h->fp);
    free(h->fullPath);
    free(h);
}

static int32_t overlayBinaryRead(MAYBE_UNUSED FileSystem* fs, void* handle, void* dst, int32_t n) {
    if (handle == nullptr || 0 >= n) return 0;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    if (h->isPakSlice) {
        long cur = ftell(h->fp);
        size_t rel = (cur >= (long)h->baseOffset) ? (size_t)cur - h->baseOffset : 0;
        if (rel >= h->sliceSize) return 0;
        size_t rem = h->sliceSize - rel;
        size_t toRead = (size_t)n < rem ? (size_t)n : rem;
        return (int32_t) fread(dst, 1, toRead, h->fp);
    }
    return (int32_t) fread(dst, 1, (size_t) n, h->fp);
}

static int32_t overlayBinaryWrite(MAYBE_UNUSED FileSystem* fs, void* handle, const void* src, int32_t n) {
    if (handle == nullptr || 0 >= n) return 0;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    if (h->isPakSlice) return 0;
    return (int32_t) fwrite(src, 1, (size_t) n, h->fp);
}

static int32_t overlayBinaryTell(MAYBE_UNUSED FileSystem* fs, void* handle) {
    if (handle == nullptr) return 0;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    long raw = ftell(h->fp);
    return h->isPakSlice ? (int32_t)((size_t)raw - h->baseOffset) : (int32_t)raw;
}

static bool overlayBinarySeek(MAYBE_UNUSED FileSystem* fs, void* handle, int32_t pos) {
    if (handle == nullptr) return false;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    if (h->isPakSlice) {
        if (pos < 0 || (size_t)pos > h->sliceSize) return false;
        return fseek(h->fp, (long)(h->baseOffset + (size_t)pos), SEEK_SET) == 0;
    }
    return fseek(h->fp, pos, SEEK_SET) == 0;
}

static int32_t overlayBinarySize(MAYBE_UNUSED FileSystem* fs, void* handle) {
    if (handle == nullptr) return 0;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    if (h->isPakSlice) return (int32_t) h->sliceSize;
    FILE* f = h->fp;
    long saved = ftell(f);
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, saved, SEEK_SET);
    return (int32_t) size;
}

static void overlayBinaryRewrite(MAYBE_UNUSED FileSystem* fs, void* handle) {
    if (handle == nullptr) return;
    OverlayBinaryHandle* h = (OverlayBinaryHandle*) handle;
    if (h->fp != nullptr) fclose(h->fp);
    // "wb+" truncates the existing file (or creates it if it vanished since open) and gives back read+write
    h->fp = fopen(h->fullPath, "wb+");
}

static bool overlayDirectoryExists(FileSystem* fs, const char* relativePath) {
    char* fullPath = resolveForRead((OverlayFileSystem*) fs, relativePath);
    struct stat st;
    bool exists = (stat(fullPath, &st) == 0 && S_ISDIR(st.st_mode));
    free(fullPath);
    if (!exists) {
        exists = PakVfs_directoryExists(relativePath);
    }
    return exists;
}

static bool overlayCreateDirectory(FileSystem* fs, const char* relativePath) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    overlayInvalidateExistsCache(ofs);
    char* fullPath = resolveForWrite(ofs, relativePath);
    int result = overlayMkdir(fullPath);
    free(fullPath);
    return result == 0;
}

static bool overlayDeleteDirectoryRecursive(const char* dirPath, int depth) {
    if (depth > 16) return false;
    size_t dirLen = strlen(dirPath);
    while (dirLen > 1 && (dirPath[dirLen - 1] == '/' || dirPath[dirLen - 1] == '\\')) {
        dirLen--;
    }
    char* cleanDir = (char*) safeMalloc(dirLen + 1);
    memcpy(cleanDir, dirPath, dirLen);
    cleanDir[dirLen] = '\0';

#ifdef _WIN32
    char* search = (char*) safeMalloc(dirLen + 3);
    memcpy(search, cleanDir, dirLen);
    search[dirLen] = '/';
    search[dirLen + 1] = '*';
    search[dirLen + 2] = '\0';
    WIN32_FIND_DATAA findData;
    HANDLE h = FindFirstFileA(search, &findData);
    free(search);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const char* name = findData.cFileName;
            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
            size_t nameLen = strlen(name);
            char* child = (char*) safeMalloc(dirLen + nameLen + 2);
            memcpy(child, cleanDir, dirLen);
            child[dirLen] = '/';
            memcpy(child + dirLen + 1, name, nameLen + 1);
            if ((findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                overlayDeleteDirectoryRecursive(child, depth + 1);
            } else {
                remove(child);
            }
            free(child);
        } while (FindNextFileA(h, &findData));
        FindClose(h);
    }
#else
    DIR* dir = opendir(cleanDir);
    if (dir != nullptr) {
        struct dirent* ent;
        while ((ent = readdir(dir)) != nullptr) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
            size_t nameLen = strlen(ent->d_name);
            char* child = (char*) safeMalloc(dirLen + nameLen + 2);
            memcpy(child, cleanDir, dirLen);
            child[dirLen] = '/';
            memcpy(child + dirLen + 1, ent->d_name, nameLen + 1);
            struct stat st;
            if (stat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
                overlayDeleteDirectoryRecursive(child, depth + 1);
            } else {
                remove(child);
            }
            free(child);
        }
        closedir(dir);
    }
#endif
    int result = overlayRmdir(cleanDir);
    free(cleanDir);
    return result == 0;
}

static bool overlayDeleteDirectory(FileSystem* fs, const char* relativePath) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    overlayInvalidateExistsCache(ofs);
    if (relativePath == nullptr || relativePath[0] == '\0' || strstr(relativePath, "..") != nullptr) {
        return false;
    }
    char* fullPath = resolveForWrite(ofs, relativePath);
    size_t saveLen = strlen(ofs->savePath);
    bool ok = false;
    // Only allow recursive deletion strictly inside ofs->savePath (never savePath itself or outside).
    if (strncmp(fullPath, ofs->savePath, saveLen) == 0 && fullPath[saveLen] != '\0') {
        ok = overlayDeleteDirectoryRecursive(fullPath, 0);
    } else {
        ok = (overlayRmdir(fullPath) == 0);
    }
    free(fullPath);
    return ok;
}

// ===[ Directory Enumeration ]===

// Appends an entry, deduping by name.
static void dirListPush(FileSystemDirEntry** list, const char* name, bool isDirectory) {
    repeat(arrlen(*list), i) {
        if (strcmp((*list)[i].name, name) == 0) return;
    }
    FileSystemDirEntry entry = {0};
    entry.name = safeStrdup(name);
    entry.isDirectory = isDirectory;
    arrput(*list, entry);
}

// Enumerates a single on-disk directory, appending its entries to the list. Missing directories are silently skipped.
static void listSingleDir(FileSystemDirEntry** list, const char* fullDir) {
#ifdef _WIN32
    // FindFirstFileA wants a "<dir>/*" search pattern.
    size_t dirLen = strlen(fullDir);
    char* search = safeMalloc(dirLen + 3);
    memcpy(search, fullDir, dirLen);
    search[dirLen] = '/';
    search[dirLen + 1] = '*';
    search[dirLen + 2] = '\0';
    WIN32_FIND_DATAA findData;
    HANDLE h = FindFirstFileA(search, &findData);
    free(search);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const char* name = findData.cFileName;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        bool isDir = (findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        dirListPush(list, name, isDir);
    } while (FindNextFileA(h, &findData));
    FindClose(h);
#else
    DIR* dir = opendir(fullDir);
    if (dir == nullptr) return;
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        // d_type may be DT_UNKNOWN on some filesystems, so stat to be sure.
        bool isDir = false;
        size_t dirLen = strlen(fullDir);
        size_t nameLen = strlen(ent->d_name);
        char* full = (char *)safeMalloc(dirLen + nameLen + 2);
        memcpy(full, fullDir, dirLen);
        full[dirLen] = '/';
        memcpy(full + dirLen + 1, ent->d_name, nameLen + 1);
        struct stat st;
        if (stat(full, &st) == 0) isDir = S_ISDIR(st.st_mode);
        free(full);
        dirListPush(list, ent->d_name, isDir);
    }
    closedir(dir);
#endif
}

static void pakListDirAdapter(const char* name, bool isDir, void* user) {
    dirListPush((FileSystemDirEntry**) user, name, isDir);
}

static FileSystemDirEntry* overlayListDirectory(FileSystem* fs, const char* relativeDirPath) {
    OverlayFileSystem* ofs = (OverlayFileSystem*) fs;
    char* normalized = normalizePath(relativeDirPath);
    FileSystemDirEntry* list = nullptr;
    if (isAbsolute(normalized)) {
        listSingleDir(&list, normalized);
    } else {
        // Save area first so it wins on dedupe, matching the read overlay (save shadows bundle).
        char* saveFull = joinPath(ofs->savePath, normalized);
        listSingleDir(&list, saveFull);
        free(saveFull);
        char* bundleFull = joinPath(ofs->bundlePath, normalized);
        listSingleDir(&list, bundleFull);
        free(bundleFull);
        PakVfs_listDirectory(normalized, pakListDirAdapter, &list);
    }
    free(normalized);
    return list;
}

// ===[ Vtable ]===

static FileSystemVtable overlayFileSystemVtable;

// ===[ Lifecycle ]===

// Returns a heap-allocated copy of `path` guaranteed to end with '/'. Empty input becomes "./".
static char* withTrailingSlash(const char* path) {
    if (path == nullptr || path[0] == '\0') return safeStrdup("./");
    size_t len = strlen(path);
    char last = path[len - 1];
    if (last == '/' || last == '\\') {
        char* out = safeStrdup(path);
        if (last == '\\') out[len - 1] = '/';
        return out;
    }
    char* out = (char *)safeMalloc(len + 2);
    memcpy(out, path, len);
    out[len] = '/';
    out[len + 1] = '\0';
    return out;
}

OverlayFileSystem* OverlayFileSystem_create(const char* bundlePath, const char* savePath) {
    OverlayFileSystem* fs = (OverlayFileSystem *)safeCalloc(1, sizeof(OverlayFileSystem));
    fs->base.vtable = &overlayFileSystemVtable;
    overlayFileSystemVtable.resolvePath = overlayResolvePath;
    overlayFileSystemVtable.fileExists = overlayFileExists;
    overlayFileSystemVtable.readFileText = overlayReadFileText;
    overlayFileSystemVtable.writeFileText = overlayWriteFileText;
    overlayFileSystemVtable.deleteFile = overlayDeleteFile;
    overlayFileSystemVtable.readFileBinary = overlayReadFileBinary;
    overlayFileSystemVtable.writeFileBinary = overlayWriteFileBinary;
    overlayFileSystemVtable.binaryOpen = overlayBinaryOpen;
    overlayFileSystemVtable.binaryClose = overlayBinaryClose;
    overlayFileSystemVtable.binaryRead = overlayBinaryRead;
    overlayFileSystemVtable.binaryWrite = overlayBinaryWrite;
    overlayFileSystemVtable.binaryTell = overlayBinaryTell;
    overlayFileSystemVtable.binarySeek = overlayBinarySeek;
    overlayFileSystemVtable.binarySize = overlayBinarySize;
    overlayFileSystemVtable.binaryRewrite = overlayBinaryRewrite;
    overlayFileSystemVtable.directoryExists = overlayDirectoryExists;
    overlayFileSystemVtable.createDirectory = overlayCreateDirectory;
    overlayFileSystemVtable.deleteDirectory = overlayDeleteDirectory;
    overlayFileSystemVtable.listDirectory = overlayListDirectory;
    fs->bundlePath = withTrailingSlash(bundlePath);
    fs->savePath = withTrailingSlash(savePath);
    fs->modPath = nullptr;
    return fs;
}

void OverlayFileSystem_setModPath(OverlayFileSystem* fs, const char* modPath) {
    if (fs == nullptr) return;
    overlayInvalidateExistsCache(fs);
    free(fs->modPath);
    fs->modPath = (modPath != nullptr && modPath[0] != '\0') ? withTrailingSlash(modPath) : nullptr;
}

void OverlayFileSystem_destroy(OverlayFileSystem* fs) {
    if (fs == nullptr) return;
    overlayInvalidateExistsCache(fs);
    free(fs->bundlePath);
    free(fs->savePath);
    free(fs->modPath);
    free(fs);
}
