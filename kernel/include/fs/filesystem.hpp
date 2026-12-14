#ifndef __KOS__FS__FILESYSTEM_H
#define __KOS__FS__FILESYSTEM_H

#include <common/types.hpp>

using namespace kos::common;

namespace kos { 
    namespace fs {
        // Directory entry structure for enumeration
        struct DirEntry {
            int8_t name[13];    // 8.3 name + null terminator
            uint32_t size;      // File size in bytes (0 for directories)
            uint8_t attr;       // FAT attributes (0x10 = directory)
            bool isDir;         // Convenience flag
        };
        
        // Callback type for directory enumeration
        // Returns true to continue enumeration, false to stop
        typedef bool (*DirEnumCallback)(const DirEntry* entry, void* userdata);
        
        class Filesystem {
        public:
            virtual ~Filesystem() {}
            virtual bool Mount() = 0;
            virtual void ListRoot() = 0;
            virtual void DebugInfo() = 0;
            static bool Exists(const int8_t* path);
            static void* GetCommandEntry(const int8_t* path);
            virtual void ListDir(const int8_t* path) { (void)path; ListRoot(); }
            virtual bool DirExists(const int8_t* path) { return path && path[0] == '/' && path[1] == 0; }
            virtual int32_t ReadFile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) {
                (void)path;
                (void)outBuf;
                (void)maxLen;
                return -1;
            }
            // Read up to len bytes from byte `offset` of a file, without
            // reading what comes before it. Returns the bytes read (0 at or
            // past the end) or -1; *size gets the file's size when not null.
            // Default: unsupported (-1).
            virtual int32_t ReadAt(const int8_t* path, uint32_t offset, uint8_t* outBuf, uint32_t len, uint32_t* size) {
                (void)path; (void)offset; (void)outBuf; (void)len; (void)size;
                return -1;
            }
            virtual int32_t WriteFile(const int8_t* path, const uint8_t* data, uint32_t len);
            virtual int32_t Mkdir(const int8_t* path, int32_t parents) { (void)path; (void)parents; return -1; }
            // Rename or move a file or directory. Default: unsupported (-1).
            // Paths are absolute and normalized by caller.
            virtual int32_t Rename(const int8_t* src, const int8_t* dst) { (void)src; (void)dst; return -1; }
            // Delete a regular file and free its clusters. Default: unsupported (-1).
            virtual int32_t Remove(const int8_t* path) { (void)path; return -1; }
            // Enumerate directory entries. Calls callback for each entry.
            // Returns number of entries enumerated, or -1 on error.
            virtual int32_t EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) {
                (void)path; (void)callback; (void)userdata; return -1;
            }
        };
        extern Filesystem* g_fs_ptr;

        // The mounted filesystem behind one lock: programs in several
        // terminals (and desktop windows) use the disk at the same time, and
        // the FAT drivers keep shared buffers. The lock is recursive, so a
        // directory listing's callback may read files.
        class LockedFilesystem : public Filesystem {
        public:
            explicit LockedFilesystem(Filesystem* inner = nullptr) : inner_(inner) {}
            void SetInner(Filesystem* inner) { inner_ = inner; }
            bool Mount() override;
            void ListRoot() override;
            void DebugInfo() override;
            void ListDir(const int8_t* path) override;
            bool DirExists(const int8_t* path) override;
            int32_t ReadFile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) override;
            int32_t ReadAt(const int8_t* path, uint32_t offset, uint8_t* outBuf, uint32_t len, uint32_t* size) override;
            int32_t WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) override;
            int32_t Mkdir(const int8_t* path, int32_t parents) override;
            int32_t Rename(const int8_t* src, const int8_t* dst) override;
            int32_t Remove(const int8_t* path) override;
            int32_t EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) override;
        private:
            Filesystem* inner_;
        };
        // Mounts `fs` behind the lock as g_fs_ptr
        void SetMountedFilesystem(Filesystem* fs);
        // ...existing code...
    }
}

#endif
