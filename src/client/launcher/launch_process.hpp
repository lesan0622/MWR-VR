#pragma once
#include <string>

namespace launcher_process
{
	void use_executable_directory();
	void start_game(bool unlock_campaign, const std::string& campaign_directory);
	// OpenVR backend only: start SteamVR and wait for vrserver before the game loads.
	void ensure_steamvr_for_openvr();
}
