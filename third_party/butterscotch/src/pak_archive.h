#ifndef _BS_PAK_ARCHIVE_H_
#define _BS_PAK_ARCHIVE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Uncompressed store-only archive ("BPAK" v1) for zero-overhead asset packaging
// on PS Vita and desktop platforms.
//
// Lookup priority across the runtime:
//   loose file on disk > later-mounted .pak > earlier-mounted .pak
//
// Once mounted at startup, all PakVfs_find / PakVfs_exists / PakVfs_readFile
// calls are read-only against immutable tables and open independent file
// handles, making them safe across main, audio streaming, and texture threads.

#define BPAK_MAGIC_0 'B'
#define BPAK_MAGIC_1 'P'
#define BPAK_MAGIC_2 'A'
#define BPAK_MAGIC_3 'K'
#define BPAK_VERSION 1U

// Mounts a BPAK v1 archive on top of the global VFS stack.
// Returns true on success, false if missing or invalid.
bool PakVfs_mount(const char* pakPath);

// Unmounts all mounted archives and frees all associated memory.
void PakVfs_unmountAll(void);

// Returns the number of currently mounted archives.
uint32_t PakVfs_mountCount(void);

// Finds a relative path (case-insensitive, '/' or '\\' separators) in the
// mounted archives (newest mount wins). Outputs the backing .pak filesystem
// path, byte offset, and exact payload size.
bool PakVfs_find(const char* relativePath,
                 const char** outPakPath,
                 uint64_t* outOffset,
                 uint64_t* outSize);

// Same as PakVfs_find, but also accepts a full path rooted inside any mounted
// archive's parent directory (e.g. "ux0:data/pt19plus/pvr/page_001.bc3.pvr").
bool PakVfs_findAnyPath(const char* path,
                        const char** outPakPath,
                        uint64_t* outOffset,
                        uint64_t* outSize);

// Returns true if relativePath exists in any mounted archive.
bool PakVfs_exists(const char* relativePath);

// Returns true if any mounted archive contains files under relativeDirPath.
bool PakVfs_directoryExists(const char* relativeDirPath);

// Reads an entire file from the mounted archives into a newly malloc'd buffer
// (with an extra trailing NUL byte at buf[size] for text convenience).
// Caller must free() the returned buffer. Returns NULL if not found.
uint8_t* PakVfs_readFile(const char* relativePath, size_t* outSize);
uint8_t* PakVfs_readFileAnyPath(const char* path, size_t* outSize);

// Enumerates immediate child files and subdirectories of relativeDirPath across
// all mounted archives. Duplicate names may be emitted across mounts; callers
// such as OverlayFileSystem deduplicate them.
void PakVfs_listDirectory(const char* relativeDirPath,
                          void (*callback)(const char* name, bool isDir, void* user),
                          void* user);

#ifdef __cplusplus
}
#endif

#endif /* _BS_PAK_ARCHIVE_H_ */
