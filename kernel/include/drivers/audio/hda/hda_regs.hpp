#ifndef KOS_DRIVERS_AUDIO_HDA_REGS_HPP
#define KOS_DRIVERS_AUDIO_HDA_REGS_HPP

// Intel High Definition Audio controller registers (HDA specification
// rev. 1.0a, section 3.3). Offsets are from the start of BAR0.

#include <common/types.hpp>

namespace kos { namespace drivers { namespace audio { namespace hda {

using kos::common::uint8_t;
using kos::common::uint16_t;
using kos::common::uint32_t;

// PCI identification: class "multimedia", subclass "HD Audio". Any vendor
// that follows the specification works the same way.
constexpr uint8_t  kPciClassMultimedia = 0x04;
constexpr uint8_t  kPciSubclassHda     = 0x03;

// Size of the register block behind BAR0
constexpr uint32_t kMmioSize = 0x4000;

// Global registers
constexpr uint32_t GCAP     = 0x00;  // 16: global capabilities
constexpr uint32_t VMIN     = 0x02;  // 8:  minor version
constexpr uint32_t VMAJ     = 0x03;  // 8:  major version (1)
constexpr uint32_t OUTPAY   = 0x04;  // 16: output payload capability (16-bit words)
constexpr uint32_t INPAY    = 0x06;  // 16: input payload capability
constexpr uint32_t GCTL     = 0x08;  // 32: global control
constexpr uint32_t WAKEEN   = 0x0C;  // 16: wake enable
constexpr uint32_t STATESTS = 0x0E;  // 16: codecs that asked for a state change (present)
constexpr uint32_t GSTS     = 0x10;  // 16: global status
constexpr uint32_t INTCTL   = 0x20;  // 32: interrupt control
constexpr uint32_t INTSTS   = 0x24;  // 32: interrupt status
constexpr uint32_t CORBCTL  = 0x4C;  // 8:  command ring control
constexpr uint32_t RIRBCTL  = 0x5C;  // 8:  response ring control

// Command ring (CORB): commands to the codecs, 4 bytes each
constexpr uint32_t CORBLBASE = 0x40;  // 32: ring address, low (128-byte aligned)
constexpr uint32_t CORBUBASE = 0x44;  // 32: ring address, high
constexpr uint32_t CORBWP    = 0x48;  // 16: last entry written by software
constexpr uint32_t CORBRP    = 0x4A;  // 16: last entry read by the controller
constexpr uint32_t CORBSTS   = 0x4D;  // 8
constexpr uint32_t CORBSIZE  = 0x4E;  // 8
// Response ring (RIRB): answers from the codecs, 8 bytes each
constexpr uint32_t RIRBLBASE = 0x50;
constexpr uint32_t RIRBUBASE = 0x54;
constexpr uint32_t RIRBWP    = 0x58;  // 16: last entry written by the controller
constexpr uint32_t RINTCNT   = 0x5A;  // 16: responses before RINTFL is raised
constexpr uint32_t RIRBSTS   = 0x5D;  // 8
constexpr uint32_t RIRBSIZE  = 0x5E;  // 8
// Immediate command interface: one command at a time, no DMA
constexpr uint32_t ICOI = 0x60;       // 32: command out
constexpr uint32_t ICII = 0x64;       // 32: response in
constexpr uint32_t ICIS = 0x68;       // 16: status

constexpr uint16_t CORBRP_RST   = 0x8000;
constexpr uint16_t RIRBWP_RST   = 0x8000;
constexpr uint8_t  RIRBSTS_RINTFL = 0x01;  // write 1 to clear
constexpr uint8_t  RIRBSTS_RIRBOIS = 0x04; // overrun, write 1 to clear
constexpr uint8_t  CORBSTS_CMEI = 0x01;
// CORBSIZE/RIRBSIZE: bits 1:0 select the size, bits 7:4 say which are supported
constexpr uint8_t  RINGSIZE_SEL_2   = 0x0;
constexpr uint8_t  RINGSIZE_SEL_16  = 0x1;
constexpr uint8_t  RINGSIZE_SEL_256 = 0x2;
constexpr uint8_t  RINGSIZE_CAP_2   = 0x10;
constexpr uint8_t  RINGSIZE_CAP_16  = 0x20;
constexpr uint8_t  RINGSIZE_CAP_256 = 0x40;
constexpr uint16_t ICIS_ICB = 0x0001;  // command busy
constexpr uint16_t ICIS_IRV = 0x0002;  // response valid, write 1 to clear
// RIRB entry, second word
constexpr uint32_t RESPEX_CODEC_MASK = 0x0F;
constexpr uint32_t RESPEX_UNSOL      = 0x10;

// GCAP fields
constexpr uint16_t GCAP_64OK = 0x0001;            // 64-bit addresses
inline uint32_t GcapOss(uint16_t g)  { return (g >> 12) & 0xF; }   // output streams
inline uint32_t GcapIss(uint16_t g)  { return (g >> 8) & 0xF; }    // input streams
inline uint32_t GcapBss(uint16_t g)  { return (g >> 3) & 0x1F; }   // bidirectional streams
inline uint32_t GcapNsdo(uint16_t g) { return (g >> 1) & 0x3; }    // serial data out signals

// GCTL bits
constexpr uint32_t GCTL_CRST   = 0x00000001;  // 0 = controller held in reset
constexpr uint32_t GCTL_FCNTRL = 0x00000002;
constexpr uint32_t GCTL_UNSOL  = 0x00000100;

// CORBCTL / RIRBCTL: the DMA engine run bit
constexpr uint8_t  CORBCTL_RUN   = 0x02;
constexpr uint8_t  RIRBCTL_DMAEN = 0x02;
// Raise RIRBSTS.RINTFL every RINTCNT responses. Without it some controllers
// (QEMU) stop after RINTCNT responses, since the flag they wait to see
// cleared is never set. INTCTL decides whether it becomes an interrupt.
constexpr uint8_t  RIRBCTL_RINTCTL = 0x01;

// Stream descriptors: input streams first, then output, then bidirectional,
// each 0x20 bytes from 0x80. SDnCTL is 24 bits; its low byte holds RUN.
constexpr uint32_t SD_BASE   = 0x80;
constexpr uint32_t SD_STRIDE = 0x20;
constexpr uint32_t SD_CTL    = 0x00;  // 8 (low byte of the 24-bit control)
constexpr uint32_t SD_STS    = 0x03;  // 8: status, write 1 to clear
constexpr uint8_t  SDCTL_SRST = 0x01; // stream reset
constexpr uint8_t  SDCTL_RUN  = 0x02; // DMA run
constexpr uint8_t  SDSTS_ALL  = 0x1C; // BCIS, FIFOE, DESE
inline uint32_t SdOffset(uint32_t index) { return SD_BASE + index * SD_STRIDE; }

// Most stream descriptors the register block can hold (15 of each kind)
constexpr uint32_t kMaxStreams = 30;

}}}} // namespace

#endif
