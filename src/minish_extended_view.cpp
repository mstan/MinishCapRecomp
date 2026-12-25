#include "minish_extended_view.h"
#include "minish_hud_layout.h"
#include "minish_object_anchor.h"
#include "mods/minish_definitive14.h"

#include <algorithm>
#include <array>
#include "view_config.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "gba_bus.h"
#include "gba_ppu.h"
#include "runtime_arm.h"
#include "runtime.h"
#include "runtime_bus_bridge.h"

extern "C" unsigned g_ws_active;
extern "C" unsigned g_ws_extra_left;
extern "C" unsigned g_ws_extra_right;

namespace minish {
namespace {

// Pinned USA-ROM data symbols imported from zeldaret/tmc. The two Special
// buffers are not hardware tilemaps: they are the game's complete rendered
// room layers (128x128 8px tiles). The original game copies only the visible
// 32x32 ring from these buffers to VRAM as the camera moves.
constexpr std::uint32_t kMapTop = 0x0200B650u;
constexpr std::uint32_t kMapBottom = 0x02025EB0u;
constexpr std::uint32_t kMapDataTopSpecial = 0x02002F00u;
constexpr std::uint32_t kMapDataBottomSpecial = 0x02019EE0u;
constexpr std::uint32_t kMessage = 0x02000050u;
constexpr std::uint32_t kHud = 0x0200AF00u;
constexpr std::uint32_t kRoomControls = 0x03000BF0u;
constexpr std::uint32_t kScreen = 0x03000F50u;
constexpr std::uint32_t kPlayerEntity = 0x03001160u;
constexpr std::uint32_t kAuxPlayerEntities = 0x030011E8u;
constexpr std::uint32_t kEntities = 0x030015A0u;
constexpr int kFullMapStride = 128;
constexpr int kHudElementsOffset = 0x34;
constexpr int kHudElementSize = 0x20;
constexpr int kEntitySize = 0x88;

struct ScanlineState {
    gba::GbaBus* bus = nullptr;
    int screen_y = -1;
    std::uint32_t full_map[4]{};
    int camera_x = 0;
    int camera_y = 0;
    int ring_bias_x = 0;
    int ring_bias_y = 0;
    int room_width = 0;
    int room_height = 0;
    std::uint8_t hud_hide_flags = 0;
    bool message_active = false;
    bool cloud_overlay = false;
};

ScanlineState g_state;
gba::GbaBus* g_bus = nullptr;
int g_ring_bias_x = 0;
int g_ring_bias_y = 0;
// MC-WS-002 seam trace: resolver scores exposed for the per-frame trace row.
int g_bias_best_score = -1;
int g_bias_zero_score = -1;

// The hardware scroll supplies the displayed pixel phase. Tile-ring rotation
// changes only complete 8px tiles, while EWRAM supplies the absolute room tile.
// Reconstruct this from the current frame instead of integrating host camera
// history: the latter could anchor one game tick ahead after a state restore.
// The nearest matching phase tolerates the normal one/two-pixel EWRAM lead;
// the authentic ring-entry matcher below resolves whole-metatile rotation.
int align_camera_phase(int room_camera, int hardware_scroll) {
    int delta = (hardware_scroll - room_camera) & 7;
    if (delta > 3) delta -= 8;
    return room_camera + delta;
}

bool g_camera_used_ewram = false;

struct ObjXCacheEntry {
    std::uint16_t attr0 = 0;
    std::uint16_t attr1 = 0;
    std::uint16_t attr2 = 0;
    int out_x = 0;
    int out_y = 0;
    int action = 0;
    unsigned scale = 0;
    std::uint32_t generation = 0;
};

std::array<ObjXCacheEntry, 128> g_obj_x_cache{};
std::uint32_t g_obj_x_cache_generation = 1;
// The view is placed when a frame is latched and that same frame is then shown
// through it, so the view, the room and the HUD always belong together.
struct FieldCamera : HudView {
    bool active=false;
    int margin_x=0, margin_y=0;
};
// camera belongs to the frame being latched. The picture on its way to the
// screen is usually the one before it, whose view is kept in finished_camera.
FieldCamera camera, finished_camera;
std::uint64_t g_camera_frame = 0;
// The view the player asked for; plain_* is the view without any zoom.
struct CameraPlan {
    int percent=100, width=0, height=0, margin_x=0, margin_y=0;
    int plain_left=0, plain_width=240;
};
CameraPlan g_camera_plan;
unsigned g_extra_top = 0;
unsigned g_extra_bottom = 0;
std::uint64_t g_state_epoch = 0;

// One guest tick, room-relative. While a frame is drawn, RAM already holds the
// tick that the next frame shows.
struct GuestTick {
    bool valid=false;
    std::uint64_t frame=0, epoch=0;
    int camera_x=0, camera_y=0, shake_x=0, shake_y=0, player_x=0, player_y=0;
};
GuestTick g_next_tick, g_drawn_tick;

int minish_clip_read(std::uint32_t pc, std::uint32_t address,
                     std::uint32_t width, std::uint32_t original,
                     std::uint32_t* out) {
    // Exact USA Draw OBJ geometry table; only the clipping read changes.
    // The descriptor, original OAM coordinates and other readers stay intact.
    if (!g_ws_active || !out || width != 1 || !original || original > 128 ||
        address < 0x0300695Cu || address >= 0x03006A5Cu) return 0;
    unsigned extra = 0;
    if ((pc == 0x080B2904u || pc == 0x03006678u) && (address & 3u) == 3)
        extra = g_extra_top;
    else if ((pc == 0x080B2924u || pc == 0x03006698u) && (address & 3u) == 2)
        extra = g_ws_extra_left;
    if (!extra) return 0;
    // At half scale even a 16px OBJ plus the backing margin can exceed
    // a byte. Keep the widest clip instead of reverting to native culling.
    *out = std::min(255u, original + extra);
    return 1;
}


// Horizontal visibility helpers in the original game use the native 240px
// viewport as an immediate/literal. These exact sites retain their original
// constants unless the adaptive view has actually opened margins.
extern "C" int minish_view_alu_immediate(std::uint32_t pc,
                                           std::uint32_t original,
                                           std::uint32_t* out_value) {
    if (!out_value || !g_ws_active) return 0;

    switch (pc) {
        case 0x080040B2u:  // CheckOnScreen: preserve its 63px left guard.
            if (original != 0x3Fu) return 0;
            *out_value = original + g_ws_extra_left;
            return 1;
        case 0x080040C8u:  // CheckOnScreen: preserve its top guard.
            if (original != 0x3Fu) return 0;
            *out_value = original + g_extra_top;
            return 1;
        case 0x080562E6u:  // CheckRegionOnScreen: bottom edge.
            if (original != 0xA0u) return 0;
            *out_value = original + g_extra_bottom;
            return 1;
        case 0x080562EAu:  // Total vertical comparison span.
            if (original != 0xA0u) return 0;
            *out_value = original + g_extra_top + g_extra_bottom;
            return 1;
        case 0x080B28FCu:
        case 0x03006670u:  // Copied native OBJ bottom clip.
            if (original != 0xA0u) return 0;
            *out_value = original + g_extra_bottom;
            return 1;
        case 0x080562DAu:  // CheckRegionOnScreen: right viewport edge.
            if (original != 0xF0u) return 0;
            *out_value = original + g_ws_extra_right;
            return 1;
        case 0x080562E8u:  // CheckRegionOnScreen: total comparison span.
            if (original != 0xF0u) return 0;
            *out_value = original + g_ws_extra_left + g_ws_extra_right;
            return 1;
        case 0x080B291Cu:  // ROM source of sub_080B2874's OBJ clip.
        case 0x03006690u:  // Live IWRAM copy of that ARM instruction.
            if (original != 0xF0u) return 0;
            *out_value = original + g_ws_extra_right;
            return 1;
        default:
            return 0;
    }
}

extern "C" int minish_view_rom_read32(std::uint32_t address,
                                        std::uint32_t original,
                                        std::uint32_t* out_value) {
    if (!out_value || !g_ws_active) return 0;
    if (address == 0x0800436Cu && original == 0x16Eu) {
        *out_value = original + g_ws_extra_left + g_ws_extra_right;
        return 1;
    }
    if (address == 0x08004370u && original == 0x11Eu) {
        *out_value = original + g_extra_top + g_extra_bottom;
        return 1;
    }
    return 0;
}

gba::GbaBus* active_game_bus() {
    if (!g_bus) g_bus = gbarecomp::active_bus();
    return g_bus;
}

std::uint8_t rd8(gba::GbaBus* bus, std::uint32_t addr) {
    if (addr >= 0x02000000u && addr < 0x02040000u)
        return bus->ewram_ptr()[addr - 0x02000000u];
    if (addr >= 0x03000000u && addr < 0x03008000u)
        return bus->iwram_ptr()[addr - 0x03000000u];
    return 0;
}

std::uint16_t rd16(gba::GbaBus* bus, std::uint32_t addr) {
    return static_cast<std::uint16_t>(rd8(bus, addr)) |
           static_cast<std::uint16_t>(rd8(bus, addr + 1u) << 8);
}

std::uint32_t rd32(gba::GbaBus* bus, std::uint32_t addr) {
    return static_cast<std::uint32_t>(rd16(bus, addr)) |
           (static_cast<std::uint32_t>(rd16(bus, addr + 2u)) << 16);
}

// Exact USA gMain imported from zeldaret/tmc. Only TASK_GAME's main
// state owns authored room margins. GAMEMAIN_SUBTASK is a full-screen menu;
// dialogue and room cutscenes retain the ordinary room presentation.
bool native_scene() {
    auto* bus = active_game_bus();
    constexpr std::uint32_t kMain = 0x03001000u;
    return !bus || rd8(bus, kMain + 2u) != 2u ||
           rd8(bus, kMain + 3u) != 2u || rd8(bus, kMain + 4u) == 7u;
}

int bg_for_settings(std::uint32_t settings) {
    // Screen::bg0/bg1/bg2/bg3 are twelve-byte records at these offsets.
    constexpr std::uint32_t offsets[] = {0x08u, 0x14u, 0x20u, 0x2Cu};
    for (int bg = 0; bg < 4; ++bg) {
        if (settings == kScreen + offsets[bg]) return bg;
    }
    return -1;
}

bool is_hyrule_cloud_overlay(gba::GbaBus* bus) {
    // CloudOverlayManager configures BG3 as a screen-block-30, char-block-1
    // alpha-blended texture and scrolls it diagonally. Its 256px map is meant
    // to tile; unlike a room layer, retaining the hardware wrap is authentic.
    const std::uint16_t bg_control = rd16(bus, kScreen + 0x2Cu);
    const std::uint16_t blend_control = rd16(bus, kScreen + 0x66u);
    return (bg_control & 0x1F0Cu) == 0x1E04u &&
           (blend_control & 0x00C8u) == 0x0048u;
}

std::uint16_t hardware_ring_entry(gba::GbaBus* bus, int bg,
                                  int hardware_x, int screen_y) {
    const std::uint16_t bgcnt = bus->io().read16(0x08u + bg * 2u);
    const int hofs = bus->io().read16(0x10u + bg * 4u) & 0x1FFu;
    const int vofs = bus->io().read16(0x12u + bg * 4u) & 0x1FFu;
    const int width_tiles = (bgcnt & 0x4000u) ? 64 : 32;
    const int height_tiles = (bgcnt & 0x8000u) ? 64 : 32;
    const int tile_x = ((hardware_x + hofs) & (width_tiles * 8 - 1)) >> 3;
    const int tile_y = ((screen_y + vofs) & (height_tiles * 8 - 1)) >> 3;
    const int block = (tile_x >> 5) +
        (tile_y >> 5) * (width_tiles >> 5);
    const std::uint32_t offset = ((bgcnt >> 8) & 0x1Fu) * 0x800u +
        static_cast<std::uint32_t>(block) * 0x800u +
        static_cast<std::uint32_t>(
            ((tile_y & 31) * 32 + (tile_x & 31)) * 2);
    const std::uint8_t* vram = bus->vram_ptr();
    return static_cast<std::uint16_t>(vram[offset]) |
        static_cast<std::uint16_t>(vram[offset + 1u] << 8);
}

void resolve_ring_bias(gba::GbaBus* bus) {
    // UpdateScrollVram rotates its 16px-metatile ring one VBlank behind the
    // new HOFS/VOFS phase. Rather than predicting that transient from CPU
    // timing, match a small set of authentic ring entries against the full
    // room map once per frame. This selects the exact block represented by
    // the latched PPU state and costs far less than one scanline's pixels.
    constexpr int biases[] = {0, -16, 16};
    constexpr int probes_x[] = {0, 47, 95, 143, 191, 239};
    constexpr int probes_y[] = {0, 31, 63, 95, 127, 159};
    int best_score = -1;
    int zero_score = -1;
    int best_x = 0;
    int best_y = 0;
    for (int bias_x : biases) {
        for (int bias_y : biases) {
            int score = 0;
            for (int bg = 0; bg < 4; ++bg) {
                const std::uint32_t full_map = g_state.full_map[bg];
                if (!full_map) continue;
                for (int screen_y : probes_y) {
                    const int room_y = g_state.camera_y + screen_y + bias_y;
                    if (room_y < 0 || room_y >= g_state.room_height) continue;
                    for (int hardware_x : probes_x) {
                        const int room_x =
                            g_state.camera_x + hardware_x + bias_x;
                        if (room_x < 0 || room_x >= g_state.room_width)
                            continue;
                        const std::uint32_t index = static_cast<std::uint32_t>(
                            (room_y >> 3) * kFullMapStride + (room_x >> 3));
                        if (rd16(bus, full_map + index * 2u) ==
                            hardware_ring_entry(
                                bus, bg, hardware_x, screen_y)) {
                            ++score;
                        }
                    }
                }
            }
            if (bias_x == 0 && bias_y == 0) zero_score = score;
            if (score > best_score) {
                best_score = score;
                best_x = bias_x;
                best_y = bias_y;
            }
        }
    }
    // Repeated/transparent scenery can produce weak accidental matches.
    // Require a clear multi-probe win before departing from the nominal map.
    const bool confident = best_score >= zero_score + 8;
    g_ring_bias_x = confident ? best_x : 0;
    g_ring_bias_y = confident ? best_y : 0;
    g_bias_best_score = best_score;
    g_bias_zero_score = zero_score;
}

// ── MC-WS-002 seam trace ─────────────────────────────────────────────────
// One CSV row per frame latch, armed by GBARECOMP_WS_CAMTRACE=<path>. Records
// the margin provider's EWRAM-derived camera next to the hardware HOFS/VOFS
// the center 240px is composed from, plus VCOUNT at latch time (WHEN in the
// frame the margin camera was sampled) and the ring-bias resolver decision.
// The margin/center seam is real iff, frame-over-frame, d(camera) diverges
// from d(HOFS/VOFS) or the bias flips while the camera moves smoothly.
void camtrace_frame(gba::GbaBus* bus, int scroll_x, int scroll_y,
                    int origin_x, int origin_y, int shake_x, int shake_y) {
    static std::FILE* f = nullptr;
    static bool tried = false;
    static unsigned long long n = 0;
    if (!tried) {
        tried = true;
        const char* p = std::getenv("GBARECOMP_WS_CAMTRACE");
        if (p && *p) {
            f = std::fopen(p, "w");
            if (f) {
                std::fprintf(f,
                    "n,vcount,cam_x,cam_y,scroll_x,scroll_y,origin_x,origin_y,"
                    "shake_x,shake_y,hofs0,vofs0,hofs1,vofs1,hofs2,vofs2,"
                    "hofs3,vofs3,bias_x,bias_y,bias_best,bias_zero,"
                    "room_w,room_h,maps,cammode\n");
            }
        }
    }
    if (!f) return;
    const unsigned vcount = bus->io().read16(0x006u);
    int hofs[4];
    int vofs[4];
    for (int bg = 0; bg < 4; ++bg) {
        hofs[bg] = bus->io().read16(0x10u + bg * 4u) & 0x1FF;
        vofs[bg] = bus->io().read16(0x12u + bg * 4u) & 0x1FF;
    }
    int maps = 0;
    for (int bg = 0; bg < 4; ++bg)
        if (g_state.full_map[bg]) maps |= 1 << bg;
    std::fprintf(f,
        "%llu,%u,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
        "%d,%d,%d,%d\n",
        n++, vcount, g_state.camera_x, g_state.camera_y, scroll_x, scroll_y,
        origin_x, origin_y, shake_x, shake_y,
        hofs[0], vofs[0], hofs[1], vofs[1], hofs[2], vofs[2],
        hofs[3], vofs[3],
        g_state.ring_bias_x, g_state.ring_bias_y,
        g_bias_best_score, g_bias_zero_score,
        g_state.room_width, g_state.room_height, maps,
        g_camera_used_ewram ? 1 : 0);
    std::fflush(f);
}

void remember_tick(GuestTick tick) {
    const auto* ppu = gbarecomp::active_ppu();
    tick.valid = true;
    tick.frame = ppu ? ppu->frame_count() : 0;
    tick.epoch = g_runtime_state_epoch;
    // Several latches can belong to one frame.
    if (!g_next_tick.valid || g_next_tick.frame != tick.frame ||
        g_next_tick.epoch != tick.epoch)
        g_drawn_tick = g_next_tick;
    g_next_tick = tick;
}

void place_camera() {
    const auto* ppu = gbarecomp::active_ppu();
    const std::uint64_t frame = ppu ? ppu->frame_count() : 0;
    if (frame != g_camera_frame) finished_camera = camera;
    g_camera_frame = frame;
    camera = {};
    const CameraPlan& plan = g_camera_plan;
    if (plan.percent == 100) return;
    const int left = g_state.camera_x + g_state.ring_bias_x;
    const int top = g_state.camera_y + g_state.ring_bias_y;
    const bool drawn = g_drawn_tick.valid &&
        g_drawn_tick.epoch == g_next_tick.epoch &&
        g_drawn_tick.frame + 1u == g_next_tick.frame &&
        g_drawn_tick.camera_x == left && g_drawn_tick.camera_y == top;
    const GuestTick& tick = drawn ? g_drawn_tick : g_next_tick;
    // A quake moves the picture inside a view that follows the steady camera.
    const int steady_left = left - tick.shake_x, steady_top = top - tick.shake_y;
    camera.active = true;
    camera.margin_x = plan.margin_x;
    camera.margin_y = plan.margin_y;
    if (steady_left < 0 || steady_top < 0 ||
        steady_left + 240 > g_state.room_width ||
        steady_top + 160 > g_state.room_height ||
        plan.width > g_state.room_width || plan.height > g_state.room_height) {
        // Between rooms: the plain view, cut from the same larger picture.
        camera.x = -plan.plain_left;
        camera.width = plan.plain_width;
        camera.height = 160;
        return;
    }
    // Never past the picture or the room, whichever ends first.
    const auto place = [](int wanted, int size, int native, int margin,
                          int origin, int room) {
        const int low = std::max(-margin, -origin);
        const int high = std::min(native + margin, room - origin) - size;
        return std::min(std::max(wanted, low), high);
    };
    camera.percent = plan.percent;
    camera.width = plan.width;
    camera.height = plan.height;
    camera.x = place(tick.player_x - steady_left - plan.width / 2, plan.width,
                     240, plan.margin_x, left, g_state.room_width);
    camera.y = place(tick.player_y - 8 - steady_top - plan.height / 2, plan.height,
                     160, plan.margin_y, top, g_state.room_height);
}

void refresh_scanline(gba::GbaBus* bus, int screen_y) {
    if (g_state.bus == bus && g_state.screen_y == screen_y) return;

    const bool new_frame = g_state.bus != bus || screen_y <= g_state.screen_y;
    if (!new_frame) {
        // Guest gameplay updates run during visible scanlines, but the GBA's
        // displayed ring/scroll registers remain latched until VBlank. Keep
        // the authored-margin camera and metadata latched for the same whole
        // frame instead of sampling changing EWRAM on every scanline.
        g_state.screen_y = screen_y;
        return;
    }

    if (++g_obj_x_cache_generation == 0) {
        g_obj_x_cache = {};
        g_obj_x_cache_generation = 1;
    }

    g_state = {};
    g_state.bus = bus;
    g_state.screen_y = screen_y;

    const int bottom_bg = bg_for_settings(rd32(bus, kMapBottom));
    const int top_bg = bg_for_settings(rd32(bus, kMapTop));
    if (bottom_bg >= 0) g_state.full_map[bottom_bg] = kMapDataBottomSpecial;
    if (top_bg >= 0) g_state.full_map[top_bg] = kMapDataTopSpecial;

    const int origin_x = static_cast<int>(rd16(bus, kRoomControls + 0x06u));
    const int origin_y = static_cast<int>(rd16(bus, kRoomControls + 0x08u));
    const int scroll_x = static_cast<std::int16_t>(
        rd16(bus, kRoomControls + 0x0Au));
    const int scroll_y = static_cast<std::int16_t>(
        rd16(bus, kRoomControls + 0x0Cu));
    const int base_camera_x = scroll_x - origin_x;
    const int base_camera_y = scroll_y - origin_y;
    const int shake_x = static_cast<std::int8_t>(
        rd8(bus, kRoomControls + 0x24u));
    const int shake_y = static_cast<std::int8_t>(
        rd8(bus, kRoomControls + 0x25u));
    const int ewram_cam_x = base_camera_x + shake_x;
    const int ewram_cam_y = base_camera_y + shake_y;
    // Use the same latched pixel phase as the native center, without a host
    // accumulator whose initial anchor could differ after load/rewind.
    static const bool use_ewram_cam = [] {
        const char* e = std::getenv("GBARECOMP_WS_CAM_EWRAM");
        return e && *e && *e != '0';
    }();
    const int ref_bg = bottom_bg >= 0 ? bottom_bg : top_bg;
    g_camera_used_ewram = use_ewram_cam || ref_bg < 0;
    if (g_camera_used_ewram) {
        g_state.camera_x = ewram_cam_x;
        g_state.camera_y = ewram_cam_y;
    } else {
        const int hofs = bus->io().read16(0x10u + ref_bg * 4u) & 0x1FF;
        const int vofs = bus->io().read16(0x12u + ref_bg * 4u) & 0x1FF;
        g_state.camera_x = align_camera_phase(ewram_cam_x, hofs);
        g_state.camera_y = align_camera_phase(ewram_cam_y, vofs);
    }
    g_state.room_width = static_cast<int>(
        rd16(bus, kRoomControls + 0x1Eu));
    g_state.room_height = static_cast<int>(
        rd16(bus, kRoomControls + 0x20u));
    if (new_frame) resolve_ring_bias(bus);
    g_state.ring_bias_x = g_ring_bias_x;
    g_state.ring_bias_y = g_ring_bias_y;
    g_state.hud_hide_flags = rd8(bus, kHud + 1u);
    g_state.message_active = (rd8(bus, kMessage) & 0x7Fu) != 0;
    g_state.cloud_overlay = is_hyrule_cloud_overlay(bus);
    GuestTick tick;
    tick.camera_x = ewram_cam_x;
    tick.camera_y = ewram_cam_y;
    tick.shake_x = shake_x;
    tick.shake_y = shake_y;
    tick.player_x = int(rd16(bus, kPlayerEntity + 0x2Eu)) - origin_x;
    tick.player_y = int(rd16(bus, kPlayerEntity + 0x32u)) - origin_y;
    remember_tick(tick);
    place_camera();
    if (new_frame)
        camtrace_frame(bus, scroll_x, scroll_y, origin_x, origin_y,
                       shake_x, shake_y);
}

extern "C" int minish_tilemap_provider(int bg, int hardware_x, int screen_y,
                                        std::uint16_t* out_entry) {
    gba::GbaBus* bus = active_game_bus();
    if (!bus || !out_entry || bg < 0 || bg > 3) return 0;
    refresh_scanline(bus, screen_y);

    const std::uint32_t full_map = g_state.full_map[bg];
    if (!full_map) {
        if (bg == 3 && g_state.cloud_overlay)
            return gba::kWsTilemapKeepWrapped;
        // UI and other non-room layers have no authored continuation. Returning
        // false makes only their expanded-margin pixels transparent instead of
        // repeating the 256px hardware ring.
        return gba::kWsTilemapUnavailable;
    }

    // Fail closed while a room is absent/loading or if guest state is outside
    // the format's 64x64-metatile maximum.
    if (g_state.room_width <= 0 || g_state.room_width > 1024 ||
        g_state.room_height <= 0 || g_state.room_height > 1024) {
        return gba::kWsTilemapUnavailable;
    }

    const int room_x = g_state.camera_x + hardware_x + g_state.ring_bias_x;
    const int room_y = g_state.camera_y + screen_y + g_state.ring_bias_y;
    if (room_x < 0 || room_y < 0 ||
        room_x >= g_state.room_width || room_y >= g_state.room_height) {
        return gba::kWsTilemapUnavailable;
    }

    const std::uint32_t index = static_cast<std::uint32_t>(
        (room_y >> 3) * kFullMapStride + (room_x >> 3));
    *out_entry = rd16(bus, full_map + index * 2u);
    return gba::kWsTilemapReplace;
}

extern "C" int minish_hud_bg_x_provider(int bg, int output_x, int screen_y,
                                         int* out_hardware_x) {
    if (!out_hardware_x || bg != 0) return 0;
    if (screen_y < 8 || (screen_y >= 32 && screen_y < 128)) return 0;
    gba::GbaBus* bus = active_game_bus();
    // Native pause/map pages reuse HUD graphics. Keep their complete native
    // composition centered instead of relocating pieces of menu text.
    if (!bus || rd8(bus, 0x03001002u) != 2u || rd8(bus, 0x03001004u) != 2u)
        return 0;
    refresh_scanline(bus, screen_y);
    if (g_state.message_active) return 0;

    const int left = static_cast<int>(g_ws_extra_left);
    const int right = static_cast<int>(g_ws_extra_right);
    const int extra = left + right;
    const int hide_flags = g_state.hud_hide_flags;
    const bool hearts = (hide_flags & 0x10) == 0 &&
        screen_y >= 8 && screen_y < 32;
    const bool keys = (hide_flags & 0x80) == 0 &&
        screen_y >= 128 && screen_y < 144;
    const bool rupees = (hide_flags & 0x40) == 0 &&
        screen_y >= 144 && screen_y < 160;
    // Exact DE1.4 adds the ones glyph in the final native tile column.
    const int rupee_end = definitive14_active() ? 240 : 232;

    // Hearts and the sword charge bar occupy BG0 rows 1..3, columns 0..11:
    // keep their distance from the physical left edge. A narrow margin holds
    // only part of them; the rest continues over the native columns.
    if (hearts && left > 0 && output_x < 96) {
        *out_hardware_x = output_x;
        return 1;
    }
    // Dungeon keys use rows 16..17; rupees use rows 18..19. Preserve their
    // distance from the physical right edge at every view width.
    const int right_x = output_x - extra;
    if (right > 0 && ((keys && right_x >= 200 && right_x < 232) ||
                      (rupees && right_x >= 192 && right_x < rupee_end))) {
        *out_hardware_x = right_x;
        return 1;
    }
    // The expanded renderer normally centers the complete native BG0. Once a
    // HUD region has an edge-anchored copy, suppress that centered source so
    // the player never sees both versions at once.
    const int native_x = output_x - left;
    if ((left > 0 && hearts && native_x >= 0 && native_x < 96) ||
        (right > 0 && keys && native_x >= 200 && native_x < 232) ||
        (right > 0 && rupees && native_x >= 192 && native_x < rupee_end))
        return -1;
    return 0;
}

int signed_oam_y(std::uint16_t attr0) {
    int y = attr0 & 0xFFu;
    return y >= 160 ? y - 256 : y;
}

int distance(int a, int b) {
    const int d = a - b;
    return d < 0 ? -d : d;
}

bool world_entity_anchor(gba::GbaBus* bus, std::uint32_t entity,
                         EntityAnchor* out) {
    const unsigned kind = rd8(bus, entity + 0x08u);
    const unsigned flags = rd8(bus, entity + 0x10u);
    const unsigned draw = rd8(bus, entity + 0x18u) & 3u;
    if (kind == 0 || kind > 9 || (flags & 0x10u) != 0 || draw == 0)
        return false;

    const int entity_x = static_cast<std::int16_t>(rd16(bus, entity + 0x2Eu));
    const int entity_y = static_cast<std::int16_t>(rd16(bus, entity + 0x32u));
    const int entity_z = static_cast<std::int16_t>(rd16(bus, entity + 0x36u));
    const int scroll_x = static_cast<std::int16_t>(
        rd16(bus, kRoomControls + 0x0Au));
    const int scroll_y = static_cast<std::int16_t>(
        rd16(bus, kRoomControls + 0x0Cu));
    const int offset_x = static_cast<std::int8_t>(rd8(bus, entity + 0x62u));
    const int offset_y = static_cast<std::int8_t>(rd8(bus, entity + 0x63u));
    *out = {entity_x - scroll_x + offset_x,
            entity_y - scroll_y - entity_z + offset_y,
            rd16(bus, entity + 0x60u) & 0x3FFu,
            rd8(bus, entity + 0x1Au) & 0x0Fu};
    return true;
}

extern "C" int minish_hud_obj_x_provider(int oam_index, std::uint16_t attr0,
                                          std::uint16_t attr1,
                                          std::uint16_t attr2, int* out_x) {
    gba::GbaBus* bus = active_game_bus();
    if (!bus || !out_x || (rd8(bus, kMessage) & 0x7Fu) != 0 ||
        rd8(bus, 0x03001002u) != 2u || rd8(bus, 0x03001004u) != 2u)
        return 0;

    ObjXCacheEntry* cache = oam_index >= 0 && oam_index < 128
        ? &g_obj_x_cache[static_cast<std::size_t>(oam_index)] : nullptr;
    if (cache && cache->generation == g_obj_x_cache_generation &&
        cache->attr0 == attr0 && cache->attr1 == attr1 &&
        cache->attr2 == attr2) {
        if (cache->action > 0) *out_x = cache->out_x;
        return cache->action;
    }
    auto finish = [&](int action, int x, int y = 0) {
        if (action > 0) *out_x = x;
        if (cache) {
            cache->attr0 = attr0;
            cache->attr1 = attr1;
            cache->attr2 = attr2;
            cache->out_x = x;
            cache->out_y = y;
            cache->action = action;
            cache->scale = 0;
            cache->generation = g_obj_x_cache_generation;
        }
        return action;
    };

    const int raw_x = attr1 & 0x1FFu;
    const int raw_y = signed_oam_y(attr0);
    const unsigned tile = attr2 & 0x3FFu;
    for (int index = 0; index < 24; ++index) {
        const std::uint32_t element = kHud + kHudElementsOffset +
            static_cast<std::uint32_t>(index * kHudElementSize);
        const std::uint8_t flags = rd8(bus, element);
        if ((flags & 3u) != 3u) continue;  // allocated and currently drawn

        const unsigned type = rd8(bus, element + 1u);
        const bool right_hud = type <= 5u || type == 9u || type == 10u;
        const bool left_hud = type >= 6u && type <= 8u;
        if (!right_hud && !left_hud) continue;

        const unsigned base_tile = rd16(bus, element + 0x1Au) & 0x3FFu;
        const unsigned num_tiles = rd8(bus, element + 0x19u);
        // The three button elements use a shared dynamic tile allocation and
        // report numTiles=0 even while DrawDirect emits their OAM pieces.
        // Position matching keeps the conservative fallback span tied to the
        // active element instead of treating every early OAM entry as HUD.
        const unsigned tile_span = num_tiles != 0 ? num_tiles : 0x20u;
        if (((tile - base_tile) & 0x3FFu) >= tile_span)
            continue;

        const int element_x = static_cast<std::int16_t>(
            rd16(bus, element + 0x0Cu));
        const int element_y = static_cast<std::int16_t>(
            rd16(bus, element + 0x0Eu));
        if (distance(raw_x, element_x) > 32 ||
            distance(raw_y, element_y) > 32) {
            continue;
        }

        if (camera.active) {
            const int x=camera.x+(right_hud ? camera.width-camera.world(240-raw_x) : camera.world(raw_x));
            const int y=camera.y+(element_y>=128 ? camera.height-camera.world(160-raw_y) : camera.world(raw_y));
            finish(gba::kWsObjScreenSpace,x,y);
            if (cache) cache->scale=camera.world(256);
            return gba::kWsObjScreenSpace;
        }
        const int x = raw_x + (right_hud
            ? static_cast<int>(g_ws_extra_right)
            : -static_cast<int>(g_ws_extra_left));
        const int y = raw_y + (element_y >= 128
            ? static_cast<int>(g_extra_bottom) : -static_cast<int>(g_extra_top));
        return finish(gba::kWsObjScreenSpace, x, y);
    }

    // World OBJ X is stored as unsigned 9-bit OAM. Native hardware interprets
    // 256..511 as off-left, which aliases authored objects that are genuinely
    // at X >= 256 in the expanded right margin. Match OAM pieces to live world
    // entities and take the coordinate that belongs to the entity's actual
    // camera-relative anchor (minish_object_anchor.h).
    ObjectAnchorMatch match(
        {raw_x, raw_y, tile, static_cast<unsigned>(attr2 >> 12)},
        {static_cast<int>(g_ws_extra_left), static_cast<int>(g_ws_extra_right),
         (g_extra_top | g_extra_bottom) != 0});
    const auto consider = [&](std::uint32_t entity) {
        EntityAnchor anchor;
        if (world_entity_anchor(bus, entity, &anchor)) match.consider(anchor);
    };
    consider(kPlayerEntity);
    for (int index = 0; index < 7; ++index)
        consider(kAuxPlayerEntities +
                 static_cast<std::uint32_t>(index * kEntitySize));
    for (int index = 0; index < 72; ++index)
        consider(kEntities + static_cast<std::uint32_t>(index * kEntitySize));
    if (match.matched()) return finish(1, match.x(), match.y());
    return finish(0, 0);
}


// The room's edge in the margins. The game parks characters just outside it
// (Zelda waits there after leaving Link's house), where the hardware screen
// ended. Same bounds as the room tiles above.
extern "C" int minish_world_bounds_provider(int screen_y, int* left, int* right) {
    gba::GbaBus* bus = active_game_bus();
    if (!bus || !left || !right || rd8(bus, 0x03001002u) != 2u ||
        rd8(bus, 0x03001004u) != 2u)
        return 0;
    refresh_scanline(bus, screen_y);
    if (g_state.room_width <= 0 || g_state.room_width > 1024 ||
        g_state.room_height <= 0 || g_state.room_height > 1024)
        return 0;
    const int room_y = g_state.camera_y + screen_y + g_state.ring_bias_y;
    *left = -(g_state.camera_x + g_state.ring_bias_x);
    *right = room_y >= 0 && room_y < g_state.room_height
        ? *left + g_state.room_width : *left;
    return 1;
}

extern "C" int minish_obj_y_provider(int index, std::uint16_t a0,
                                     std::uint16_t a1, std::uint16_t a2, int* out) {
    if (!out || index < 0 || index >= 128) return 0;
    int unused = 0;
    if (minish_hud_obj_x_provider(index, a0, a1, a2, &unused) <= 0) return 0;
    *out = g_obj_x_cache[static_cast<std::size_t>(index)].out_y;
    return 1;
}

extern "C" int minish_hud_xy_provider(int bg, int x, int y, int* sx, int* sy) {
    if (bg != 0 || !sx || !sy) return 0;
    auto* bus = active_game_bus();
    if (!bus) return 0;
    refresh_scanline(bus, y);
    if (g_state.message_active) return 0;
    const int left = static_cast<int>(g_ws_extra_left);
    const int right = static_cast<int>(g_ws_extra_right);
    const int top = static_cast<int>(g_extra_top);
    const int bottom = static_cast<int>(g_extra_bottom);
    const unsigned flags = g_state.hud_hide_flags;
    if (camera.active) return zoomed_hud(camera, flags, x, y, sx, sy);
    // The XY hook receives native-relative X; corner samples borrow the
    // unchanged native HUD, including its source window masks.
    if (top && y + top >= 8 && y + top < 32 &&
        hud_sample(x + left, y + top, flags)) {
        *sx = x + left; *sy = y + top; return 1;
    }
    if (bottom && y - bottom >= 128 &&
        hud_sample(x - right, y - bottom, flags)) {
        *sx = x - right; *sy = y - bottom; return 1;
    }
    int old_x = 0;
    const int action = minish_hud_bg_x_provider(bg, x + left, y, &old_x);
    if (((top && y < 32) || (bottom && y >= 128)) &&
        (hud_sample(x, y, flags) || (action > 0 && hud_sample(old_x, y, flags))))
        return -1;
    if (action > 0) { *sx = old_x; *sy = y; }
    return action;
}

// How far one answer of the tilemap and HUD hooks above holds.
extern "C" int minish_bg_span_provider(int bg, int x, int y, int* columns, int* rows) {
    auto* bus = active_game_bus();
    if (!bus || !columns || !rows || bg < 0 || bg > 3) return 0;
    refresh_scanline(bus, y);
    *columns = *rows = HudBands::kFar;
    if (bg == 0 && !g_state.message_active) {
        const HudBands bands = camera.active ? HudBands::zoomed(camera)
            : HudBands::margins(static_cast<int>(g_ws_extra_left), static_cast<int>(g_ws_extra_right),
                                static_cast<int>(g_extra_top), static_cast<int>(g_extra_bottom));
        if (!bands.span(x, y, columns, rows)) return 0;
    }
    // Without a room map the tilemap hook has one answer for the whole layer.
    if (!g_state.full_map[bg] || g_state.room_width <= 0 || g_state.room_width > 1024 ||
        g_state.room_height <= 0 || g_state.room_height > 1024) return 1;
    // One map tile inside the room, or everything up to it from outside.
    const auto limit = [](int at, int size, int* run) {
        if (at < 0) *run = std::min(*run, -at);
        else if (at < size) *run = std::min({*run, 8 - (at & 7), size - at});
    };
    limit(g_state.camera_x + x + g_state.ring_bias_x, g_state.room_width, columns);
    limit(g_state.camera_y + y + g_state.ring_bias_y, g_state.room_height, rows);
    return 1;
}

}  // namespace

void install_extended_view(std::uint32_t, std::uint32_t) {
    g_state = {};
    g_ring_bias_x = 0;
    g_ring_bias_y = 0;
    g_bus = nullptr;
    g_obj_x_cache = {};
    g_obj_x_cache_generation = 1;
    camera = finished_camera = {};
    g_camera_plan = {};
    g_next_tick = {};
    g_drawn_tick = {};
    gba::g_ws_tilemap_provider = &minish_tilemap_provider;
    gba::g_ws_bg_span_provider = &minish_bg_span_provider;
    gba::g_ws_authored_margin_layers = 1;
    gba::g_ws_bg_x_provider = &minish_hud_bg_x_provider;
    gba::g_ws_bg_x_provider_layers = 1u << 0;
    gba::g_ws_obj_attr_x_provider = &minish_hud_obj_x_provider;
    gba::g_ws_obj_world_bounds_provider = &minish_world_bounds_provider;
    g_runtime_thumb_alu_imm_override = &minish_view_alu_immediate;
    gba::g_rom_read32_override = &minish_view_rom_read32;
    std::fprintf(stderr,
        "[minish:view] authentic room-map margin source enabled\n");
}

}  // namespace minish

namespace minish {
void configure_scene_presentation(gbarecomp::RunOptions& options) {
    options.presentation_request = [](gbarecomp::RunOptions::PresentationRequest* request) {
        if (!request) return;
        request->native_view = native_scene();
        request->anchor_top = request->native_view;
        auto* bus=active_game_bus();
        request->camera_active=!request->native_view && bus &&
            rd8(bus,0x03001004u)==2 && !rd8(bus,0x030010a8u) &&
            !rd8(bus,0x0300400bu) && !rd32(bus,0x0300401cu) && !(rd8(bus,kMessage)&0x7fu);
        if(request->camera_active) {
            request->camera_width_limit=std::min<int>(rd16(bus,kRoomControls+0x1eu),240+gba::GbaPpu::kMaxExtraX);
            request->camera_height_limit=std::min<int>(rd16(bus,kRoomControls+0x20u),160+gba::GbaPpu::kMaxExtraY);
        }
    };
    if (!options.camera_zoom_feature) return;
    options.camera_view=[](gbarecomp::ViewGeometry* geometry,int level,
                            gbarecomp::RunOptions::CameraView* view) {
        const CameraPlan plain{100,0,0,0,0,int(geometry->extra_left),int(geometry->width)};
        g_camera_plan=plain;
        auto* bus=active_game_bus();
        const int room_w=bus ? rd16(bus,kRoomControls+0x1eu) : 0;
        const int room_h=bus ? rd16(bus,kRoomControls+0x20u) : 0;
        const int w=(int(geometry->width)*100+level/2)/level;
        const int h=(160*100+level/2)/level;
        // Cover the largest one-sided margin. Walking into a room edge
        // moves only the source rectangle, never the captured frame stride.
        const int mx=std::max(1,w-240),my=std::max(1,h-160);
        if (level==100 || !bus || w>room_w || h>room_h ||
            mx>int(gba::GbaPpu::kMaxExtraX) || my>int(gba::GbaPpu::kMaxExtraY)) {
            camera={};
            return;
        }
        geometry->extra_left=geometry->extra_right=mx;
        geometry->extra_top=geometry->extra_bottom=my;
        geometry->width=240+2*mx;
        geometry->height=160+2*my;
        g_camera_plan={level,w,h,mx,my,plain.plain_left,plain.plain_width};
        const auto matches=[&](const FieldCamera& view) {
            return view.active && view.margin_x==mx && view.margin_y==my &&
                (view.percent==100 || view.percent==level);
        };
        const auto* ppu=gbarecomp::active_ppu();
        const bool next_started=ppu && ppu->frame_count()==g_camera_frame &&
            ppu->vcount()<gba::GbaPpu::kLinesVisible;
        FieldCamera shown=next_started ? finished_camera : camera;
        // A new zoom level has no finished picture yet; it is drawn again from
        // this moment.
        if (!matches(shown)) {
            g_state.bus=nullptr;
            refresh_scanline(bus,-my);
            shown=finished_camera=camera;
        }
        *view={mx+shown.x,my+shown.y,shown.width,shown.height};
    };
}

void update_extended_view(const gbarecomp::ExtendedViewFrameInfo* frame) {
    if (!frame) return;
    g_extra_top = frame->extra_top;
    g_extra_bottom = frame->extra_bottom;
    const bool vertical = (g_extra_top | g_extra_bottom) != 0;
    if (g_state_epoch != frame->state_epoch) {
        g_state_epoch = frame->state_epoch;
        g_state.bus = nullptr;
    }
    if (!g_runtime_bus_read_override || g_runtime_bus_read_override == &minish_clip_read)
        g_runtime_bus_read_override = vertical ? &minish_clip_read : nullptr;
    gba::g_ws_bg_x_provider = vertical ? nullptr : &minish_hud_bg_x_provider;
    gba::g_ws_bg_xy_provider = vertical ? &minish_hud_xy_provider : nullptr;
    gba::g_ws_bg_xy_provider_layers = 1u;
    gba::g_ws_obj_attr_y_provider = vertical ? &minish_obj_y_provider : nullptr;
    gba::g_ws_obj_scale_provider = g_camera_plan.percent==100 ? nullptr : +[](int index)->unsigned {
        const auto& cached=g_obj_x_cache[static_cast<std::size_t>(index)];
        return cached.generation==g_obj_x_cache_generation ? cached.scale : 0u;
    };
}
}  // namespace minish
