#ifndef __KOS__FS__FAT32_H
#define __KOS__FS__FAT32_H

#include <common/types.hpp>
#include <drivers/blockdevice.hpp>
#include <fs/filesystem.hpp>

using namespace kos::common;
using namespace kos::drivers;

namespace kos { 
    namespace fs {

        struct FAT32_BPB {
            uint16_t bytesPerSector;
            uint8_t sectorsPerCluster;
            uint16_t reservedSectors;
            uint8_t numFATs;
            uint32_t sectorsPerFAT;
            uint32_t rootCluster;
            uint32_t totalSectors;
        };

    class FAT32 : public Filesystem {
        public:
            FAT32(BlockDevice* dev);
            virtual ~FAT32();
            virtual bool Mount();
            virtual void ListRoot(); // print short names to TTY
            virtual void DebugInfo(); // print cached BPB/layout values
            virtual void ListDir(const int8_t* path) override;
            virtual bool DirExists(const int8_t* path) override;
            // Append-oriented WriteFile implementation. Each call appends 'len' bytes to
            // an existing file or creates a new file if it does not exist. Uses 8.3 short
            // names only. Returns number of bytes appended or -1 on failure.
            virtual int32_t WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) override;
            // Rename/move (8.3 only). Supports:
            //  - Same-directory rename for files and directories
            //  - Cross-directory move for files only (no overwrite)
            virtual int32_t Rename(const int8_t* src, const int8_t* dst) override;
            // Delete a regular file (8.3 name, or the short alias of a long
            // name): frees its cluster chain and marks its entries deleted.
            // Returns 0 on success, -1 if missing, -2 if it is a directory.
            virtual int32_t Remove(const int8_t* path) override;

        private:
            BlockDevice* dev;
            FAT32_BPB bpb;
            uint32_t volumeStartLBA; // partition start (0 for superfloppy)
            uint32_t fatStartLBA;
            uint32_t dataStartLBA;
            bool mountedFlag;

            bool ReadSector(uint32_t lba, uint8_t* buf);
            bool WriteSector(uint32_t lba, const uint8_t* buf);
            uint32_t ClusterToLBA(uint32_t cluster);
            uint32_t DetectFAT32PartitionStart();
            // Helpers for simple file read
            bool ReadSectors(uint32_t lba, uint32_t count, uint8_t* buf);
            bool WriteSectors(uint32_t lba, uint32_t count, const uint8_t* buf);
            bool ReadCluster(uint32_t cluster, uint8_t* buf);
            bool WriteCluster(uint32_t cluster, const uint8_t* buf);
            uint32_t NextCluster(uint32_t cluster);
            bool UpdateFAT(uint32_t cluster, uint32_t value);
            uint32_t AllocateCluster();
            uint32_t allocHint = 2; // where the next free-cluster search starts
            bool FindShortNameInDirCluster(uint32_t dirCluster, const int8_t* shortName83, uint32_t& outStartCluster, uint32_t& outFileSize);
            bool AddEntryToDirCluster(uint32_t dirCluster, const uint8_t shortName11[11], uint32_t startCluster, bool isDir);
            void PackShortName11(const int8_t* name83, uint8_t out11[11], bool& okIs83, bool upperOnly = true);
            bool InitDirCluster(uint32_t newDirCluster, uint32_t parentCluster);
            // Helper to locate a short 8.3 entry inside a directory cluster chain and
            // return the cluster that contains the entry plus the byte offset inside that cluster.
            bool FindShortEntryWithOffset(uint32_t dirCluster, const uint8_t shortName11[11], uint32_t& outClusterContaining, uint32_t& outEntryOffset, uint32_t& outStartCluster, uint32_t& outFileSize, uint8_t& outAttr);
            bool AddFileEntryToDir(uint32_t dirCluster, const uint8_t shortName11[11], uint32_t startCluster, uint32_t initialSize);
            // A path to the first cluster and size of its last component
            bool ResolvePath(const int8_t* path, uint32_t& outStartCluster, uint32_t& outFileSize);
            // Where the last ReadAt stopped, so reading a file in order does
            // not walk its cluster chain from the start each time. Any change
            // to the disk (fsGen) makes it stale.
            uint32_t fsGen = 0;
            uint32_t hintGen = 0xFFFFFFFFu, hintFirst = 0, hintIndex = 0, hintCluster = 0;
        public:
            virtual int32_t ReadFile(const int8_t* path, uint8_t* outBuf, uint32_t maxLen) override;
            virtual int32_t ReadAt(const int8_t* path, uint32_t offset, uint8_t* outBuf, uint32_t len, uint32_t* size) override;
            virtual int32_t Mkdir(const int8_t* path, int32_t parents) override;
            virtual int32_t EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) override;
    };

}}

#endif
