#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace gbarecomp { struct RunOptions; }
namespace minish {
void configure_definitive14(gbarecomp::RunOptions& options);
bool definitive14_active();
// Prepare the native mod from the original cartridge and player-supplied IPS.
bool prepare_definitive14_image(std::uint8_t* image, std::size_t image_size,
    const std::vector<std::uint8_t>& ips, const char** error);
}
