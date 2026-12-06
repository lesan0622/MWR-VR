#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace campaign_mod
{
	struct package
	{
		std::filesystem::path directory;
		std::string name;
		bool has_zone;
	};

	std::optional<package> inspect(const std::filesystem::path& directory);
	std::vector<package> discover();
	const std::optional<package>& selected();
}
