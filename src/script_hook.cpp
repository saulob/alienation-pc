#include "script_hook.h"
#include "unx/cheat_listener.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "aln_cheats.h"
#include "aln_move_speed.h"
#include "aln_noclip.h"
#include "runtime_cheats.h"
#include "runtime_hosting.h"
#include "runtime_invasion.h"

namespace {

using aln::cheats::Cheat;

// Bytecode header words.
enum : size_t { kMagicWord = 0, kCodeBaseWord = 5, kCodeSizeWord = 6, kNameCountWord = 7, kNameTableWord = 8,
                kNameTotalWord = 9, kHeaderWords = 10 };
constexpr uint32_t kMagic = 0x214e0403u;
constexpr char kPlayerMachine[] = "AN.Player.Player_Character";

constexpr uint32_t kStateMachineHash = 0x4d8a5b4cu;
constexpr uint32_t kHealthComponentHash = 0x6314b388u;
constexpr uint32_t kHitpointsHash = 0x8f3258f9u;
constexpr uint32_t kRushCooldownTimerHash = 0x1e310d11u;
constexpr uint32_t kOwnerHash = 0x00d206deu;
constexpr uint32_t kChargesHash = 0x15e7b4e5u;
constexpr uint32_t kCurrentAmmoHash = 0x79802f52u;
constexpr uint32_t kAbilityStateHash = 0x8c8a842bu;
constexpr uint32_t kChargePhaseHash = 0x0c0b6f50u;
constexpr uint32_t kBulletsPerChargeHash = 0x91656802u;
constexpr uint32_t kReplenishRateHash = 0xb47374c2u;
constexpr uint32_t kReloadPhaseHash = 0xc5ed1f72u;
constexpr char kAbilityCharging[] = "charging";
constexpr uint32_t kLocalPlayerHash = 0x66a45c0fu;
constexpr uint32_t kPlayerIdxHash = 0x3e8d78ddu;
constexpr uint32_t kInvisibleHash = 0x5651b35fu;
constexpr uint32_t kArmorHash = 0xbe6dbdf4u;
constexpr uint32_t kUpgradeLevelHash = 0xe0b744b0u;
constexpr uint32_t kActivePointsHash = 0x822f07ecu;
constexpr uint32_t kPassivePointsHash = 0x65127afbu;
constexpr uint32_t kPlayerDataHash = 0xa894e9a4u;
constexpr uint32_t kStatsHash = 0xf5086742u;
constexpr uint32_t kCumulativeXpHash = 0x1a1232b0u;
constexpr uint32_t kMoneyHash = 0xd80e3428u;
constexpr uint32_t kPocketMultiplierHash = 0x2cdfb381u;
constexpr uint32_t kPocketMultiplierMaxHash = 0xdcd16402u;
constexpr uint32_t kPocketMultiplierIsMaxHash = 0xbcab3081u;
constexpr uint32_t kUsePocketHash = 0x8ec68b15u;
constexpr uint32_t kTagHash = 0x39f744e4u;
constexpr uint32_t kFromHash = 0xba6db29cu;
constexpr uint32_t kMinHitpointsHash = 0xfae020e2u;
constexpr char kEnemyTag[] = "alien";
constexpr uint32_t kWallhackHash = 0xebbe661fu;
constexpr uint32_t kWallhackMarkerHash = 0x9c194c7du;
// The free-movement speed ramp (unnamed in the string table): read where the marker store's verified window reads it.
constexpr uint32_t kFreeMoveRampHash = 0x97ac9451u;
constexpr uint32_t kToggleWallhackHash = 0x68711060u;
constexpr uint32_t kPosHash = 0x4cf50319u;
constexpr uint32_t kMoveSpeedHash = 0x1e81309cu;
constexpr uint32_t kAliveHash = 0xed0efa3bu;
constexpr uint32_t kIsRushingHash = 0xcfca0096u;
constexpr uint32_t kHitHash = 0x42355e4eu;
constexpr uint32_t kHitPosHash = 0x5caa101au;
constexpr uint32_t kRigidbodyHash = 0xe969be1eu;
constexpr uint32_t kTransformHash = 0x40e9eadcu;
constexpr uint32_t kScriptedFlags[] = {
    0xcea366b1u, // in_vehicle
    0xfd0b21c8u, // is_climbing
    0x4d7d5e2au, // is_vaulting
    0xc3b99de5u, // is_grabbed
    0xcadd8266u, // is_ragdolling
    0x209af17du, // drop_pod_respawning
    0x1fb5927au, // teleporting_in
};

constexpr struct {
    uint32_t hash;
    const char *name;
} kFields[] = {{kStateMachineHash, "state_machine"},
               {kHealthComponentHash, "_health"},
               {kHitpointsHash, "hitpoints"},
               {kRushCooldownTimerHash, "rush_cooldown_timer"},
               {kOwnerHash, "owner"},
               {kChargesHash, "_charges"},
               {kCurrentAmmoHash, "current_ammo"},
               {kAbilityStateHash, "state"},
               {kChargePhaseHash, "charge_phase"},
               {kBulletsPerChargeHash, "bullets_per_charge"},
               {kReplenishRateHash, "ammo_replenish_rate"},
               {kReloadPhaseHash, "reload_phase"},
               {kLocalPlayerHash, "is_local_player"},
               {kPlayerIdxHash, "player_idx"},
               {kArmorHash, "_armor"},
               {kUpgradeLevelHash, "upgrade_level"},
               {kActivePointsHash, "active_points"},
               {kPassivePointsHash, "passive_points"},
               {kPlayerDataHash, "player_data"},
               {kStatsHash, "stats"},
               {kCumulativeXpHash, "cumulative_xp"},
               {kMoneyHash, "_money"},
               {kPocketMultiplierHash, "pocket_multiplier"},
               {kPocketMultiplierMaxHash, "pocket_multiplier_max"},
               {kPocketMultiplierIsMaxHash, "pocket_multiplier_is_max"},
               {kUsePocketHash, "use_pocket"},
               {kTagHash, "tag"},
               {kFromHash, "from"},
               {kMinHitpointsHash, "min_hitpoints"},
               {kWallhackHash, "wallhack"},
               {kWallhackMarkerHash, "wallhack_marker_pos"},
               {kToggleWallhackHash, "player_toggle_wallhack"},
               {kPosHash, "pos"},
               {kMoveSpeedHash, "move_speed"},
               {kAliveHash, "alive"},
               {kIsRushingHash, "is_rushing"},
               {kScriptedFlags[0], "in_vehicle"},
               {kScriptedFlags[1], "is_climbing"},
               {kScriptedFlags[2], "is_vaulting"},
               {kScriptedFlags[3], "is_grabbed"},
               {kScriptedFlags[4], "is_ragdolling"},
               {kScriptedFlags[5], "drop_pod_respawning"},
               {kScriptedFlags[6], "teleporting_in"},
               {kHitHash, "hit"},
               {kHitPosHash, "hit_pos"},
               {kRigidbodyHash, "rigidbody"},
               {kTransformHash, "transform"}};

constexpr ScriptSite kEu100Sites[] = {
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x16fb6fu, 0x14, 48, "fb16000002010b010c02021e00051788b314630b0011f958328f0b03220b0111e220e0fa0b02117f08b79e1faf000b0114f958328f17dc5b"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x197de6u, 0x14, 28, "f47c190000030b0711e220e0fa0b0811f958328f0b032a1f19000b0814f958328f0b0911"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x198680u, 0x14, 40, "3086190000040f010b0d11e220e0fa0b0e11f958328f05000000000b080d011f19002a1f19000b0e14f958328f0b050b"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x199f46u, 0x14, 8, "58328f0b012a0b0314f958328f1b089f"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x194691u, 0x19, 8, "85930b01230b022519110d311e050000"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x194d58u, 0x19, 8, "85930b01230b022519110d311e380001"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x194d82u, 0x19, 8, "3f170d29665c2a2819110d311e380001"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x194d8fu, 0x19, 8, "38000117d4c2fe2519110d311e380002"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x093dccu, 0x14, 24, "0038000317e5b4e71517e5b4e71511522f80790b032a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x490094u, 0x14, 40, "1b55ec48000002040e010b000b020c04021e000317e5b4e71517e5b4e71511522f80790b042a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x0d9805u, 0x14, 40, "1bb8920d000002040e010b000b020c04021e000317e5b4e71517e5b4e71511522f80790b042a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x515015u, 0x14, 24, "5100000317e5b4e71517e5b4e71511522f80790b032a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MOVE_SPEED, 0x17e06au, 0x0b, 10, "11219a0f522a1f0e00280b030c03021e0001"},
    {SCRIPT_ACTION_COOLDOWN_GRENADE, 0x19b0a9u, 0x0b, 12, "11c27473b428050000c842240b01021ca6b11900"},
    {SCRIPT_ACTION_COOLDOWN_ABILITY, 0x17ce10u, 0x11, 4, "00020b0111506f0b0c050000803f2c"},
    {SCRIPT_ACTION_LEVEL_CHECK, 0x190275u, 0x30, 2, "0b01300e011c6b051900000306000b02"},
    {SCRIPT_ACTION_XP_TICK, 0x192592u, 0x00, 17, "3a00010600000117213054111c400119000002"},
    {SCRIPT_ACTION_POINTS_PLAYER, 0x17048au, 0x06, 10, "0b010c03021e00200600060006003c02"},
    {SCRIPT_ACTION_POINTS_MENU, 0x28b2e7u, 0x06, 14, "09e3b228001bd8b12800002006000600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x03dc5fu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c87dd0300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x05e82bu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c53e90500"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0706dau, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c02080700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0cee88u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cb0ef0c00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0e6f72u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c9a700e00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x13edd5u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cfdee1300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x15e3f0u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c18e51500"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x200d85u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cad0e2000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x21bb94u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cbcbc2100"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x269019u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c41912600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4c0358u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c80044c00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4f7388u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cb0744f00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5090a6u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cce915000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x52247eu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1ca6255200"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5743b4u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cdc445700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5d0a44u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c6c0b5d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5e0a04u, 0x14, 0, "14f958328f0b050b161400a297901851451d3412f65adf0e06002f1c2c0b5e00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5fed2cu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c54ee5f00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x624b80u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1ca84c6200"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x635b53u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c7b5c6300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x6490e0u, 0x14, 0, "14f958328f0b050b161400a297901851451d3412f65adf0e06002f1c08926400"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x65cd06u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c2ece6500"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x667773u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c9b786600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x688a21u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c498b6800"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x6b5a09u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c315b6b00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x6d0aa2u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cca0b6d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x710461u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c89057100"},
    {SCRIPT_ACTION_NOCLIP_TOGGLE, 0x19c6c7u, 0x1c, 10, "18d6a5fedd10601071681cd5c71900"},
    {SCRIPT_ACTION_NOCLIP_TOGGLE, 0x19c7feu, 0x1d, 10, "18d6a5fedd10601071681dccc61900"},
    {SCRIPT_ACTION_NOCLIP_PLACE, 0x19c718u, 0x19, 10, "811e28175194ac972822197d4c199c1772a93aa511deb6d6d5"},
    {SCRIPT_ACTION_NOCLIP_GROUND, 0x19c753u, 0x1c, 7, "0b00114e5e35421c59c71900"},
    {SCRIPT_ACTION_NOCLIP_ENTRY, 0x19c6d5u, 0x1c, 9, "0002171f66beeb042c1cdbc61900"},
    {SCRIPT_ACTION_NOCLIP_RESUME, 0x19c6ccu, 0x00, 0, "0002171f66beeb042c1cdbc61900"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x19c6ceu, 0x17, 2, "0002171f66beeb042c1cdbc61900"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x19c6d3u, 0x04, 7, "0002171f66beeb042c1cdbc61900"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x19c6d4u, 0x2c, 8, "0002171f66beeb042c1cdbc61900"},
    {SCRIPT_ACTION_STEALTH, 0x18c1e2u, 0x14, 8, "be06002f00010b03145fb351560b"},
};
constexpr ScriptSite kEu106Sites[] = {
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1ac29bu, 0x14, 48, "c21a000002010b010c02021e00051788b314630b0011f958328f0b03220b0111e220e0fa0b02117f08b79e1fb0000b0114f958328f17dc5b"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1d5a52u, 0x14, 28, "60591d0000030b0711e220e0fa0b0811f958328f0b032a1f19000b0814f958328f0b0911"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1d623du, 0x14, 40, "ed611d0000040f010b0d11e220e0fa0b0e11f958328f05000000000b080d011f19002a1f19000b0e14f958328f0b050b"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1d82f3u, 0x14, 8, "58328f0b012a0b0314f958328f1bb582"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x1d24bfu, 0x19, 8, "85930b01230b022519110d311e050000"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x1d2b86u, 0x19, 8, "85930b01230b022519110d311e380001"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x1d2bb0u, 0x19, 8, "3f170d29665c2a2819110d311e380001"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x1d2bbdu, 0x19, 8, "38000117d4c2fe2519110d311e380002"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x0aa0abu, 0x14, 24, "0038000317e5b4e71517e5b4e71511522f80790b032a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x2ea46bu, 0x14, 40, "1b2c902e000002040e010b000b020c04021e000317e5b4e71517e5b4e71511522f80790b042a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x0f43a9u, 0x14, 40, "1b433e0f000002040e010b000b020c04021e000317e5b4e71517e5b4e71511522f80790b042a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x378dc7u, 0x14, 24, "3700000317e5b4e71517e5b4e71511522f80790b032a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MOVE_SPEED, 0x1bb03bu, 0x0b, 10, "11219a0f522a1f0e00280b030c03021e0001"},
    {SCRIPT_ACTION_COOLDOWN_GRENADE, 0x1d95dcu, 0x0b, 12, "11c27473b428050000c842240b01021cd9961d00"},
    {SCRIPT_ACTION_COOLDOWN_ABILITY, 0x1b9bafu, 0x11, 4, "00020b0111506f0b0c050000803f2c"},
    {SCRIPT_ACTION_LEVEL_CHECK, 0x1cde8cu, 0x30, 2, "0b01300e011c31e21c00000306000b02"},
    {SCRIPT_ACTION_XP_TICK, 0x1d02fbu, 0x00, 17, "3a00010600000117213054111c57dd1c000002"},
    {SCRIPT_ACTION_POINTS_PLAYER, 0x1acc50u, 0x06, 8, "0c03021e00200600060006003c020601"},
    {SCRIPT_ACTION_POINTS_MENU, 0x294505u, 0x06, 9, "1be643290000200600060006003c020601"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x048b29u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c518c0400"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x06d44du, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c75d50600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x07feadu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cd5ff0700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0e9106u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c2e920e00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x102084u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cac211000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x17b0a8u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cd0b11700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x19b9c4u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cecba1900"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x1fbc54u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c7cbd1f00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x217b99u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cc17c2100"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x270f1bu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c43102700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x31e76eu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c96e83100"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x3599ecu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c149b3500"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x36c243u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c6bc33600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x386badu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cd56c3800"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x3deefbu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c23f03d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x43c885u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cadc94300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x44d099u, 0x14, 0, "14f958328f0b050b161400a297901851451d3412f65adf0e06002f1cc1d14400"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x471009u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c31114700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x499b3eu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c669c4900"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4ab1afu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cd7b24a00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4bee5eu, 0x14, 0, "14f958328f0b050b161400a297901851451d3412f65adf0e06002f1c86ef4b00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4d3965u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c8d3a4d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4deb5cu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c84ec4d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x500fb1u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cd9105000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5308eau, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c120a5300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x54d7f0u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c18d95400"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x59306du, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c95315900"},
    {SCRIPT_ACTION_NOCLIP_TOGGLE, 0x1dac79u, 0x1c, 10, "18d6a5fedd10601071681cdfad1d00"},
    {SCRIPT_ACTION_NOCLIP_TOGGLE, 0x1dae08u, 0x1d, 10, "18d6a5fedd10601071681d7eac1d00"},
    {SCRIPT_ACTION_NOCLIP_PLACE, 0x1dacf2u, 0x19, 10, "811e28175194ac972822197d4c199c1772a93aa511deb6d6d5"},
    {SCRIPT_ACTION_NOCLIP_GROUND, 0x1dad2du, 0x1c, 7, "0b00114e5e35421c41ad1d00"},
    {SCRIPT_ACTION_NOCLIP_ENTRY, 0x1dac87u, 0x1c, 9, "0002171f66beeb042c1cb5ac1d00"},
    {SCRIPT_ACTION_NOCLIP_RESUME, 0x1dac7eu, 0x00, 0, "0002171f66beeb042c1cb5ac1d00"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x1dac80u, 0x17, 2, "0002171f66beeb042c1cb5ac1d00"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x1dac85u, 0x04, 7, "0002171f66beeb042c1cb5ac1d00"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x1dac86u, 0x2c, 8, "0002171f66beeb042c1cb5ac1d00"},
    {SCRIPT_ACTION_NOCLIP_FALL, 0x1dada4u, 0x1d, 15, "08161409a2ad1d001bc6c71a000e011d25bf1d00"},
    {SCRIPT_ACTION_STEALTH, 0x1c9ce7u, 0x14, 8, "be06002f00010b03145fb351560b02112781b8561c5d9f1c"},
};
constexpr ScriptSite kKr100Sites[] = {
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x179fddu, 0x14, 48, "9f17000002010b010c02021e00051788b314630b0011f958328f0b03220b0111e220e0fa0b02117f08b79e1fb0000b0114f958328f17dc5b"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1a2b00u, 0x14, 28, "0e2a1a0000030b0711e220e0fa0b0811f958328f0b032a1f19000b0814f958328f0b0911"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1a339au, 0x14, 40, "4a331a0000040f010b0d11e220e0fa0b0e11f958328f05000000000b080d011f19002a1f19000b0e14f958328f0b050b"},
    {SCRIPT_ACTION_HEALTH_FLOOR, 0x1a4cc2u, 0x14, 8, "58328f0b012a0b0314f958328f1b844c"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x19f2dbu, 0x19, 8, "85930b01230b022519110d311e050000"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x19f9a2u, 0x19, 8, "85930b01230b022519110d311e380001"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x19f9ccu, 0x19, 8, "3f170d29665c2a2819110d311e380001"},
    {SCRIPT_ACTION_RUSH_KEEP, 0x19f9d9u, 0x19, 8, "38000117d4c2fe2519110d311e380002"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x097a0au, 0x14, 24, "0038000317e5b4e71517e5b4e71511522f80790b032a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x499444u, 0x14, 40, "1b058049000002040e010b000b020c04021e000317e5b4e71517e5b4e71511522f80790b042a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x0dfc8du, 0x14, 40, "1b40f70d000002040e010b000b020c04021e000317e5b4e71517e5b4e71511522f80790b042a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MAGAZINE_KEEP, 0x521732u, 0x14, 24, "5200000317e5b4e71517e5b4e71511522f80790b032a0d0114522f8079040e01"},
    {SCRIPT_ACTION_MOVE_SPEED, 0x188846u, 0x0b, 10, "11219a0f522a1f0e00280b030c03021e0001"},
    {SCRIPT_ACTION_COOLDOWN_GRENADE, 0x1a5e25u, 0x0b, 12, "11c27473b428050000c842240b01021c225f1a00"},
    {SCRIPT_ACTION_COOLDOWN_ABILITY, 0x187465u, 0x11, 4, "00020b0111506f0b0c050000803f2c"},
    {SCRIPT_ACTION_LEVEL_CHECK, 0x19ae2du, 0x30, 2, "0b01300e011c23b11900000306000b02"},
    {SCRIPT_ACTION_XP_TICK, 0x19d174u, 0x00, 17, "3a00010600000117213054111cf8ac19000002"},
    {SCRIPT_ACTION_POINTS_PLAYER, 0x17a906u, 0x06, 10, "0b010c03021e00200600060006003c02"},
    {SCRIPT_ACTION_POINTS_MENU, 0x2935d1u, 0x06, 14, "09cd3529001bc2342900002006000600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x03dd1au, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c42de0300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x061239u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c61130600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0737a6u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cce380700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0d4d19u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c414e0d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x0ed3f9u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c21d50e00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x148986u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cae8a1400"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x1686fbu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c23881600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x207310u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c38742000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x222810u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c38292200"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x27073bu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c63082700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x4c9b2du, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c559c4c00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x503349u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c71345000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x515725u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c4d585100"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x52ebc8u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cf0ec5200"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x581b09u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c311c5800"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5dddd1u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cf9de5d00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x5ee3adu, 0x14, 0, "14f958328f0b050b161400a297901851451d3412f65adf0e06002f1cd5e45e00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x60ca82u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1caacb6000"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x63385fu, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c87396300"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x6449c0u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1ce84a6400"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x658543u, 0x14, 0, "14f958328f0b050b161400a297901851451d3412f65adf0e06002f1c6b866500"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x66c854u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c7cc96600"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x677390u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cb8746700"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x698c95u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1cbd8d6900"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x6c6d6du, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c956e6c00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x6e2e25u, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c4d2f6e00"},
    {SCRIPT_ACTION_DAMAGE_SCALE, 0x723b6au, 0x14, 0, "14f958328f0b050b101400a297901851451d3412f65adf0e06002f1c923c7200"},
    {SCRIPT_ACTION_NOCLIP_TOGGLE, 0x1a7443u, 0x1c, 10, "18d6a5fedd10601071681ca9751a00"},
    {SCRIPT_ACTION_NOCLIP_TOGGLE, 0x1a75d2u, 0x1d, 10, "18d6a5fedd10601071681d48741a00"},
    {SCRIPT_ACTION_NOCLIP_PLACE, 0x1a74bcu, 0x19, 10, "811e28175194ac972822197d4c199c1772a93aa511deb6d6d5"},
    {SCRIPT_ACTION_NOCLIP_GROUND, 0x1a74f7u, 0x1c, 7, "0b00114e5e35421c0b751a00"},
    {SCRIPT_ACTION_NOCLIP_ENTRY, 0x1a7451u, 0x1c, 9, "0002171f66beeb042c1c7f741a00"},
    {SCRIPT_ACTION_NOCLIP_RESUME, 0x1a7448u, 0x00, 0, "0002171f66beeb042c1c7f741a00"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x1a744au, 0x17, 2, "0002171f66beeb042c1c7f741a00"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x1a744fu, 0x04, 7, "0002171f66beeb042c1c7f741a00"},
    {SCRIPT_ACTION_NOCLIP_STEP, 0x1a7450u, 0x2c, 8, "0002171f66beeb042c1c7f741a00"},
    {SCRIPT_ACTION_NOCLIP_FALL, 0x1a756eu, 0x1d, 15, "08c213096c751a001b08a517000e011d33861a00"},
    {SCRIPT_ACTION_STEALTH, 0x196d3fu, 0x14, 8, "be06002f00010b03145fb351560b"},
};

// The store of join_game_invader in the Network_Manager's stop_scan handler, the same instructions in every build.
constexpr char kInvaderJoinWindow[] = "01129817b7a61f0000199817b7a60b0112d6bd5ed31f000019d6bd5ed30b011264c5b6db1987575656";
// The `is_invader` store of the Join_Invite screen's client_join_game_request, which the invitation path hard-codes false.
constexpr char kInvaderRequestWindow100[] = "920b0411851195fa0b0114851195fa030b01144d1ba48f09cdf06b001b4ce86b00";
constexpr char kInvaderRequestWindow106[] = "0001010c020100010b0114723255a0030b01144d1ba48f099fa553001b1e9a5300";
constexpr char kInvaderRequestWindowKr[] = "920b0411851195fa0b0114851195fa030b01144d1ba48f09d3046d001bb3fb6c00";
// `setvar selected_mission; getvar selected_mission` of the menu manager's run_game handler, then its `pick 0`.
constexpr char kInvaderMissionWindow[] = "19a2d2f33618a2d2f3360b00";
struct GroupSite {
    const char *build;
    ScriptSite site;
};
constexpr GroupSite kInvasionSites[] = {
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_JOIN, 0x155d8au, 0x19, 36, kInvaderJoinWindow}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_REQUEST, 0x6bf0beu, 0x14, 18, kInvaderRequestWindow100}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_MISSION, 0x254f16u, 0x0b, 10, kInvaderMissionWindow}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x255963u, 0x14, 10, "1c9d5925000002030b01144d1ba48f"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x2559abu, 0x14, 22, "0c04041b91b72400000217a2d2f33611171d69430b01144d1ba48f"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x26102fu, 0x14, 10, "1c691026000002030b01144d1ba48f"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x261077u, 0x14, 22, "0c05041b91b72400000217a2d2f33611171d69430b01144d1ba48f"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_GAME_INIT, 0x2549b8u, 0x1d, 5, "10171d69431d39382500"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_HOST_ADMISSION, 0x15925au, 0x1d, 5, "114d1ba48f1ddb911500"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_HOST_PRESENT, 0x1591f8u, 0x08, 5, "000308d511082012"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVADER_PERMISSION, 0x1592aeu, 0x1c, 7, "12928d65c3042c1c16931500"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVASION_KILLED_INVADER, 0x25ce78u, 0x08, 5, "17e44f9e3408e710"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVASION_KILLED_DEFENDER, 0x25ced9u, 0x08, 5, "17e44f9e3408e810"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVASION_INVADER_DIED, 0x25ce5au, 0x04, 7, "1b99d22500000204"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_INVASION_DEFENDER_DIED, 0x25cf2bu, 0x08, 7, "1b00cf2500000208e92f"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_JOIN, 0x192b8bu, 0x19, 36, kInvaderJoinWindow}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_REQUEST, 0x53a590u, 0x14, 18, kInvaderRequestWindow106}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_MISSION, 0x2566feu, 0x0b, 10, kInvaderMissionWindow}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x2572a0u, 0x14, 12, "1ceb72250000010300010b01144d1ba48f"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x268987u, 0x14, 12, "1cd289260000010300010b01144d1ba48f"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_GAME_INIT, 0x2560f7u, 0x1d, 5, "10171d69431d023f2500"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_HOST_ADMISSION, 0x19626bu, 0x1d, 5, "114d1ba48f1d9f611900"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_HOST_PRESENT, 0x1961bcu, 0x08, 5, "0003084b12089712"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_HOST_DISABLED, 0x1961d9u, 0x08, 5, "0003084b12089812"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVADER_PERMISSION, 0x1962f9u, 0x1c, 7, "12928d65c3042c1c61631900"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVASION_KILLED_INVADER, 0x264128u, 0x08, 5, "17e44f9e34086511"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVASION_KILLED_DEFENDER, 0x264197u, 0x08, 5, "17e44f9e34086611"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVASION_INVADER_DIED, 0x264105u, 0x04, 7, "1b82402600000204"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_INVASION_DEFENDER_DIED, 0x2641f2u, 0x08, 7, "1bc7412600000208eb31"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_JOIN, 0x15ffbdu, 0x19, 36, kInvaderJoinWindow}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_REQUEST, 0x6d04c4u, 0x14, 18, kInvaderRequestWindowKr}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_MISSION, 0x25c44bu, 0x0b, 10, kInvaderMissionWindow}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x25ce9au, 0x14, 12, "1ce5ce250000010300010b01144d1ba48f"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_REQUEST_MENU, 0x268707u, 0x14, 12, "1c5287260000010300010b01144d1ba48f"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_GAME_INIT, 0x25beedu, 0x1d, 5, "10171d69431d21ac2500"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_HOST_ADMISSION, 0x163565u, 0x1d, 5, "114d1ba48f1d99341600"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_HOST_PRESENT, 0x1634b6u, 0x08, 5, "000308fc11084812"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_HOST_DISABLED, 0x1634d3u, 0x08, 5, "000308fc11084912"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVADER_PERMISSION, 0x1635b9u, 0x1c, 7, "12928d65c3042c1c21361600"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVASION_KILLED_INVADER, 0x264443u, 0x08, 5, "17e44f9e34080811"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVASION_KILLED_DEFENDER, 0x2644a4u, 0x08, 5, "17e44f9e34080911"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVASION_INVADER_DIED, 0x264425u, 0x04, 7, "1b6d482600000204"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_INVASION_DEFENDER_DIED, 0x2644f6u, 0x08, 7, "1bcb4426000002087830"}},
};

// The mission screen's saved options (is_private, friends_only, invasion_allowed) at the restore that fills the
// selected mission and, from 1.06 on, at the squad message built from them, plus the stores of the player's own changes.
constexpr GroupSite kHostingSites[] = {
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6e1f62u, 0x14, 9, "3800020317a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6e1f83u, 0x14, 39, "0317a2d2f33614a33c7ec917a2d2f3361562ac392e09fa1e6e001b23b96d0000020317a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6e1fb0u, 0x14, 8, "00020417a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6e1fd1u, 0x14, 39, "0417a2d2f33614a33c7ec917a2d2f3361562ac392e09fa1e6e001b23b96d0000020317a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_INVASION, 0x6e2077u, 0x14, 12, "1cef206e0000010400010b0114f98e9832"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_RESTORE_INVASION, 0x6e3b24u, 0x14, 12, "1cd33b6e0000010300010b0114f98e9832"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE, 0x6e3b3cu, 0x14, 12, "1237edf4711262ac392e0d011462ac392e"}},
    {"CUSA00062-1.00", {SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS, 0x6e3b54u, 0x14, 12, "1237edf47112a33c7ec90d0114a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560a83u, 0x14, 9, "3800020317a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560aa4u, 0x14, 39, "0317a2d2f33614a33c7ec917a2d2f3361562ac392e091b0a56001bb593550000020317a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560ad1u, 0x14, 8, "00020417a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x560af2u, 0x14, 39, "0417a2d2f33614a33c7ec917a2d2f3361562ac392e091b0a56001bb593550000020317a2d2f33614a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_TOUCH_INVASION, 0x560b9du, 0x14, 12, "1c150c560000010400010b0114f98e9832"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_RESTORE_INVASION, 0x56335bu, 0x14, 12, "1c0a34560000010300010b0114f98e9832"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE, 0x563373u, 0x14, 12, "1237edf4711262ac392e0d011462ac392e"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS, 0x56338bu, 0x14, 12, "1237edf47112a33c7ec90d0114a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE, 0x56ce3du, 0x14, 12, "1237edf4711262ac392e0b011462ac392e"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS, 0x56ce50u, 0x14, 12, "1237edf47112a33c7ec90b0114a33c7ec9"}},
    {"CUSA00062-1.06", {SCRIPT_ACTION_HOSTING_SQUAD_INVASION, 0x56ce63u, 0x14, 12, "1237edf47112f98e98320b0314f98e9832"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6f4449u, 0x14, 9, "3800020317a2d2f33614a33c7ec9"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6f446au, 0x14, 39, "0317a2d2f33614a33c7ec917a2d2f3361562ac392e09e1436f001b16dd6e0000020317a2d2f33614a33c7ec9"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6f4497u, 0x14, 8, "00020417a2d2f33614a33c7ec9"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY, 0x6f44b8u, 0x14, 39, "0417a2d2f33614a33c7ec917a2d2f3361562ac392e09e1436f001b16dd6e0000020317a2d2f33614a33c7ec9"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_TOUCH_INVASION, 0x6f455eu, 0x14, 12, "1cd6456f0000010400010b0114f98e9832"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_RESTORE_INVASION, 0x6f632bu, 0x14, 12, "1cda636f0000010300010b0114f98e9832"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE, 0x6f6343u, 0x14, 12, "1237edf4711262ac392e0d011462ac392e"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS, 0x6f635bu, 0x14, 12, "1237edf47112a33c7ec90d0114a33c7ec9"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE, 0x6fe373u, 0x14, 12, "1237edf4711262ac392e0b011462ac392e"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS, 0x6fe386u, 0x14, 12, "1237edf47112a33c7ec90b0114a33c7ec9"}},
    {"CUSA04430-1.00", {SCRIPT_ACTION_HOSTING_SQUAD_INVASION, 0x6fe399u, 0x14, 12, "1237edf47112f98e98320b0314f98e9832"}},
};

constexpr ScriptBuild kBuilds[] = {
    {"CUSA00062-1.00", 0x2b7700u, 0x2bba74u, 0x2b92cbu, 0xf0602u, 0x72a324u, 529, kEu100Sites, std::size(kEu100Sites),
     0x2b75c0u, 0x1ad730u, 4833, 19, 0x916e0u},
    {"CUSA00062-1.06", 0x2bc960u, 0x2c0cd4u, 0x2be52bu, 0xf87c7u, 0x5ae0c6u, 569, kEu106Sites, std::size(kEu106Sites),
     0x2bc820u, 0x1b0760u, 4959, 19, 0x91980u},
    {"CUSA04430-1.00", 0x2b8d00u, 0x2bd074u, 0x2ba8cbu, 0xf1b48u, 0x73d7b3u, 531, kKr100Sites, std::size(kKr100Sites),
     0x2b8bc0u, 0x1ae340u, 4876, 19, 0x91700u},
};

template <size_t N>
bool HasSites(const GroupSite (&rows)[N], const ScriptBuild *build) {
    for (const GroupSite &row : rows)
        if (build && build->build && std::string_view(build->build) == row.build) return true;
    return false;
}

bool HasInvasionSites(const ScriptBuild *build) {
    return HasSites(kInvasionSites, build);
}

bool HasHostingSites(const ScriptBuild *build) {
    return HasSites(kHostingSites, build);
}

// The cheat sites of the build, then its invasion and hosting sites.
std::vector<const ScriptSite *> SitesOf(const ScriptBuild *build) {
    std::vector<const ScriptSite *> sites;
    for (size_t i = 0; build && i < build->site_count; ++i) sites.push_back(&build->sites[i]);
    for (const GroupSite &row : kInvasionSites)
        if (build && build->build && std::string_view(build->build) == row.build) sites.push_back(&row.site);
    for (const GroupSite &row : kHostingSites)
        if (build && build->build && std::string_view(build->build) == row.build) sites.push_back(&row.site);
    return sites;
}

// Instruction lengths of the Stated interpreter; 0 is an opcode the interpreter rejects.
constexpr std::array<uint8_t, 256> MakeLengths() {
    std::array<uint8_t, 256> length{};
    for (int op = 0; op < SCRIPT_OPCODE_COUNT; ++op) length[op] = 1;
    for (int op : {0x00, 0x06, 0x0a, 0x0b, 0x0d, 0x0e, 0x0f, 0x3c, 0x3d, 0x3e, 0x3f}) length[op] = 2;
    for (int op : {0x08, 0x0c, 0x1f}) length[op] = 3;
    for (int op = 0x48; op < SCRIPT_OPCODE_COUNT; ++op) length[op] = 3;
    for (int op : {0x05, 0x07, 0x09, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x34,
                   0x35})
        length[op] = 5;
    return length;
}
constexpr std::array<uint8_t, 256> kLength = MakeLengths();

uint32_t Word(const uint8_t *data, size_t at) {
    uint32_t value;
    std::memcpy(&value, data + at, 4);
    return value;
}

int HexValue(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

std::vector<uint8_t> Unhex(const char *hex) {
    std::vector<uint8_t> out;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) out.push_back(uint8_t(HexValue(hex[i]) << 4 | HexValue(hex[i + 1])));
    return out;
}

size_t Occurrences(const uint8_t *data, size_t size, const std::vector<uint8_t> &needle) {
    size_t count = 0;
    if (needle.empty() || needle.size() > size) return 0;
    const uint8_t *end = data + size - needle.size() + 1;
    for (const uint8_t *at = data; at < end; ++at) {
        at = static_cast<const uint8_t *>(std::memchr(at, needle[0], size_t(end - at)));
        if (!at) break;
        if (!std::memcmp(at, needle.data(), needle.size())) ++count;
    }
    return count;
}

const char *CString(const uint8_t *data, size_t size, size_t at) {
    if (at >= size || !std::memchr(data + at, 0, size - at)) return nullptr;
    return reinterpret_cast<const char *>(data + at);
}

bool ConstantIs(const uint8_t *data, size_t size, const uint32_t *header, uint16_t index, std::string_view text) {
    const size_t table = header[kNameTableWord];
    if (index >= header[kNameCountWord] || table + 8u * index + 8 > size) return false;
    const char *name = CString(data, size, Word(data, table + 8u * index + 4));
    return name && text == name;
}

bool NamesHold(const uint8_t *data, size_t size, const uint32_t *header, const ScriptBuild &build) {
    const size_t names = header[kNameTotalWord], table = header[kNameTableWord];
    if (header[kNameCountWord] > names || table + 8 * names > size ||
        !ConstantIs(data, size, header, build.player_const, kPlayerMachine) ||
        (build.charging_const && !ConstantIs(data, size, header, build.charging_const, kAbilityCharging)) ||
        (build.enemy_tag_const && !ConstantIs(data, size, header, build.enemy_tag_const, kEnemyTag)))
        return false;
    for (const auto &field : kFields) {
        bool found = false;
        for (size_t i = 0; i < names && !found; ++i) {
            if (Word(data, table + 8 * i) != field.hash) continue;
            const char *name = CString(data, size, Word(data, table + 8 * i + 4));
            found = name && std::string_view(name) == field.name;
        }
        if (!found) return false;
    }
    return true;
}

// Every instruction start of the code, or empty when the code does not decode or already holds the trap opcode.
std::vector<bool> InstructionStarts(const uint8_t *code, size_t size) {
    std::vector<bool> starts(size, false);
    size_t pc = 0;
    while (pc < size) {
        const uint8_t op = code[pc];
        if (op == SCRIPT_TRAP_OPCODE || kLength[op] == 0) return {};
        starts[pc] = true;
        pc += kLength[op];
    }
    if (pc != size) return {};
    return starts;
}

struct Trap {
    uint32_t offset;
    uint8_t opcode;
    ScriptAction action;
    bool deferred;  ///< not in the stream: written into the live code after the game's loader has walked it
};

std::vector<Trap> g_traps;
// Missions.Mission_Details' own Invade store (`push true; <mission>; setf invade`) with the mission picked from the
// stack, then the `pick 0` the trap replaced and a jump to the instruction after it. The run_game trap runs it.
constexpr size_t kMissionSnippetSize = 15;
std::array<uint8_t, kMissionSnippetSize> g_mission_snippet{};
bool g_mission_snippet_ready = false;
std::mutex g_deferred_mutex;
std::atomic<uint64_t> g_deferred_code{0};
unsigned g_deferred_count = 0;

constexpr uint8_t kLoaderLengths[0x40] = {2, 1, 1, 1, 1, 5, 2, 5, 3, 5, 2, 2, 3, 2, 2, 2, 5, 5, 5, 1, 5, 5,
                                          5, 5, 5, 5, 5, 5, 5, 5, 1, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
                                          1, 1, 1, 1, 1, 1, 1, 1, 5, 5, 1, 1, 1, 1, 1, 1, 2, 2, 2, 2};
constexpr int kLoaderResyncSteps = 256;

size_t LoaderLength(uint8_t op) {
    return op < std::size(kLoaderLengths) ? kLoaderLengths[op] : 1;
}

std::vector<bool> LoaderStarts(const uint8_t *code, size_t size) {
    std::vector<bool> starts(size, false);
    for (size_t pc = 0; pc < size; pc += LoaderLength(code[pc])) starts[pc] = true;
    return starts;
}

// The loader meets the same native calls in `patched` as in `original` from `from` (a start of its walk) until both
// walks stand on the same instruction again.
bool LoaderNeutral(const uint8_t *original, const uint8_t *patched, size_t size, size_t from) {
    std::vector<size_t> before, after;
    size_t a = from, b = from;
    for (int step = 0; step < kLoaderResyncSteps; ++step) {
        if (step && a == b) return before == after;
        if (a <= b && a < size) {
            if (original[a] == SCRIPT_LOADER_NATIVE_CALL) before.push_back(a);
            a += LoaderLength(original[a]);
        } else if (b < size) {
            if (patched[b] == SCRIPT_LOADER_NATIVE_CALL) after.push_back(b);
            b += LoaderLength(patched[b]);
        } else {
            return a >= size && before == after;
        }
    }
    return false;
}

// The first trap the game runs after loading a block puts the deferred ones into that block's code.
void InstallDeferred(uint64_t code) {
    std::lock_guard<std::mutex> lock(g_deferred_mutex);
    if (g_deferred_code.load(std::memory_order_relaxed) == code) return;
    unsigned written = 0;
    for (const Trap &t : g_traps) {
        if (!t.deferred) continue;
        uint8_t *at = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(code + t.offset));
        if (*at == t.opcode) *at = SCRIPT_TRAP_OPCODE, ++written;
    }
    g_deferred_code.store(code, std::memory_order_relaxed);
    if (written) std::printf("Cheats: %u script sites trapped after the game's script loader\n", written);
}
bool g_resolver_ready = false;
unsigned g_active = 0;
uint16_t g_player_const = 0;
uint16_t g_charging_const = 0;
uint16_t g_enemy_tag_const = 0;

bool SiteWindow(const uint8_t *code, size_t size, const ScriptSite &site, std::vector<uint8_t> &window) {
    window = Unhex(site.window);
    return site.offset >= site.before && size_t(site.offset - site.before) + window.size() <= size &&
           window.size() > site.before && window[site.before] == site.opcode &&
           !std::memcmp(code + site.offset - site.before, window.data(), window.size());
}

// The VM's NaN-boxed values: a 7-bit type in the top bits, a pointer or 32-bit payload below.
constexpr uint64_t kTypeMask = 0xfe00000000000000ull;
constexpr uint64_t kPointerMask = 0x00ffffffffffffffull;
constexpr uint64_t kIntType = 0x0600000000000000ull;
constexpr uint64_t kFloatType = 0x0a00000000000000ull;
constexpr uint64_t kIdType = 0x0c00000000000000ull;
constexpr uint64_t kLocalHandleType = 0x0e00000000000000ull;
constexpr uint64_t kMachineHandleType = 0x1000000000000000ull;
constexpr uint64_t kStringType = 0x1c00000000000000ull;
constexpr uint64_t kTableType = 0x2400000000000000ull;
// A heap string: its name hash (0 when it has none) and its NUL-terminated text.
constexpr uint64_t kStringHashOffset = 0x14;
constexpr uint64_t kStringTextOffset = 0x20;
constexpr size_t kMaxStringText = 256;

// The interpreter's frame and machine layout, verified with its handlers by script_interpreter_verify.
constexpr int64_t kConstantsFrameOffset = -0x3d0;
constexpr int64_t kBlockFrameOffset = -0x3c8;
constexpr int64_t kResolverFrameOffset = -0xf0;
constexpr uint64_t kBlockCodeOffset = 0x14;
constexpr uint64_t kMachineSelfSlotOffset = 0x90;
constexpr uint64_t kMachineSlotsOffset = 0x80;
constexpr uint64_t kMachineStackTopOffset = 0x98;
constexpr uint64_t kMachineStackBaseOffset = 0xa0;
constexpr uint64_t kTableEndOffset = 0x10;
constexpr uint64_t kTableBeginOffset = 0x18;
constexpr int kMaxSelfSlot = 8;
constexpr uint64_t kMaxTableEntries = 1u << 20;

template <typename T>
T Load(uint64_t address) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void *>(static_cast<uintptr_t>(address)), sizeof(value));
    return value;
}

template <typename T>
void Store(uint64_t address, T value) {
    std::memcpy(reinterpret_cast<void *>(static_cast<uintptr_t>(address)), &value, sizeof(value));
}

// The value slot of `hash` in a table (sorted 16-byte {u32 hash, u64 value} entries), or 0.
uint64_t FieldSlot(uint64_t table, uint32_t hash) {
    if (!table) return 0;
    const uint64_t begin = Load<uint64_t>(table + kTableBeginOffset);
    const uint64_t end = Load<uint64_t>(table + kTableEndOffset);
    if (!begin || end < begin || (end - begin) % 16 || (end - begin) / 16 > kMaxTableEntries) return 0;
    uint64_t lo = 0, hi = (end - begin) / 16;
    while (lo < hi) {
        const uint64_t mid = (lo + hi) / 2;
        if (Load<uint32_t>(begin + mid * 16) < hash) lo = mid + 1;
        else hi = mid;
    }
    return lo < (end - begin) / 16 && Load<uint32_t>(begin + lo * 16) == hash ? begin + lo * 16 + 8 : 0;
}

uint64_t TableOf(uint64_t value) {
    return (value & kTypeMask) == kTableType ? value & kPointerMask : 0;
}

uint64_t SelfTable(uint64_t machine) {
    const int32_t slot = Load<int32_t>(machine + kMachineSelfSlotOffset);
    if (slot < 0 || slot >= kMaxSelfSlot) return 0;
    return Load<uint64_t>(machine + kMachineSlotsOffset + 8u * uint64_t(slot)) & kPointerMask;
}

bool IsHandle(uint64_t type) {
    return type == kLocalHandleType || type == kMachineHandleType;
}

const char *StringText(uint64_t value) {
    if ((value & kTypeMask) != kStringType || !(value & kPointerMask)) return nullptr;
    return reinterpret_cast<const char *>(static_cast<uintptr_t>((value & kPointerMask) + kStringTextOffset));
}

// The interpreter's own equality (eboot 0x1bd410 in 1.06) for the types names and references use: heap strings by
// hash when both have one and then by text, handles and ids by their 32-bit payload.
bool VmEqual(uint64_t a, uint64_t b) {
    const uint64_t ta = a & kTypeMask, tb = b & kTypeMask;
    if (IsHandle(ta) || IsHandle(tb)) return IsHandle(ta) && IsHandle(tb) && uint32_t(a) == uint32_t(b);
    if (ta != tb) return false;
    if (ta == kIdType) return uint32_t(a) == uint32_t(b);
    if (ta != kStringType) return false;
    const uint64_t pa = a & kPointerMask, pb = b & kPointerMask;
    if (!pa || !pb) return pa == pb;
    const uint32_t ha = Load<uint32_t>(pa + kStringHashOffset), hb = Load<uint32_t>(pb + kStringHashOffset);
    if (ha && hb && ha != hb) return false;
    const char *sa = StringText(a), *sb = StringText(b);
    return std::strncmp(sa, sb, kMaxStringText) == 0;
}

bool IsNumber(uint64_t value) {
    const uint64_t type = value & kTypeMask;
    return type == kIntType || type == kFloatType;
}

double NumberOf(uint64_t value) {
    if ((value & kTypeMask) == kIntType) return double(int32_t(uint32_t(value)));
    float f;
    const uint32_t bits = uint32_t(value);
    std::memcpy(&f, &bits, 4);
    return double(f);
}

uint64_t NumberLike(uint64_t original, double number) {
    if ((original & kTypeMask) == kIntType) return kIntType | uint32_t(int32_t(number));
    const float f = float(number);
    uint32_t bits;
    std::memcpy(&bits, &f, 4);
    return (original & ~0xffffffffull) | bits;
}

struct VmContext {
    uint64_t machine, self, top, base;
    uint64_t pc;       ///< the trapped instruction
    uint32_t offset;   ///< ... from the start of the code
    uint64_t constants;
    uint64_t resolver_context;
};

uint64_t Constant(const VmContext &vm, uint16_t index) {
    return vm.constants ? Load<uint64_t>(vm.constants + 8u * index) : 0;
}

bool IsPlayerTable(uint64_t table, uint64_t player) {
    const uint64_t slot = FieldSlot(table, kStateMachineHash);
    return slot && VmEqual(Load<uint64_t>(slot), player);
}

bool IsPlayerMachine(const VmContext &vm) {
    return IsPlayerTable(vm.self, Constant(vm, g_player_const));
}

constexpr uint64_t kBoolType = 0x0400000000000000ull;
constexpr uint64_t kTrue = kBoolType | 1;
constexpr uint64_t kFalse = kBoolType;

struct Seat {
    aln::cheats::UnitKind kind;
    int slot;
};

// The one classifier of a player machine: `is_local_player` is true for every local human (co-op guests included), and
// `player_idx` is the slot. A machine whose flag or slot cannot be read is Unknown, which no cheat touches.
Seat ClassifyPlayerTable(uint64_t table, uint64_t player_name) {
    using aln::cheats::Ownership;
    using aln::cheats::UnitKind;
    if (!IsPlayerTable(table, player_name)) return {UnitKind::Other, -1};
    Ownership ownership = Ownership::Unknown;
    if (const uint64_t local = FieldSlot(table, kLocalPlayerHash)) {
        const uint64_t flag = Load<uint64_t>(local);
        ownership = flag == kTrue ? Ownership::Local : flag == kFalse ? Ownership::NonLocal : Ownership::Unknown;
    }
    const uint64_t index = FieldSlot(table, kPlayerIdxHash);
    const int slot = index && (Load<uint64_t>(index) & kTypeMask) == kIntType ? int(int32_t(uint32_t(Load<uint64_t>(index)))) : -1;
    return {aln::cheats::ClassifyPlayer(ownership, slot), slot};
}

Seat SelfSeat(const VmContext &vm) {
    return ClassifyPlayerTable(vm.self, Constant(vm, g_player_const));
}

uint64_t FieldTable(uint64_t table, uint32_t hash) {
    const uint64_t slot = FieldSlot(table, hash);
    return slot ? TableOf(Load<uint64_t>(slot)) : 0;
}

bool IsInt(uint64_t value) {
    return (value & kTypeMask) == kIntType;
}

int64_t IntField(uint64_t table, uint32_t hash, int64_t missing) {
    const uint64_t slot = FieldSlot(table, hash);
    return slot && IsNumber(Load<uint64_t>(slot)) ? int64_t(NumberOf(Load<uint64_t>(slot))) : missing;
}

enum class Outcome { Applied, Unchanged, CheatOff, Stack, NotPlayer, WrongTarget, NotNumber, NotPlayerOwned, OnlineLocked, NotLocalHuman, Count };

// Keeps a decrease of the number below the target on the VM stack from happening.
Outcome KeepNotLower(const VmContext &vm, uint64_t current_slot) {
    const uint64_t incoming = Load<uint64_t>(vm.top - 16);
    if (!current_slot || !IsNumber(Load<uint64_t>(current_slot)) || !IsNumber(incoming)) return Outcome::NotNumber;
    if (NumberOf(incoming) >= NumberOf(Load<uint64_t>(current_slot))) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 16, Load<uint64_t>(current_slot));
    return Outcome::Applied;
}

// Applied only for a local human of any slot.
Outcome RequireLocalHuman(const VmContext &vm) {
    const Seat seat = SelfSeat(vm);
    if (seat.kind == aln::cheats::UnitKind::Other) return Outcome::NotPlayer;
    return runtime_cheat_unit_applies(int(seat.kind)) ? Outcome::Applied : Outcome::NotLocalHuman;
}

// The local human slot of this machine; also the observation that keeps the slot in the action rounds.
bool LocalSlot(const VmContext &vm, int *slot) {
    const Seat seat = SelfSeat(vm);
    if (!runtime_cheat_unit_applies(int(seat.kind))) return false;
    *slot = seat.slot;
    return true;
}

// Enemy sight filters drop a target whose `_stealth.invisible` is true; the player update writes that field.
Outcome StealthInvisible(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::Stealth))) return Outcome::CheatOff;
    if (vm.top < vm.base + 16) return Outcome::Stack;
    if (const Outcome refused = RequireLocalHuman(vm); refused != Outcome::Applied) return refused;
    const uint64_t stealth = TableOf(Load<uint64_t>(vm.top - 8));
    if (!stealth || !FieldSlot(stealth, kInvisibleHash)) return Outcome::WrongTarget;
    if ((Load<uint64_t>(vm.top - 16) & kTypeMask) != kBoolType) return Outcome::NotNumber;
    Store<uint64_t>(vm.top - 16, kTrue);
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) std::printf("Cheats: Stealth Mode on: enemy sight skips local players\n");
    return Outcome::Applied;
}

// The one player the one-shot actions change.
bool IsActionPlayer(const VmContext &vm) {
    const Seat seat = SelfSeat(vm);
    return runtime_cheat_action_target(int(seat.kind), seat.slot) != 0;
}

Outcome HealthFloor(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::InfiniteHealth))) return Outcome::CheatOff;
    if (vm.top < vm.base + 16) return Outcome::Stack;
    if (const Outcome refused = RequireLocalHuman(vm); refused != Outcome::Applied) return refused;
    const uint64_t target = Load<uint64_t>(vm.top - 8);
    const uint64_t health = FieldSlot(vm.self, kHealthComponentHash);
    if (!health || Load<uint64_t>(health) != target) return Outcome::WrongTarget;
    return KeepNotLower(vm, FieldSlot(TableOf(target), kHitpointsHash));
}

Outcome RushKeep(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::InfiniteRush))) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    if (const Outcome refused = RequireLocalHuman(vm); refused != Outcome::Applied) return refused;
    const uint64_t timer = FieldSlot(vm.self, kRushCooldownTimerHash);
    const uint64_t incoming = Load<uint64_t>(vm.top - 8);
    if (!timer || !IsNumber(Load<uint64_t>(timer)) || !IsNumber(incoming)) return Outcome::NotNumber;
    if (NumberOf(incoming) <= NumberOf(Load<uint64_t>(timer))) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, Load<uint64_t>(timer));
    return Outcome::Applied;
}

// The interpreter context the game's resolver reads (rbp - 0xf0) and the engine's machine slots.
constexpr uint64_t kContextGame = 0x00, kContextScene = 0x08, kContextMachine = 0x20, kContextHandle = 0x50;
constexpr uint64_t kGameScenes = 0x50, kScenesArray = 0x08, kSceneContainer = 0x20, kContainerSlots = 0x30;
constexpr uint64_t kMachineSlotSize = 0xc8, kMachineLive = 0x04, kMachineMode = 0x40;
constexpr int32_t kSharedStateMode = 2;

uint64_t HandleSlot(uint64_t context, uint64_t type, uint32_t handle) {
    const uint32_t scene = (handle >> 5) & 7;
    uint64_t container = 0;
    if (scene == ((Load<uint32_t>(context + kContextHandle) >> 5) & 7)) {
        container = Load<uint64_t>(context + kContextScene);
    } else if (type == kMachineHandleType) {
        const uint64_t game = Load<uint64_t>(context + kContextGame);
        const uint64_t scenes = game ? Load<uint64_t>(Load<uint64_t>(game + kGameScenes) + kScenesArray) : 0;
        const uint64_t owner_scene = scenes ? Load<uint64_t>(scenes + 8u * scene) : 0;
        container = owner_scene ? Load<uint64_t>(owner_scene + kSceneContainer) : 0;
    }
    const uint64_t slots = container ? Load<uint64_t>(container + kContainerSlots) : 0;
    if (!slots) return 0;
    const uint64_t machine = slots + uint64_t(handle >> 8) * kMachineSlotSize;
    return Load<uint32_t>(machine + kMachineLive) && Load<uint32_t>(machine) == handle ? machine : 0;
}

uint64_t ResolveValue(uint64_t context, uint64_t value) {
    const uint64_t type = value & kTypeMask;
    if (type == kTableType) return value & kPointerMask;
    if (!context || !IsHandle(type)) return 0;
    const uint32_t handle = uint32_t(value);
    const uint64_t machine = HandleSlot(context, type, handle);
    const uint64_t current = Load<uint64_t>(context + kContextMachine);
    if (!machine || !current) return 0;
    int32_t state = Load<int32_t>(machine + kMachineSelfSlotOffset);
    const bool own = Load<uint32_t>(current) == handle;
    const bool other_buffer = type == kLocalHandleType && (own || Load<int32_t>(current + kMachineMode) != kSharedStateMode);
    if (other_buffer) state = 1 - state;
    if (state != 0 && state != 1) return 0;
    return TableOf(Load<uint64_t>(machine + kMachineSlotsOffset + 8u * uint64_t(state)));
}

} // namespace

extern "C" uint64_t script_resolve(uint64_t context, uint64_t value) {
    const uint64_t table = ResolveValue(context, value);
    return table ? kTableType | table : 0;
}

namespace {

struct OwnerChain {
    ScriptOwnership ownership = SCRIPT_OWNER_UNKNOWN;
    uint64_t player = 0; ///< the player's self table when the chain reaches one
};

OwnerChain FollowOwner(uint64_t context, uint64_t self_table, uint64_t player_name) {
    std::array<uint64_t, SCRIPT_OWNER_MAX_DEPTH + 1> seen{};
    uint64_t table = self_table;
    for (size_t depth = 0; table && depth <= SCRIPT_OWNER_MAX_DEPTH; ++depth) {
        if (std::find(seen.begin(), seen.begin() + depth, table) != seen.begin() + depth) return {};
        seen[depth] = table;
        if (IsPlayerTable(table, player_name))
            return {depth ? SCRIPT_OWNER_PLAYER_OWNED : SCRIPT_OWNER_PLAYER, table};
        const uint64_t owner = FieldSlot(table, kOwnerHash);
        if (!owner) return {SCRIPT_OWNER_OTHER, 0};
        table = ResolveValue(context, Load<uint64_t>(owner));
    }
    return {};
}

} // namespace

extern "C" ScriptOwnership script_classify_owner(uint64_t context, uint64_t self_table, uint64_t player) {
    return FollowOwner(context, self_table, player).ownership;
}

extern "C" int script_classify_player(uint64_t self_table, uint64_t player_name, int *slot) {
    const Seat seat = ClassifyPlayerTable(self_table, player_name);
    if (slot) *slot = seat.slot;
    return int(seat.kind);
}

namespace {

constexpr int kMoveSpeedSlots = 4;
std::mutex g_move_speed_mutex;
std::array<aln::move_speed::Seen, kMoveSpeedSlots> g_move_speed_seen{};
// The game's own speed factor of each local slot at its last locomotion step; 0 before the first.
std::array<std::atomic<float>, kMoveSpeedSlots> g_game_speed_factor{};

float GameSpeedFactor(int slot) {
    const float factor = slot >= 0 && slot < kMoveSpeedSlots ? g_game_speed_factor[size_t(slot)].load() : 0.0f;
    return factor > 0.0f ? factor : 1.0f;
}

void ObserveMoveSpeed(int slot, int multiplier, float factor) {
    if (slot < 0 || slot >= kMoveSpeedSlots) return;
    g_game_speed_factor[size_t(slot)].store(factor);
    const bool noclip = slot == aln::noclip::kSlot && runtime_cheat_value(int(Cheat::NoClip)) != 0;
    std::string line;
    {
        std::lock_guard<std::mutex> lock(g_move_speed_mutex);
        line = aln::move_speed::Observe(g_move_speed_seen[size_t(slot)], slot, multiplier, factor, noclip);
    }
    if (!line.empty()) std::printf("%s\n", line.c_str());
}

// The factor the player's locomotion scales its horizontal walking velocity by, computed afresh every step from the
// armor's multiplier and the current boosts; the game keeps no scaled copy, so Off is the game's own value at once.
Outcome MoveSpeedScale(const VmContext &vm) {
    const int multiplier = std::max(runtime_cheat_value(int(Cheat::MovementSpeed)), 1);
    if (vm.top < vm.base + 8) return multiplier > 1 ? Outcome::Stack : Outcome::CheatOff;
    const Seat seat = SelfSeat(vm);
    const bool local = seat.kind != aln::cheats::UnitKind::Other && runtime_cheat_unit_applies(int(seat.kind));
    const uint64_t speed = Load<uint64_t>(vm.top - 8);
    const double value = IsNumber(speed) ? NumberOf(speed) : 0.0;
    const bool usable = IsNumber(speed) && std::isfinite(value) && value > 0.0;
    if (local && usable) ObserveMoveSpeed(seat.slot, multiplier, float(value));
    if (multiplier <= 1) return Outcome::CheatOff;
    if (seat.kind == aln::cheats::UnitKind::Other) return Outcome::NotPlayer;
    if (!local) return Outcome::NotLocalHuman;
    if (!IsNumber(speed)) return Outcome::NotNumber;
    if (!usable) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, NumberLike(speed, value * multiplier));
    return Outcome::Applied;
}

// The per-frame refill of a reloading equipment slot (delta_t * ammo_replenish_rate / 100) on top, the slot two below.
// Its cap is per second of game time (delta_t recovered from the rate), so 30 and 60 FPS gameplay refill alike; the
// per-frame ceiling keeps one step from ever granting a whole charge.
constexpr double kGrenadeRefillFactor = 20.0;
constexpr double kGrenadeRefillCapPerSecond = 15.0;
constexpr double kGrenadeRefillFrameCeiling = 0.5;

Outcome GrenadeRefill(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::FastCooldowns))) return Outcome::CheatOff;
    if (vm.top < vm.base + 24) return Outcome::Stack;
    if (const Outcome refused = RequireLocalHuman(vm); refused != Outcome::Applied) return refused;
    const uint64_t slot = TableOf(Load<uint64_t>(vm.top - 24));
    const uint64_t rate_slot = FieldSlot(slot, kReplenishRateHash);
    if (!rate_slot || !FieldSlot(slot, kReloadPhaseHash)) return Outcome::WrongTarget;
    const uint64_t progress = Load<uint64_t>(vm.top - 8), rate_value = Load<uint64_t>(rate_slot);
    if (!IsNumber(progress) || !IsNumber(rate_value)) return Outcome::NotNumber;
    const double value = NumberOf(progress), rate = NumberOf(rate_value);
    if (!std::isfinite(value) || value <= 0.0 || !std::isfinite(rate) || rate <= 0.0) return Outcome::Unchanged;
    const double delta_t = value * 100.0 / rate;
    const double refill = std::min({value * kGrenadeRefillFactor, kGrenadeRefillCapPerSecond * delta_t,
                                    kGrenadeRefillFrameCeiling});
    Store<uint64_t>(vm.top - 8, NumberLike(progress, refill));
    return Outcome::Applied;
}

// A class ability's charge fills only from orb pickups, and the game turns it ready when charge_phase == 1.0 exactly in
// this "charging" check, which runs once per game step. Filling it here over a fixed half second of game time lets the
// HUD bar fill and the game's own check finish it at the same speed at 30 and 60 FPS gameplay.
constexpr double kAbilityRefillSeconds = 0.5;

Outcome AbilityRefill(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::FastCooldowns))) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    if (const Outcome refused = RequireLocalHuman(vm); refused != Outcome::Applied) return refused;
    const uint64_t status = TableOf(Load<uint64_t>(vm.top - 8));
    const uint64_t state = FieldSlot(status, kAbilityStateHash);
    if (!state || !VmEqual(Load<uint64_t>(state), Constant(vm, g_charging_const)) ||
        !FieldSlot(status, kBulletsPerChargeHash))
        return Outcome::WrongTarget;
    const uint64_t phase = FieldSlot(status, kChargePhaseHash);
    if (!phase || (Load<uint64_t>(phase) & kTypeMask) != kFloatType) return Outcome::NotNumber;
    const double current = NumberOf(Load<uint64_t>(phase));
    if (!(current < 1.0)) return Outcome::Unchanged;
    const double next = current + 1.0 / (kAbilityRefillSeconds * runtime_cheats_gameplay_fps());
    // The charge is a float: a step that leaves it a rounding error short of 1.0 must still make it ready.
    Store<uint64_t>(phase, NumberLike(Load<uint64_t>(phase), next >= 1.0 - 1e-6 ? 1.0 : next));
    return Outcome::Applied;
}

// The Add Ability Points bonus (per tree, active and passive) lives in the runtime so Online Play and a new session clear
// it. The game recomputes the unused points from the level schedule, talent-point items and spent upgrades; the bonus
// joins that sum for Player 1 and in the talent menu's own count.
void AddPointsNow(const VmContext &vm) {
    const uint64_t armor = FieldTable(vm.self, kArmorHash);
    const uint64_t active = FieldSlot(armor, kActivePointsHash), passive = FieldSlot(armor, kPassivePointsHash);
    const int per_tree = aln::cheats::kAbilityPointsAdded / 2;
    runtime_cheat_points_bonus_add(per_tree);
    if (!active || !passive || !IsNumber(Load<uint64_t>(active)) || !IsNumber(Load<uint64_t>(passive))) return;
    Store<uint64_t>(active, NumberLike(Load<uint64_t>(active), NumberOf(Load<uint64_t>(active)) + per_tree));
    Store<uint64_t>(passive, NumberLike(Load<uint64_t>(passive), NumberOf(Load<uint64_t>(passive)) + per_tree));
}

// The player's per-tick XP credit on top (0 when nothing is counted up). A pending Level Up turns a 0 into 1 so the
// award pass, and with it the game's own level check, runs this tick; the action is taken at that check.
// The game's own XP multiplier is the float `_money.pocket_multiplier`: the HUD shows its integer part and the XP award
// is scaled by it. One step makes it the next whole number, with the cap raised to it where the game would clamp it back.
Outcome RaiseXpMultiplier(const VmContext &vm) {
    const uint64_t money = FieldTable(vm.self, kMoneyHash);
    const uint64_t multiplier = FieldSlot(money, kPocketMultiplierHash);
    const uint64_t cap = FieldSlot(money, kPocketMultiplierMaxHash);
    const uint64_t is_max = FieldSlot(money, kPocketMultiplierIsMaxHash);
    const uint64_t use_pocket = FieldSlot(money, kUsePocketHash);
    if (!multiplier || !cap || !is_max || !use_pocket || !IsNumber(Load<uint64_t>(multiplier)) ||
        !IsNumber(Load<uint64_t>(cap))) {
        return Outcome::WrongTarget;
    }
    const double before = NumberOf(Load<uint64_t>(multiplier)), limit = NumberOf(Load<uint64_t>(cap));
    if (Load<uint64_t>(use_pocket) == kTrue || !std::isfinite(before) || !std::isfinite(limit) || before < 0.0) {
        return Outcome::WrongTarget;
    }
    const double next = std::min(std::floor(before) + 1.0, double(INT32_MAX));
    const double raised_cap = std::max(limit, next);
    Store<uint64_t>(multiplier, NumberLike(Load<uint64_t>(multiplier), next));
    Store<uint64_t>(cap, NumberLike(Load<uint64_t>(cap), raised_cap));
    Store<uint64_t>(is_max, next >= raised_cap ? kTrue : kFalse);
    return Outcome::Applied;
}

Outcome XpTick(const VmContext &vm) {
    if (vm.top < vm.base + 8) return Outcome::Stack;
    int slot = -1;
    if (!LocalSlot(vm, &slot)) return Outcome::NotPlayer;
    runtime_cheat_observe_slot(slot);
    Outcome outcome = Outcome::Unchanged;
    if (IsActionPlayer(vm) && runtime_cheat_take_action(int(aln::cheats::Action::AddAbilityPoints))) {
        AddPointsNow(vm);
        outcome = Outcome::Applied;
    }
    const int xp = int(aln::cheats::Action::AddXpMultiplier);
    if (runtime_cheat_action_pending_slot(xp, slot) && RaiseXpMultiplier(vm) ==Outcome::Applied &&
        runtime_cheat_take_action_slot(xp, slot)) {
        outcome = Outcome::Applied;
    }
    const uint64_t credit = Load<uint64_t>(vm.top - 8);
    if (runtime_cheat_action_pending_slot(int(aln::cheats::Action::LevelUp), slot) && IsInt(credit) && int32_t(credit) == 0) {
        Store<uint64_t>(vm.top - 8, kIntType | 1u);
        outcome = Outcome::Applied;
    }
    return outcome;
}

// The game's level check `threshold <= new armor XP` (threshold second, XP on top, the armor table eight below, the
// level cap six below). A Level Up raises the XP copy to the threshold once, so the game levels up through its own path.
Outcome LevelCheck(const VmContext &vm) {
    const int action = int(aln::cheats::Action::LevelUp);
    if (!runtime_cheat_action_pending(action)) return Outcome::CheatOff;
    if (vm.top < vm.base + 72) return Outcome::Stack;
    int slot = -1;
    if (!LocalSlot(vm, &slot)) return Outcome::NotPlayer;
    if (!runtime_cheat_action_pending_slot(action, slot)) return Outcome::Unchanged;
    const uint64_t armor = FieldTable(vm.self, kArmorHash);
    if (!armor || TableOf(Load<uint64_t>(vm.top - 72)) != armor) return Outcome::WrongTarget;
    const uint64_t xp = Load<uint64_t>(vm.top - 8), threshold = Load<uint64_t>(vm.top - 16), cap = Load<uint64_t>(vm.top - 56);
    const int64_t level = IntField(armor, kUpgradeLevelHash, -1);
    if (!IsNumber(xp) || !IsNumber(threshold) || !IsNumber(cap) || level < 0) return Outcome::NotNumber;
    if (NumberOf(threshold) <= NumberOf(xp)) return Outcome::Unchanged;
    if (!runtime_cheat_take_action_slot(action, slot)) return Outcome::Unchanged;
    if (double(level) >= NumberOf(cap)) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, threshold);
    return Outcome::Applied;
}

// The start of the game's unused-point count (`acc = 0` on top, the tree flag below the return address): the bonus
// is added before the level schedule, items and spent upgrades are counted, so spending it works as for earned points.
Outcome PointsStart(const VmContext &vm, uint64_t flag_depth, bool player) {
    const int bonus = runtime_cheat_points_bonus();
    if (bonus <= 0) return Outcome::CheatOff;
    if (vm.top < vm.base + flag_depth) return Outcome::Stack;
    if (player && !IsActionPlayer(vm)) return Outcome::NotPlayer;
    const uint64_t acc = Load<uint64_t>(vm.top - 8);
    if (!IsInt(acc) || int32_t(acc) != 0 || (Load<uint64_t>(vm.top - flag_depth) & kTypeMask) != kBoolType)
        return Outcome::WrongTarget;
    Store<uint64_t>(vm.top - 8, kIntType | uint32_t(bonus));
    return Outcome::Applied;
}

// The player that `value` (a machine reference) belongs to: the machine itself or up its owner chain; 0 otherwise.
uint64_t OwningPlayer(const VmContext &vm, uint64_t value) {
    if (!g_resolver_ready) return 0;
    return FollowOwner(vm.resolver_context, ResolveValue(vm.resolver_context, value), Constant(vm, g_player_const)).player;
}

struct DamageHit {
    double hp, min_hp, damage, scaled;
    bool lethal;
};

// An enemy's health step: `new = max(min_hp, hp - max(0, D))` is about to be written (H on top, new below; the frame's
// total damage D seven below and its largest hit, whose `from` names the attacker's root owner, four below). Only the HP
// loss is multiplied; D stays the game's for reactions, effects and stats, and death reads the new HP afterwards.
Outcome DamageScale(const VmContext &vm) {
    const int multiplier = runtime_cheat_value(int(Cheat::DamageMultiplier));
    if (multiplier <= 1) return Outcome::CheatOff;
    if (vm.top < vm.base + 64) return Outcome::Stack;
    if (IsPlayerMachine(vm)) return Outcome::NotPlayer;
    const uint64_t tag = FieldSlot(vm.self, kTagHash);
    if (!tag || !VmEqual(Load<uint64_t>(tag), Constant(vm, g_enemy_tag_const))) return Outcome::WrongTarget;
    const uint64_t health_value = Load<uint64_t>(vm.top - 8);
    const uint64_t health = FieldSlot(vm.self, kHealthComponentHash);
    if (!health || Load<uint64_t>(health) != health_value) return Outcome::WrongTarget;
    const uint64_t table = TableOf(health_value);
    const uint64_t hp_slot = FieldSlot(table, kHitpointsHash), min_slot = FieldSlot(table, kMinHitpointsHash);
    const uint64_t incoming = Load<uint64_t>(vm.top - 16), total = Load<uint64_t>(vm.top - 64);
    if (!hp_slot || !min_slot || !IsNumber(Load<uint64_t>(hp_slot)) || !IsNumber(Load<uint64_t>(min_slot)) ||
        !IsNumber(incoming) || !IsNumber(total))
        return Outcome::NotNumber;
    DamageHit hit{NumberOf(Load<uint64_t>(hp_slot)), NumberOf(Load<uint64_t>(min_slot)), NumberOf(total), 0.0, false};
    if (!std::isfinite(hit.hp) || !std::isfinite(hit.min_hp) || !std::isfinite(hit.damage)) return Outcome::NotNumber;
    const double expected = std::max(hit.min_hp, hit.hp - std::max(0.0, hit.damage));
    if (std::fabs(NumberOf(incoming) - expected) > 1e-3 * std::max(1.0, std::fabs(hit.hp))) return Outcome::WrongTarget;
    if (!(hit.damage > 0.0)) return Outcome::Unchanged;
    const uint64_t source = TableOf(Load<uint64_t>(vm.top - 40));
    const uint64_t from = FieldSlot(source, kFromHash);
    const uint64_t player = from ? OwningPlayer(vm, Load<uint64_t>(from)) : 0;
    const Seat attacker = ClassifyPlayerTable(player, Constant(vm, g_player_const));
    if (!runtime_cheat_unit_applies(int(attacker.kind))) return Outcome::NotPlayerOwned;
    hit.scaled = std::max(hit.min_hp, hit.hp - hit.damage * multiplier);
    hit.lethal = hit.scaled <= 0.0;
    Store<uint64_t>(vm.top - 16, NumberLike(incoming, hit.scaled));
    return Outcome::Applied;
}

// At setf current_ammo the weapon's own `_charges` is on top and the magazine's new count below it.
Outcome MagazineKeep(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::InfiniteAmmo))) return Outcome::CheatOff;
    if (vm.top < vm.base + 16) return Outcome::Stack;
    const uint64_t charges = FieldSlot(vm.self, kChargesHash);
    const uint64_t target = Load<uint64_t>(vm.top - 8);
    if (!charges || Load<uint64_t>(charges) != target) return Outcome::WrongTarget;
    if (!g_resolver_ready) return Outcome::NotPlayerOwned;
    const OwnerChain owner = FollowOwner(vm.resolver_context, vm.self, Constant(vm, g_player_const));
    if (owner.ownership != SCRIPT_OWNER_PLAYER_OWNED) return Outcome::NotPlayerOwned;
    const Seat seat = ClassifyPlayerTable(owner.player, Constant(vm, g_player_const));
    if (!runtime_cheat_unit_applies(int(seat.kind))) return Outcome::NotLocalHuman;
    return KeepNotLower(vm, FieldSlot(TableOf(target), kCurrentAmmoHash));
}

// A vec3 value: x, y and z floats from +0x10, as the game's natives read them.
constexpr uint64_t kVec3Type = 0x1600000000000000ull;
constexpr uint64_t kVec3XOffset = 0x10;

bool ReadVec3(uint64_t value, aln::noclip::Vec3 *out) {
    const uint64_t at = value & kPointerMask;
    if ((value & kTypeMask) != kVec3Type || !at) return false;
    out->x = Load<float>(at + kVec3XOffset);
    out->y = Load<float>(at + kVec3XOffset + 4);
    out->z = Load<float>(at + kVec3XOffset + 8);
    return true;
}

bool VecField(uint64_t table, uint32_t hash, aln::noclip::Vec3 *out) {
    const uint64_t slot = FieldSlot(table, hash);
    return slot && ReadVec3(Load<uint64_t>(slot), out);
}

void WriteVec3(uint64_t value, const aln::noclip::Vec3 &v) {
    const uint64_t at = value & kPointerMask;
    Store<float>(at + kVec3XOffset, v.x);
    Store<float>(at + kVec3XOffset + 4, v.y);
    Store<float>(at + kVec3XOffset + 8, v.z);
}

float NumberField(uint64_t table, uint32_t hash) {
    const uint64_t slot = FieldSlot(table, hash);
    return slot && IsNumber(Load<uint64_t>(slot)) ? float(NumberOf(Load<uint64_t>(slot))) : std::nanf("");
}

bool FlagSet(uint64_t table, uint32_t hash) {
    const uint64_t slot = FieldSlot(table, hash);
    return slot && Load<uint64_t>(slot) == kTrue;
}

// The placement request rigidbody_set_transform stores in the body's wrapper (the value's payload - 8): the matrix at
// +0xe0 (translation in its fourth row) and dirty bit 0x04 at +0xc8 until the physics sync applies it.
constexpr uint64_t kBodyRequestTranslation = 0x110, kBodyDirtyOffset = 0xc8;
constexpr uint8_t kBodyTransformDirty = 0x04;
constexpr uint64_t kBodyValueError = 0x0100000000000000ull;
constexpr uint64_t kMatrixTag = 0xd, kMatrixTranslation = 0x40;
const uint32_t *g_body_type = nullptr;

uint64_t BodyWrapper(uint64_t value) {
    const uint32_t type = g_body_type ? *g_body_type : 0;
    const uint64_t payload = value & kPointerMask;
    if (!type || uint32_t(value >> 57) != type || (value & kBodyValueError) || payload < 8) return 0;
    return payload - 8;
}

bool ReadTranslation(uint64_t at, aln::noclip::Vec3 *out) {
    out->x = Load<float>(at);
    out->y = Load<float>(at + 4);
    out->z = Load<float>(at + 8);
    return aln::noclip::Usable(*out);
}

bool MatrixField(uint64_t table, uint32_t hash, aln::noclip::Vec3 *out) {
    const uint64_t slot = FieldSlot(table, hash);
    const uint64_t value = slot ? Load<uint64_t>(slot) : 0;
    return value >> 57 == kMatrixTag && (value & kPointerMask) && ReadTranslation((value & kPointerMask) + kMatrixTranslation, out);
}

struct NoClipState {
    std::mutex mutex;
    aln::noclip::Control control;
    aln::noclip::WalkRate walk;
    int multiplier = 0;  ///< Movement Speed's multiplier in the last logged No Clip speed; 0 while not moving freely
    bool place = false;
    uint32_t place_machine = 0;
    aln::noclip::Vec3 at;
    bool probed = false, hit = false, accepted = false;  ///< the last ground probe, until the next frame's sample
    aln::noclip::Vec3 ground;
    int stage = -1;
    aln::noclip::Flow flow;
};

NoClipState g_noclip;
// Set while the controller is not idle or a placement waits: with No Clip Off the traps return at once.
std::atomic<bool> g_noclip_busy{false};

// The free-movement traps count only Player 1's own machine while No Clip moves it.
bool CountsFlow(const VmContext &vm) {
    return g_noclip.control.owner() == Load<uint32_t>(vm.machine) && !g_noclip.control.idle();
}

void Trace(const VmContext &vm) {
    aln::noclip::Flow &f = g_noclip.flow;
    if (f.frames == aln::noclip::kTraceFrame && f.trace_len < aln::noclip::kTraceLength) f.trace[f.trace_len++] = vm.offset;
}

// A checkpoint ran: Player 1's count, or the first other machine that ran it.
bool CountCheckpoint(const VmContext &vm, int &any) {
    if (g_noclip.control.idle()) return false;
    ++any;
    if (CountsFlow(vm)) {
        Trace(vm);
        return true;
    }
    if (!g_noclip.flow.other) g_noclip.flow.other = Load<uint32_t>(vm.machine);
    return false;
}

// Player 1's arrival at step `index` of the test's instructions (0 the instruction after the toggle branch, 4 the test).
void CountStep(const VmContext &vm, int index) {
    aln::noclip::Flow &f = g_noclip.flow;
    if (f.steps[index]++ == 0) f.depth[index] = vm.top >= vm.base ? int((vm.top - vm.base) / 8) : -1;
}

const char *g_live_window = nullptr;

// The live bytes from the instruction after the toggle branch to the end of the test, against the prepared script with
// each installed trap byte: a script the game rewrote, or another copy, shows here.
void ReadLive(const VmContext &vm) {
    aln::noclip::Flow &f = g_noclip.flow;
    if (f.has_live || !g_live_window) return;
    f.has_live = true;
    f.live_matches = true;
    for (size_t i = 0; i < aln::noclip::kLiveBytes && 2 * i + 1 < std::strlen(g_live_window); ++i) {
        f.live[i] = Load<uint8_t>(vm.pc + i);
        uint8_t expected = uint8_t(HexValue(g_live_window[2 * i]) << 4 | HexValue(g_live_window[2 * i + 1]));
        for (const Trap &t : g_traps)
            if (t.offset == vm.offset + i) expected = SCRIPT_TRAP_OPCODE;
        f.live_matches = f.live_matches && f.live[i] == expected;
    }
}

bool TrapInstalled(ScriptAction action) {
    return std::any_of(g_traps.begin(), g_traps.end(), [action](const Trap &t) { return t.action == action; });
}

void SampleBody(const VmContext &vm, aln::noclip::Sample &s) {
    const uint64_t slot = FieldSlot(vm.self, kRigidbodyHash);
    const uint64_t wrapper = slot ? BodyWrapper(Load<uint64_t>(slot)) : 0;
    s.body_read = wrapper && ReadTranslation(wrapper + kBodyRequestTranslation, &s.request);
    s.pending = s.body_read && (Load<uint8_t>(wrapper + kBodyDirtyOffset) & kBodyTransformDirty);
    s.has_view = MatrixField(vm.self, kTransformHash, &s.view);
}

void UpdateNoClipBusy() {
    g_noclip_busy.store(!g_noclip.control.idle() || g_noclip.place, std::memory_order_relaxed);
}

void QueuePlacement(bool place, uint32_t machine, const aln::noclip::Vec3 &at) {
    if (!place) return;
    g_noclip.place = true;
    g_noclip.place_machine = machine;
    g_noclip.at = at;
}

aln::noclip::Frame ObserveNoClip(const VmContext &vm, bool wanted) {
    aln::noclip::Frame f;
    f.now_ms = runtime_cheats_now_ms();
    f.machine = Load<uint32_t>(vm.machine);
    f.wanted = wanted;
    f.free_mode = FlagSet(vm.self, kWallhackHash);
    f.scripted = !FlagSet(vm.self, kAliveHash);
    for (const uint32_t flag : kScriptedFlags) f.scripted = f.scripted || FlagSet(vm.self, flag);
    f.has_pos = VecField(vm.self, kPosHash, &f.pos);
    f.has_marker = VecField(vm.self, kWallhackMarkerHash, &f.marker);
    const float speed = NumberField(vm.self, kMoveSpeedHash);
    f.move_speed = std::isfinite(speed) ? speed : 0.0f;
    f.rushing = FlagSet(vm.self, kIsRushingHash);
    return f;
}

// Player 1 moving under the game's own control: the walking speed free movement is steered at. Caller holds the lock.
int MovementSpeedMultiplier() {
    return std::max(runtime_cheat_value(int(Cheat::MovementSpeed)), 1);
}

// Measured per unit of the speed factor the body moved at (the game's own times Movement Speed's), so neither the
// multiplier nor a boost that has since ended becomes the base.
void LearnWalk(const aln::noclip::Frame &f) {
    const bool normal = f.has_pos && !f.scripted && !f.free_mode && !f.rushing;
    const float factor = GameSpeedFactor(aln::noclip::kSlot) * float(MovementSpeedMultiplier());
    g_noclip.walk.Observe(f.now_ms, normal, f.pos, f.move_speed, factor);
}

// The walking speed per unit of stick now: the measured base at the game's current factor, 0 when not measured.
float WalkRateNow() {
    return g_noclip.walk.rate() * GameSpeedFactor(aln::noclip::kSlot);
}

bool PlayerOne(const VmContext &vm) {
    const Seat seat = SelfSeat(vm);
    return seat.kind != aln::cheats::UnitKind::Other && runtime_cheat_unit_applies(int(seat.kind)) &&
           seat.slot == aln::noclip::kSlot;
}

// The branch after the debug toggle test (its bool on top): true runs the game's own toggle, which captures the marker
// at the character on the way in and only clears the flag on the way out.
Outcome NoClipToggle(const VmContext &vm) {
    const bool wanted = runtime_cheat_value(int(Cheat::NoClip)) != 0;
    if (!wanted && !g_noclip_busy.load(std::memory_order_relaxed)) {
        if ((runtime_cheats_supported() & aln::cheats::Bit(Cheat::NoClip)) && !runtime_cheats_online_locked() && PlayerOne(vm)) {
            const aln::noclip::Frame frame = ObserveNoClip(vm, false);
            std::lock_guard<std::mutex> lock(g_noclip.mutex);
            LearnWalk(frame);
        }
        return Outcome::CheatOff;
    }
    if (vm.top < vm.base + 8) return Outcome::Stack;
    const Seat seat = SelfSeat(vm);
    if (seat.kind == aln::cheats::UnitKind::Other) return Outcome::NotPlayer;
    if (!runtime_cheat_unit_applies(int(seat.kind)) || seat.slot != aln::noclip::kSlot) return Outcome::NotLocalHuman;
    if ((Load<uint64_t>(vm.top - 8) & kTypeMask) != kBoolType) return Outcome::WrongTarget;
    aln::noclip::Frame frame = ObserveNoClip(vm, wanted);
    aln::noclip::Decision decision;
    aln::noclip::Sample sample;
    int sample_index = 0;
    float rate = 0.0f;
    bool measured = false, speed_changed = false;
    const int multiplier = MovementSpeedMultiplier();
    {
        std::lock_guard<std::mutex> lock(g_noclip.mutex);
        LearnWalk(frame);
        frame.walk_rate = WalkRateNow();
        decision = g_noclip.control.Step(frame);
        rate = g_noclip.control.rate();
        measured = g_noclip.control.measured();
        const bool moving = !decision.ignored && g_noclip.control.phase() == aln::noclip::Phase::Free;
        speed_changed = moving && (decision.event == aln::noclip::Event::Enabled || multiplier != g_noclip.multiplier);
        g_noclip.multiplier = moving ? multiplier : 0;
        if (decision.event == aln::noclip::Event::Enabled) g_noclip.flow = {};
        if (!decision.ignored && g_noclip.control.phase() == aln::noclip::Phase::Free) {
            ++g_noclip.flow.frames;
            g_noclip.flow.wallhack_on += frame.free_mode;
            g_noclip.flow.owner = frame.machine;
            Trace(vm);
        }
        if (!decision.ignored) {
            // The ground probe's hold from the last frame stands while free movement goes on; nothing carries over.
            if (decision.place || g_noclip.control.phase() != aln::noclip::Phase::Free) g_noclip.place = false;
            QueuePlacement(decision.place, frame.machine, decision.at);
            if (g_noclip.control.sampling()) {
                sample_index = g_noclip.control.TakeSample();
                sample.flow = g_noclip.flow;
                sample.flow.hooks = TrapInstalled(SCRIPT_ACTION_NOCLIP_RESUME) && TrapInstalled(SCRIPT_ACTION_NOCLIP_ENTRY);
                sample.probed = g_noclip.probed;
                sample.hit = g_noclip.hit;
                sample.accepted = g_noclip.accepted;
                sample.ground = g_noclip.ground;
            }
            g_noclip.probed = false;
        }
        UpdateNoClipBusy();
    }
    if (decision.ignored) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, decision.toggle ? kTrue : kFalse);
    if (const char *text = aln::noclip::EventText(decision.event)) std::printf("Cheats: %s\n", text);
    if (speed_changed)
        std::printf("Cheats: No Clip speed %.2f per unit of stick: base %.2f (%s) x Movement Speed %dx\n",
                    rate * float(multiplier), rate,
                    measured ? "the character's measured walking speed" : "no walking measured yet: the free-movement base",
                    multiplier);
    if (decision.correction.report) {
        char line[384];
        aln::noclip::DescribeCorrection(decision.correction, line, sizeof(line));
        std::printf("Cheats: %s\n", line);
    }
    if (sample_index) {
        sample.stick = frame.move_speed;
        sample.marker = frame.marker;
        sample.has_body = frame.has_pos;
        sample.body = frame.pos;
        SampleBody(vm, sample);
        char line[1536];
        aln::noclip::Describe(sample, line, sizeof(line));
        std::printf("Cheats: %s\n", line);
        std::lock_guard<std::mutex> lock(g_noclip.mutex);
        g_noclip.stage = int(aln::noclip::Classify(sample));
    }
    if (decision.event == aln::noclip::Event::RecoveryFailed && !wanted) runtime_cheat_change(int(Cheat::NoClip), 1);
    return decision.toggle || decision.place ? Outcome::Applied : Outcome::Unchanged;
}

// The marker the movement is about to store (a fresh vec3 on top): a pending placement moves it, otherwise No Clip steers
// the game's step; the game's own ground probe and transform updates follow from there.
Outcome NoClipPlace(const VmContext &vm) {
    if (!g_noclip_busy.load(std::memory_order_relaxed)) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    const uint64_t value = Load<uint64_t>(vm.top - 8);
    if ((value & kTypeMask) != kVec3Type || !(value & kPointerMask)) return Outcome::WrongTarget;
    aln::noclip::Vec3 next, stored;
    const bool read = ReadVec3(value, &next) && VecField(vm.self, kWallhackMarkerHash, &stored);
    const bool moved = !read || std::fabs(next.x - stored.x) + std::fabs(next.y - stored.y) + std::fabs(next.z - stored.z) > 1.0e-4f;
    const uint32_t machine = Load<uint32_t>(vm.machine);
    aln::noclip::Vec3 at;
    {
        std::lock_guard<std::mutex> lock(g_noclip.mutex);
        const bool counted = CountsFlow(vm);
        if (counted) {
            ++g_noclip.flow.stores;
            g_noclip.flow.moved += moved;
        }
        if (g_noclip.place && g_noclip.place_machine == machine) {
            at = g_noclip.at;
            g_noclip.place = false;
            g_noclip.flow.replaced += counted;
            UpdateNoClipBusy();
        } else if (read && counted && g_noclip.control.phase() == aln::noclip::Phase::Free) {
            at = g_noclip.control.Steer(machine, stored, next, NumberField(vm.self, kFreeMoveRampHash),
                                        MovementSpeedMultiplier());
        } else {
            return Outcome::Unchanged;
        }
    }
    if (!aln::noclip::Usable(at)) return Outcome::NotNumber;
    WriteVec3(value, at);
    return Outcome::Applied;
}

// The probe's `jt` on `hit` (the bool on top, the raycast result below it). The hit path places the character at the
// result's hit_pos, so its height becomes the held one here; a false takes the game's own "no ground" path, which places
// nothing this frame, and the next step starts from the last accepted marker.
Outcome NoClipGround(const VmContext &vm) {
    if (!g_noclip_busy.load(std::memory_order_relaxed)) return Outcome::CheatOff;
    const uint64_t hit = vm.top >= vm.base + 16 ? Load<uint64_t>(vm.top - 8) : 0;
    {
        std::lock_guard<std::mutex> lock(g_noclip.mutex);
        if (CountsFlow(vm)) {
            ++g_noclip.flow.probes;
            g_noclip.flow.unreadable += (hit & kTypeMask) != kBoolType;
        }
    }
    if (vm.top < vm.base + 16) return Outcome::Stack;
    if ((hit & kTypeMask) != kBoolType) return Outcome::WrongTarget;
    aln::noclip::Probe probe;
    probe.machine = Load<uint32_t>(vm.machine);
    probe.hit = hit == kTrue;
    probe.has_at = VecField(TableOf(Load<uint64_t>(vm.top - 16)), kHitPosHash, &probe.at);
    probe.has_marker = VecField(vm.self, kWallhackMarkerHash, &probe.marker);
    aln::noclip::GroundDecision decision;
    {
        std::lock_guard<std::mutex> lock(g_noclip.mutex);
        decision = g_noclip.control.Ground(probe);
        if (decision.set_height && probe.hit && probe.has_at) {
            const uint64_t slot = FieldSlot(TableOf(Load<uint64_t>(vm.top - 16)), kHitPosHash);
            WriteVec3(Load<uint64_t>(slot), {probe.at.x, decision.height, probe.at.z});
        }
        QueuePlacement(decision.place, probe.machine, decision.at);
        g_noclip.probed = true;
        g_noclip.hit = probe.hit && probe.has_at;
        g_noclip.accepted = decision.accept;
        g_noclip.ground = probe.at;
        if (CountsFlow(vm)) {
            g_noclip.flow.hits += probe.hit;
            g_noclip.flow.accepted += probe.hit && decision.accept;
        }
        UpdateNoClipBusy();
    }
    if (const char *text = aln::noclip::EventText(decision.event)) std::printf("Cheats: %s\n", text);
    if (decision.accept || !probe.hit) return decision.place || decision.set_height ? Outcome::Applied : Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, kFalse);
    return Outcome::Applied;
}

// Free movement's own fall_through branch (1.06, KR; the message query's answer on top): true teleports the body 10 units
// down. Skipped while No Clip moves Player 1, so a pit trigger crossed at the held height does not drop the character.
Outcome NoClipFall(const VmContext &vm) {
    if (!g_noclip_busy.load(std::memory_order_relaxed)) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    const uint64_t drop = Load<uint64_t>(vm.top - 8);
    if ((drop & kTypeMask) != kBoolType) return Outcome::WrongTarget;
    aln::noclip::Event event = aln::noclip::Event::None;
    {
        std::lock_guard<std::mutex> lock(g_noclip.mutex);
        if (drop != kTrue || !g_noclip.control.SkipsFall(Load<uint32_t>(vm.machine))) return Outcome::Unchanged;
        event = g_noclip.control.FallSkipped();
    }
    Store<uint64_t>(vm.top - 8, kFalse);
    if (const char *text = aln::noclip::EventText(event)) std::printf("Cheats: %s\n", text);
    return Outcome::Applied;
}

// The block's `wallhack == true` branch (the bool on top): read only, so the snapshot can tell whether the free-movement
// block runs at all.
Outcome NoClipEntry(const VmContext &vm) {
    if (!g_noclip_busy.load(std::memory_order_relaxed)) return Outcome::CheatOff;
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    if (!CountCheckpoint(vm, g_noclip.flow.any_tests)) return Outcome::Unchanged;
    CountStep(vm, 4);
    const uint64_t taken = vm.top >= vm.base + 8 ? Load<uint64_t>(vm.top - 8) : 0;
    if (taken == kTrue) ++g_noclip.flow.entered;
    else if (taken == kFalse) ++g_noclip.flow.skipped;
    else ++g_noclip.flow.test_unreadable;
    return Outcome::Unchanged;
}

// The first instruction after the toggle branch (`reserve`, nothing on the stack to read): counted only.
Outcome NoClipResume(const VmContext &vm) {
    if (!g_noclip_busy.load(std::memory_order_relaxed)) return Outcome::CheatOff;
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    if (CountCheckpoint(vm, g_noclip.flow.any_after_toggle)) {
        ++g_noclip.flow.after_toggle;
        CountStep(vm, 0);
        ReadLive(vm);
    }
    return Outcome::Unchanged;
}

// getv, true and eq between the instruction after the toggle branch and the test: counted only.
Outcome NoClipStep(const VmContext &vm) {
    if (!g_noclip_busy.load(std::memory_order_relaxed)) return Outcome::CheatOff;
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    int unused = 0;
    if (!CountCheckpoint(vm, unused)) return Outcome::Unchanged;
    for (const Trap &t : g_traps)
        if (t.action == SCRIPT_ACTION_NOCLIP_RESUME && vm.offset > t.offset && vm.offset - t.offset <= 8)
            CountStep(vm, vm.offset - t.offset == 2 ? 1 : vm.offset - t.offset == 7 ? 2 : 3);
    return Outcome::Unchanged;
}

void ResetNoClip() {
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    g_noclip.control.Reset();
    g_noclip.walk = {};
    g_noclip.multiplier = 0;
    g_noclip.place = false;
    g_noclip.probed = false;
    g_noclip.stage = -1;
    g_noclip.flow = {};
    UpdateNoClipBusy();
}

} // namespace

extern "C" const ScriptBuild *script_hook_build(const char *build) {
    for (const ScriptBuild &row : kBuilds)
        if (build && std::string_view(build) == row.build) return &row;
    return nullptr;
}

extern "C" unsigned script_site_cheat_bit(ScriptAction action) {
    switch (action) {
    case SCRIPT_ACTION_HEALTH_FLOOR: return aln::cheats::Bit(Cheat::InfiniteHealth);
    case SCRIPT_ACTION_RUSH_KEEP: return aln::cheats::Bit(Cheat::InfiniteRush);
    case SCRIPT_ACTION_MAGAZINE_KEEP: return aln::cheats::Bit(Cheat::InfiniteAmmo);
    case SCRIPT_ACTION_MOVE_SPEED: return aln::cheats::Bit(Cheat::MovementSpeed);
    case SCRIPT_ACTION_DAMAGE_SCALE: return aln::cheats::Bit(Cheat::DamageMultiplier);
    case SCRIPT_ACTION_COOLDOWN_GRENADE:
    case SCRIPT_ACTION_COOLDOWN_ABILITY: return aln::cheats::Bit(Cheat::FastCooldowns);
    case SCRIPT_ACTION_XP_TICK:
        return aln::cheats::Bit(aln::cheats::Action::LevelUp) | aln::cheats::Bit(aln::cheats::Action::AddAbilityPoints) |
               aln::cheats::Bit(aln::cheats::Action::AddXpMultiplier);
    case SCRIPT_ACTION_LEVEL_CHECK: return aln::cheats::Bit(aln::cheats::Action::LevelUp);
    case SCRIPT_ACTION_POINTS_PLAYER:
    case SCRIPT_ACTION_POINTS_MENU: return aln::cheats::Bit(aln::cheats::Action::AddAbilityPoints);
    case SCRIPT_ACTION_NOCLIP_TOGGLE:
    case SCRIPT_ACTION_NOCLIP_PLACE:
    case SCRIPT_ACTION_NOCLIP_GROUND:
    case SCRIPT_ACTION_NOCLIP_ENTRY:
    case SCRIPT_ACTION_NOCLIP_RESUME:
    case SCRIPT_ACTION_NOCLIP_STEP:
    case SCRIPT_ACTION_NOCLIP_FALL: return aln::cheats::Bit(Cheat::NoClip);
    case SCRIPT_ACTION_STEALTH: return aln::cheats::Bit(Cheat::Stealth);
    case SCRIPT_ACTION_INVADER_JOIN:
    case SCRIPT_ACTION_INVADER_REQUEST:
    case SCRIPT_ACTION_INVADER_MISSION:
    case SCRIPT_ACTION_INVADER_REQUEST_MENU:
    case SCRIPT_ACTION_INVADER_GAME_INIT:
    case SCRIPT_ACTION_INVADER_HOST_ADMISSION:
    case SCRIPT_ACTION_INVADER_HOST_PRESENT:
    case SCRIPT_ACTION_INVADER_HOST_DISABLED:
    case SCRIPT_ACTION_INVADER_PERMISSION:
    case SCRIPT_ACTION_INVASION_KILLED_INVADER:
    case SCRIPT_ACTION_INVASION_KILLED_DEFENDER:
    case SCRIPT_ACTION_INVASION_INVADER_DIED:
    case SCRIPT_ACTION_INVASION_DEFENDER_DIED: return SCRIPT_INVASION_BIT;
    case SCRIPT_ACTION_HOSTING_RESTORE_INVASION:
    case SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE:
    case SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS:
    case SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE:
    case SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS:
    case SCRIPT_ACTION_HOSTING_SQUAD_INVASION:
    case SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY:
    case SCRIPT_ACTION_HOSTING_TOUCH_INVASION: return SCRIPT_HOSTING_BIT;
    }
    return 0;
}

extern "C" unsigned script_build_cheats(const ScriptBuild *build) {
    unsigned cheats = 0;
    for (size_t i = 0; build && i < build->site_count; ++i) cheats |= script_site_cheat_bit(build->sites[i].action);
    return cheats;
}

extern "C" unsigned script_build_invasion(const ScriptBuild *build) {
    return HasInvasionSites(build) ? SCRIPT_INVASION_BIT : 0u;
}

extern "C" unsigned script_build_hosting(const ScriptBuild *build) {
    return HasHostingSites(build) ? SCRIPT_HOSTING_BIT : 0u;
}

extern "C" unsigned script_sites_verify(const uint8_t *bytecode, size_t size, const ScriptBuild *build, unsigned wanted,
                                        const char **why) {
    const char *scratch;
    if (!why) why = &scratch;
    *why = "";
    if (!bytecode || !build || size < 4 * kHeaderWords) return *why = "no bytecode", 0u;
    uint32_t header[kHeaderWords];
    std::memcpy(header, bytecode, sizeof(header));
    if (header[kMagicWord] != kMagic || header[kCodeBaseWord] != build->code_base ||
        header[kCodeSizeWord] != build->code_size || uint64_t(build->code_base) + build->code_size > size)
        return *why = "bytecode layout differs", 0u;
    if (!NamesHold(bytecode, size, header, *build)) return *why = "player machine names differ", 0u;
    const uint8_t *code = bytecode + build->code_base;
    const std::vector<bool> starts = InstructionStarts(code, build->code_size);
    if (starts.empty()) return *why = "bytecode does not decode", 0u;
    unsigned failed = 0;
    std::vector<uint32_t> offsets;
    for (const ScriptSite *each : SitesOf(build)) {
        const ScriptSite &site = *each;
        const unsigned bit = script_site_cheat_bit(site.action);
        if (!(wanted & bit)) continue;
        std::vector<uint8_t> window;
        const bool exact = site.offset < build->code_size && starts[site.offset] && SiteWindow(code, build->code_size, site, window);
        const bool unique = exact && Occurrences(code, build->code_size, window) == 1;
        const bool distinct = std::find(offsets.begin(), offsets.end(), site.offset) == offsets.end();
        if (!exact || !unique || !distinct) {
            failed |= bit;
            if (!**why) *why = !exact ? "a site differs" : !unique ? "a site is ambiguous" : "two sites share an instruction";
        }
        offsets.push_back(site.offset);
    }
    return wanted & (script_build_cheats(build) | script_build_invasion(build) | script_build_hosting(build)) & ~failed;
}

extern "C" unsigned script_sites_apply(uint8_t *bytecode, size_t size, const ScriptBuild *build, unsigned cheats) {
    script_traps_reset();
    if (!bytecode || !build || uint64_t(build->code_base) + build->code_size > size) return 0;
    uint8_t *code = bytecode + build->code_base;
    const std::vector<const ScriptSite *> sites = SitesOf(build);
    for (const ScriptSite *site : sites) {
        std::vector<uint8_t> window;
        if ((cheats & script_site_cheat_bit(site->action)) && !SiteWindow(code, build->code_size, *site, window))
            cheats &= ~script_site_cheat_bit(site->action);
    }
    for (const ScriptSite *site : sites)
        if (cheats & script_site_cheat_bit(site->action)) g_traps.push_back({site->offset, site->opcode, site->action, false});
    std::sort(g_traps.begin(), g_traps.end(), [](const Trap &a, const Trap &b) { return a.offset < b.offset; });
    // A trap the loader's walk would read differently waits for the live code; the others go into the stream.
    const std::vector<uint8_t> original(code, code + build->code_size);
    const std::vector<bool> walk = LoaderStarts(original.data(), original.size());
    for (size_t i = 0; i < g_traps.size(); ++i) {
        Trap &t = g_traps[i];
        code[t.offset] = SCRIPT_TRAP_OPCODE;
        bool neutral = walk[t.offset] && LoaderNeutral(original.data(), code, original.size(), t.offset);
        for (size_t j = i; neutral && j-- > 0 && t.offset - g_traps[j].offset <= kLoaderResyncSteps;)
            if (!g_traps[j].deferred) neutral = LoaderNeutral(original.data(), code, original.size(), g_traps[j].offset);
        t.deferred = !neutral;
        if (t.deferred) {
            code[t.offset] = t.opcode;
            ++g_deferred_count;
        }
    }
    for (const Trap &t : g_traps)
        if (t.action == SCRIPT_ACTION_INVADER_MISSION) {
            const int32_t back = int32_t(t.offset + 2u);
            g_mission_snippet = {0x04, 0x0b, 0x01, 0x14, 0x17, 0x1d, 0x69, 0x43, 0x0b, 0x00, 0x1b,
                                 uint8_t(back), uint8_t(back >> 8), uint8_t(back >> 16), uint8_t(back >> 24)};
            g_mission_snippet_ready = true;
        }
    g_player_const = build->player_const;
    g_live_window = nullptr;
    for (size_t i = 0; i < build->site_count; ++i)
        if (build->sites[i].action == SCRIPT_ACTION_NOCLIP_RESUME && (cheats & aln::cheats::Bit(Cheat::NoClip)))
            g_live_window = build->sites[i].window;
    g_charging_const = build->charging_const;
    g_enemy_tag_const = build->enemy_tag_const;
    g_active = cheats;
    return cheats;
}

extern "C" unsigned script_owner_cheats(void) {
    unsigned cheats = ~0u;
    if (!g_resolver_ready) cheats &= ~aln::cheats::Bit(Cheat::InfiniteAmmo);
    return cheats;
}

extern "C" void script_resolver_set_verified(int verified) {
    g_resolver_ready = verified != 0;
}

extern "C" unsigned script_traps_active(void) {
    return g_active;
}

extern "C" void script_traps_reset(void) {
    g_traps.clear();
    g_mission_snippet_ready = false;
    g_deferred_count = 0;
    g_deferred_code.store(0, std::memory_order_relaxed);
    g_active = 0;
    ResetNoClip();
}

extern "C" const uint8_t *script_loader_lengths(void) {
    return kLoaderLengths;
}

extern "C" unsigned script_traps_deferred(void) {
    return g_deferred_count;
}

extern "C" unsigned script_traps_of(unsigned bit, unsigned *deferred) {
    unsigned count = 0, late = 0;
    for (const Trap &t : g_traps)
        if (script_site_cheat_bit(t.action) & bit) ++count, late += t.deferred;
    if (deferred) *deferred = late;
    return count;
}

extern "C" int script_traps_deferred_live(void) {
    return g_deferred_count && g_deferred_code.load(std::memory_order_relaxed) != 0;
}

extern "C" int script_noclip_request_ground_reset(void) {
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    if (g_noclip.control.phase() != aln::noclip::Phase::Free) return 0;
    g_noclip.control.RequestGroundReset();
    return 1;
}

extern "C" int script_noclip_snapshot_stage(void) {
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    return g_noclip.stage;
}

extern "C" int script_noclip_flow(int *counts, int count) {
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    const aln::noclip::Flow &f = g_noclip.flow;
    const int all[] = {f.frames,   f.wallhack_on, f.after_toggle, f.any_after_toggle, f.entered,         f.skipped,
                       f.any_tests, f.stores,     f.moved,        f.replaced,         f.probes,          f.unreadable,
                       f.hits,     f.accepted,    f.steps[0],     f.steps[1],         f.steps[2],        f.steps[3],
                       f.steps[4], f.test_unreadable, f.has_live, f.live_matches,     f.trace_len};
    int written = 0;
    for (; counts && written < count && written < int(std::size(all)); ++written) counts[written] = all[written];
    return written;
}

extern "C" int script_noclip_phase(void) {
    std::lock_guard<std::mutex> lock(g_noclip.mutex);
    return int(g_noclip.control.phase());
}

namespace {

constexpr char kDispatchPattern[] =
    "4d89f3410fb61b4d8d7301" "4883fb74" "0f87????????" "488d05????????" "41bcffffffff" "4889c1" "48630499" "4801c8" "ffe0";
constexpr char kTrapHandlerBytes[] = "498b82980000004c89d3488b";
constexpr char kConstHandlerBytes[] = "498b8a98000000410fb74301488bb530fcffff";
constexpr char kGetVarHandlerBytes[] =
    "4963829000000048b9ffffffffffffff00418b7b0131f6498b84c28000000048" "21c84c8b4010488b4018";
constexpr char kJumpHelperBytes[] = "488b8d38fcffff4c6371144901c64901ce";
constexpr uint32_t kDispatchTableLea = 0x15;
// The resolver with its RIP-relative and call displacements left open; the same function in every supported build.
constexpr char kResolverPattern[] = "554889e54157415641554154534883ec184c8b2d????????4989f74989fe48b90000000000000024498b4500488945d048b800000000000000fe498b1f4821d84839c80f843d02000048b900000000000000124839c8754d498b46184c8b4008488b0831c04c89c64829ce48c1ee048d56ff83fe027c6a660f1f8400000000008d3410d1fe4863f64889f748c1e704391c398d7e010f43f80f42f289f289f839f77cddeb4048b9000000000000000e4839c8741348b900000000000000104839c80f85e2000000ba05030000c4e268f7cbc4c268f7565039d1752d498d4e08eb5889d631ff39f7751685f678124863c648c1e004391c0175064801c14989c8498b5808e97e01000048ba00000000000000104839d00f8508010000498b1689c9488b5250488b5208488b0cca4885c90f84250100004883c120488b09ba08180000c4e2e8f7f34869f6c8000000488b51308b7c32048b0c3285ff0f849700000039d90f858f000000498b7e2048b900000000000000013b1f0f85ae0000004863bc329000000048bb00000000000000104839d80f85d60000004801f2488b9cfa80000000e9dd00000048c1eb3989dfe8????????488d5dc84c89fe4989c44889dfe8????????4889df4989dfe8????????4889c1488d35????????31c04c89f74c89e231dbe8????????4c89ffe8????????e98f00000085ff488d05????????488d15????????488d35????????4c89f74189d8480f45d031c0e8????????31dbeb63488d35????????eb3548bb00000000000000104839d848638432900000000f95c3837f4002742e84db742abf0100000029c74863c7eb1e488d35????????31c04c89f731dbe8????????eb17b80100000029f848984801f2480b8cc2800000004889cb498b4500483b45d075124889d84883c4185b415c415d415e415f5dc3";
constexpr uint32_t kContextSetup = 0x95;
constexpr char kContextSetupBytes[] =
    "48899d10ffffff4c89ad18ffffffc5fa118520ffffff488b83c80000008a401c888524ffffff488b7b40488b07ff50184d89fa4889852"
    "8ffffff4c899530ffffffc78550ffffff00000000498d92a0000000418b0248899518fcffff898560ffffff";
// rigidbody_set_transform with its type-global displacement left open; the same function in every supported build.
constexpr char kTransformNativePattern[] =
    "554889e54157415653504989fe488d0d????????498b4628488b004889c248c1ea393b110f85ca00000049bfffffffffffffff004889c131db"
    "4c21f974074883c1f84889cb498d4f014885c10f85ab000000488b7b404885ff7408488b07ff5008eb0c488b4350482b434848c1e80285c074"
    "66498b4628488b40084889c148c1e9394883f90d0f85850000004c21f8c5f8284010c5f8284820c5f8285030c5f8285840c5f82983e0000000"
    "c5f8298bf0000000c5f8299300010000c5f8299b10010000808bc800000004c6431b014883c408";
// The native's type check reads the rigid body type through `lea rcx, [rip + global]` at this offset.
constexpr uint32_t kTransformNativeTypeLea = 0xd;
constexpr uint32_t kGetFieldResolverCall = 0x1c;
constexpr uint32_t kHelperSearch = 0x5000;

bool PatternAt(const uint8_t *image, uint64_t size, uint64_t at, const char *pattern) {
    const size_t count = std::strlen(pattern) / 2;
    if (at > size || size - at < count) return false;
    for (size_t i = 0; i < count; ++i) {
        const char *pair = pattern + 2 * i;
        if (pair[0] != '?' && image[at + i] != uint8_t(HexValue(pair[0]) << 4 | HexValue(pair[1]))) return false;
    }
    return true;
}

int64_t TableTarget(const uint8_t *image, uint32_t table, uint32_t opcode) {
    int32_t entry;
    std::memcpy(&entry, image + table + 4u * opcode, 4);
    return int64_t(table) + entry;
}

} // namespace

extern "C" int script_body_verify(const uint8_t *image, uint64_t size, const ScriptBuild *build, const char **why) {
    const char *scratch;
    if (!why) why = &scratch;
    g_body_type = nullptr;
    if (!build || !build->transform_native) return *why = "not a supported build", 0;
    if (!PatternAt(image, size, build->transform_native, kTransformNativePattern))
        return *why = "rigidbody_set_transform differs", 0;
    int32_t displacement;
    std::memcpy(&displacement, image + build->transform_native + kTransformNativeTypeLea + 3, 4);
    const int64_t global = int64_t(build->transform_native) + kTransformNativeTypeLea + 7 + displacement;
    if (global < 0 || uint64_t(global) + 4 > size) return *why = "the rigid body type leaves the image", 0;
    g_body_type = reinterpret_cast<const uint32_t *>(image + global);
    return 1;
}

extern "C" void script_body_reset(void) {
    g_body_type = nullptr;
}

extern "C" int script_interpreter_verify(const uint8_t *image, uint64_t size, const ScriptBuild *build, const char **why) {
    const char *scratch;
    if (!why) why = &scratch;
    if (!build) return *why = "not a supported build", 0;
    if (!PatternAt(image, size, build->dispatch, kDispatchPattern)) return *why = "interpreter dispatch differs", 0;
    int32_t lea;
    std::memcpy(&lea, image + build->dispatch + kDispatchTableLea + 3, 4);
    if (int64_t(build->dispatch) + kDispatchTableLea + 7 + lea != build->table ||
        uint64_t(build->table) + 4u * SCRIPT_OPCODE_COUNT > size)
        return *why = "opcode table differs", 0;
    if (TableTarget(image, build->table, SCRIPT_TRAP_OPCODE) != build->trap_handler ||
        !PatternAt(image, size, build->trap_handler, kTrapHandlerBytes))
        return *why = "trap opcode handler differs", 0;
    if (!PatternAt(image, size, uint64_t(TableTarget(image, build->table, 0x08)), kConstHandlerBytes) ||
        !PatternAt(image, size, uint64_t(TableTarget(image, build->table, 0x17)), kGetVarHandlerBytes))
        return *why = "interpreter frame layout differs", 0;
    const std::vector<uint8_t> helper = Unhex(kJumpHelperBytes);
    if (uint64_t(build->dispatch) + kHelperSearch > size ||
        Occurrences(image + build->dispatch, kHelperSearch, helper) != 1)
        return *why = "interpreter jump helper differs", 0;
    return 1;
}

extern "C" int script_resolver_verify(const uint8_t *image, uint64_t size, const ScriptBuild *build, const char **why) {
    const char *scratch;
    if (!why) why = &scratch;
    if (!build) return *why = "not a supported build", 0;
    if (!PatternAt(image, size, build->resolver, kResolverPattern)) return *why = "machine resolver differs", 0;
    if (!PatternAt(image, size, uint64_t(build->interpreter) + kContextSetup, kContextSetupBytes))
        return *why = "interpreter context differs", 0;
    const int64_t getf = TableTarget(image, build->table, 0x11);
    int32_t call;
    std::memcpy(&call, image + getf + kGetFieldResolverCall + 1, 4);
    if (image[getf + kGetFieldResolverCall] != 0xe8 || getf + kGetFieldResolverCall + 5 + call != build->resolver)
        return *why = "field access does not use the resolver", 0;
    return 1;
}

namespace {

bool PrefixAt(const uint8_t *image, uint64_t size, uint64_t at, const char *pattern, size_t count) {
    if (at > size || size - at < count) return false;
    for (size_t i = 0; i < count; ++i) {
        const char *pair = pattern + 2 * i;
        if (pair[0] != '?' && image[at + i] != uint8_t(HexValue(pair[0]) << 4 | HexValue(pair[1]))) return false;
    }
    return true;
}

uint32_t CountPattern(const uint8_t *image, uint64_t size, const char *pattern, size_t count, uint64_t *first) {
    uint32_t found = 0;
    for (uint64_t at = 0; count <= size && at <= size - count && found < ALN_SITE_COUNT_LIMIT; ++at)
        if (PrefixAt(image, size, at, pattern, count) && !found++ && first) *first = at;
    return found;
}

void ScanAnchor(AlnSiteAnchor *anchor, const uint8_t *image, uint64_t size, const char *pattern) {
    const size_t count = std::strlen(pattern) / 2;
    anchor->matches = CountPattern(image, size, pattern, count, &anchor->first);
    if (!anchor->matches)
        anchor->partial = CountPattern(image, size, pattern, std::min<size_t>(count, ALN_SITE_PARTIAL_BYTES), nullptr);
}

} // namespace

extern "C" int script_interpreter_locate(const uint8_t *image, uint64_t size, ScriptBuild *build, AlnSiteScan *scan,
                                         const char **why) {
    *build = ScriptBuild{};
    build->build = "located";
    scan->count = 0;
    AlnSiteAnchor *dispatch = aln_site_anchor(scan, "interpreter dispatch");
    AlnSiteAnchor *resolver = aln_site_anchor(scan, "machine resolver");
    AlnSiteAnchor *context = aln_site_anchor(scan, "interpreter context");
    ScanAnchor(dispatch, image, size, kDispatchPattern);
    ScanAnchor(resolver, image, size, kResolverPattern);
    ScanAnchor(context, image, size, kContextSetupBytes);
    if (size > UINT32_MAX) return *why = "the image is too large", 0;
    if (dispatch->matches != 1)
        return *why = dispatch->matches ? "the interpreter dispatch is not unique" : "the interpreter dispatch not found", 0;
    int32_t lea;
    std::memcpy(&lea, image + dispatch->first + kDispatchTableLea + 3, 4);
    const int64_t table = int64_t(dispatch->first) + kDispatchTableLea + 7 + lea;
    if (table < 0 || uint64_t(table) + 4u * SCRIPT_OPCODE_COUNT > size) return *why = "the opcode table leaves the image", 0;
    const int64_t trap = TableTarget(image, uint32_t(table), SCRIPT_TRAP_OPCODE);
    if (trap < 0 || uint64_t(trap) >= size) return *why = "the trap opcode handler leaves the image", 0;
    build->dispatch = uint32_t(dispatch->first);
    build->table = uint32_t(table);
    build->trap_handler = uint32_t(trap);
    if (resolver->matches == 1) build->resolver = uint32_t(resolver->first);
    if (context->matches == 1 && context->first >= kContextSetup) build->interpreter = uint32_t(context->first - kContextSetup);
    return 1;
}

extern "C" size_t script_hook_stub_bytes(void) {
    return guest_hook_stub_size();
}

namespace {

constexpr uint32_t kJoinGameHash = 0xa6b71798u;
constexpr uint32_t kJoinInvaderHash = 0xdbb6c564u;

// setvar join_game_invader after `pick 1; getf join_invader`: the flag at top - 8, the stop_scan message at top - 24.
// The message must hold that same flag, so a different stack is never written.
Outcome InvaderJoin(const VmContext &vm) {
    const uint64_t flag = Load<uint64_t>(vm.top - 8);
    const uint64_t message = TableOf(Load<uint64_t>(vm.top - 24));
    const uint64_t flag_slot = FieldSlot(message, kJoinInvaderHash);
    const bool absent = !flag_slot && message;
    if (!message || (flag_slot && Load<uint64_t>(flag_slot) != flag)) {
        runtime_invasion_join(nullptr, INVASION_FLAG_ABSENT);
        return Outcome::Stack;
    }
    char session[129] = {};
    const uint64_t session_slot = FieldSlot(message, kJoinGameHash);
    if (const char *text = session_slot ? StringText(Load<uint64_t>(session_slot)) : nullptr)
        std::memcpy(session, text, strnlen(text, sizeof(session) - 1));
    const int native = absent ? INVASION_FLAG_ABSENT : flag == kTrue ? INVASION_FLAG_TRUE : INVASION_FLAG_FALSE;
    const int invader = runtime_invasion_join(session[0] ? session : nullptr, native);
    if (invader == (native == INVASION_FLAG_TRUE)) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, invader ? kTrue : kFalse);
    return Outcome::Applied;
}

constexpr uint32_t kParagonLevelHash = 0xfa951185u;

// setf is_invader of the join request: the value at top - 16 (the false the game always pushes), the request table at top - 8.
// The runtime says whether this join is an invasion, so the invitation's request carries the flag the mission list's does.
Outcome InvaderRequest(const VmContext &vm) {
    const uint64_t table = TableOf(Load<uint64_t>(vm.top - 8));
    if (!table || !FieldSlot(table, kParagonLevelHash)) return Outcome::Stack;
    const uint64_t flag = Load<uint64_t>(vm.top - 16);
    if (flag != kTrue && flag != kFalse) return Outcome::Stack;
    if (!runtime_invasion_request(flag == kTrue)) return Outcome::Unchanged;
    if (flag == kTrue) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 16, kTrue);
    return Outcome::Applied;
}

constexpr uint32_t kDataHash = 0x349e4fe4u;
constexpr uint32_t kGameModeHash = 0xd0eaf594u;
constexpr uint32_t kIsPrivateHash = 0x2e39ac62u;

// The game's mode of the screen that runs the site: its Data.game_mode, "normal" or "hardcore".
int HostingMode(const VmContext &vm) {
    const uint64_t data = FieldSlot(vm.self, kDataHash);
    const uint64_t slot = data ? FieldSlot(TableOf(Load<uint64_t>(data)), kGameModeHash) : 0;
    const char *mode = slot ? StringText(Load<uint64_t>(slot)) : nullptr;
    if (!mode) return HOSTING_MODE_UNKNOWN;
    if (!std::strncmp(mode, "normal", kMaxStringText)) return HOSTING_MODE_NORMAL;
    if (!std::strncmp(mode, "hardcore", kMaxStringText)) return HOSTING_MODE_HARDCORE;
    return HOSTING_MODE_UNKNOWN;
}

constexpr uint32_t kInvadeHash = 0x43691d17u;
constexpr uint32_t kIsInvitedHash = 0x6ad096d4u;

int NativeFlag(uint64_t value) {
    return value == kTrue ? INVASION_FLAG_TRUE : value == kFalse ? INVASION_FLAG_FALSE : INVASION_FLAG_ABSENT;
}

// The mission run_game just stored in selected_mission, at top - 8. Whether it becomes the game's own Invade mission:
// only an invitation's mission (is_invited, no invade) while this process holds an admitted invader room.
bool InvaderMission(const VmContext &vm) {
    const uint64_t mission = TableOf(Load<uint64_t>(vm.top - 8));
    if (!mission) return false;
    const uint64_t invited = FieldSlot(mission, kIsInvitedHash);
    const uint64_t invade = FieldSlot(mission, kInvadeHash);
    const int is_invited = invited && Load<uint64_t>(invited) == kTrue;
    const int mode = HostingMode(vm);
    const char *text = mode == HOSTING_MODE_NORMAL ? "normal" : mode == HOSTING_MODE_HARDCORE ? "hardcore" : "unknown";
    return runtime_invasion_mission(is_invited, invade ? NativeFlag(Load<uint64_t>(invade)) : INVASION_FLAG_ABSENT, text) != 0;
}

// The game's own invasion steps, reported and never changed: the flag each one reads, or ABSENT when it reads none.
void InvasionObserved(ScriptAction action, const VmContext &vm) {
    const bool value = vm.top >= vm.base + 8;
    switch (action) {
    case SCRIPT_ACTION_INVADER_REQUEST_MENU:
        if (vm.top >= vm.base + 16) runtime_invasion_native(INVASION_NATIVE_REQUEST, NativeFlag(Load<uint64_t>(vm.top - 16)));
        return;
    case SCRIPT_ACTION_INVADER_GAME_INIT:
        if (value) runtime_invasion_native(INVASION_NATIVE_GAME_INIT, NativeFlag(Load<uint64_t>(vm.top - 8)));
        return;
    case SCRIPT_ACTION_INVADER_HOST_ADMISSION:
        if (value) runtime_invasion_native(INVASION_NATIVE_HOST_ADMISSION, NativeFlag(Load<uint64_t>(vm.top - 8)));
        return;
    case SCRIPT_ACTION_INVADER_PERMISSION:
        if (value) runtime_invasion_native(INVASION_NATIVE_PERMISSION, NativeFlag(Load<uint64_t>(vm.top - 8)));
        return;
    case SCRIPT_ACTION_INVADER_HOST_PRESENT: return runtime_invasion_native(INVASION_NATIVE_HOST_PRESENT, INVASION_FLAG_ABSENT);
    case SCRIPT_ACTION_INVADER_HOST_DISABLED: return runtime_invasion_native(INVASION_NATIVE_HOST_DISABLED, INVASION_FLAG_ABSENT);
    case SCRIPT_ACTION_INVASION_KILLED_INVADER: return runtime_invasion_native(INVASION_NATIVE_KILLED_INVADER, INVASION_FLAG_ABSENT);
    case SCRIPT_ACTION_INVASION_KILLED_DEFENDER: return runtime_invasion_native(INVASION_NATIVE_KILLED_DEFENDER, INVASION_FLAG_ABSENT);
    case SCRIPT_ACTION_INVASION_INVADER_DIED: return runtime_invasion_native(INVASION_NATIVE_INVADER_DIED, INVASION_FLAG_ABSENT);
    case SCRIPT_ACTION_INVASION_DEFENDER_DIED: return runtime_invasion_native(INVASION_NATIVE_DEFENDER_DIED, INVASION_FLAG_ABSENT);
    default: return;
    }
}

// setf of a Hosting option: the value the game is about to store at top - 16, the table it goes to at top - 8. A squad
// never allows invasion while it is private, unless the game is Hardcore (the game's own rule, applied to the message).
Outcome HostingOption(ScriptAction action, const VmContext &vm) {
    const uint64_t table = TableOf(Load<uint64_t>(vm.top - 8));
    if (!table) return Outcome::WrongTarget;
    const int mode = HostingMode(vm);
    AlnHostingStart start;
    const bool any = runtime_hosting_start(mode, &start) != 0;
    const uint64_t current = Load<uint64_t>(vm.top - 16);
    uint64_t value = current;
    int field = HOSTING_FIELD_VISIBILITY;
    switch (action) {
    case SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE:
    case SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE:
        if (any && start.visibility) value = start.is_private ? kTrue : kFalse;
        break;
    case SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS:
    case SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS:
        if (any && start.visibility) value = start.friends_only ? kTrue : kFalse;
        break;
    case SCRIPT_ACTION_HOSTING_RESTORE_INVASION:
    case SCRIPT_ACTION_HOSTING_SQUAD_INVASION: {
        field = HOSTING_FIELD_INVASION;
        if (any && start.invasion) value = start.invasion_allowed ? kTrue : kFalse;
        const uint64_t priv = action == SCRIPT_ACTION_HOSTING_SQUAD_INVASION ? FieldSlot(table, kIsPrivateHash) : 0;
        if (any && value == kTrue && mode != HOSTING_MODE_HARDCORE && priv && Load<uint64_t>(priv) == kTrue) value = kFalse;
        break;
    }
    default: return Outcome::Unchanged;
    }
    if (value == current) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 16, value);
    runtime_hosting_applied(field);
    return Outcome::Applied;
}

Outcome Apply(ScriptAction action, const VmContext &vm) {
    switch (action) {
    case SCRIPT_ACTION_HEALTH_FLOOR: return HealthFloor(vm);
    case SCRIPT_ACTION_DAMAGE_SCALE: return DamageScale(vm);
    case SCRIPT_ACTION_RUSH_KEEP: return RushKeep(vm);
    case SCRIPT_ACTION_MAGAZINE_KEEP: return MagazineKeep(vm);
    case SCRIPT_ACTION_MOVE_SPEED: return MoveSpeedScale(vm);
    case SCRIPT_ACTION_COOLDOWN_GRENADE: return GrenadeRefill(vm);
    case SCRIPT_ACTION_COOLDOWN_ABILITY: return AbilityRefill(vm);
    case SCRIPT_ACTION_XP_TICK: return XpTick(vm);
    case SCRIPT_ACTION_LEVEL_CHECK: return LevelCheck(vm);
    case SCRIPT_ACTION_POINTS_PLAYER: return PointsStart(vm, 24, true);
    case SCRIPT_ACTION_POINTS_MENU: return PointsStart(vm, 40, false);
    case SCRIPT_ACTION_NOCLIP_TOGGLE: return NoClipToggle(vm);
    case SCRIPT_ACTION_NOCLIP_PLACE: return NoClipPlace(vm);
    case SCRIPT_ACTION_NOCLIP_GROUND: return NoClipGround(vm);
    case SCRIPT_ACTION_NOCLIP_ENTRY: return NoClipEntry(vm);
    case SCRIPT_ACTION_NOCLIP_RESUME: return NoClipResume(vm);
    case SCRIPT_ACTION_NOCLIP_STEP: return NoClipStep(vm);
    case SCRIPT_ACTION_NOCLIP_FALL: return NoClipFall(vm);
    case SCRIPT_ACTION_STEALTH: return StealthInvisible(vm);
    case SCRIPT_ACTION_INVADER_JOIN: return InvaderJoin(vm);
    case SCRIPT_ACTION_INVADER_REQUEST: return InvaderRequest(vm);
    case SCRIPT_ACTION_INVADER_MISSION:
    case SCRIPT_ACTION_INVADER_REQUEST_MENU:
    case SCRIPT_ACTION_INVADER_GAME_INIT:
    case SCRIPT_ACTION_INVADER_HOST_ADMISSION:
    case SCRIPT_ACTION_INVADER_HOST_PRESENT:
    case SCRIPT_ACTION_INVADER_HOST_DISABLED:
    case SCRIPT_ACTION_INVADER_PERMISSION:
    case SCRIPT_ACTION_INVASION_KILLED_INVADER:
    case SCRIPT_ACTION_INVASION_KILLED_DEFENDER:
    case SCRIPT_ACTION_INVASION_INVADER_DIED:
    case SCRIPT_ACTION_INVASION_DEFENDER_DIED: return Outcome::Unchanged;  // script_trap_handler runs these itself
    case SCRIPT_ACTION_HOSTING_RESTORE_INVASION:
    case SCRIPT_ACTION_HOSTING_RESTORE_PRIVATE:
    case SCRIPT_ACTION_HOSTING_RESTORE_FRIENDS:
    case SCRIPT_ACTION_HOSTING_SQUAD_PRIVATE:
    case SCRIPT_ACTION_HOSTING_SQUAD_FRIENDS:
    case SCRIPT_ACTION_HOSTING_SQUAD_INVASION: return HostingOption(action, vm);
    case SCRIPT_ACTION_HOSTING_TOUCH_VISIBILITY:
        runtime_hosting_touched(HOSTING_FIELD_VISIBILITY);
        return Outcome::Unchanged;
    case SCRIPT_ACTION_HOSTING_TOUCH_INVASION:
        runtime_hosting_touched(HOSTING_FIELD_INVASION);
        return Outcome::Unchanged;
    }
    return Outcome::Unchanged;
}

} // namespace

extern "C" int script_hook_install(uint8_t *image, uint64_t size, const char *build_key, uint8_t *stubs, size_t stubs_size) {
    const ScriptBuild *build = script_hook_build(build_key);
    const char *why = "";
    if (!script_interpreter_verify(image, size, build, &why)) {
        std::printf("Cheats: script hooks unavailable: %s\n", why);
        return 0;
    }
    const GuestHookStatus status =
        guest_hook_install_table_entry(image, size, build->table, SCRIPT_OPCODE_COUNT, SCRIPT_TRAP_OPCODE,
                                       build->trap_handler, script_trap_handler, stubs, stubs_size);
    if (status != GUEST_HOOK_OK) {
        std::printf("Cheats: script hooks unavailable: %s\n", guest_hook_status_text(status));
        return 0;
    }
    std::printf("Cheats: script interpreter verified, trap opcode 0x%02x hooked\n", SCRIPT_TRAP_OPCODE);
    script_resolver_set_verified(script_resolver_verify(image, size, build, &why));
    if (!g_resolver_ready) std::printf("Cheats: weapon owner checks unavailable: %s\n", why);
    if (!script_body_verify(image, size, build, &why)) std::printf("Cheats: No Clip snapshots without the rigid body: %s\n", why);
    return 1;
}

// At the dispatch of the trap opcode: r11 is the instruction, r10 the machine, rbp the interpreter's frame. rbx leaves
// with the opcode to run: the replaced one, or the trap opcode itself, which the stub sends to the game's own handler.
extern "C" void GUEST_HOOK_ABI script_trap_handler(GuestRegs *regs) {
    regs->rbx = SCRIPT_TRAP_OPCODE;
    const uint64_t block = Load<uint64_t>(regs->rbp + kBlockFrameOffset);
    const uint64_t code = block ? block + uint64_t(int64_t(Load<int32_t>(block + kBlockCodeOffset))) : 0;
    const uint64_t offset = regs->r11 - code;
    const auto trap = std::lower_bound(g_traps.begin(), g_traps.end(), offset,
                                       [](const Trap &t, uint64_t value) { return t.offset < value; });
    if (!code || regs->r11 < code || trap == g_traps.end() || trap->offset != offset) return;
    regs->rbx = trap->opcode;
    if (g_deferred_count && g_deferred_code.load(std::memory_order_relaxed) != code) InstallDeferred(code);
    VmContext vm{};
    vm.machine = regs->r10;
    vm.pc = regs->r11;
    vm.offset = uint32_t(offset);
    vm.self = SelfTable(vm.machine);
    vm.top = Load<uint64_t>(vm.machine + kMachineStackTopOffset);
    vm.base = Load<uint64_t>(vm.machine + kMachineStackBaseOffset);
    vm.constants = Load<uint64_t>(regs->rbp + kConstantsFrameOffset);
    vm.resolver_context = regs->rbp + kResolverFrameOffset;
    if (trap->action == SCRIPT_ACTION_INVADER_JOIN || trap->action == SCRIPT_ACTION_INVADER_REQUEST) {
        if (vm.top >= vm.base + (trap->action == SCRIPT_ACTION_INVADER_JOIN ? 24 : 16)) Apply(trap->action, vm);
        return;
    }
    if (trap->action == SCRIPT_ACTION_INVADER_MISSION) {
        // The stub dispatches rbx with r11 the instruction and r14 the next: the snippet runs in the game's own handlers.
        if (g_mission_snippet_ready && vm.top >= vm.base + 8 && InvaderMission(vm)) {
            regs->rbx = g_mission_snippet[0];
            regs->r11 = uint64_t(uintptr_t(g_mission_snippet.data()));
            regs->r14 = regs->r11 + 1;
        }
        return;
    }
    if (script_site_cheat_bit(trap->action) == SCRIPT_INVASION_BIT) {
        InvasionObserved(trap->action, vm);
        return;
    }
    if (script_site_cheat_bit(trap->action) == SCRIPT_HOSTING_BIT) {
        if (vm.top >= vm.base + 16) Apply(trap->action, vm);
        return;
    }
    if (!runtime_cheats_online_locked() && vm.self && vm.top >= vm.base) {
        Apply(trap->action, vm);
        aln::unx::note_cheat_applied();
    }
}
