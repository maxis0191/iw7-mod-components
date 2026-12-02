#pragma once

#include <cstddef>
#include <cstdint>

namespace vm_prop_ic
{
    enum class entry_state : std::uint8_t
    {
        empty = 0,
        found = 1,
        missing = 2,
    };

    // L1-resident direct-mapped inline cache for IW7 static GSC class property lookups (FUN_140c087c0).
    // Maps (class_map_obj_id, classnum, canonical_field_key) -> (state, field_descriptor_dword).
    template <std::size_t Slots = 1024>
    class cache
    {
        static_assert(Slots >= 64 && (Slots & (Slots - 1)) == 0, "Slots must be power of two >= 64");

        struct entry
        {
            std::uint64_t tag = 0;
            std::uint32_t descriptor = 0;
            std::uint8_t state = 0;
        };

        entry entries_[Slots]{};

    public:
        static constexpr std::uint64_t make_tag(
            const std::uint16_t class_map_obj_id,
            const std::uint16_t classnum,
            const std::uint32_t field_key) noexcept
        {
            return (static_cast<std::uint64_t>(class_map_obj_id) << 40) |
                (static_cast<std::uint64_t>(classnum) << 24) |
                static_cast<std::uint64_t>(field_key & 0xFFFFFFu);
        }

        static constexpr std::size_t index_for(std::uint64_t tag) noexcept
        {
            tag ^= tag >> 30;
            tag *= 0xBF58476D1CE4E5B9ull;
            tag ^= tag >> 27;
            return static_cast<std::size_t>(tag) & (Slots - 1);
        }

        void clear() noexcept
        {
            for (auto& e : entries_)
            {
                e.state = static_cast<std::uint8_t>(entry_state::empty);
            }
        }

        bool lookup(const std::uint64_t tag, std::uint8_t& out_state, std::uint32_t& out_desc) const noexcept
        {
            const auto& e = entries_[index_for(tag)];
            if (e.state == static_cast<std::uint8_t>(entry_state::empty) || e.tag != tag)
            {
                return false;
            }
            out_state = e.state;
            out_desc = e.descriptor;
            return true;
        }

        void store(const std::uint64_t tag, const std::uint8_t state, const std::uint32_t desc) noexcept
        {
            auto& e = entries_[index_for(tag)];
            e.tag = tag;
            e.descriptor = desc;
            e.state = state;
        }
    };
}
