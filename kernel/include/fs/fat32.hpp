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
            // First sector of the mounted volume (0: whole disk); for the disk inventory.
            uint32_t VolumeStart() const { return volumeStartLBA; }
            virtual void ListRoot(); // print short names to TTY
            virtual void DebugInfo(); // print cached BPB/layout values
            virtual void ListDir(const int8_t* path) override;
            virtual bool DirExists(const int8_t* path) override;
            // Append to an existing file or create a missing short/VFAT entry.
            virtual int32_t WriteFile(const int8_t* path, const uint8_t* data, uint32_t len) override;
            int32_t WriteFileMode(const int8_t* path, const uint8_t* data, uint32_t len, bool append) override;
            // Rename in place (files/directories) or move a file to another directory; never overwrite.
            virtual int32_t Rename(const int8_t* src, const int8_t* dst) override;
    bool SupportsUserFileIo() const override { return true; }
    bool CanPublishDirectory() const override { return true; }
            // Delete a file or empty directory and free its clusters. -2 means not empty.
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
            uint16_t fsInfoSector = 0, backupBootSector = 0;
            bool writeBlocked = false, fsInfoInvalidated = false, mirroredFat = true;
            uint32_t ClusterLimit() const;
            bool ReadFatLink(uint32_t cluster, uint32_t& next);
            bool BeginWrite();
            void ReleaseNewChain(uint32_t start);
            uint32_t NextCluster(uint32_t cluster);
            bool UpdateFAT(uint32_t cluster, uint32_t value);
            uint32_t AllocateCluster();
            uint32_t allocHint = 2; // where the next free-cluster search starts
            struct DirPosition { uint32_t first, lba; uint16_t offset; uint16_t time = 0, date = 0; };
            struct DirectorySlot { uint32_t lba; uint16_t off; };
            struct DirectoryGroup {
                DirectorySlot slots[vfat::SlotCount+1];
                unsigned count;
                uint8_t entry[32];
            };
            struct DirectoryEdits {
                static constexpr unsigned Capacity=6;  // 3 sectors per record
                struct Edit { uint32_t lba; uint8_t before[512],after[512]; };
                Edit sectors[Capacity];
                unsigned count;
            };
            bool LoadDirectoryGroup(uint32_t dir,const DirPosition& target,DirectoryGroup& out);
            uint8_t* StageDirectorySlot(DirectoryEdits& edits,const DirectorySlot& slot,unsigned& sectorIndex);
            bool StageErase(DirectoryEdits& edits,const DirectoryGroup& group);
            bool CommitDirectoryEdits(DirectoryEdits& edits,unsigned aliasSector,unsigned dstSectors);
            bool StoreDirectoryRecord(uint32_t dir, const vfat::NamePlan& plan, const int8_t* name,
                                      unsigned length, uint32_t first, uint32_t size, uint8_t attr,
                                      const DirectoryGroup* source=nullptr);
            void PackShortName11(const int8_t* name83, uint8_t out11[11], bool& okIs83, bool upperOnly = true);
            bool InitDirCluster(uint32_t newDirCluster, uint32_t parentCluster);
            struct FileLocation { DirPosition pos; uint32_t size; uint8_t attr; };
            bool EntryParent(const int8_t* path,uint32_t& dir,const int8_t*& leaf,unsigned& length);
            bool ValidateFileChain(const FileLocation& file);
            using EntryVisitor = bool (*)(const DirEntryV2&, const DirPosition&, void*);
            int32_t Locate(uint32_t dir,const int8_t* part,unsigned length,FileLocation& file);
            bool WriteNewPayload(const uint8_t* data, uint32_t len, uint32_t& first);
            bool ReplacePayload(const FileLocation& file, const uint8_t* data, uint32_t len);
            bool AppendPayload(const FileLocation& file, const uint8_t* data, uint32_t len);
            vfat::NamePlanStatus PlanCreation(uint32_t dir,const int8_t* name,unsigned len,vfat::NamePlan& plan);
            int32_t WalkDirectory(uint32_t dir, EntryVisitor visit, void* context);
            vfat::NamePlanStatus PrepareNewName(uint32_t dir, const int8_t* name, unsigned length,
                                                vfat::NamePlan& plan,const DirPosition* ignore=nullptr);
#ifdef KOS_VFAT_READ_TEST
            void TestAliasPlanning();
            bool failPublishForTest = false;
            bool failEraseForTest = false;
            int32_t allocationBudgetForTest = -1;
            void TestCreation();
            void TestMutations();
#endif
            bool ResolveEntry(const int8_t* path, uint32_t& first, uint32_t& size, bool wantDir);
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
            int32_t EnumDirV2(const int8_t* path, DirEnumCallbackV2 callback, void* userdata) override;
            virtual int32_t EnumDir(const int8_t* path, DirEnumCallback callback, void* userdata) override;
    };

}}

#endif
