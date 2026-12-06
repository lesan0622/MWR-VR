#include <std_include.hpp>
#include "component/gfl_scripts.hpp"
#include <fstream>

// The game symbol table references this adapter even in an offline executable.
namespace game { void mwr_angles_to_axis(const float*, float (*)[3]) {} }
namespace console { void print(int, const char*, ...) {} }

namespace
{
	std::vector<char> arena;
	int pops{};
	int lookups{};

	void check(bool condition, const char* message)
	{
		if (!condition) throw std::runtime_error(message);
	}

	char* allocate(unsigned size, unsigned align, unsigned type, int source)
	{
		check(arena.empty() && align == 4 && type == game::PHYS_ALLOC_HIGH &&
			source == game::PMEM_SOURCE_SCRIPT, "wrong script arena allocation");
		arena.resize(size);
		return arena.data();
	}

	int pop(char* ptr, unsigned size, unsigned, unsigned, int)
	{
		check(ptr == arena.data() && size == arena.size(), "wrong script arena release");
		++pops;
		arena.clear();
		return 1;
	}

	game::XAssetHeader stock_lookup(game::XAssetType, const char*, int) { ++lookups; return {}; }
	int stock_default(game::XAssetType, const char*) { return 1; }
	game::dvar_t* no_map(const char*) { return nullptr; }
}

int main()
{
	try
	{
		const auto folder = std::filesystem::temp_directory_path() /
			std::format("mwr-gfl-script-test-{}-{}", GetCurrentProcessId(), GetTickCount64());
		check(std::filesystem::create_directory(folder), "could not create fixture");
		const auto cleanup = gsl::finally([&] { std::filesystem::remove_all(folder); });
		check(gfl_scripts::prepare(folder) == 0, "a campaign may provide only assets or menus");
		std::filesystem::create_directory(folder / "maps");
		std::ofstream(folder / "maps/_load.gsc") << "main() {}";
		std::ofstream(folder / "maps/test.gsc") <<
			"choose(n) { switch (n) { case 1: return 11; case 7: return 17; default: return 0; } }";

		game::PMem_AllocFromSource_NoDebug = reinterpret_cast<size_t>(&allocate);
		game::PMem_PopFromSource_NoDebug = reinterpret_cast<size_t>(&pop);
		game::DB_FindXAssetHeader = reinterpret_cast<size_t>(&stock_lookup);
		game::DB_IsXAssetDefault = reinterpret_cast<size_t>(&stock_default);
		game::Dvar_FindVar = reinterpret_cast<size_t>(&no_map);
		check(gfl_scripts::prepare(folder) == 2, "loose scripts not compiled");

		constexpr auto type = game::ASSET_TYPE_SCRIPTFILE;
		check(gfl_scripts::find_script(type, "42320", 0).scriptfile != nullptr, "missing H1 maps/_load token");
		check(!gfl_scripts::find_script(type, "maps/absent", 0).data && lookups == 1, "stock lookup skipped");
		check(!gfl_scripts::is_default(type, "maps/test") && gfl_scripts::is_default(type, "maps/absent"),
			"incorrect asset default status");

		auto* script = gfl_scripts::find_script(type, "maps/test", 0).scriptfile;
		check(script && script->bytecode, "missing named script");
		const std::string pristine(script->bytecode, script->bytecodeLen);
		// Native H1 OP_endswitch, three entries, first key 7 (0x800007).
		check(pristine.find(std::string("\x3b\x03\x00\x07\x00\x80\x00", 7)) != std::string::npos,
			"integer switch keys must be ordered descending");
		script->bytecode[0] ^= 1;
		gfl_scripts::release(false, true);
		gfl_scripts::release(true, false);
		check(!pops && gfl_scripts::find_script(type, "maps/test", 0).scriptfile->bytecode[0] != pristine.front(),
			"map-local linked copy discarded prematurely");
		gfl_scripts::release(true, true);
		gfl_scripts::release(true, true);
		check(pops == 1 && !script->bytecode, "script arena survived map shutdown");
		script = gfl_scripts::find_script(type, "maps/test", 0).scriptfile;
		check(std::string_view(script->bytecode, script->bytecodeLen) == pristine, "relinked stale bytecode");
		gfl_scripts::release(true, true);

		std::filesystem::resize_file(folder / "maps/test.gsc", 2 * 1024 * 1024 + 1);
		try { gfl_scripts::prepare(folder); }
		catch (const std::runtime_error& e)
		{
			check(std::string_view(e.what()).find("oversized") != std::string_view::npos, "size guard missing");
			return 0;
		}
		throw std::runtime_error("accepted oversized script");
	}
	catch (const std::exception& e)
	{
		std::cerr << e.what() << '\n';
		return 1;
	}
}
