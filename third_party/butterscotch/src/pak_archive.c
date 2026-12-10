#include "pak_archive.h"
#include "utils.h"
#include "stb_ds.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BPAK_MAX_MOUNTS 8U
#define BPAK_HEADER_SIZE 24U

typedef struct {
    char* path;       // original-case normalized relative path (no leading '/')
    char* lowerPath;  // lowercase normalized key
    uint64_t offset;
    uint64_t size;
} PakEntry;

typedef struct {
    char* key;
    uint32_t value; // index into PakMount.entries
} PakIndexSlot;

typedef struct {
    char* pakPath;
    char* mountDirLower; // lowercase directory prefix ending with '/' (or "")
    PakEntry* entries;
    uint32_t entryCount;
    PakIndexSlot* indexByLowerPath; // stb_ds shmap
} PakMount;

static PakMount gPakMounts[BPAK_MAX_MOUNTS];
static uint32_t gPakMountCount = 0;

static uint32_t readU32LE(const uint8_t* p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t readU64LE(const uint8_t* p) {
    return (uint64_t)readU32LE(p) | ((uint64_t)readU32LE(p + 4) << 32);
}

// Normalizes a relative path into outBuf:
//   '\\' -> '/', strips leading "./" and "/", collapses repeated "/",
//   optionally lowercases and/or strips trailing "/".
// Returns length written, or 0 if empty/overflow.
static size_t normalizeRelPath(const char* in, char* outBuf, size_t outCap,
                               bool toLower, bool stripTrailingSlash) {
    if (in == NULL || outBuf == NULL || outCap < 2) return 0;
    const char* s = in;
    while (*s == '/' || *s == '\\') s++;
    while (s[0] == '.' && (s[1] == '/' || s[1] == '\\')) {
        s += 2;
        while (*s == '/' || *s == '\\') s++;
    }
    size_t len = 0;
    bool prevSlash = false;
    for (; *s != '\0'; ++s) {
        char c = (*s == '\\') ? '/' : *s;
        if (c == '/') {
            if (prevSlash) continue;
            prevSlash = true;
        } else {
            prevSlash = false;
            if (toLower) c = (char)tolower((unsigned char)c);
        }
        if (len + 1 >= outCap) return 0;
        outBuf[len++] = c;
    }
    if (stripTrailingSlash) {
        while (len > 0 && outBuf[len - 1] == '/') len--;
    }
    outBuf[len] = '\0';
    return len;
}

static void freeMount(PakMount* m) {
    if (m == NULL) return;
    shfree(m->indexByLowerPath);
    m->indexByLowerPath = NULL;
    if (m->entries != NULL) {
        for (uint32_t i = 0; i < m->entryCount; ++i) {
            free(m->entries[i].path);
            free(m->entries[i].lowerPath);
        }
        free(m->entries);
        m->entries = NULL;
    }
    free(m->pakPath);
    m->pakPath = NULL;
    free(m->mountDirLower);
    m->mountDirLower = NULL;
    m->entryCount = 0;
}

static char* extractDirPrefixLower(const char* pakPath) {
    size_t len = strlen(pakPath);
    char* copy = (char*)safeMalloc(len + 1);
    size_t lastSlash = 0;
    bool hasSlash = false;
    for (size_t i = 0; i < len; ++i) {
        char c = (pakPath[i] == '\\') ? '/' : (char)tolower((unsigned char)pakPath[i]);
        copy[i] = c;
        if (c == '/') {
            lastSlash = i;
            hasSlash = true;
        }
    }
    copy[len] = '\0';
    if (!hasSlash) {
        copy[0] = '\0';
    } else {
        copy[lastSlash + 1] = '\0';
    }
    return copy;
}

bool PakVfs_mount(const char* pakPath) {
    if (pakPath == NULL || pakPath[0] == '\0') return false;
    if (gPakMountCount >= BPAK_MAX_MOUNTS) {
        fprintf(stderr, "PakVfs: mount limit (%u) reached for '%s'\n", BPAK_MAX_MOUNTS, pakPath);
        return false;
    }

    FILE* f = fopen(pakPath, "rb");
    if (f == NULL) return false;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long fileSizeLong = ftell(f);
    if (fileSizeLong < (long)BPAK_HEADER_SIZE) {
        fclose(f);
        return false;
    }
    uint64_t fileSize = (uint64_t)fileSizeLong;
    fseek(f, 0, SEEK_SET);

    uint8_t hdr[BPAK_HEADER_SIZE];
    if (fread(hdr, 1, BPAK_HEADER_SIZE, f) != BPAK_HEADER_SIZE) {
        fclose(f);
        return false;
    }
    if (hdr[0] != BPAK_MAGIC_0 || hdr[1] != BPAK_MAGIC_1 ||
        hdr[2] != BPAK_MAGIC_2 || hdr[3] != BPAK_MAGIC_3) {
        fclose(f);
        return false;
    }
    uint32_t version = readU32LE(hdr + 4);
    uint32_t entryCount = readU32LE(hdr + 8);
    uint64_t tableOffset = readU64LE(hdr + 16);
    if (version != BPAK_VERSION || tableOffset < BPAK_HEADER_SIZE || tableOffset > fileSize) {
        fprintf(stderr, "PakVfs: invalid header in '%s' (ver=%u entries=%u tableOff=%llu size=%llu)\n",
                pakPath, version, entryCount, (unsigned long long)tableOffset, (unsigned long long)fileSize);
        fclose(f);
        return false;
    }

    uint64_t tableBytes = fileSize - tableOffset;
    if (tableBytes > (64ULL * 1024ULL * 1024ULL)) {
        fclose(f);
        return false;
    }
    uint8_t* tableBuf = (uint8_t*)malloc((size_t)(tableBytes > 0 ? tableBytes : 1));
    if (tableBuf == NULL) {
        fclose(f);
        return false;
    }
    if (tableBytes > 0) {
        if (fseek(f, (long)tableOffset, SEEK_SET) != 0 ||
            fread(tableBuf, 1, (size_t)tableBytes, f) != (size_t)tableBytes) {
            free(tableBuf);
            fclose(f);
            return false;
        }
    }
    fclose(f);

    PakMount mount;
    memset(&mount, 0, sizeof(mount));
    mount.pakPath = safeStrdup(pakPath);
    mount.mountDirLower = extractDirPrefixLower(pakPath);
    mount.entryCount = entryCount;
    if (entryCount > 0) {
        mount.entries = (PakEntry*)safeCalloc(entryCount, sizeof(PakEntry));
    }

    size_t pos = 0;
    bool ok = true;
    char normOrig[512];
    char normLower[512];
    for (uint32_t i = 0; i < entryCount; ++i) {
        if (pos + 20U > (size_t)tableBytes) {
            ok = false;
            break;
        }
        uint32_t pathLen = readU32LE(tableBuf + pos);
        uint64_t dataOff = readU64LE(tableBuf + pos + 4);
        uint64_t dataSize = readU64LE(tableBuf + pos + 12);
        pos += 20U;
        if (pathLen == 0 || pathLen >= sizeof(normOrig) ||
            pos + pathLen > (size_t)tableBytes ||
            dataOff > fileSize || dataSize > fileSize - dataOff) {
            ok = false;
            break;
        }
        char rawPath[512];
        memcpy(rawPath, tableBuf + pos, pathLen);
        rawPath[pathLen] = '\0';
        pos += pathLen;

        if (normalizeRelPath(rawPath, normOrig, sizeof(normOrig), false, true) == 0 ||
            normalizeRelPath(rawPath, normLower, sizeof(normLower), true, true) == 0) {
            ok = false;
            break;
        }
        mount.entries[i].path = safeStrdup(normOrig);
        mount.entries[i].lowerPath = safeStrdup(normLower);
        mount.entries[i].offset = dataOff;
        mount.entries[i].size = dataSize;
        shput(mount.indexByLowerPath, mount.entries[i].lowerPath, i);
    }

    free(tableBuf);
    if (!ok) {
        fprintf(stderr, "PakVfs: corrupt entry table in '%s'\n", pakPath);
        freeMount(&mount);
        return false;
    }

    gPakMounts[gPakMountCount++] = mount;
    fprintf(stderr, "PakVfs: mounted '%s' (%u entries, %.2f MiB)\n",
            pakPath, entryCount, (double)fileSize / (1024.0 * 1024.0));
    return true;
}

void PakVfs_unmountAll(void) {
    for (uint32_t i = 0; i < gPakMountCount; ++i) {
        freeMount(&gPakMounts[i]);
    }
    gPakMountCount = 0;
}

uint32_t PakVfs_mountCount(void) {
    return gPakMountCount;
}

static const char* stripMountedRootPrefix(const char* path) {
    if (path == NULL || path[0] == '\0' || gPakMountCount == 0) return path;
    size_t len = strlen(path);
    if (len >= 512) return path;
    char lower[512];
    for (size_t i = 0; i < len; ++i) {
        lower[i] = (path[i] == '\\') ? '/' : (char)tolower((unsigned char)path[i]);
    }
    lower[len] = '\0';
    for (uint32_t m = gPakMountCount; m > 0; --m) {
        const char* dir = gPakMounts[m - 1].mountDirLower;
        if (dir == NULL || dir[0] == '\0') continue;
        size_t dirLen = strlen(dir);
        if (len >= dirLen && strncmp(lower, dir, dirLen) == 0) {
            return path + dirLen;
        }
    }
    return path;
}

bool PakVfs_find(const char* relativePath,
                 const char** outPakPath,
                 uint64_t* outOffset,
                 uint64_t* outSize) {
    if (gPakMountCount == 0 || relativePath == NULL) return false;
    relativePath = stripMountedRootPrefix(relativePath);
    char key[512];
    if (normalizeRelPath(relativePath, key, sizeof(key), true, true) == 0) return false;

    for (uint32_t m = gPakMountCount; m > 0; --m) {
        PakMount* mount = &gPakMounts[m - 1];
        ptrdiff_t slot = shgeti(mount->indexByLowerPath, key);
        if (slot >= 0) {
            const PakEntry* e = &mount->entries[mount->indexByLowerPath[slot].value];
            if (outPakPath != NULL) *outPakPath = mount->pakPath;
            if (outOffset != NULL) *outOffset = e->offset;
            if (outSize != NULL) *outSize = e->size;
            return true;
        }
    }
    return false;
}

bool PakVfs_findAnyPath(const char* path,
                        const char** outPakPath,
                        uint64_t* outOffset,
                        uint64_t* outSize) {
    if (gPakMountCount == 0 || path == NULL || path[0] == '\0') return false;
    if (PakVfs_find(path, outPakPath, outOffset, outSize)) return true;

    // Normalize path to lowercase '/' and try stripping each mounted .pak's
    // parent directory prefix (e.g. "ux0:data/pt19plus/").
    size_t len = strlen(path);
    if (len >= 512) return false;
    char lower[512];
    for (size_t i = 0; i < len; ++i) {
        lower[i] = (path[i] == '\\') ? '/' : (char)tolower((unsigned char)path[i]);
    }
    lower[len] = '\0';

    for (uint32_t m = gPakMountCount; m > 0; --m) {
        const char* dir = gPakMounts[m - 1].mountDirLower;
        if (dir == NULL || dir[0] == '\0') continue;
        size_t dirLen = strlen(dir);
        if (len > dirLen && strncmp(lower, dir, dirLen) == 0) {
            if (PakVfs_find(path + dirLen, outPakPath, outOffset, outSize)) return true;
        }
    }
    return false;
}

bool PakVfs_exists(const char* relativePath) {
    return PakVfs_find(relativePath, NULL, NULL, NULL);
}

bool PakVfs_directoryExists(const char* relativeDirPath) {
    if (gPakMountCount == 0 || relativeDirPath == NULL) return false;
    relativeDirPath = stripMountedRootPrefix(relativeDirPath);
    char prefix[512];
    size_t prefLen = normalizeRelPath(relativeDirPath, prefix, sizeof(prefix), true, true);
    if (prefLen == 0) return true; // root directory always exists if any pak mounted

    for (uint32_t m = 0; m < gPakMountCount; ++m) {
        PakMount* mount = &gPakMounts[m];
        for (uint32_t i = 0; i < mount->entryCount; ++i) {
            const char* p = mount->entries[i].lowerPath;
            if (strncmp(p, prefix, prefLen) == 0 && p[prefLen] == '/') {
                return true;
            }
        }
    }
    return false;
}

static uint8_t* readPakSlice(const char* pakPath, uint64_t offset, uint64_t size, size_t* outSize) {
    FILE* f = fopen(pakPath, "rb");
    if (f == NULL) return NULL;
    if (fseek(f, (long)offset, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    uint8_t* buf = (uint8_t*)malloc((size_t)size + 1U);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    if (size > 0 && fread(buf, 1, (size_t)size, f) != (size_t)size) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    buf[size] = '\0';
    if (outSize != NULL) *outSize = (size_t)size;
    return buf;
}

uint8_t* PakVfs_readFile(const char* relativePath, size_t* outSize) {
    const char* pakPath = NULL;
    uint64_t offset = 0;
    uint64_t size = 0;
    if (!PakVfs_find(relativePath, &pakPath, &offset, &size)) return NULL;
    return readPakSlice(pakPath, offset, size, outSize);
}

uint8_t* PakVfs_readFileAnyPath(const char* path, size_t* outSize) {
    const char* pakPath = NULL;
    uint64_t offset = 0;
    uint64_t size = 0;
    if (!PakVfs_findAnyPath(path, &pakPath, &offset, &size)) return NULL;
    return readPakSlice(pakPath, offset, size, outSize);
}

void PakVfs_listDirectory(const char* relativeDirPath,
                          void (*callback)(const char* name, bool isDir, void* user),
                          void* user) {
    if (gPakMountCount == 0 || callback == NULL) return;
    if (relativeDirPath != NULL) relativeDirPath = stripMountedRootPrefix(relativeDirPath);
    char prefix[512];
    size_t prefLen = (relativeDirPath != NULL)
        ? normalizeRelPath(relativeDirPath, prefix, sizeof(prefix), true, true)
        : 0;

    for (uint32_t m = gPakMountCount; m > 0; --m) {
        PakMount* mount = &gPakMounts[m - 1];
        for (uint32_t i = 0; i < mount->entryCount; ++i) {
            const char* lower = mount->entries[i].lowerPath;
            const char* orig = mount->entries[i].path;
            const char* rest = NULL;
            if (prefLen == 0) {
                rest = orig;
            } else if (strncmp(lower, prefix, prefLen) == 0 && lower[prefLen] == '/') {
                rest = orig + prefLen + 1;
            } else {
                continue;
            }
            if (*rest == '\0') continue;
            const char* slash = strchr(rest, '/');
            if (slash == NULL) {
                callback(rest, false, user);
            } else {
                size_t dirLen = (size_t)(slash - rest);
                if (dirLen > 0 && dirLen < 256) {
                    char dirName[256];
                    memcpy(dirName, rest, dirLen);
                    dirName[dirLen] = '\0';
                    callback(dirName, true, user);
                }
            }
        }
    }
}
