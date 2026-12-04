#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>
namespace gbarecomp { struct RunOptions; }
namespace minish {
void configure_definitive14(gbarecomp::RunOptions& options);
void set_definitive14_executable(const char* executable);
bool definitive14_active();
// Prepare the native mod from the original cartridge and bundled author IPS.
bool prepare_definitive14_image(std::uint8_t* image, std::size_t image_size,
    const std::vector<std::uint8_t>& ips, const char** error);
}
