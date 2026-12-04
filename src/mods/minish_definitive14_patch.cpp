#include "minish_definitive14.h"
#include "mod_runtime.h"

bool minish::prepare_definitive14_image(std::uint8_t* image,
    std::size_t image_size, const std::vector<std::uint8_t>& ips, const char** error) {
    if (ips.size() != 26644 || gba::sha1(ips.data(), ips.size()).hex() !=
        "1778b00b1595f46cd7cb146e952352e3b6bbd818") {
        if (error) *error = "Bundled Definitive Edition USA 1.4 data is invalid. Reinstall the complete application.";
        return false;
    }
    return gbarecomp::apply_mod_ips(image, image_size, {ips},
        "b4bd50e4131b027c334547b4524e2dbbd4227130",
        "5de00d88ecc367c9d374c6b2601caa51a17ca743", error);
}
