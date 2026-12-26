#include <lib/user_media.hpp>
#include <memory/uaccess.hpp>
#include <ui/app_gfx.hpp>
#include <audio/audio_kernel.hpp>
#include <graphics/framebuffer.hpp>

namespace kos::lib {
namespace {
namespace u = memory::uaccess;
namespace gfx = ui::appgfx;
namespace pcm = audio::api;

int32_t GfxResult(int32_t r) {
    switch (r) {
        case KOS_GFX_E_INVALID: return KOS_SC_E_ARGUMENT;
        case KOS_GFX_E_UNAVAILABLE: return KOS_SC_E_UNAVAILABLE;
        case KOS_GFX_E_NO_MEMORY: return KOS_SC_E_MEMORY;
        case KOS_GFX_E_LIMIT: return KOS_SC_E_CAPACITY;
        case KOS_GFX_E_HANDLE: return KOS_SC_E_HANDLE;
        case KOS_GFX_E_UNSUPPORTED: return KOS_SC_E_UNSUPPORTED;
        default: return r;
    }
}
int32_t AudioResult(int32_t r) {
    switch (r) {
        case KOS_AUDIO_E_INVALID: return KOS_SC_E_ARGUMENT;
        case KOS_AUDIO_E_UNAVAILABLE: return KOS_SC_E_UNAVAILABLE;
        case KOS_AUDIO_E_NO_MEMORY: return KOS_SC_E_MEMORY;
        case KOS_AUDIO_E_LIMIT: return KOS_SC_E_CAPACITY;
        case KOS_AUDIO_E_HANDLE: return KOS_SC_E_HANDLE;
        case KOS_AUDIO_E_UNSUPPORTED: return KOS_SC_E_UNSUPPORTED;
        case KOS_AUDIO_E_DEVICE: return KOS_SC_E_IO;
        case KOS_AUDIO_E_TIMEOUT: return KOS_SC_E_TIMEOUT;
        case KOS_AUDIO_E_STOPPED: return KOS_SC_E_CANCELLED;
        default: return r;
    }
}
template<class T> bool Read(T& dst, uint32_t address) {
    return u::CopyFromUser(&dst, sizeof(dst), address, sizeof(dst)) == u::Result::Ok;
}
template<class T> int32_t Write(uint32_t address, const T& src, int32_t result) {
    return u::CopyToUser(address, &src, sizeof(src), sizeof(src)) == u::Result::Ok
        ? result : KOS_SC_E_ADDRESS;
}
}

int32_t DispatchUserMedia(uint32_t op, uint32_t a, uint32_t b, uint32_t c) {
    switch (op) {
        case KOS_SC_MEDIA_FEATURES:
            if (a || b || c) return KOS_SC_E_ARGUMENT;
            return (gfx::Available() ? KOS_USER_MEDIA_GFX : 0u) |
                   (pcm::PlaybackAvailable() ? KOS_USER_MEDIA_AUDIO : 0u);
        case KOS_SC_DISPLAY_INFO: {
            kos_user_display_info_t info{};
            if (b != sizeof(info) || c) return KOS_SC_E_ARGUMENT;
            info.size = sizeof(info);
            if (kos::gfx::IsAvailable()) {
                const auto& fb = kos::gfx::GetInfo();
                info.available = 1; info.width = fb.width; info.height = fb.height; info.bpp = fb.bpp;
            }
            return Write(a, info, KOS_SC_OK);
        }
        case KOS_SC_GFX_OPEN: {
            kos_gfx_window_desc_t desc;
            if (b != sizeof(desc) || c) return KOS_SC_E_ARGUMENT;
            if (!Read(desc, a)) return KOS_SC_E_ADDRESS;
            // A window of its own size stays small; a maximized one may
            // fill the work area, up to the desktop's limit (kos/gfx.h).
            const bool maximized = desc.flags == KOS_GFX_WINDOW_MAXIMIZED;
            if (desc.struct_size != sizeof(desc) ||
                desc.width > (maximized ? KOS_GFX_MAX_WIDTH : KOS_USER_GFX_WIDTH) ||
                desc.height > (maximized ? KOS_GFX_MAX_HEIGHT : KOS_USER_GFX_HEIGHT)) return KOS_SC_E_ARGUMENT;
            kos_gfx_window_t h = 0;
            const auto r = gfx::OpenQueued(&desc, &h);
            return r < 0 ? GfxResult(r) : static_cast<int32_t>(h);
        }
        case KOS_SC_GFX_PRESENT: {
            kos_gfx_surface_t sf;
            if (!a) return KOS_SC_E_HANDLE;
            if (c != sizeof(sf)) return KOS_SC_E_ARGUMENT;
            if (!Read(sf, b)) return KOS_SC_E_ADDRESS;
            if (sf.struct_size != sizeof(sf) || !sf.width || !sf.height ||
                sf.width > KOS_GFX_MAX_WIDTH || sf.height > KOS_GFX_MAX_HEIGHT ||   // PresentUser: the window's size
                sf.stride != sf.width * 4u || sf.length != sf.stride * sf.height)
                return KOS_SC_E_ARGUMENT;
            return GfxResult(gfx::PresentUser(a, &sf));
        }
        case KOS_SC_GFX_EVENT: {
            kos_gfx_event_t event{};
            if (!a) return KOS_SC_E_HANDLE;
            if (c != sizeof(event)) return KOS_SC_E_ARGUMENT;
            // Do not drain an event into a bad destination.
            if (u::CheckWritable(b, sizeof(event)) != u::Result::Ok) return KOS_SC_E_ADDRESS;
            const auto r = gfx::NextEvent(a, &event, 0);
            return r == 1 ? Write(b, event, 1) : GfxResult(r);
        }
        case KOS_SC_GFX_CLOSE:
            return b || c ? KOS_SC_E_ARGUMENT : GfxResult(gfx::Close(a));
        case KOS_SC_AUDIO_DEVICE_INFO: {
            kos_audio_device_info_t info{};
            if (c != sizeof(info)) return KOS_SC_E_ARGUMENT;
            if (u::CheckWritable(b, sizeof(info)) != u::Result::Ok) return KOS_SC_E_ADDRESS;
            if (!pcm::PlaybackAvailable()) return KOS_SC_E_UNAVAILABLE;
            info.struct_size = sizeof(info);
            const auto r = pcm::DeviceInfo(a, &info);
            return r < 0 ? AudioResult(r) : Write(b, info, r);
        }
        case KOS_SC_AUDIO_OPEN: {
            kos_audio_stream_desc_t desc;
            if (b != sizeof(desc) || c) return KOS_SC_E_ARGUMENT;
            if (!Read(desc, a)) return KOS_SC_E_ADDRESS;
            if (desc.struct_size != sizeof(desc) || desc.buffer_frames > KOS_USER_AUDIO_BUFFER ||
                desc.start_frames > KOS_USER_AUDIO_BUFFER) return KOS_SC_E_ARGUMENT;
            if (desc.device != KOS_AUDIO_DEFAULT_DEVICE || (desc.format.channels != 1 && desc.format.channels != 2) ||
                (desc.format.rate != 44100 && desc.format.rate != 48000) || desc.format.sample_format != KOS_AUDIO_FORMAT_S16LE)
                return KOS_SC_E_UNSUPPORTED;
            if (!pcm::PlaybackAvailable()) return KOS_SC_E_UNAVAILABLE;
            kos_audio_stream_t h = 0;
            const auto r = pcm::Open(&desc, &h);
            return r < 0 ? AudioResult(r) : static_cast<int32_t>(h);
        }
        case KOS_SC_AUDIO_WRITE: {
            if (c > KOS_USER_AUDIO_WRITE || (b & 1u)) return KOS_SC_E_ARGUMENT;
            if (!c) return AudioResult(pcm::Write(a, nullptr, 0, 0));
            kos_audio_stream_info_t info{};
            info.struct_size = sizeof(info);
            const auto checked = pcm::StreamInfo(a, &info);
            if (checked < 0) return AudioResult(checked);
            if (info.format.channels != 1 && info.format.channels != 2) return KOS_SC_E_UNSUPPORTED;
            int16_t samples[KOS_USER_AUDIO_WRITE * 2];
            const size_t copy_bytes = static_cast<size_t>(c) *
                                      static_cast<size_t>(info.format.channels) *
                                      sizeof(int16_t);
            if (u::CopyFromUser(samples, sizeof(samples), b, copy_bytes) != u::Result::Ok)
                return KOS_SC_E_ADDRESS;
            return AudioResult(pcm::Write(a, samples, c, 0));
        }
        case KOS_SC_AUDIO_STATUS: {
            kos_audio_status_t status{};
            if (c != sizeof(status)) return KOS_SC_E_ARGUMENT;
            if (u::CheckWritable(b, sizeof(status)) != u::Result::Ok) return KOS_SC_E_ADDRESS;
            status.struct_size = sizeof(status);
            const auto r = pcm::Status(a, &status);
            return r < 0 ? AudioResult(r) : Write(b, status, r);
        }
        case KOS_SC_AUDIO_DRAIN:
            // Begin or poll a drain; never sleep inside a user syscall.
            return b || c ? KOS_SC_E_ARGUMENT : AudioResult(pcm::Drain(a, 0));
        case KOS_SC_AUDIO_CLOSE:
            return b || c ? KOS_SC_E_ARGUMENT : AudioResult(pcm::CloseDeferred(a));
        default:
            return KOS_SC_E_OPERATION;
    }
}
}
