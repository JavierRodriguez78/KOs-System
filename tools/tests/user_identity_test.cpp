#include <process/user_process.hpp>
using kos::process::UserProcessContext;
using kos::common::int8_t;
int main() {
    UserProcessContext process{};
    if(process.uid!=0xffffffffu||process.gid!=0xffffffffu||process.user_name[0])return 1;
    int8_t user[KOS_SC_IDENTITY_NAME]={'u','s','e','r',0};
    for(unsigned i=5;i<sizeof(user);++i)user[i]='z';
    process.BindIdentity(1001,1001,user);
    const auto snapshot=process;
    user[0]='x';
    if(snapshot.uid!=1001||snapshot.gid!=1001||snapshot.user_name[0]!='u'||
       snapshot.user_name[3]!='r')return 2;
    for(unsigned i=4;i<sizeof(snapshot.user_name);++i)if(snapshot.user_name[i])return 3;
    for(auto& c:user)c='a';
    process.BindIdentity(0,0,user);
    if(process.uid||process.gid||process.user_name[30]!='a'||process.user_name[31])return 4;
    if(snapshot.uid!=1001||snapshot.user_name[0]!='u')return 5;
    return 0;
}
