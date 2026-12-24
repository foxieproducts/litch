#include "modules/settings_registry.hpp"
#include "modules/detail/settings_snapshot_layout.hpp"

#include <cstdint>

#include "hardware/lis2dw12_settings.hpp"
#include "hardware/usb_cc_sense.hpp"
#include "modules/hint_thinking_style_setting.hpp"
#include "modules/light_square_appearance.hpp"
#include "modules/settle_animation_setting.hpp"
#include "modules/takeback_grace_setting.hpp"

namespace modules::settings_registry {
namespace {

static constexpr const char* const BOOT_DISPLAY_VALUES[] = {"fox", "artwork", "off"};
static constexpr const char* const PROMOTION_MODE_VALUES[] = {"queen", "choose"};
static constexpr const char* const HINT_THINKING_STYLE_VALUES[] = {
    "foxie_sweep", "player_clockwise", "none", "beachball", "cauldron_brewing",
};

static constexpr const char* const TURN_ANIM_STYLE_VALUES[] = {
    "active_end_only",
    "active_end_pingpong_sides",
    "both_ends",
    "side_middle_band",
    "away_from_active_end",
    "none",
};

static constexpr const char* const CHECKMATE_ANIM_STYLE_VALUES[] = {
    "fireworks",
    "fire-lob",
    "ripple-bloom",
    "winner-sweep",
    "winner-constellation",
};

static constexpr const char* const MOVE_CONFIRM_VALUES[] = {
    "settle_2s",
    "settle_5s",
    "press_circle_to_confirm",
    "no_settling",
};

static constexpr const char* const SETTLE_ANIM_STYLE_VALUES[] = {
    "landing_flash",
    "mini_orbit",
    "ripple",
    "none",
    "rainbow_orbit",
};

static constexpr const char* const SLEEP_TIMEOUT_VALUES[] = {
    "5m",
    "30m",
    "60m",
    "disabled",
};

static constexpr const char* const MOTION_WAKE_MODE_VALUES[] = {
    "motion",
    "tap",
    "motion_and_tap",
};

static constexpr const char* const LIGHT_SQUARE_MODE_VALUES[] = {
    "white",
    "color",
};

using schema::FLAGS_INTERNAL_PERSISTED;
using schema::FLAGS_PERSISTED;
using schema::FLAGS_VISIBLE_MUST_SAVE;
using schema::FLAGS_VISIBLE_PERSISTED;

static constexpr fxc::SettingDescriptor SETTINGS[] = {
#define LITCH_REGISTER_SETTING(...) fxc::SettingDescriptor(__VA_ARGS__)
#include "modules/detail/settings_catalog.inc"
#undef LITCH_REGISTER_SETTING
};

// Bind the compiled descriptors (including their real flags) to the per-instance cache.
static_assert(schema::MeasureSnapshot(SETTINGS) == schema::SNAPSHOT);

static constexpr size_t SETTINGS_COUNT = sizeof(SETTINGS) / sizeof(SETTINGS[0]);

} // namespace

const fxc::SettingDescriptor* EnumerateAll(size_t& outCount) {
    outCount = SETTINGS_COUNT;
    return SETTINGS;
}

} // namespace modules::settings_registry
