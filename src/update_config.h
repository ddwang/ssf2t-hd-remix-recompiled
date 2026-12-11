#pragma once

#include <filesystem>

#include "updater/update_controller.h"

namespace ssf2t {

// Off: the only release feed is upstream's, so an update would replace this fork's program with upstream's. The
// launcher then never contacts GitHub, and releases do not carry the Windows update helper.
inline constexpr bool kSelfUpdater = false;

trg::update::UpdateConfig MakeUpdateConfig(const std::filesystem::path& install_dir);

}  // namespace ssf2t
