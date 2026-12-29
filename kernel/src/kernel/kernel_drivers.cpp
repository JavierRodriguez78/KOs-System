#include <hwinfo/pci_store.hpp>
#include <kernel/drivers.hpp>
#include <drivers/driver.hpp>
#include <drivers/keyboard/keyboard.hpp>
#include <drivers/keyboard/keyboard_driver.hpp>
#include <drivers/mouse/mouse_driver.hpp>
#include <drivers/net/rtl8139/rtl8139.hpp>
#include <drivers/net/e1000/e1000.hpp>
#include <drivers/net/rtl8169/rtl8169.hpp>
#include <drivers/net/rtl8822be/rtl8822be.hpp>
#include <drivers/audio/hda/hda_driver.hpp>
#include <drivers/gpu/virtio_gpu.hpp>
#include <drivers/ps2/ps2.hpp>
#include <drivers/usb/usb_core.hpp>
#include <arch/x86/hardware/pci/peripheral_component_intercontroller.hpp>
#include <arch/x86/hardware/interrupts/interrupt_manager.hpp>
#include <arch/x86/hardware/port/port8bit.hpp>
#include <console/logger.hpp>
#include <ui/input.hpp>
#include <process/scheduler.hpp>
#include <kernel/globals.hpp>
#include <kernel/input_debug.hpp>
#include <lib/serial.hpp>

using namespace kos;
using namespace kos::process;
using namespace kos::arch::x86::hardware::port;
using namespace kos::drivers::keyboard;
using namespace kos::drivers::net;
using namespace kos::drivers::mouse;
using namespace kos::arch::x86::hardware::interrupts;
using namespace kos::arch::x86::hardware::pci;

namespace kos { 
    namespace kernel {

        void InitDrivers(InterruptManager* interrupts)
        {
            Logger::Log("Initializing Hardware, Stage 1");
            static DriverManager drvManager; // Driver manager instance

            // Initialize shell pointer for keyboard handler fallback
            g_shell = &g_shell_instance;

            // Initialize PS/2 controller once before creating keyboard/mouse drivers
            Logger::Log("Initializing PS/2 controller");
            kos::drivers::ps2::PS2Controller::Instance().Init();

            // Initialize USB subsystem for USB keyboard/mouse support
            Logger::Log("Probing USB controllers");
            kos::drivers::usb::UsbCore::Init();

            Logger::Log("Loading device drivers");
            auto registerDriver = [&](const char* name, kos::drivers::Driver* driver) {
                const bool ok = drvManager.AddDriver(driver);
                Logger::LogStatus(name, ok);
            };

            static ShellKeyboardHandler skbhandler;
            static KeyboardDriver keyboard(interrupts, &skbhandler);
            // Expose keyboard driver globally for optional polling fallback
            g_keyboard_driver_ptr = &keyboard;
            registerDriver("Keyboard driver registered", &keyboard);

            // In graphics mode, route mouse events to UI input
            static MouseDriver mouse(interrupts, g_mouse_ui_handler_ptr);
            
            // Expose pointer for fallback polling path invoked by WindowManager
            g_mouse_driver_ptr = &mouse;
            registerDriver("Mouse driver registered", &mouse);

            // Add scaffold NIC drivers; they will self-probe for matching PCI devices
            static rtl8139::Rtl8139Driver nic_rtl8139;
            static e1000::E1000Driver   nic_e1000;
            static rtl8169::Rtl8169Driver nic_rtl8169;
            static rtl8822be::Rtl8822beDriver nic_rtl8822be;
            registerDriver("RTL8139 driver registered", &nic_rtl8139);
            registerDriver("E1000 driver registered", &nic_e1000);
            registerDriver("RTL8169 driver registered", &nic_rtl8169);
            registerDriver("RTL8822BE driver registered", &nic_rtl8822be);
            // Intel HD Audio: finds and resets the controller, if there is one
            static kos::drivers::audio::hda::HdaDriver audio_hda(interrupts);
            registerDriver("HD Audio driver registered", &audio_hda);
            // virtio-gpu: transport and control queue (#45), if QEMU has one
            static kos::drivers::gpu::virtio_gpu::VirtioGpuDriver gpu_virtio;
            registerDriver("virtio-gpu driver registered", &gpu_virtio);
            PeripheralComponentIntercontroller PCIController;
            PCIController.SelectDrivers(&drvManager);
            Logger::Log("Initializing Hardware, Stage 2");
            drvManager.ActivateAll();
            // GPU, network and audio functions with their drivers (#331).
            kos::hwinfo::LogPciInventory();
            Logger::LogStatus("Hardware initialized Stage 2", true);
            Logger::Log("Initializing Hardware, Stage 3");
            interrupts->Activate();
            Logger::LogStatus("Hardware initialized Stage 3", true);
    
            // Explicitly enable timer interrupt (IRQ0) and keyboard interrupt (IRQ1)
            interrupts->EnableIRQ(0);
            Logger::LogStatus("Timer IRQ0 enabled", true);
            interrupts->EnableIRQ(1);
            Logger::LogStatus("Keyboard IRQ1 enabled", true);
            // Ensure PIC cascade (IRQ2) is unmasked so slave IRQs (8-15) propagate
            interrupts->EnableIRQ(2);
            Logger::LogStatus("PIC cascade IRQ2 enabled", true);
            // Enable mouse IRQ (PS/2 auxiliary device)
            interrupts->EnableIRQ(12);
            Logger::LogStatus("Mouse IRQ12 enabled", true);
    
            // Enable preemptive scheduling now that interrupts are active
            g_scheduler->EnablePreemption();
            Logger::LogStatus("Preemptive scheduling enabled", true);

            // Avoid intrusive PS/2 reprogramming after interrupts are live.
            // VirtualBox can stall here, which prevents the kernel from reaching
            // graphics initialization and hides the VMSVGA diagnostics we need.
            g_kbd_poll_enabled = false;
            Logger::LogStatus("Keyboard verification skipped", true);
        }
    }
 }
