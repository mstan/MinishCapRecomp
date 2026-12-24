#include "game_entry.h"
#include "minish_extended_view.h"
#include "mods/minish_definitive14.h"

namespace {
void configure_game(gbarecomp::RunOptions& opts, bool mobile) {
    if (!mobile) opts.camera_zoom_feature = "adaptive-view";
    opts.launcher_native_save_bytes = 8192;
    opts.bios_free_supported = true;
    opts.builtin_game_name  = "The Legend of Zelda: The Minish Cap";
    opts.builtin_rom_sha1   = "b4bd50e4131b027c334547b4524e2dbbd4227130";
    // CRC32 of the pinned USA ROM (same dump the SHA-1 above gates on).
    // The launcher's GAME card uses it for its "ROM verified" check; the
    // asset picker treats it as informational next to the SHA-1 gate.
    opts.builtin_rom_crc32  = 0xABCEBBB1u;
    opts.mod_game_id        = "minish-cap-us";
    minish::configure_definitive14(opts);
    opts.mod_owns_adaptive_view = true;
    // The adaptive-view implementation remains game-owned, but its activation
    // is now authoritative in Mods rather than the generic Display settings.
    opts.max_resize_view_width = 480;
    opts.resize_driven_view    = true;
    opts.extended_view_init    = &minish::install_extended_view;
    opts.extended_view_frame   = &minish::update_extended_view;
    minish::configure_scene_presentation(opts);
    opts.launcher_expose_widescreen = false;
    opts.launcher_expose_adaptive_view = false;
    opts.launcher_region    = "USA";
    opts.launcher_game_config = GBARECOMP_DEFAULT_GAME_CONFIG;
    if (mobile) {
        opts.ui_touch_friendly = true;
        opts.orientation = gbarecomp::RunOptions::Orientation::Any;
        opts.freely_resizable_window = true;
        opts.resize_view_sizing = gbarecomp::RunOptions::ViewSizing::Density;
        // Keeps even 128px affine clip dimensions representable in their byte
        // reads while exposing authored rows on large or folded surfaces.
        opts.max_resize_view_height = 384;
    }
    // Save: game.toml [save] has no explicit path — the runtime derives
    // <rom>.sav, and the launcher seam shows the same derivation.
}
int prepare_game_arguments(std::vector<std::string>& args,
                           gbarecomp::RunOptions&, bool mobile) {
    minish::set_definitive14_executable(mobile || args.empty() ? nullptr : args.front().c_str());
    return -1;
}
}  // namespace

namespace gbarecomp {
GameEntry game_entry() {
    return {configure_game, prepare_game_arguments};
}
}  // namespace gbarecomp
