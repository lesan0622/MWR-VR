#pragma once

#include <csetjmp>
#include <filesystem>
#include "game/game.hpp"

namespace gfl_scripts
{
	std::size_t prepare(const std::filesystem::path& mod_root);
	game::XAssetHeader find_script(game::XAssetType type, const char* name, int allow_default);
	int is_default(game::XAssetType type, const char* name);
	void release(bool free_scripts, bool post_shutdown);
}
