#pragma once

#include <filesystem>
#include <optional>

namespace gfl_models
{
	std::optional<std::filesystem::path> find_zone(const std::filesystem::path& mod_directory);
	// Prepares the selected campaign's standalone fastfile before common zones load.
	void install(const std::filesystem::path& mod_directory);
}
