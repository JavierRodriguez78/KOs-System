/* QEMU-only fixture linked as a real isolated ELF32, not a legacy app. */
#include <kos/user_media.h>

static uint32_t pixels[192 * 112];
static int16_t pcm[2 * KOS_USER_AUDIO_WRITE];
static const char path[] = "/home/users/0/media.bin";
struct handles { uint32_t gfx, audio; };

static void yield(void) { (void)kos_user_media_call(KOS_SC_YIELD, 0, 0, 0); }
static void say(const char* line, uint32_t n) {
    (void)kos_user_media_call(KOS_SC_CONSOLE_WRITE, KOS_SC_STDOUT, (uint32_t)(uintptr_t)line, n);
}
#define SAY(s) say(s, sizeof(s) - 1u)
#define REQUIRE(cond, code) do { if (!(cond)) return code; } while (0)

static int32_t file(uint32_t mode) {
    int32_t h;
    do {
        h = kos_user_media_call(KOS_SC_FILE_OPEN, (uint32_t)(uintptr_t)path, mode, 0);
        if (h == KOS_SC_E_AGAIN) yield();
    } while (h == KOS_SC_E_AGAIN);
    return h;
}

static int peer(void) {
    struct handles shared = {0, 0};
    for (;;) {
        int32_t h = file(KOS_SC_OPEN_READ);
        if (h == KOS_SC_E_NOT_FOUND) { yield(); continue; }
        REQUIRE(h > 0, 60);
        const int32_t got = kos_user_media_call(KOS_SC_FILE_READ, (uint32_t)h,
                                               (uint32_t)(uintptr_t)&shared, sizeof(shared));
        REQUIRE(kos_user_media_call(KOS_SC_FILE_CLOSE, (uint32_t)h, 0, 0) == 0, 61);
        if (got == sizeof(shared)) break;
        REQUIRE(got == 0 || got == KOS_SC_E_AGAIN, 62);
        yield();
    }
    kos_gfx_event_t ev;
    kos_audio_status_t st;
    const kos_gfx_surface_t sf = {sizeof(sf), KOS_GFX_FORMAT_XRGB8888, 192, 112, 192 * 4,
                                  sizeof(pixels), pixels};
    REQUIRE(kos_user_gfx_present(shared.gfx, &sf) == KOS_SC_E_HANDLE, 63);
    REQUIRE(kos_user_gfx_event(shared.gfx, &ev) == KOS_SC_E_HANDLE, 64);
    REQUIRE(kos_user_gfx_close(shared.gfx) == KOS_SC_E_HANDLE, 65);
    REQUIRE(kos_user_audio_status(shared.audio, &st) == KOS_SC_E_HANDLE, 66);
    REQUIRE(kos_user_audio_write(shared.audio, pcm, 1) == KOS_SC_E_HANDLE, 67);
    REQUIRE(kos_user_audio_close(shared.audio) == KOS_SC_E_HANDLE, 68);
    SAY("ring3-media: ownership ok\n");
    return 0;
}

static int owner(int fault) {
    const kos_gfx_window_desc_t gd = {sizeof(gd), KOS_GFX_ABI_VERSION, 192, 112,
                                     KOS_GFX_FORMAT_XRGB8888, 0, "Ring 3 media"};
    const kos_audio_stream_desc_t ad = {
        sizeof(ad), KOS_AUDIO_ABI_VERSION, KOS_AUDIO_DEFAULT_DEVICE,
        {KOS_AUDIO_FORMAT_S16LE, 2, 48000}, 0, 8192, 1024, {0}, "Ring 3 tone"
    };
    REQUIRE(kos_user_media_features() == (KOS_USER_MEDIA_GFX | KOS_USER_MEDIA_AUDIO), 10);
    kos_audio_device_info_t info = {0};
    REQUIRE(kos_user_audio_device_info(0,&info)==0 &&
            info.struct_size==sizeof(info) && info.id!=0 &&
            info.flags==(KOS_AUDIO_DEV_OUTPUT|KOS_AUDIO_DEV_DEFAULT) &&
            info.formats==KOS_AUDIO_FORMAT_BIT(KOS_AUDIO_FORMAT_S16LE) &&
            info.rates==(KOS_AUDIO_RATE_44100|KOS_AUDIO_RATE_48000) &&
            info.channels_max==2 && info.preferred.rate==48000 &&
            info.name[KOS_AUDIO_NAME_MAX-1]==0 &&
            !info.reserved[0] && !info.reserved[1] && !info.reserved[2] && !info.reserved[3], 70);
    REQUIRE(kos_user_audio_device_info(1,&info)==KOS_SC_E_UNAVAILABLE, 71);
    REQUIRE(kos_user_audio_device_info(0,(kos_audio_device_info_t*)0)==KOS_SC_E_ADDRESS, 72);
    REQUIRE(kos_user_media_call(KOS_SC_AUDIO_DEVICE_INFO,0,(uint32_t)(uintptr_t)&info,sizeof(info)-1)==KOS_SC_E_ARGUMENT, 73);
    REQUIRE(kos_user_media_call(KOS_SC_AUDIO_DEVICE_INFO,0,0x02000000u,sizeof(info))==KOS_SC_E_ADDRESS, 74);
    int32_t g = kos_user_gfx_open(&gd), a = kos_user_audio_open(&ad);
    REQUIRE(g > 0, 11);
    REQUIRE(a > 0, 12);
    if (!fault) {
        const int32_t extra = kos_user_gfx_open(&gd);
        REQUIRE(extra > 0 && kos_user_gfx_open(&gd) == KOS_SC_E_CAPACITY, 13);
        REQUIRE(kos_user_gfx_close((uint32_t)extra) == 0 &&
                kos_user_gfx_close((uint32_t)extra) == KOS_SC_E_HANDLE, 14);
        const int32_t second = kos_user_audio_open(&ad), third = kos_user_audio_open(&ad);
        const int32_t fourth = kos_user_audio_open(&ad);
        REQUIRE(second > 0 && third > 0 && fourth > 0 &&
                kos_user_audio_open(&ad) == KOS_SC_E_CAPACITY, 15);
        REQUIRE(kos_user_audio_close((uint32_t)second) == 0 &&
                kos_user_audio_close((uint32_t)second) == KOS_SC_E_HANDLE &&
                kos_user_audio_close((uint32_t)third) == 0 &&
                kos_user_audio_close((uint32_t)fourth) == 0, 16);
    }
    const kos_gfx_surface_t sf = {sizeof(sf), KOS_GFX_FORMAT_XRGB8888, 192, 112, 192 * 4,
                                  sizeof(pixels), pixels};
    for (uint32_t y = 0; y < 112; ++y)
        for (uint32_t x = 0; x < 192; ++x)
            pixels[y * 192 + x] = y < 56 ? KOS_GFX_RGB(34, 193, 149) : KOS_GFX_RGB(170, 52, 218);
    int32_t r;
    do { r = kos_user_gfx_present((uint32_t)g, &sf); if (r == KOS_SC_E_AGAIN) yield(); }
    while (r == KOS_SC_E_AGAIN);
    REQUIRE(r == 0, 17);
    /* Invalid ABI size and out-of-range span must not update the front frame. */
    kos_gfx_surface_t bad = sf;
    bad.length--;
    REQUIRE(kos_user_gfx_present((uint32_t)g, &bad) == KOS_SC_E_ARGUMENT, 18);
    REQUIRE(kos_user_audio_write((uint32_t)a, pcm, KOS_USER_AUDIO_WRITE + 1) == KOS_SC_E_ARGUMENT, 19);
    REQUIRE(kos_user_audio_status((uint32_t)a, (kos_audio_status_t*)0) == KOS_SC_E_ADDRESS, 20);
    REQUIRE(kos_user_audio_write((uint32_t)a, (const int16_t*)0, 1) == KOS_SC_E_ADDRESS, 27);
    REQUIRE(kos_user_gfx_event((uint32_t)g, (kos_gfx_event_t*)0) == KOS_SC_E_ADDRESS, 28);
    bad = sf;
    bad.pixels = (const void*)0x02000000u; // just beyond the user allocation range
    do { r = kos_user_gfx_present((uint32_t)g, &bad); if (r == KOS_SC_E_AGAIN) yield(); }
    while (r == KOS_SC_E_AGAIN);
    REQUIRE(r == KOS_SC_E_ADDRESS, 29);

    uint32_t sent = 0, phase = 0;
    while (sent < 24576u) {
        uint32_t next = phase;
        for (uint32_t i = 0; i < KOS_USER_AUDIO_WRITE; ++i) {
            pcm[2 * i] = pcm[2 * i + 1] = next < 24000u ? 8000 : -8000;
            next = (next + 440u) % 48000u;
        }
        r = kos_user_audio_write((uint32_t)a, pcm, KOS_USER_AUDIO_WRITE);
        REQUIRE(r >= 0, 21);
        phase = (phase + (uint32_t)r * 440u) % 48000u;
        sent += (uint32_t)r;
        yield();
    }
    if (fault) {
        __asm__ volatile ("ud2");
        return 22;
    }
    struct handles shared = {(uint32_t)g, (uint32_t)a};
    int32_t h = file(KOS_SC_OPEN_APPEND);
    REQUIRE(h > 0, 23);
    do {
        r = kos_user_media_call(KOS_SC_FILE_WRITE, (uint32_t)h,
                                (uint32_t)(uintptr_t)&shared, sizeof(shared));
        if (r == KOS_SC_E_AGAIN) yield();
    } while (r == KOS_SC_E_AGAIN);
    REQUIRE(r == sizeof(shared) && kos_user_media_call(KOS_SC_FILE_CLOSE, (uint32_t)h, 0, 0) == 0, 24);

    kos_gfx_event_t event;
    for (;;) {
        r = kos_user_gfx_event((uint32_t)g, &event);
        REQUIRE(r >= 0, 25);
        if (r == 1 && event.type == KOS_GFX_EVENT_KEY_DOWN && event.key == 'm') break;
        yield();
    }
    kos_audio_status_t status;
    REQUIRE(kos_user_audio_status((uint32_t)a, &status) == 0 && status.played_lo > 0, 26);
    SAY("ring3-media: keyboard event and PCM ok\n");
    return 0; // intentionally leave the window and stream open
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    return argv[1][0] == 'p' ? peer() : owner(argv[1][0] == 'f');
}
