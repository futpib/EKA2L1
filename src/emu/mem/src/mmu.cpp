/*
 * Copyright (c) 2019 EKA2L1 Team.
 * 
 * This file is part of EKA2L1 project.
 * 
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 * 
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include <common/log.h>
#include <config/config.h>
#include <cpu/arm_interface.h>
#include <mem/control.h>
#include <mem/mmu.h>

#include <mem/model/flexible/mmu.h>
#include <cpu/aot/memory_experiment.h>
#include <stdexcept>
#include <mem/model/multiple/mmu.h>
#include <mem/model/multiple/control.h>

namespace eka2l1::mem {
    // Mapping and external executable-alias changes share this generation.
    // Copy page metadata so retirement never leaves a page-table pointer here.
    class normal_data_mapping_cache {
        struct entry {
            std::uint64_t generation = 0;
            asid space = 0;
            vm_address page = 0;
            page_info info{};
        };
        std::array<entry, 64> entries_{};
    public:
        template<class Resolve>
        page_info lookup(asid space, vm_address page, unsigned bits, Resolve resolve) {
            const auto generation = mapping_generation.load(std::memory_order_acquire);
            auto &e = entries_[((page >> bits) ^ space) & 63];
            if (e.generation != generation || e.space != space || e.page != page) {
                const auto *p = resolve();
                e = {generation, space, page, p ? *p : page_info{}};
                if (e.info.host_addr && external_executable_overlap(e.info.host_addr, std::size_t(1) << bits))
                    e.info = {};
            }
            return e.info;
        }
    };

    mmu_base::mmu_base(control_base *manager, arm::core *cpu, config::state *conf)
        : manager_(manager)
        , cpu_(cpu)
        , conf_(conf) {
        using namespace arm::aot;
        if (memory_experiment::enabled())
            cpu->experimental_dirty = observe_mapping_changes();
        if (memory_experiment::mode) {
            if (manager_->page_size_bits_ != 12) throw std::runtime_error("Memory experiments require 4 KiB guest pages");
            auto view = std::make_shared<memory_experiment::view>();
            cpu->experimental_memory = [this, view](bool enter) -> std::uintptr_t {
                if (!enter) { view->leave(); return 0; }
                memory_experiment::range direct{};
                if (memory_experiment::mode == 2 && manager_->model_type() == mem_model_type::multiple) {
                    auto *control = static_cast<control_multiple *>(manager_);
                    direct = control->direct_arena(current_addr_space());
                }
                return view->enter(mapping_generation.load(std::memory_order_acquire), current_addr_space(), [this] {
                    std::vector<memory_experiment::binding> pages;
                    for (std::uint32_t table=0; table<4096; ++table) {
                        // A missing table returns null even when its first page
                        // would be uncommitted. Resolve through the manager to
                        // preserve the multiple model's global-directory rules.
                        const auto *first=manager_->get_page_info(current_addr_space(),table<<20);
                        if (!first) continue;
                        // Page-table storage is contiguous. Check the far end
                        // before walking it: the old multiple model switches
                        // directories just after 0x60000000, within one table.
                        const bool contiguous=manager_->get_page_info(current_addr_space(),(table<<20)|0xff000)==first+255;
                        for (std::uint32_t page=0;page<256;++page) {
                            const auto guest=(table<<20)|(page<<12);
                            const auto *info=contiguous?first+page:manager_->get_page_info(current_addr_space(),guest);
                            if(guest && info && info->host_addr) pages.push_back({guest,
                                static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(info->host_addr)),
                                static_cast<std::uint32_t>(info->perm)});
                        }
                    }
                    return pages;
                }, direct);
            };
        }
        cpu->code_mapping_generation = &mapping_generation;
        cpu->code_address_space = 0;
        // Set CPU read/write functions
        cpu->read_8bit = [this](const vm_address addr, std::uint8_t *data) { return read_8bit_data(addr, data); };
        cpu->read_16bit = [this](const vm_address addr, std::uint16_t *data) { return read_16bit_data(addr, data); };
        cpu->read_32bit = [this](const vm_address addr, std::uint32_t *data) { return read_32bit_data(addr, data); };
        cpu->read_64bit = [this](const vm_address addr, std::uint64_t *data) { return read_64bit_data(addr, data); };
        cpu->read_code = [this](const vm_address addr, std::uint32_t *data) { return read_code(addr, data); };
        cpu->resolve_code = [this, cache = executable_mapping_cache{}](const vm_address addr, arm::core::code_mapping &view) mutable {
            view = {};
            view.address_space = current_addr_space();
            const auto page = cache.lookup(view.address_space, addr & ~manager_->offset_mask_, manager_->page_size_bits_,
                [&] { return manager_->get_page_info(view.address_space, addr); });
            if (!page.host_addr || !(page.perm & prot_exec)) return false;
            view.readable = !conf_->log_read && (page.perm & prot_read);
            const auto offset = addr & manager_->offset_mask_;
            view.bytes = static_cast<const std::uint8_t *>(page.host_addr) + offset;
            view.size = manager_->page_size() - offset;
            return true;
        };

        cpu->resolve_data = [this, cache = normal_data_mapping_cache{}](const vm_address addr, bool write, arm::core::data_mapping &view) mutable {
            view = {};
            if (conf_->log_read || (write && conf_->log_write)) return false;
            view.address_space = current_addr_space();
            const auto page = cache.lookup(view.address_space, addr & ~manager_->offset_mask_, manager_->page_size_bits_,
                [&] { return manager_->get_page_info(view.address_space, addr); });
            const auto required = write ? prot_read | prot_write : prot_read;
            if (!page.host_addr || !page.data_backing || !page.data_backing->load(std::memory_order_acquire)
                || (page.perm & required) != required
                || (page.perm & prot_exec)) return false;
            const auto offset = addr & manager_->offset_mask_;
            view.bytes = static_cast<std::uint8_t *>(page.host_addr) + offset;
            view.size = manager_->page_size() - offset;
            return true;
        };

        cpu->write_8bit = [this](const vm_address addr, std::uint8_t *data) { return write_8bit_data(addr, data); };
        cpu->write_16bit = [this](const vm_address addr, std::uint16_t *data) { return write_16bit_data(addr, data); };
        cpu->write_32bit = [this](const vm_address addr, std::uint32_t *data) { return write_32bit_data(addr, data); };
        cpu->write_64bit = [this](const vm_address addr, std::uint64_t *data) { return write_64bit_data(addr, data); };

        cpu->exclusive_write_8bit = [this](const vm_address addr, std::uint8_t value, std::uint8_t expected) {
            return write_exclusive<std::uint8_t>(addr, value, expected);
        };

        cpu->exclusive_write_16bit = [this](const vm_address addr, std::uint16_t value, std::uint16_t expected) {
            return write_exclusive<std::uint16_t>(addr, value, expected);
        };

        cpu->exclusive_write_32bit = [this](const vm_address addr, std::uint32_t value, std::uint32_t expected) {
            return write_exclusive<std::uint32_t>(addr, value, expected);
        };

        cpu->exclusive_write_64bit = [this](const vm_address addr, std::uint64_t value, std::uint64_t expected) {
            return write_exclusive<std::uint64_t>(addr, value, expected);
        };
    }

    void mmu_base::map_to_cpu(const vm_address addr, const std::size_t size, void *ptr, const prot perm) {
        //cpu_->map_backing_mem(addr, size, reinterpret_cast<std::uint8_t *>(ptr), perm);
    }

    void mmu_base::unmap_from_cpu(const vm_address addr, const std::size_t size) {
        const std::uint32_t psize = manager_->page_size();
        vm_address addr_temp = addr;

        for (std::size_t i = 0; i < size / psize; i++) {
            cpu_->dirty_tlb_page(addr_temp);
            addr_temp += psize;
        }
    }

    /// ================== MISCS ====================

    bool mmu_base::read_8bit_data(const vm_address addr, std::uint8_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint8_t *ptr = reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_);

        *data = *ptr;

        if (conf_->log_read) {
            LOG_TRACE(MEMORY, "Read 1 byte from address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::read_16bit_data(const vm_address addr, std::uint16_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint16_t *ptr = reinterpret_cast<std::uint16_t *>(reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        *data = *ptr;

        if (conf_->log_read) {
            LOG_TRACE(MEMORY, "Read 2 bytes from address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::read_32bit_data(const vm_address addr, std::uint32_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint32_t *ptr = reinterpret_cast<std::uint32_t *>(reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        *data = *ptr;

        if (conf_->log_read) {
            LOG_TRACE(MEMORY, "Read 4 bytes from address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::read_64bit_data(const vm_address addr, std::uint64_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint64_t *ptr = reinterpret_cast<std::uint64_t *>(reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        *data = *ptr;

        if (conf_->log_read) {
            LOG_TRACE(MEMORY, "Read 8 bytes from address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::write_8bit_data(const vm_address addr, std::uint8_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint8_t *ptr = reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_);

        *ptr = *data;

        if (conf_->log_write) {
            LOG_TRACE(MEMORY, "Write 1 byte to address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::write_16bit_data(const vm_address addr, std::uint16_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint16_t *ptr = reinterpret_cast<std::uint16_t *>(reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        *ptr = *data;

        if (conf_->log_write) {
            LOG_TRACE(MEMORY, "Write 2 bytes to address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::write_32bit_data(const vm_address addr, std::uint32_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint32_t *ptr = reinterpret_cast<std::uint32_t *>(reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        *ptr = *data;

        if (conf_->log_write) {
            LOG_TRACE(MEMORY, "Write 4 bytes to address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::write_64bit_data(const vm_address addr, std::uint64_t *data) {
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        std::uint64_t *ptr = reinterpret_cast<std::uint64_t *>(reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        *ptr = *data;

        if (conf_->log_write) {
            LOG_TRACE(MEMORY, "Write 8 bytes to address 0x{:X}", addr);
        }

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }

    bool mmu_base::read_code(const vm_address addr, std::uint32_t *data) {
        // Mirror the data readers: resolve via page_info and seed the CPU TLB so
        // repeated fetches from the same code page (block translation, runtime
        // re-reads) skip the page-directory walk. The TLB caches the host page
        // pointer, not the instruction word, so reads stay current; SMC still
        // invalidates the entry through make_dirty / imb_range.
        page_info *inf = manager_->get_page_info(current_addr_space(), addr);
        if (!inf || !inf->host_addr) {
            return false;
        }

        *data = *reinterpret_cast<std::uint32_t *>(
            reinterpret_cast<std::uint8_t *>(inf->host_addr) + (addr & manager_->offset_mask_));

        cpu_->set_tlb_page(addr & ~manager_->offset_mask_, reinterpret_cast<std::uint8_t *>(inf->host_addr),
            inf->perm);

        return true;
    }
}
