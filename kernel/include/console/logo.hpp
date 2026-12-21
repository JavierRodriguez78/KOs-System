#ifndef KOS_CONSOLE_LOGO_HPP
#define KOS_CONSOLE_LOGO_HPP

#include <common/types.hpp>

using namespace kos::common;

namespace kos { 
    namespace console {

        // The KOs logo as coloured blocks in the terminal (`logo`): 48 columns
        // wide, quarter blocks in a graphical terminal, half blocks in VGA text
        void PrintLogoBlockArt();
        // A smaller one, 30 columns wide, shown when a shell opens
        void PrintLogoCompact();
        // The logo as 0xAARRGGBB pixels, kLogoImageW wide (height in `height`):
        // the letters with a margin, each pixel the average of its part of the
        // picture. Built on the first call (a few tenths of a second under
        // QEMU), from a thread; later calls return the same pixels.
        constexpr uint32_t kLogoImageW = 384, kLogoImageH = 320;
        const uint32_t* LogoImage(uint32_t& width, uint32_t& height);
        // The colour around the letters
        uint32_t LogoBackground();
        // LogoImage straight to the framebuffer, centred: for when there is
        // no desktop to draw over it (on the desktop see ui/logo_window.hpp)
        void PrintLogoFramebuffer32();

    }
}

#endif // KOS_CONSOLE_LOGO_HPP
