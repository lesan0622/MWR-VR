#include <std_include.hpp>
#include "gfl_models.hpp"
#include "gfl_model_zone.hpp"
#include "console.hpp"
#include "game/game.hpp"
#include <array>
#include <share.h>
#include <utils/hook.hpp>
#include <utils/string.hpp>

namespace gfl_models
{
	std::optional<std::filesystem::path> find_zone(const std::filesystem::path& mod_directory)
	{
		for (const char* relative : {"zone/mod.ff", "mod.ff"})
		{
			const auto path = mod_directory / relative;
			std::error_code error;
			const auto size = std::filesystem::file_size(path, error);
			if (error) continue;
			std::ifstream input(path, std::ios::binary);
			if (read_source_header(input, size)) return path;
		}
		return {};
	}

	namespace
	{
		std::string zone_name;

		std::string digest(std::ifstream& input)
		{
			input.clear();
			input.seekg(0);
			hash_state state{};
			sha256_init(&state);
			std::array<unsigned char, 65536> block{};
			while (input)
			{
				input.read(reinterpret_cast<char*>(block.data()), block.size());
				sha256_process(&state, block.data(), static_cast<unsigned long>(input.gcount()));
			}
			if (input.bad() || !input.eof()) throw std::runtime_error("Campaign mod: cannot read zone.");
			std::array<unsigned char, 32> hash{};
			sha256_done(&state, hash.data());
			input.clear();
			input.seekg(0);
			return utils::string::dump_hex({reinterpret_cast<const char*>(hash.data()), hash.size()}, "");
		}

		bool valid_cache(const std::filesystem::path& path, const std::filesystem::path& receipt,
			const std::string& source_hash)
		{
			// Full source and output digests, both SHA-256 in hex, with one newline.
			std::string record(129, '\0');
			std::ifstream metadata(receipt, std::ios::binary);
			if (!metadata.read(record.data(), record.size()) || metadata.peek() != std::char_traits<char>::eof() ||
				!record.starts_with(source_hash + "\n")) return false;
			std::ifstream cached(path, std::ios::binary | std::ios::ate);
			// LZ4's worst-case overhead per 64 KiB block, including framing, is under 1%.
			if (!cached || cached.tellg() <= 0 || cached.tellg() > static_cast<std::streamoff>(max_zone_size + max_zone_size / 100))
				return false;
			return digest(cached) == record.substr(65);
		}

		std::string prepare_cache(const std::filesystem::path& source)
		{
			// Keep the same source open and deny concurrent writes across hashing and conversion.
			std::ifstream input(source, std::ios::binary | std::ios::ate, _SH_DENYWR);
			const auto size = static_cast<std::streamoff>(input.tellg());
			input.seekg(0);
			if (!input || size <= 0 || !read_source_header(input, size))
				throw std::runtime_error("Campaign mod: cannot read the selected H1 fastfile: " + source.string());
			const auto source_hash = digest(input);
			// Native XZoneInfoInternal has a 64-byte name. Identical sources may share one zone.
			const auto name = "overlord_mod_" + source_hash.substr(0, 32);
			const auto cache = std::filesystem::path("zone") / (name + ".ff");
			const auto receipt = std::filesystem::path("zone") / (name + ".sha256");
			// Publish the zone and its checksum together before another instance can use them.
			const auto lock = CreateMutexA(nullptr, FALSE, ("Local\\MWR-VR-" + name).c_str());
			if (!lock) throw std::runtime_error("Campaign mod: cannot open the zone cache lock.");
			const auto close_lock = gsl::finally([&] { CloseHandle(lock); });
			const auto waited = WaitForSingleObject(lock, INFINITE);
			if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED)
				throw std::runtime_error("Campaign mod: cannot acquire the zone cache lock.");
			const auto unlock = gsl::finally([&] { ReleaseMutex(lock); });
			if (valid_cache(cache, receipt, source_hash)) return name;

			console::info("[Campaign mod] Preparing %s.\n", cache.generic_string().c_str());
			const auto suffix = L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
			auto temporary = cache;
			temporary += suffix;
			auto temporary_receipt = receipt;
			temporary_receipt += suffix;
			const auto cleanup = gsl::finally([&]
			{
				std::error_code ignored;
				std::filesystem::remove(temporary, ignored);
				std::filesystem::remove(temporary_receipt, ignored);
			});
			{
				std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
				if (!output) throw std::runtime_error("Campaign mod: cannot create the cache in the game's zone folder.");
				convert_zone(input, output, size);
				output.close();
				if (!output) throw std::runtime_error("Campaign mod: incomplete zone cache. Check free space.");
			}
			{
				std::ifstream encoded(temporary, std::ios::binary);
				std::ofstream record(temporary_receipt, std::ios::binary | std::ios::trunc);
				record << source_hash << '\n' << digest(encoded);
				record.close();
				if (!record) throw std::runtime_error("Campaign mod: cannot write zone cache checksums.");
			}
			constexpr DWORD replace = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH;
			if (!MoveFileExW(temporary.c_str(), cache.c_str(), replace) ||
				!MoveFileExW(temporary_receipt.c_str(), receipt.c_str(), replace))
				throw std::runtime_error("Campaign mod: cannot publish the zone cache in the game's zone folder.");
			return name;
		}

		void load_common(game::XZoneInfo* zones, unsigned count, game::DBSyncMode mode)
		{
			game::XZoneInfo models{zone_name.c_str(), game::DB_ZONE_COMMON | game::DB_ZONE_CUSTOM, 0};
			game::DB_LoadXAssets(&models, 1, game::DB_LOAD_ASYNC);
			game::DB_LoadXAssets(zones, count, mode);
		}

		void skip_companion_zones(utils::hook::assembler& a)
		{
			const auto custom = a.new_label();
			a.test(ebp, game::DB_ZONE_CUSTOM);
			a.jnz(custom);
			a.mov(r8d, 9);
			a.mov(rdx, 0x140782210);
			a.jmp(0x1401F4006);
			a.bind(custom);
			a.and_(ebp, ~game::DB_ZONE_CUSTOM);
			a.jmp(0x1401F4023);
		}
	}

	void install(const std::filesystem::path& mod_directory)
	{
		const auto common_call = reinterpret_cast<unsigned char*>(0x1405634AA);
		constexpr unsigned char zone_builder[]{0x41,0xb8,0x09,0,0,0,0x48,0x8d,0x15,0x0a,0xe2,0x58,0x00};
		if (*common_call != 0xe8 || utils::hook::follow_branch(common_call) != reinterpret_cast<void*>(0x1401F31E0) ||
			std::memcmp(reinterpret_cast<const void*>(0x1401F3FF9), zone_builder, sizeof(zone_builder)))
			throw std::runtime_error("Campaign mod: unexpected H1 single-player zone loader.");
		const auto source = find_zone(mod_directory);
		if (!source) throw std::runtime_error("Campaign mod: expected a standalone H1 v66 zlib zone at zone/mod.ff or mod.ff.");
		zone_name = prepare_cache(*source);
		utils::hook::jump(0x1401F3FF9, utils::hook::assemble(skip_companion_zones), true);
		utils::hook::call(0x1405634AA, load_common);
	}
}
