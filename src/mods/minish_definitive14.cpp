#include "minish_definitive14.h"
#include "mod_runtime.h"
#include "host_platform.h"
#include "runtime.h"
#include <filesystem>

extern "C" const RuntimeNativeProgram de14_kNativeProgram;
namespace {
bool enabled = false;
bool prepared = false;
std::string preparation_error;
std::string patch_path = "patches/definitive14/MinishCapDefinitiveEdition_USA1.4.ips";
void reset_definitive() { enabled = false; prepared = false; }
void activate_definitive() { enabled = true; }
const gbarecomp::ModNativeProgramProfile profiles[] = {
    {"5de00d88ecc367c9d374c6b2601caa51a17ca743", &de14_kNativeProgram, "definitive-1-4",
     "minish-cap.gameplay.definitive-edition", "definitive-edition"},
};
gbarecomp::ModRomDataResult prepare(std::uint8_t* data, std::size_t size, const char** error) {
    using gbarecomp::ModRomDataResult;
    prepared = false;
    if (!enabled) return ModRomDataResult::Unchanged;
    std::error_code file_error;
    if (std::filesystem::file_size(std::filesystem::u8path(patch_path), file_error) != 26644 ||
        file_error) {
        preparation_error = "Definitive Edition data is missing or invalid. Reinstall the complete application.";
        if (error) *error = preparation_error.c_str();
        return ModRomDataResult::Failed;
    }
    preparation_error.clear();
    const auto ips = gbarecomp::read_file(patch_path, &preparation_error);
    if (!preparation_error.empty()) {
        if (error) *error = preparation_error.c_str();
        return ModRomDataResult::Failed;
    }
    prepared = minish::prepare_definitive14_image(data, size, ips, error);
    return prepared ? ModRomDataResult::PreparedNativeProgram : ModRomDataResult::Failed;
}
GBA_MOD_CONSTRUCTOR(register_definitive14) {
    gba_mod_register_reset_callback(reset_definitive);
    gba_mod_register_activation_plugin("minish-cap.definitive-edition-1-4", activate_definitive);
}
}
bool minish::definitive14_active() { return prepared; }
void minish::set_definitive14_executable(const char* executable) {
    const auto root = executable && *executable
        ? std::filesystem::absolute(std::filesystem::u8path(executable)).parent_path()
        : std::filesystem::current_path();
    const auto path = (root / "patches/definitive14/MinishCapDefinitiveEdition_USA1.4.ips").u8string();
    patch_path.assign(path.begin(), path.end());
}
void minish::configure_definitive14(gbarecomp::RunOptions& options) {
    prepared = false;
    options.prepare_mod_rom_data = prepare;
    options.mod_native_programs = profiles;
    options.mod_native_program_count = 1;
}
