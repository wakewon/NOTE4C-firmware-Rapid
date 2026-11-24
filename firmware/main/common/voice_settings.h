#pragma once

#include "common/voice_provider.h"

namespace voice {

enum class ConfigState { Missing, Ready, Error };

uint32_t ProviderConfigRevision();
ConfigState ReadProviderConfig(ProviderConfig& config, std::string& error);
bool LoadProviderConfig(ProviderConfig& config, std::string& error);
bool SaveProviderConfig(const ProviderConfig& config, std::string& error);
bool ClearProviderConfig(std::string& error);

}  // namespace voice
