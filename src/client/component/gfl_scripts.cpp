#include <std_include.hpp>
#include "gfl_scripts.hpp"
#include "console.hpp"
#include "memory.hpp"

#include <utils/compression.hpp>
#include <xsk/gsc/engine/h1.hpp>

namespace gfl_scripts
{
	namespace
	{
		struct campaign_script
		{
			std::string pristine_code;
			std::string packed_stack;
			game::ScriptFile file{};
		};

		std::unordered_map<std::string, campaign_script> scripts;
		unsigned arena_size{};
		char* arena{};
		unsigned arena_used{};

		// The original pack contains 3.7 MiB of source, at most 202 KiB per file.
		constexpr std::size_t max_source_size = 2 * 1024 * 1024;
		constexpr std::size_t max_total_source_size = 16 * 1024 * 1024;

		std::vector<std::uint8_t> read_source(const std::filesystem::path& file, std::size_t remaining)
		{
			std::ifstream stream(file, std::ios::binary | std::ios::ate);
			const auto length = static_cast<std::streamoff>(stream.tellg());
			if (length < 0 || static_cast<std::uintmax_t>(length) > std::min(remaining, max_source_size))
				throw std::runtime_error("Campaign mod: unreadable or oversized script " + file.generic_string());
			std::vector<std::uint8_t> data(static_cast<std::size_t>(length));
			stream.seekg(0);
			if (!stream.read(reinterpret_cast<char*>(data.data()), length))
				throw std::runtime_error("Campaign mod: incomplete script " + file.generic_string());
			return data;
		}
	}

	std::size_t prepare(const std::filesystem::path& mod_root)
	{
		// Only resolve includes from files discovered in the selected mod.
		std::map<std::string, std::vector<std::uint8_t>> sources;
		std::size_t remaining = max_total_source_size;
		for (const auto& entry : std::filesystem::recursive_directory_iterator(mod_root))
		{
			const auto& path = entry.path();
			if ((path.extension() != ".gsc" && path.extension() != ".gsh") || !entry.is_regular_file()) continue;
			auto source = read_source(path, remaining);
			remaining -= source.size();
			sources.emplace(path.lexically_relative(mod_root).generic_string(), std::move(source));
		}

		xsk::gsc::h1::context context(xsk::gsc::instance::server);
		context.init(xsk::gsc::build::prod, [&sources](const xsk::gsc::context*, const std::string& name)
			-> std::pair<xsk::gsc::buffer, std::vector<std::uint8_t>>
		{
			const auto it = sources.find(name);
			if (it == sources.end()) throw std::runtime_error("Campaign mod: missing script include " + name);
			return {{}, it->second};
		});

		decltype(scripts) compiled;
		std::size_t total{};
		for (auto& [relative, source] : sources)
		{
			if (!relative.ends_with(".gsc")) continue;
			const auto script_name = std::filesystem::path(relative).replace_extension().generic_string();
			const auto token = context.token_id(script_name);
			auto [it, inserted] = compiled.try_emplace(token ? std::to_string(token) : script_name);
			if (!inserted) throw std::runtime_error("Campaign mod: duplicate script name " + relative);

			try
			{
				const auto assembly = context.compiler().compile(relative, source);
				const auto [code, stack, devmap] = context.assembler().assemble(*assembly);
				total += code.size + 1;
				if (!code.size || total > memory::custom_script_mem_size || stack.size > INT_MAX)
					throw std::runtime_error("script exceeds the H1 campaign script arena");
				auto& script = it->second;
				script.pristine_code.assign(reinterpret_cast<const char*>(code.data), code.size);
				script.packed_stack = utils::compression::zlib::compress(
					std::string(reinterpret_cast<const char*>(stack.data), stack.size));
				if (script.packed_stack.empty() || script.packed_stack.size() > INT_MAX)
					throw std::runtime_error("could not compress script stack");
				script.file = {it->first.c_str(), static_cast<int>(script.packed_stack.size()),
					static_cast<int>(stack.size), static_cast<int>(code.size), script.packed_stack.data(), nullptr};
			}
			catch (const std::exception& e)
			{
				throw std::runtime_error("Campaign mod: failed to compile " + relative + ": " + e.what());
			}
		}
		scripts.swap(compiled);
		arena_size = static_cast<unsigned>(total);
		return scripts.size();
	}

	game::XAssetHeader find_script(game::XAssetType type, const char* name, int allow_default)
	{
		const auto it = scripts.find(name);
		if (type != game::ASSET_TYPE_SCRIPTFILE || it == scripts.end())
			return game::DB_FindXAssetHeader(type, name, allow_default);

		auto& script = it->second;
		if (!script.file.bytecode)
		{
			if (!arena)
				arena = game::PMem_AllocFromSource_NoDebug(arena_size, 4, game::PHYS_ALLOC_HIGH, game::PMEM_SOURCE_SCRIPT);
			const auto bytes = static_cast<unsigned>(script.pristine_code.size()) + 1;
			if (!arena || bytes > arena_size - arena_used) throw std::runtime_error("Campaign mod: campaign script arena exhausted");
			// H1 links in place. Copy the original bytes (including a trailing zero)
			// into this map's native script arena once per asset and map lifetime.
			script.file.bytecode = arena + arena_used;
			std::memcpy(script.file.bytecode, script.pristine_code.c_str(), bytes);
			arena_used += bytes;

			const std::string_view asset_name = it->first;
			if (asset_name.starts_with("maps/"))
			{
				const auto* map = game::Dvar_FindVar("mapname");
				if (map && map->current.string && asset_name.substr(5) == map->current.string)
					console::info("[Campaign mod] Linking campaign script %s\n", name);
			}
		}
		game::XAssetHeader header{};
		header.scriptfile = &script.file;
		return header;
	}

	int is_default(game::XAssetType type, const char* name)
	{
		if (type == game::ASSET_TYPE_SCRIPTFILE && scripts.contains(name)) return 0;
		return game::DB_IsXAssetDefault(type, name);
	}

	void release(bool free_scripts, bool post_shutdown)
	{
		if (!free_scripts || !post_shutdown || !arena) return;
		game::PMem_PopFromSource_NoDebug(arena, arena_size, 4, game::PHYS_ALLOC_HIGH, game::PMEM_SOURCE_SCRIPT);
		arena = nullptr;
		arena_used = 0;
		for (auto& [name, script] : scripts) script.file.bytecode = nullptr;
	}
}
