#include <services/user_service.hpp>
#include <ui/input.hpp>
#include <ui/clipboard.hpp>
#include <process/pipe.hpp>
#include <process/message_queue.hpp>
#include <lib/string.hpp>
#include <console/logger.hpp>
#include <memory/heap.hpp>
#include <fs/filesystem.hpp>

using namespace kos::services;
using namespace kos::lib;
using namespace kos::console;

// Singleton instance pointer
static UserService* g_user_service = nullptr;

namespace kos { namespace services {
    UserService* GetUserService() { return g_user_service; }
} }

bool UserService::Start() {
    // Initialize empty user list
    m_user_count = 0;
    m_current_index = -1;
    // Try to load persisted users
    bool loaded = false;
    if (kos::fs::g_fs_ptr) {
        static uint8_t buf[4096];
        int32_t n = kos::fs::g_fs_ptr->ReadFile((const int8_t*)"/ETC/USERS.CFG", buf, sizeof(buf)-1);
        if (n <= 0) {
            n = kos::fs::g_fs_ptr->ReadFile((const int8_t*)"/etc/users.cfg", buf, sizeof(buf)-1);
        }
        if (n > 0) {
            buf[n] = 0;
            char* cur = (char*)buf;
            while (*cur) {
                char* line = cur;
                char* nl = (char*)kos::lib::String::memchr(cur, '\n', (uint32_t)((buf + n) - (uint8_t*)cur));
                if (nl) { *nl = 0; cur = nl + 1; } else { cur += kos::lib::String::strlen((const int8_t*)cur); }
                if (*line == 0 || *line == '#') continue;
                // Format: name:uid:gid:passhash:salt:locked
                char* p = line;
                char* name = p; while (*p && *p != ':') ++p; if (*p != ':') continue; *p++ = 0;
                char* suid = p; while (*p && *p != ':') ++p; if (*p != ':') continue; *p++ = 0;
                char* sgid = p; while (*p && *p != ':') ++p; if (*p != ':') continue; *p++ = 0;
                char* shash = p; while (*p && *p != ':') ++p; if (*p != ':') continue; *p++ = 0;
                char* ssalt = p; while (*p && *p != ':') ++p; if (*p != ':') continue; *p++ = 0;
                char* slock = p; // last field to end
                // parse
                uint32_t uid = 0, gid = 0; uint64_t passh = 0; uint64_t salt = 0; bool locked = false;
                // simple decimal for uid/gid
                for (char* q = suid; *q; ++q) { if (*q >= '0' && *q <= '9') uid = uid*10 + (*q - '0'); }
                for (char* q = sgid; *q; ++q) { if (*q >= '0' && *q <= '9') gid = gid*10 + (*q - '0'); }
                // hex for hash (optional 0x prefix)
                char* h = shash; if (h[0]=='0' && (h[1]=='x'||h[1]=='X')) h+=2; 
                while (*h) {
                    uint8_t v;
                    if (*h>='0' && *h<='9') v = *h - '0';
                    else if (*h>='a' && *h<='f') v = 10 + (*h - 'a');
                    else if (*h>='A' && *h<='F') v = 10 + (*h - 'A');
                    else break;
                    passh = (passh<<4) | v; ++h;
                }
                // parse salt hex
                char* ssp = ssalt; if (ssp[0]=='0' && (ssp[1]=='x'||ssp[1]=='X')) ssp+=2; 
                while (*ssp) {
                    uint8_t v;
                    if (*ssp>='0' && *ssp<='9') v = *ssp - '0';
                    else if (*ssp>='a' && *ssp<='f') v = 10 + (*ssp - 'a');
                    else if (*ssp>='A' && *ssp<='F') v = 10 + (*ssp - 'A');
                    else break;
                    salt = (salt<<4) | v; ++ssp;
                }
                locked = (slock[0]=='1' || slock[0]=='t' || slock[0]=='T' || slock[0]=='y' || slock[0]=='Y');
                // add
                if (m_user_count < kMaxUsers) {
                    User u{}; u.uid = uid; u.gid = gid; u.pass_hash = passh; u.salt = salt; u.locked = locked;
                    int i = 0; while (name[i] && i < (int)sizeof(u.name)-1) { u.name[i] = name[i]; ++i; } u.name[i] = 0;
                    const auto existing=IndexOf(u.name);
                    if(existing>=0) {
                        if(m_users[existing].uid==u.uid&&m_users[existing].gid==u.gid)m_users[existing]=u;
                    } else {
                        bool uid_used=false;
                        for(int32_t j=0;j<m_user_count;++j)if(m_users[j].uid==u.uid)uid_used=true;
                        if(!uid_used)m_users[m_user_count++]=u;
                    }
                }
            }
            loaded = (m_user_count > 0);
        }
    }
    if (!loaded) {
        // Keep the default login usable even on a read-only boot disk.
        m_bootstrapping=true;
        AddUser((const int8_t*)"root", (const int8_t*)"root", true);
        AddUser((const int8_t*)"user", (const int8_t*)"user", false);
        m_bootstrapping=false;
        SaveUsers();
    }

    Logger::Log("UserService started: root + user created");
    // Register singleton accessor
    g_user_service = this;
    return true;
}

uint64_t UserService::HashPassword(const int8_t* s, uint64_t salt) const {
    // Simple salted mix: two rounds of FNV-1a with salt folded
    const uint64_t FNV_OFFSET = 0xcbf29ce484222325ULL ^ (salt*0x9e3779b97f4a7c15ULL);
    const uint64_t FNV_PRIME  = 0x100000001b3ULL;
    uint64_t h = FNV_OFFSET;
    if (s) {
        while (*s) {
            h ^= (uint8_t)(*s++);
            h *= FNV_PRIME;
        }
    }
    // second round with salt bytes
    uint64_t t = salt;
    for (int i=0;i<8;i++){ h ^= (uint8_t)(t & 0xFF); h *= FNV_PRIME; t >>= 8; }
    return h ^ (salt<<1);
}

int32_t UserService::IndexOf(const int8_t* name) const {
    if (!name) return -1;
    for (int32_t i = 0; i < m_user_count; ++i) {
        if (String::strcmp(m_users[i].name, name) == 0) return i;
    }
    return -1;
}

bool UserService::ValidateUsername(const int8_t* name) const {
    if(!name||name[0]<'a'||name[0]>'z')return false;
    for(uint32_t i=0;i<32;++i) {
        const auto c=name[i];
        if(!c)return true;
        if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'))return false;
    }
    return false;
}

bool UserService::SaveUsers() {
    if(!kos::fs::g_fs_ptr)return true; // memory-only boot remains supported
    // Each of at most 16 records has 31 + 2*10 + 2*18 + delimiters bytes.
    // Replace, do NOT append: old credential records must not win on reboot.
    char out[2048]{};uint32_t pos=0;
    auto put=[&](char c){if(pos>=sizeof(out))return false;out[pos++]=c;return true;};
    auto dec=[&](uint32_t n){char rev[10];uint32_t count=0;do{rev[count++]=char('0'+n%10);n/=10;}while(n);while(count)if(!put(rev[--count]))return false;return true;};
    auto hex=[&](uint64_t v){if(!put('0')||!put('x'))return false;for(int shift=60;shift>=0;shift-=4){const auto n=(v>>shift)&15u;if(!put(char(n<10?'0'+n:'a'+n-10)))return false;}return true;};
    for(int32_t i=0;i<m_user_count;++i) {
        const auto& u=m_users[i];
        for(uint32_t n=0;n<sizeof(u.name)&&u.name[n];++n)if(!put(u.name[n]))return false;
        if(!put(':')||!dec(u.uid)||!put(':')||!dec(u.gid)||!put(':')||!hex(u.pass_hash)||
            !put(':')||!hex(u.salt)||!put(':')||!put(u.locked?'1':'0')||!put('\n'))return false;
    }
    return kos::fs::g_fs_ptr->WriteFileMode("/ETC/USERS.CFG",(const uint8_t*)out,pos,false)==int32_t(pos);
}

bool UserService::AddUser(const int8_t* name, const int8_t* password, bool superuser) {
    if(!ValidateUsername(name)||!password||!*password||m_user_count>=kMaxUsers||IndexOf(name)>=0)return false;
    // Names are canonical lower case; prevent aliases to older mixed-case accounts.
    for(int32_t i=0;i<m_user_count;++i){
        const auto* old=m_users[i].name;uint32_t n=0;
        for(;old[n]&&name[n];++n){auto c=old[n];if(c>='A'&&c<='Z')c+=32;if(c!=name[n])break;}
        if(!old[n]&&!name[n])return false;
    }
    if(superuser&&m_user_count)return false;
    User u{};u.uid=superuser?0u:1000u;
    if(!superuser)for(int32_t i=0;i<m_user_count;++i)if(m_users[i].uid>=u.uid){
        if(m_users[i].uid>=0xfffffffeu)return false;
        u.uid=m_users[i].uid+1;
    }
    // Preserve the established default UID 1001 for the user account.
    if(!superuser&&u.uid==1000u)u.uid=1001u;
    u.gid=u.uid;
    for(uint32_t i=0;name[i];++i)u.name[i]=name[i];
    uint64_t salt=0x9e3779b97f4a7c15ULL;
    for(uint32_t i=0;name[i];++i){salt^=(uint8_t)name[i];salt=(salt<<13)|(salt>>51);salt*=0x100000001b3ULL;}
    salt^=(uint64_t)m_user_count*0x5851f42d4c957f2dULL;
    u.salt=salt;u.pass_hash=HashPassword(password,salt);
    m_users[m_user_count++]=u;
    if(m_bootstrapping||SaveUsers())return true;
    m_users[--m_user_count]={};return false;
}

bool UserService::DelUser(const int8_t* name) {
    const auto idx=IndexOf(name);
    if(idx<0||m_users[idx].uid==0)return false;
    const auto removed=m_users[idx];const auto former=m_current_index;
    for(int32_t i=idx+1;i<m_user_count;++i)m_users[i-1]=m_users[i];
    m_users[--m_user_count]={};
    if(idx==m_current_index)m_current_index=-1;
    else if(idx<m_current_index)--m_current_index;
    if(SaveUsers())return true;
    for(int32_t i=m_user_count;i>idx;--i)m_users[i]=m_users[i-1];
    m_users[idx]=removed;++m_user_count;m_current_index=former;return false;
}
bool UserService::SetPassword(const int8_t* name,const int8_t* password) {
    const auto idx=IndexOf(name);
    if(idx<0||m_users[idx].locked||!password||!*password)return false;
    const auto previous=m_users[idx].pass_hash;
    m_users[idx].pass_hash=HashPassword(password,m_users[idx].salt);
    if(SaveUsers())return true;
    m_users[idx].pass_hash=previous;return false;
}

bool UserService::Authenticate(const int8_t* name, const int8_t* password) {
    int32_t idx = IndexOf(name);
    if (idx < 0) return false;
    if (m_users[idx].locked) return false;
    uint64_t h = HashPassword(password, m_users[idx].salt);
    return h == m_users[idx].pass_hash;
}

bool UserService::Login(const int8_t* name, const int8_t* password) {
    if (!Authenticate(name, password)) return false;
    m_current_index = IndexOf(name);
    kos::ui::clipboard::Clear();   // a new session never sees the last one's copy
    if (m_current_index>=0) {
        kos::ui::BeginMouseSession(m_users[m_current_index].uid);
        if(kos::process::g_pipe_manager)kos::process::g_pipe_manager->BeginProtectedSession(m_users[m_current_index].uid);
        if(kos::process::g_message_queue_manager)kos::process::g_message_queue_manager->BeginProtectedSession(m_users[m_current_index].uid);
    }
    return (m_current_index >= 0);
}

void UserService::Logout() {
    kos::ui::EndMouseSession();
    kos::ui::clipboard::Clear();
    if(kos::process::g_pipe_manager)kos::process::g_pipe_manager->BeginProtectedSession(0xffffffffu);
    if(kos::process::g_message_queue_manager)kos::process::g_message_queue_manager->BeginProtectedSession(0xffffffffu);
    m_current_index = -1;
}

const User* UserService::CurrentUser() const {
    if (m_current_index < 0 || m_current_index >= m_user_count) return nullptr;
    return &m_users[m_current_index];
}

const int8_t* UserService::CurrentUserName() const {
    const User* u = CurrentUser();
    return u ? u->name : (const int8_t*)"(none)";
}

bool UserService::IsSuperuser() const {
    const User* u = CurrentUser();
    return u && (u->uid == 0);
}

int32_t UserService::UserCount() const { return m_user_count; }

const User* UserService::Find(const int8_t* name) const {
    int32_t idx = IndexOf(name);
    return (idx >= 0) ? &m_users[idx] : nullptr;
}

const User* UserService::UserAt(int32_t index) const {
    if (index < 0 || index >= m_user_count) return nullptr;
    return &m_users[index];
}
