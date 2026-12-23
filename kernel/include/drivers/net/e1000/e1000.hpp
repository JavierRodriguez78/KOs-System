#pragma once

#include <drivers/driver.hpp>
#include <drivers/net/e1000/e1000_consts.hpp>
#include <arch/x86/hardware/cpu/smp.hpp>
#include <common/types.hpp>

using namespace kos::common;

namespace kos { 
    namespace drivers { 
        namespace net {
            namespace e1000 {

                /*
                *@brief E1000 network driver class.
                *This class implements the E1000 network driver for Intel 8254x/8255x
                *Ethernet controllers.
                */
                class E1000Driver : public Driver {
                    public:

                        /**
                         * @brief Construct a new E1000Driver object
                         */
                        E1000Driver();
                        
                        /*
                        * @brief Activate the E1000 network driver.
                        * This method initializes the driver and prepares it for operation.
                        */
                        virtual void Activate() override;
                        
                        /*
                        * @brief Reset the E1000 network driver.
                        * @return int   0 on success, negative error code on failure.
                        * This method resets the driver and prepares it for a new operation.
                        */
                        virtual int Reset() override { return 0; }

                        /*
                        * @brief Deactivate the E1000 network driver.
                        * This method deactivates the driver and releases any resources it holds.
                        */
                        virtual void Deactivate() override {}
                        
                        /*
                        * @brief Send a packet using TX ring
                        */
                        bool tx_send(const uint8_t* data, uint32_t len);
                        struct TxStats {
                            uint32_t queued, reclaimed, full, invalid, errors, pending;
                        };
                        // Kernel-only. Counters wrap naturally at 32 bits.
                        TxStats tx_stats();
                        void tx_poll();
                        void service();
                        struct Health {
                            uint32_t generation, link_down, link_up, tx_unavailable;
                            uint32_t watchdog, resets, reset_failures, tx_canceled;
                            bool online;
                        };
                        Health health();
                        // Cached software counters only. No descriptor reclaim,
                        // MMIO or read-to-clear register access; health/TX are
                        // copied under the same lock, RX fields are independent.
                        struct RxStats;
                        void software_counters(Health& h, TxStats& tx, RxStats& rx);

                        bool set_mac_address(const uint8_t mac[6]);
                        
                        /*
                        * @brief Poll for received packets
                        */
                        void rx_poll();
                        struct RxStats {
                            uint32_t delivered, bad_length, descriptor_error, fragmented;
                            uint32_t processed, ring_pressure, missed;
                        };
                        // Kernel-only, monotonic modulo 32 bits; fields are sampled independently.
                        RxStats rx_stats() const;

                        /*
                        * @brief Emit one-shot RX-path hardware register snapshot to logger
                        */
                        void snapshot_rx_registers();

                    private:
                        /*
                        * @brief Probe the PCI bus for the E1000 device.
                        * @return true if the device is found, false otherwise.
                        * This method scans the PCI bus to locate the E1000 network device.
                        */
                        bool probe_once();
                        
                        /*
                        * @brief Initialize the E1000 hardware
                        * @return true if initialization succeeded, false otherwise
                        */
                        bool init_hardware();

                        /*
                        * @brief Enable PCI memory and bus-mastering for DMA
                        */
                        bool enable_pci_bus_mastering(bool enable = true);
                        
                        /*
                        * @brief Read MAC address from device
                        */
                        void read_mac_address(uint8_t mac[6]);
                        
                        /*
                        * @brief Log the E1000 device information.
                        * This method logs relevant information about the detected E1000 device.
                        */  
                        void log_device();
                        
                        /*
                        * @brief Read 32-bit value from MMIO register
                        */
                        uint32_t mmio_read32(uint32_t reg);
                        
                        /*
                        * @brief Write 32-bit value to MMIO register
                        */
                        void mmio_write32(uint32_t reg, uint32_t val);
                        
                        /*
                         * @brief Initialize TX descriptor ring
                         */
                        bool init_tx_ring();
                        void free_unstarted_tx_ring();
                        bool tx_enqueue_locked(const uint8_t* data, uint32_t len);
                        void tx_reclaim_locked();
                        void tx_publish_locked();
#ifdef KOS_E1000_TX_TEST
                        bool probe_tx_ring(const uint8_t mac[6]);
#endif

                        
                        /*
                         * @brief Initialize RX descriptor ring
                         */
                        bool init_rx_ring();
                        void program_tx_ring();
                        void program_rx_ring();
                        void start_engines();
                        void set_online_locked(bool online);
                        bool recover_locked();
                        void write_mac_locked(const uint8_t mac[6]);
                        void free_unstarted_rx_ring();
#ifdef KOS_E1000_RX_TEST
                        bool probe_rx_frame(const uint8_t* frame, uint16_t len);
                        uint32_t rx_probe_frames_{0};
                        bool rx_probe_pressure_{false};
#endif

                        /*
                        * @brief E1000 vendor ID.
                        */
                        uint16_t vendor_{0};
                        
                        /*
                        * @brief E1000 device ID.
                        * @var device_id
                        */
                        uint16_t device_{0};
                        uint16_t bus_{0};
                        uint16_t dev_{0};
                        uint16_t fn_{0};
                        
                        /*
                        * @brief E1000 device I/O base address.
                        * @var io_base
                        */
                        uint32_t io_base_{0};
                        bool bar0_is_mmio_{true};
                        
                        /*
                        * @brief E1000 MMIO base address (virtual)
                        * @var mmio_base
                        */
                        volatile uint8_t* mmio_base_{nullptr};
                        
                        /*
                        * @brief E1000 device IRQ line.
                        * @var irq
                        */
                        uint8_t irq_{0};
                        
                        /*
                        * @brief E1000 device found status.
                        * @var found
                        */  
                        bool found_{false};
                        
                        // TX descriptor ring structures
                        struct TxDesc {
                            uint64_t addr;
                            uint16_t length;
                            uint8_t cso;
                            uint8_t cmd;
                            uint8_t status;
                            uint8_t css;
                            uint16_t special;
                        } __attribute__((packed));
                        
                        // RX descriptor ring structures
                        struct RxDesc {
                            uint64_t addr;
                            uint16_t length;
                            uint16_t checksum;
                            uint8_t status;
                            uint8_t errors;
                            uint16_t special;
                        } __attribute__((packed));
                        
                        TxDesc* tx_descs_{nullptr};
                        uint8_t* tx_buffers_[TX_DESC_COUNT]{};
                        kos::arch::x86::smp::SpinLock tx_lock_{};
                        TxStats tx_stats_{};
                        uint32_t tx_head_{0}; // oldest descriptor not reclaimed
                        uint32_t tx_tail_{0}; // first descriptor not queued
                        uint32_t tx_dma_{0}, rx_dma_{0};
                        uint32_t last_progress_{0}, phase_tick_{0};
                        enum class Phase : uint8_t { Running, Quiescing, Resetting, Failed };
                        Phase phase_{Phase::Running};
                        Health health_{};
                        uint8_t active_mac_[6]{};
                        bool io_running_{false}; // release/acquire for the RX poll path
#ifdef KOS_E1000_RECOVERY_TEST
                        bool probe_stalled_{false};
#endif

                        
                        RxDesc* rx_descs_{nullptr};
                        uint8_t* rx_buffers_[RX_DESC_COUNT]{};
                        uint32_t rx_head_{0}; // next descriptor to consume
                        bool rx_polling_{false};
                        bool rx_discard_chain_{false};
                        RxStats rx_stats_{};
                    };
                }
            }
        }
    }
