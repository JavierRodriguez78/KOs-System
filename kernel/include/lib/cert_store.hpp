// The protected certificate store (#620, kernel/docs/webserver-certstore.md).
//
// The record logic works on a small disk interface, so a host test can fail
// every step of a replacement and check that the old record survives. The
// kernel's Disk is the mounted FAT32 volume (cert_store.cpp); who may ask
// for what is decided before these functions run.
#pragma once
#include <kos/cert_store.h>

namespace kos::lib::cert_store {

// Paths are absolute. Results: >= 0 or a KOS_SC_E_* code.
struct Disk {
    virtual ~Disk() {}
    virtual int32_t Size(const char* path, uint32_t& size) = 0;          // KOS_SC_E_NOT_FOUND if absent
    virtual int32_t Read(const char* path, uint8_t* buf, uint32_t len) = 0;  // bytes read
    virtual int32_t Write(const char* path, const uint8_t* data, uint32_t len, bool append) = 0;
    virtual int32_t Rename(const char* from, const char* to) = 0;        // never over an existing name
    virtual int32_t Remove(const char* path) = 0;
    virtual int32_t MakeFolder(const char* path) = 0;                    // OK if it exists
    // The index-th file name of the folder (0, 1, ...); E_NOT_FOUND past the end
    virtual int32_t Entry(const char* folder, uint32_t index, char* name, uint32_t cap) = 0;
};

constexpr const char* kFolder = "/etc/tls";

// True when the path is the store's folder or inside it (any case).
bool Within(const char* path);

// A whole record: head, lengths in range, size exact, checksum.
bool Valid(const uint8_t* record, uint32_t size);

int32_t Stage(Disk& disk, const char* name, uint32_t offset, const uint8_t* bytes, uint32_t len);
// scratch: KOS_CERT_RECORD_MAX bytes, wiped by the caller
int32_t Commit(Disk& disk, const char* name, uint8_t* scratch);
int32_t Abort(Disk& disk, const char* name);
// The valid record of NAME into scratch; size = its bytes. A record left as
// NAME.old by an interrupted replacement is put back first.
int32_t Load(Disk& disk, const char* name, uint8_t* scratch, uint32_t& size);
int32_t Remove(Disk& disk, const char* name);
// NAME's checksum, read from its head alone: it changes with each replacement
int32_t Stamp(Disk& disk, const char* name, uint32_t& checksum);
// The index-th name in the store (names of .kcs records only)
int32_t Name(Disk& disk, uint32_t index, char (&name)[20]);

}  // namespace kos::lib::cert_store
