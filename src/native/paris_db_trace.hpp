#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <std_include.hpp>

#include "console/console.hpp"

// Zone load trace (diagnostic, off by default). With IW7_DB_TRACE=1 in the environment of the game process, every call of the engine's
// DB_TryLoadXFileInternal (hook 0x1403BBC40, fastfiles.cpp db_try_load_x_file_internal_stub) prints ONE line before the engine runs:
//
//   [DBTRACE] try_load zone=<name> flags=0x<hex> base_map=<0|1> was_paused=<0|1> failure_mode=<n> resident_slot=<n|-1> slot_e58=<0|1|-> slot_eb8=<0|1|-> g_1453e7340=<n> zones_resident=<n>
//
// Purpose: the official-client join crash at iw7_ship+0xA0F77 (relink path FUN_140A7C8A0 -> FUN_1403BB480 reads zone->blocks[2].data, null, when
// DAT_1453E7340 == 0). The relink path is taken when a queued zone's name is already in the zone slot table and its bit in DAT_145677E58 is clear
// (FUN_140A7ADF0 at 140A7AEC8..140A7B12F). This line names the zone and says whether it is still resident when the engine is asked to load it.
//
// Offsets (engine atlas, ops/engine/engine.py decomp, 5 Dec 2026):
//   0x143A124F8  zone slot table, 0x175 slots of 0x478 bytes; FUN_1403BC3A0 compares I_stricmp(name, table + i*0x478) for i = 1..0x174 and returns i
//                (0xFFFF when absent); DB_Zones_GetZoneNameFromIndex (0x1403BC410) returns table + i*0x478; DB_Zones_IsValidZoneIndex tests byte 0 != 0.
//                So the name is the first field of the slot, a NUL terminated string, and an empty first byte is a free slot.
//   0x145677E58  qword bitset (bit = 0x8000000000000000 >> (slot & 63) in qword slot >> 6) tested by FUN_140A7ADF0 for the relink decision.
//   0x145677EB8  second bitset of the same function (cleared next to e58 on the fresh path, read on the relink path).
//   0x1453E7340  byte flag read by FUN_140A7ADF0 (`DAT_1453e7340 != 0`) and by FUN_1403BB480.
// Reads are plain loads of image data (always mapped, the image base is fixed at 0x140000000); the line is a snapshot, a slot may change while it is read.
namespace paris_db_trace
{
	constexpr std::uintptr_t zone_table = 0x143A124F8ull;
	constexpr std::size_t zone_stride = 0x478;
	constexpr int zone_slot_count = 0x175;
	constexpr std::size_t zone_name_max = 0x40;
	constexpr std::uintptr_t bits_e58 = 0x145677E58ull;
	constexpr std::uintptr_t bits_eb8 = 0x145677EB8ull;
	constexpr std::uintptr_t flag_1453e7340 = 0x1453E7340ull;

	// Case-insensitive like the engine's I_stricmp; at most zone_name_max bytes are compared.
	inline bool same_name(const char* slot_name, const char* name)
	{
		for (std::size_t i = 0; i < zone_name_max; ++i)
		{
			auto a = static_cast<unsigned char>(slot_name[i]);
			auto b = static_cast<unsigned char>(name[i]);
			if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a + ('a' - 'A'));
			if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b + ('a' - 'A'));
			if (a != b) return false;
			if (a == 0) return true;
		}
		return true;
	}

	inline bool enabled()
	{
		static const bool on = []
		{
			char value[8]{};
			return GetEnvironmentVariableA("IW7_DB_TRACE", value, sizeof(value)) != 0 && value[0] == '1';
		}();
		return on;
	}

	// The bit the engine tests for a slot: 1 when set.
	inline int slot_bit(std::uintptr_t base, int slot)
	{
		const auto qword = *reinterpret_cast<const volatile std::uint64_t*>(base + static_cast<std::uintptr_t>(slot >> 6) * 8);
		return (qword & (0x8000000000000000ull >> (slot & 63))) != 0 ? 1 : 0;
	}

	inline void trace_try_load(const char* zone_name, const unsigned int zone_flags, const bool is_base_map,
		const bool was_paused, const int failure_mode)
	{
		if (!enabled())
		{
			return;
		}

		const char* name = zone_name ? zone_name : "(null)";
		int resident = -1;
		int resident_count = 0;
		for (int slot = 1; slot < zone_slot_count; ++slot)
		{
			const auto* slot_name = reinterpret_cast<const char*>(zone_table + static_cast<std::uintptr_t>(slot) * zone_stride);
			if (slot_name[0] == '\0')
			{
				continue;
			}

			++resident_count;
			if (resident < 0 && zone_name && same_name(slot_name, name))
			{
				resident = slot;
			}
		}

		char e58[4] = "-";
		char eb8[4] = "-";
		if (resident >= 0)
		{
			e58[0] = static_cast<char>('0' + slot_bit(bits_e58, resident));
			e58[1] = '\0';
			eb8[0] = static_cast<char>('0' + slot_bit(bits_eb8, resident));
			eb8[1] = '\0';
		}

		const auto flag = *reinterpret_cast<const volatile std::uint8_t*>(flag_1453e7340);
		console::info("[DBTRACE] try_load zone=%s flags=0x%X base_map=%d was_paused=%d failure_mode=%d resident_slot=%d slot_e58=%s slot_eb8=%s g_1453e7340=%u zones_resident=%d\n",
			name, zone_flags, is_base_map ? 1 : 0, was_paused ? 1 : 0, failure_mode, resident, e58, eb8, static_cast<unsigned>(flag), resident_count);
	}
}
