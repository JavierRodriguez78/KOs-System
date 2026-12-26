#include <kos/mouse_control.h>
#include <stdio.h>
#define CHECK(x) do { if(!(x)){fprintf(stderr,"%d: %s\n",__LINE__,#x);return 1;} } while(0)
int main(void) {
    CHECK(sizeof(kos_mouse_info_t)==36);
    CHECK(kos_mouse_parse(1,0,0,0).op==KOS_MOUSE_QUERY);
    CHECK(kos_mouse_parse(2,"auto",0,0).op==KOS_MOUSE_PREVIEW);
    CHECK(kos_mouse_mutation(kos_mouse_parse(3,"auto","--confirm",0)));
    CHECK(!kos_mouse_mutation(kos_mouse_parse(2,"auto",0,0)));
    kos_mouse_request_t r=kos_mouse_parse(4,"1600","900","--confirm");
    CHECK(kos_mouse_mutation(r)&&r.w==1600&&r.h==900);
    CHECK(kos_mouse_parse(3,"1600","900",0).op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_parse(4,"1600x","900","--confirm").op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_parse(4,"-1","900","--confirm").op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_parse(4,"4294967296","900","--confirm").op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_parse(4,"8193","900","--confirm").op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_parse(4,"320","199","--confirm").op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_parse(4,"1600","900","--yes").op==KOS_MOUSE_INVALID);
    CHECK(kos_mouse_scale(1600,900,1280,800));
    CHECK(!kos_mouse_scale(320,200,1280,800));
    CHECK(!kos_mouse_scale(8192,8192,1280,800));
    CHECK(!kos_mouse_scale(1600,900,0,0));
    CHECK(!kos_mouse_mutation((kos_mouse_request_t){KOS_MOUSE_AUTO,1,0}));
    CHECK(!kos_mouse_mutation((kos_mouse_request_t){255,1600,900}));
    CHECK(!kos_mouse_mutation((kos_mouse_request_t){KOS_MOUSE_SET,0xffffffff,900}));
    puts("Mouse control: strict CLI, ABI, scale and mutation validation PASS");
    return 0;
}
