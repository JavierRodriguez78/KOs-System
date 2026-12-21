#pragma once
#ifndef  __KOS__DRIVERS__MOUSE_H
#define  __KOS__DRIVERS__MOUSE_H

#include <common/types.hpp>
#include <arch/x86/hardware/interrupts/interrupt_handler.hpp>
#include <arch/x86/hardware/port/port.hpp>
#include <arch/x86/hardware/port/port8bit.hpp>
#include <drivers/driver.hpp>
#include <drivers/mouse/mouse_event_handler.hpp>

using namespace kos::common;
using namespace kos::arch::x86::hardware::interrupts;
using namespace kos::arch::x86::hardware::port;
using namespace kos::drivers::mouse;

namespace kos{
    namespace drivers{
        namespace mouse{
        
            class MouseDriver:public InterruptHandler, public Driver
            {
                // I/O ports for mouse communication
                Port8Bit dataport;
                // Command port to send commands to the mouse
                Port8Bit commandport;
                // Buffer to store incoming mouse data
                uint8_t buffer[4];
                // Current offset in the buffer
                uint8_t offset;
                // Buttons currently pressed
                uint8_t buttons;
                // Mouse event handler
                MouseEventHandler* handler;
                // Polling buffer for fallback mode
                uint8_t pbuf[4];
                // 3, or 4 when the mouse has a wheel (IntelliMouse)
                uint8_t packetSize = 3;
                uint8_t poff = 0;
                // Debug: dump raw bytes for a short duration
                bool dumpEnabled = false;
                uint32_t dumpCount = 0; // number of bytes dumped
                // VMware/QEMU absolute pointer (vmmouse) state
                bool vmAbsolute = false;
                uint8_t vmButtons = 0;

                // Feed one PS/2 byte coming from IRQ (source=1) or poll (source=2).
                void ProcessByte(uint8_t b, uint8_t* buf, uint8_t& off, uint8_t source);
                // Decode a complete 3-byte PS/2 packet (relative mode).
                void DispatchPacket(const uint8_t* pkt);
                // Emit button down/up events for changes against `buttons`.
                void DispatchButtons(uint8_t newMask);
                // Switch a PS/2 mouse to the IntelliMouse protocol (a wheel). True if it has one.
                bool EnableWheel();
                // Probe and enable the vmmouse absolute protocol. Returns true on success.
                bool EnableVmMouse();
                // Drain queued vmmouse packets and dispatch absolute positions.
                void DrainVmMouse();

                public:
                    /*
                    @ brief Constructor for MouseDriver.
                    @ param manager Pointer to the InterruptManager.
                    @ param handler Pointer to the MouseEventHandler to handle mouse events.    
                    */
                    MouseDriver(InterruptManager* manager, MouseEventHandler* handler);
                    
                    /*
                    @ brief Destructor for MouseDriver.
                    */
                    ~MouseDriver();
                    
                    /*
                    @ brief Handle mouse interrupts.
                    @ param esp Stack pointer.
                    @ return Updated stack pointer.
                    */
                    virtual uint32_t HandleInterrupt(uint32_t esp);
                    
                    /*
                    @ brief Activate the mouse driver.
                    */  
                    virtual void Activate();

            // Fallback polling when IRQ12 doesn't fire. Non-blocking; processes at most one packet.
            void PollOnce();

                    // Enable/disable debug raw byte dumping (printed via Logger)
                    void EnableDebugDump(bool on) { dumpEnabled = on; dumpCount = 0; }

                    // True when the pointer is driven by the absolute vmmouse protocol
                    // (host and guest cursor stay in sync under QEMU/VMware).
                    bool IsAbsolute() const { return vmAbsolute; }

                    // True when the PS/2 mouse reports a wheel
                    bool HasWheel() const { return packetSize == 4; }
            };
        }
    }
}
#endif