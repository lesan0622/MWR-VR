#include <std_include.hpp>
#include "gfl_campaign.hpp"
#include "gfl_models.hpp"
#include "gfl_scripts.hpp"
#include "command.hpp"
#include "console.hpp"
#include "game/game.hpp"
#include "game/scripting/array.hpp"
#include "game/scripting/execution.hpp"
#include "memory.hpp"
#include "scheduler.hpp"
#include "scripting.hpp"
#include "loader/component_loader.hpp"

#include <utils/flags.hpp>
#include <utils/hook.hpp>

namespace campaign_mod
{
	namespace
	{
		std::optional<std::string> read_text(const std::filesystem::path& path)
		{
			std::ifstream input(path, std::ios::binary | std::ios::ate);
			const auto size = static_cast<std::streamoff>(input.tellg());
			if (size < 0 || size > 64 * 1024) return {};
			std::string text(static_cast<size_t>(size), '\0');
			input.seekg(0);
			if (!input.read(text.data(), size) || input.peek() != std::char_traits<char>::eof() || input.bad())
				return {};
			return text;
		}
	}

	std::optional<package> inspect(const std::filesystem::path& directory)
	{
		namespace fs = std::filesystem;
		if (directory.has_root_path() || std::find(directory.begin(), directory.end(), "..") != directory.end()) return {};
		auto path = directory.lexically_normal();
		if (!path.has_filename()) path = path.parent_path();
		if (_wcsicmp(path.parent_path().c_str(), L"mods") || path.filename() == "." || path.filename() == ".."
			|| path.filename().native().find_first_of(L":") != std::wstring::npos)
			return {};

		std::error_code error;
		const auto root = fs::canonical("mods", error);
		if (error) return {};
		const auto actual = fs::canonical(path, error);
		if (error || actual.parent_path() != root) return {};

		// MWR registers its filesystem search paths through the Windows narrow API.
		try
		{
			if (fs::path(path.string()) != path) return {};
		}
		catch (const std::system_error&) { return {}; }

		const auto manifest = read_text(path / "info.json");
		if (!manifest) return {};
		const auto info = nlohmann::json::parse(*manifest, nullptr, false);
		if (!info.is_object() || !info.contains("name") || !info["name"].is_string()) return {};
		auto name = info["name"].get<std::string>();
		if (name.empty()) return {};
		if (info.contains("version") && info["version"].is_string())
		{
			const auto version = info["version"].get<std::string>();
			if (!version.empty()) name += " " + version;
		}

		const bool has_zone = gfl_models::find_zone(path).has_value();
		if (!has_zone)
		{
			// A present but unsupported zone must not be silently dropped.
			std::error_code ec;
			if (fs::exists(path / "zone/mod.ff", ec) || fs::exists(path / "mod.ff", ec)) return {};
			bool found = false;
			for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
			{
				if (!it->is_regular_file(ec)) continue;
				const auto& file = it->path();
				if (file.extension() == ".gsc" || (file.filename() == "__init__.lua"
					&& file.parent_path().parent_path() == path / "ui_scripts"))
				{
					found = true;
					break;
				}
			}
			if (!found) return {};
		}
		return package{path, std::move(name), has_zone};
	}

	std::vector<package> discover()
	{
		std::vector<package> packages;
		std::error_code ec;
		for (std::filesystem::directory_iterator it("mods", ec), end; !ec && it != end; it.increment(ec))
			if (auto mod = inspect(it->path())) packages.push_back(std::move(*mod));
		std::sort(packages.begin(), packages.end(), [](const package& a, const package& b)
		{
			return a.directory < b.directory;
		});
		return packages;
	}

	const std::optional<package>& selected()
	{
		static const auto selection = []() -> std::optional<package>
		{
			if (!utils::flags::has_flag("mod")) return {};
			if (const auto value = utils::flags::get_flag("mod"))
			{
				const std::filesystem::path path(std::u8string(value->begin(), value->end()));
				if (auto mod = inspect(path)) return mod;
			}
			throw std::runtime_error("Campaign mod: select an installed H1 campaign under mods/<folder>.");
		}();
		return selection;
	}

	namespace
	{
		constexpr auto asset_size = 4ull << 30;
		constexpr auto script_low = 1ull << 20;
		constexpr auto script_high = script_low + memory::custom_script_mem_size;
		constexpr auto phys_low = 28ull << 30;
		constexpr auto phys_high = 12ull << 30;
		constexpr auto stream_size = 32ull << 20;

		// H1 SP PMem_Init layout from GriffinVR Bridge. H1 encodes script
		// positions relative to the LOW base, including bytecode linked in HIGH.
		void init_memory()
		{
			constexpr auto size = asset_size * 2 + script_low + script_high + phys_low + phys_high;
			auto* base = static_cast<unsigned char*>(VirtualAlloc(nullptr, size, MEM_RESERVE, PAGE_READWRITE));
			if (!base) throw std::runtime_error("Campaign mod: could not reserve campaign asset memory.");
			auto* stream = static_cast<unsigned char*>(VirtualAlloc(nullptr, stream_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
			if (!stream)
			{
				VirtualFree(base, 0, MEM_RELEASE);
				throw std::runtime_error("Campaign mod: could not allocate the streaming buffer.");
			}
			*game::pmem_size = size;
			*game::pmem_buffer = base;
			auto* next = base;
			const auto set_pair = [&](game::PhysicalMemory& pool, size_t low, size_t high, int flags)
			{
				pool = {};
				auto& low_arena = pool.prim[game::PHYS_ALLOC_LOW];
				low_arena.buf = next;
				low_arena.pos = low;
				low_arena.unk1 = flags;
				next += low;
				auto& high_arena = pool.prim[game::PHYS_ALLOC_HIGH];
				high_arena.buf = next;
				high_arena.pos = high;
				high_arena.unk1 = flags;
				next += high;
			};
			set_pair(*game::g_mem, asset_size, asset_size, 0);
			set_pair(*game::g_scriptmem, script_low, script_high, 0);
			set_pair(*game::g_physmem, phys_low, phys_high, 2);
			*game::stream_buffer = stream;
			*game::stream_size = stream_size;
		}

		void check_call(uintptr_t site, uintptr_t expected)
		{
			auto* instruction = reinterpret_cast<unsigned char*>(site);
			if (*instruction != 0xe8 || utils::hook::follow_branch(instruction) != reinterpret_cast<void*>(expected))
				throw std::runtime_error("Campaign mod: unexpected MWR campaign call site.");
		}

		void report_actor_models()
		{
			if (!game::SV_Loaded()) return;
			try
			{
				const auto actors = scripting::call<scripting::array>("getaiarray");
				for (int i = 0; i < actors.size(); ++i)
				{
					const auto value = actors.get(i);
					if (!value.is<scripting::entity>()) continue;
					const auto actor = value.as<scripting::entity>();
					const auto model = actor.get("model");
					if (model.is<std::string>())
						console::info("[Campaign mod] Actor %u: %s\n", static_cast<unsigned>(actor.get_entity_reference().entnum),
							model.as<std::string>().c_str());
				}
			}
			catch (const std::exception& error)
			{
				console::warn("[Campaign mod] Could not list actor models: %s\n", error.what());
			}
		}
	}

	class component final : public component_interface
	{
	public:
		void post_unpack() override
		{
			const auto& mod = selected();
			if (!mod) return;

			constexpr uintptr_t pmem_init = 0x14038639C;
			constexpr uintptr_t script_limit = 0x140420252;
			constexpr uintptr_t find_script = 0x1403C7217;
			constexpr uintptr_t is_default = 0x1403C7227;
			check_call(pmem_init, 0x140420260);
			check_call(find_script, 0x1401F1120);
			check_call(is_default, 0x1401F25A0);
			constexpr unsigned char stock_limit[] = {0xc7, 0x01, 0x00, 0x00, 0x20, 0x00};
			if (std::memcmp(reinterpret_cast<const void*>(script_limit - 2), stock_limit, sizeof(stock_limit)))
				throw std::runtime_error("Campaign mod: unexpected MWR script memory limit.");

			const auto count = gfl_scripts::prepare(mod->directory);
			if (mod->has_zone) gfl_models::install(mod->directory);
			if (count || mod->has_zone)
			{
				utils::hook::set<uint32_t>(script_limit, static_cast<uint32_t>(script_low + script_high));
				utils::hook::call(pmem_init, init_memory);
			}
			if (count)
			{
				utils::hook::call(find_script, gfl_scripts::find_script);
				utils::hook::call(is_default, gfl_scripts::is_default);
				scripting::on_shutdown(gfl_scripts::release);
			}
			const auto status = [] { scheduler::once(report_actor_models, scheduler::pipeline::server); };
			command::add("campaign_mod_status", status);
			command::add("gfl_status", status);
			console::info("[Campaign mod] Loaded %zu campaign scripts from %s.\n", count, mod->directory.generic_string().c_str());
		}
	};
}

REGISTER_COMPONENT(campaign_mod::component)
