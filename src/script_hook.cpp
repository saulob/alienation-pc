#include "script_hook.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "aln_cheats.h"
#include "runtime_cheats.h"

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
               {kMinHitpointsHash, "min_hitpoints"}};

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
};

constexpr ScriptBuild kBuilds[] = {
    {"CUSA00062-1.00", 0x2b7700u, 0x2bba74u, 0x2b92cbu, 0xf0602u, 0x72a324u, 529, kEu100Sites, std::size(kEu100Sites),
     0x2b75c0u, 0x1ad730u, 4833, 19},
    {"CUSA00062-1.06", 0x2bc960u, 0x2c0cd4u, 0x2be52bu, 0xf87c7u, 0x5ae0c6u, 569, kEu106Sites, std::size(kEu106Sites),
     0x2bc820u, 0x1b0760u, 4959, 19},
    {"CUSA04430-1.00", 0x2b8d00u, 0x2bd074u, 0x2ba8cbu, 0xf1b48u, 0x73d7b3u, 531, kKr100Sites, std::size(kKr100Sites),
     0x2b8bc0u, 0x1ae340u, 4876, 19},
};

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
};

std::vector<Trap> g_traps;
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

// The local human player: other players' machines (local co-op guests aside) run the same code without the flag.
bool IsLocalPlayer(const VmContext &vm) {
    const uint64_t local = FieldSlot(vm.self, kLocalPlayerHash);
    return IsPlayerMachine(vm) && local && Load<uint64_t>(local) == kTrue;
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

// DEBUG_SAULO: why a trap left the VM state alone, and one-shot proof of the trap path.
enum class Outcome { Applied, Unchanged, CheatOff, Stack, NotPlayer, WrongTarget, NotNumber, NotPlayerOwned, OnlineLocked, Count };

constexpr const char *OutcomeName(Outcome outcome) {
    switch (outcome) {
    case Outcome::Applied: return "applied";
    case Outcome::Unchanged: return "no_change_needed";
    case Outcome::CheatOff: return "cheat_off";
    case Outcome::Stack: return "stack_too_short";
    case Outcome::NotPlayer: return "machine_not_player";
    case Outcome::WrongTarget: return "target_not_expected_table";
    case Outcome::NotNumber: return "value_not_number";
    case Outcome::NotPlayerOwned: return "machine_not_player_owned";
    case Outcome::OnlineLocked: return "online_locked";
    case Outcome::Count: break;
    }
    return "?";
}

// Keeps a decrease of the number below the target on the VM stack from happening.
Outcome KeepNotLower(const VmContext &vm, uint64_t current_slot) {
    const uint64_t incoming = Load<uint64_t>(vm.top - 16);
    if (!current_slot || !IsNumber(Load<uint64_t>(current_slot)) || !IsNumber(incoming)) return Outcome::NotNumber;
    if (NumberOf(incoming) >= NumberOf(Load<uint64_t>(current_slot))) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 16, Load<uint64_t>(current_slot));
    return Outcome::Applied;
}

Outcome HealthFloor(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::InfiniteHealth))) return Outcome::CheatOff;
    if (vm.top < vm.base + 16) return Outcome::Stack;
    if (!IsPlayerMachine(vm)) return Outcome::NotPlayer;
    const uint64_t target = Load<uint64_t>(vm.top - 8);
    const uint64_t health = FieldSlot(vm.self, kHealthComponentHash);
    if (!health || Load<uint64_t>(health) != target) return Outcome::WrongTarget;
    return KeepNotLower(vm, FieldSlot(TableOf(target), kHitpointsHash));
}

Outcome RushKeep(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::InfiniteRush))) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    if (!IsPlayerMachine(vm)) return Outcome::NotPlayer;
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

extern "C" ScriptOwnership script_classify_owner(uint64_t context, uint64_t self_table, uint64_t player) {
    std::array<uint64_t, SCRIPT_OWNER_MAX_DEPTH + 1> seen{};
    uint64_t table = self_table;
    for (size_t depth = 0; table && depth <= SCRIPT_OWNER_MAX_DEPTH; ++depth) {
        if (std::find(seen.begin(), seen.begin() + depth, table) != seen.begin() + depth) return SCRIPT_OWNER_UNKNOWN;
        seen[depth] = table;
        if (IsPlayerTable(table, player)) return depth ? SCRIPT_OWNER_PLAYER_OWNED : SCRIPT_OWNER_PLAYER;
        const uint64_t owner = FieldSlot(table, kOwnerHash);
        if (!owner) return SCRIPT_OWNER_OTHER;
        table = ResolveValue(context, Load<uint64_t>(owner));
    }
    return SCRIPT_OWNER_UNKNOWN;
}

namespace {

bool PlayerOwned(const VmContext &vm) {
    return g_resolver_ready && script_classify_owner(vm.resolver_context, vm.self, Constant(vm, g_player_const)) ==
           SCRIPT_OWNER_PLAYER_OWNED;
}

// The multiplier the player's locomotion states scale their horizontal walking velocity by; vertical velocity, rush,
// knockback and network correction are applied elsewhere.
Outcome MoveSpeedScale(const VmContext &vm) {
    const int multiplier = runtime_cheat_value(int(Cheat::MovementSpeed));
    if (multiplier <= 1) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    if (!IsPlayerMachine(vm)) return Outcome::NotPlayer;
    const uint64_t speed = Load<uint64_t>(vm.top - 8);
    if (!IsNumber(speed)) return Outcome::NotNumber;
    const double value = NumberOf(speed);
    if (!std::isfinite(value) || value <= 0.0) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, NumberLike(speed, value * multiplier));
    return Outcome::Applied;
}

// The per-frame refill of a reloading equipment slot (delta_t * ammo_replenish_rate / 100) on top, the slot two below.
// Capped per frame so one step never skips a whole charge.
constexpr double kGrenadeRefillFactor = 20.0;
constexpr double kGrenadeRefillCap = 0.25;

Outcome GrenadeRefill(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::FastCooldowns))) return Outcome::CheatOff;
    if (vm.top < vm.base + 24) return Outcome::Stack;
    if (!IsPlayerMachine(vm)) return Outcome::NotPlayer;
    const uint64_t slot = TableOf(Load<uint64_t>(vm.top - 24));
    if (!FieldSlot(slot, kReplenishRateHash) || !FieldSlot(slot, kReloadPhaseHash)) return Outcome::WrongTarget;
    const uint64_t progress = Load<uint64_t>(vm.top - 8);
    if (!IsNumber(progress)) return Outcome::NotNumber;
    const double value = NumberOf(progress);
    if (!std::isfinite(value) || value <= 0.0) return Outcome::Unchanged;
    Store<uint64_t>(vm.top - 8, NumberLike(progress, std::min(value * kGrenadeRefillFactor, kGrenadeRefillCap)));
    return Outcome::Applied;
}

// A class ability's charge fills only from orb pickups, and the game turns it ready when charge_phase == 1.0 exactly in
// this "charging" check. Filling it here a step per frame lets the HUD bar fill and the game's own check finish it.
constexpr float kAbilityRefillStep = 1.0f / 30.0f;

Outcome AbilityRefill(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::FastCooldowns))) return Outcome::CheatOff;
    if (vm.top < vm.base + 8) return Outcome::Stack;
    if (!IsPlayerMachine(vm)) return Outcome::NotPlayer;
    const uint64_t status = TableOf(Load<uint64_t>(vm.top - 8));
    const uint64_t state = FieldSlot(status, kAbilityStateHash);
    if (!state || !VmEqual(Load<uint64_t>(state), Constant(vm, g_charging_const)) ||
        !FieldSlot(status, kBulletsPerChargeHash))
        return Outcome::WrongTarget;
    const uint64_t phase = FieldSlot(status, kChargePhaseHash);
    if (!phase || (Load<uint64_t>(phase) & kTypeMask) != kFloatType) return Outcome::NotNumber;
    const double current = NumberOf(Load<uint64_t>(phase));
    if (!(current < 1.0)) return Outcome::Unchanged;
    const double next = current + kAbilityRefillStep;
    Store<uint64_t>(phase, NumberLike(Load<uint64_t>(phase), next >= 1.0 ? 1.0 : next));
    return Outcome::Applied;
}

// Points the Add Ability Points action granted this session, per tree (active and passive). The game recomputes the unused
// points from the level schedule, talent-point items and spent upgrades; the bonus joins that sum wherever it is made.
std::atomic<int> g_points_bonus{0};

void DebugLevel(int64_t from, int64_t to, const char *note);
void DebugPoints(int64_t before, int64_t after);

void AddPointsNow(const VmContext &vm) {
    const uint64_t armor = FieldTable(vm.self, kArmorHash);
    const uint64_t active = FieldSlot(armor, kActivePointsHash), passive = FieldSlot(armor, kPassivePointsHash);
    const int per_tree = aln::cheats::kAbilityPointsAdded / 2;
    g_points_bonus += per_tree;
    if (!active || !passive || !IsNumber(Load<uint64_t>(active)) || !IsNumber(Load<uint64_t>(passive))) {
        DebugPoints(-1, -1);  // DEBUG_SAULO
        return;
    }
    const double before = NumberOf(Load<uint64_t>(active)) + NumberOf(Load<uint64_t>(passive));
    Store<uint64_t>(active, NumberLike(Load<uint64_t>(active), NumberOf(Load<uint64_t>(active)) + per_tree));
    Store<uint64_t>(passive, NumberLike(Load<uint64_t>(passive), NumberOf(Load<uint64_t>(passive)) + per_tree));
    DebugPoints(int64_t(before), int64_t(before) + 2 * per_tree);  // DEBUG_SAULO
}

// The player's per-tick XP credit on top (0 when nothing is counted up). A pending Level Up turns a 0 into 1 so the
// award pass, and with it the game's own level check, runs this tick; the action is taken at that check.
void DebugXpMultiplier(const VmContext &vm, double from, double to, double max, const char *note);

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
        DebugXpMultiplier(vm, 0, 0, 0, "money_fields_missing");  // DEBUG_SAULO
        return Outcome::WrongTarget;
    }
    const double before = NumberOf(Load<uint64_t>(multiplier)), limit = NumberOf(Load<uint64_t>(cap));
    if (Load<uint64_t>(use_pocket) == kTrue || !std::isfinite(before) || !std::isfinite(limit) || before < 0.0) {
        DebugXpMultiplier(vm, before, before, limit, "unsupported_mode");  // DEBUG_SAULO
        return Outcome::WrongTarget;
    }
    const double next = std::min(std::floor(before) + 1.0, double(INT32_MAX));
    const double raised_cap = std::max(limit, next);
    Store<uint64_t>(multiplier, NumberLike(Load<uint64_t>(multiplier), next));
    Store<uint64_t>(cap, NumberLike(Load<uint64_t>(cap), raised_cap));
    Store<uint64_t>(is_max, next >= raised_cap ? kTrue : kFalse);
    DebugXpMultiplier(vm, before, next, raised_cap, "applied");  // DEBUG_SAULO
    return Outcome::Applied;
}

Outcome XpTick(const VmContext &vm) {
    if (vm.top < vm.base + 8) return Outcome::Stack;
    if (!IsLocalPlayer(vm)) return Outcome::NotPlayer;
    Outcome outcome = Outcome::Unchanged;
    if (runtime_cheat_take_action(int(aln::cheats::Action::AddAbilityPoints))) {
        AddPointsNow(vm);
        outcome = Outcome::Applied;
    }
    if (runtime_cheat_take_action(int(aln::cheats::Action::AddXpMultiplier)) && RaiseXpMultiplier(vm) == Outcome::Applied) {
        outcome = Outcome::Applied;
    }
    const uint64_t credit = Load<uint64_t>(vm.top - 8);
    if (runtime_cheat_action_pending(int(aln::cheats::Action::LevelUp)) && IsInt(credit) && int32_t(credit) == 0) {
        Store<uint64_t>(vm.top - 8, kIntType | 1u);
        outcome = Outcome::Applied;
    }
    return outcome;
}

// The game's level check `threshold <= new armor XP` (threshold second, XP on top, the armor table eight below, the
// level cap six below). A Level Up raises the XP copy to the threshold once, so the game levels up through its own path.
Outcome LevelCheck(const VmContext &vm) {
    if (!runtime_cheat_action_pending(int(aln::cheats::Action::LevelUp))) return Outcome::CheatOff;
    if (vm.top < vm.base + 72) return Outcome::Stack;
    if (!IsLocalPlayer(vm)) return Outcome::NotPlayer;
    const uint64_t armor = FieldTable(vm.self, kArmorHash);
    if (!armor || TableOf(Load<uint64_t>(vm.top - 72)) != armor) return Outcome::WrongTarget;
    const uint64_t xp = Load<uint64_t>(vm.top - 8), threshold = Load<uint64_t>(vm.top - 16), cap = Load<uint64_t>(vm.top - 56);
    const int64_t level = IntField(armor, kUpgradeLevelHash, -1);
    if (!IsNumber(xp) || !IsNumber(threshold) || !IsNumber(cap) || level < 0) return Outcome::NotNumber;
    if (NumberOf(threshold) <= NumberOf(xp)) return Outcome::Unchanged;
    if (!runtime_cheat_take_action(int(aln::cheats::Action::LevelUp))) return Outcome::Unchanged;
    if (double(level) >= NumberOf(cap)) {
        DebugLevel(level, level, "at_level_cap");  // DEBUG_SAULO
        return Outcome::Unchanged;
    }
    Store<uint64_t>(vm.top - 8, threshold);
    DebugLevel(level, level + 1, "requested");  // DEBUG_SAULO
    return Outcome::Applied;
}

// The start of the game's unused-point count (`acc = 0` on top, the tree flag below the return address): the bonus
// is added before the level schedule, items and spent upgrades are counted, so spending it works as for earned points.
Outcome PointsStart(const VmContext &vm, uint64_t flag_depth, bool player) {
    const int bonus = g_points_bonus.load();
    if (bonus <= 0) return Outcome::CheatOff;
    if (vm.top < vm.base + flag_depth) return Outcome::Stack;
    if (player && !IsLocalPlayer(vm)) return Outcome::NotPlayer;
    const uint64_t acc = Load<uint64_t>(vm.top - 8);
    if (!IsInt(acc) || int32_t(acc) != 0 || (Load<uint64_t>(vm.top - flag_depth) & kTypeMask) != kBoolType)
        return Outcome::WrongTarget;
    Store<uint64_t>(vm.top - 8, kIntType | uint32_t(bonus));
    return Outcome::Applied;
}

// The player that `value` (a machine reference) belongs to: the machine itself or up its owner chain; 0 otherwise.
uint64_t OwningPlayer(const VmContext &vm, uint64_t value) {
    if (!g_resolver_ready) return 0;
    const uint64_t player = Constant(vm, g_player_const);
    uint64_t table = ResolveValue(vm.resolver_context, value);
    for (int depth = 0; table && depth <= SCRIPT_OWNER_MAX_DEPTH; ++depth) {
        if (IsPlayerTable(table, player)) return table;
        const uint64_t owner = FieldSlot(table, kOwnerHash);
        if (!owner) return 0;
        table = ResolveValue(vm.resolver_context, Load<uint64_t>(owner));
    }
    return 0;
}

struct DamageHit {
    double hp, min_hp, damage, scaled;
    bool lethal;
};

void DebugDamage(const VmContext &vm, const DamageHit &hit, int multiplier, const char *source);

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
    const uint64_t local = player ? FieldSlot(player, kLocalPlayerHash) : 0;
    if (!local || Load<uint64_t>(local) != kTrue) {
        DebugDamage(vm, hit, multiplier, !from ? "no_source" : player ? "remote_player" : "not_player");  // DEBUG_SAULO
        return Outcome::NotPlayerOwned;
    }
    hit.scaled = std::max(hit.min_hp, hit.hp - hit.damage * multiplier);
    hit.lethal = hit.scaled <= 0.0;
    Store<uint64_t>(vm.top - 16, NumberLike(incoming, hit.scaled));
    DebugDamage(vm, hit, multiplier, "local_player");  // DEBUG_SAULO
    return Outcome::Applied;
}

// At setf current_ammo the weapon's own `_charges` is on top and the magazine's new count below it.
Outcome MagazineKeep(const VmContext &vm) {
    if (!runtime_cheat_value(int(Cheat::InfiniteAmmo))) return Outcome::CheatOff;
    if (vm.top < vm.base + 16) return Outcome::Stack;
    const uint64_t charges = FieldSlot(vm.self, kChargesHash);
    const uint64_t target = Load<uint64_t>(vm.top - 8);
    if (!charges || Load<uint64_t>(charges) != target) return Outcome::WrongTarget;
    if (!PlayerOwned(vm)) return Outcome::NotPlayerOwned;
    return KeepNotLower(vm, FieldSlot(TableOf(target), kCurrentAmmoHash));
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
    }
    return 0;
}

extern "C" unsigned script_build_cheats(const ScriptBuild *build) {
    unsigned cheats = 0;
    for (size_t i = 0; build && i < build->site_count; ++i) cheats |= script_site_cheat_bit(build->sites[i].action);
    return cheats;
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
    for (size_t i = 0; i < build->site_count; ++i) {
        const ScriptSite &site = build->sites[i];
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
    return wanted & script_build_cheats(build) & ~failed;
}

extern "C" unsigned script_sites_apply(uint8_t *bytecode, size_t size, const ScriptBuild *build, unsigned cheats) {
    script_traps_reset();
    if (!bytecode || !build || uint64_t(build->code_base) + build->code_size > size) return 0;
    uint8_t *code = bytecode + build->code_base;
    for (size_t i = 0; i < build->site_count; ++i) {
        const ScriptSite &site = build->sites[i];
        std::vector<uint8_t> window;
        if ((cheats & script_site_cheat_bit(site.action)) && !SiteWindow(code, build->code_size, site, window))
            cheats &= ~script_site_cheat_bit(site.action);
    }
    for (size_t i = 0; i < build->site_count; ++i) {
        const ScriptSite &site = build->sites[i];
        if (!(cheats & script_site_cheat_bit(site.action))) continue;
        code[site.offset] = SCRIPT_TRAP_OPCODE;
        g_traps.push_back({site.offset, site.opcode, site.action});
    }
    std::sort(g_traps.begin(), g_traps.end(), [](const Trap &a, const Trap &b) { return a.offset < b.offset; });
    g_player_const = build->player_const;
    g_charging_const = build->charging_const;
    g_enemy_tag_const = build->enemy_tag_const;
    g_active = cheats;
    return cheats;
}

extern "C" unsigned script_owner_cheats(void) {
    return g_resolver_ready ? ~0u : ~aln::cheats::Bit(Cheat::InfiniteAmmo);
}

extern "C" void script_resolver_set_verified(int verified) {
    g_resolver_ready = verified != 0;
}

extern "C" unsigned script_traps_active(void) {
    return g_active;
}

extern "C" void script_traps_reset(void) {
    g_traps.clear();
    g_active = 0;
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

extern "C" size_t script_hook_stub_bytes(void) {
    return guest_hook_stub_size();
}

namespace {

// DEBUG_SAULO: one-shot and counted proof of the live trap path; remove once Saulo confirms the cheats in game.
constexpr const char *ActionName(ScriptAction action) {
    switch (action) {
    case SCRIPT_ACTION_HEALTH_FLOOR: return "health";
    case SCRIPT_ACTION_DAMAGE_SCALE: return "enemy_damage";
    case SCRIPT_ACTION_RUSH_KEEP: return "rush";
    case SCRIPT_ACTION_MAGAZINE_KEEP: return "magazine";
    case SCRIPT_ACTION_MOVE_SPEED: return "movement_speed";
    case SCRIPT_ACTION_COOLDOWN_GRENADE: return "grenade_cooldown";
    case SCRIPT_ACTION_COOLDOWN_ABILITY: return "ability_cooldown";
    case SCRIPT_ACTION_XP_TICK: return "xp_tick";
    case SCRIPT_ACTION_LEVEL_CHECK: return "level_check";
    case SCRIPT_ACTION_POINTS_PLAYER: return "points_player";
    case SCRIPT_ACTION_POINTS_MENU: return "points_menu";
    }
    return "?";
}

constexpr int kDebugActions = SCRIPT_ACTION_DAMAGE_SCALE + 1;

struct DebugAction {
    std::atomic<uint64_t> entered{0}, applied{0};
    std::atomic<uint32_t> outcomes_logged{0};
};

std::array<DebugAction, kDebugActions> g_debug;
std::atomic<uint64_t> g_debug_unknown{0};
std::atomic<uint64_t> g_debug_block{0};
std::atomic<bool> g_debug_first{false};
const char *g_debug_build = "?";

std::string MachineName(const VmContext &vm) {
    const uint64_t slot = vm.self ? FieldSlot(vm.self, kStateMachineHash) : 0;
    const char *text = slot ? StringText(Load<uint64_t>(slot)) : nullptr;
    return text ? std::string(text, strnlen(text, 64)) : std::string("?");
}

size_t LiveTraps(uint64_t block) {
    const uint64_t code = block + uint64_t(int64_t(Load<int32_t>(block + kBlockCodeOffset)));
    size_t live = 0;
    for (const Trap &trap : g_traps) live += Load<uint8_t>(code + trap.offset) == SCRIPT_TRAP_OPCODE;
    return live;
}

void DebugEntered(const Trap &trap, uint64_t block, const VmContext &vm) {
    if (!g_debug_first.exchange(true)) {
        g_debug_block = block;
        std::printf("DEBUG_SAULO Cheats first trap entered site=%s offset=0x%x build=%s block=0x%llx live_traps=%zu/%zu\n",
                    ActionName(trap.action), trap.offset, g_debug_build, (unsigned long long)block, LiveTraps(block),
                    g_traps.size());
    } else if (g_debug_block.exchange(block) != block) {
        std::printf("DEBUG_SAULO Cheats trap entered from another bytecode block=0x%llx live_traps=%zu/%zu\n",
                    (unsigned long long)block, LiveTraps(block), g_traps.size());
    }
    DebugAction &debug = g_debug[size_t(trap.action)];
    if (debug.entered.fetch_add(1) == 0)
        std::printf("DEBUG_SAULO Cheats trap entered site=%s offset=0x%x machine=%s resume_opcode=0x%02x\n",
                    ActionName(trap.action), trap.offset, MachineName(vm).c_str(), trap.opcode);
}

void DebugOutcome(const Trap &trap, Outcome outcome, const VmContext &vm) {
    DebugAction &debug = g_debug[size_t(trap.action)];
    if (outcome == Outcome::Applied) debug.applied.fetch_add(1);
    const uint32_t bit = 1u << int(outcome);
    if (outcome == Outcome::Unchanged || outcome == Outcome::CheatOff || (debug.outcomes_logged.fetch_or(bit) & bit))
        return;
    if (outcome == Outcome::Applied)
        std::printf("DEBUG_SAULO Cheats trap applied site=%s offset=0x%x machine=%s\n", ActionName(trap.action),
                    trap.offset, MachineName(vm).c_str());
    else
        std::printf("DEBUG_SAULO Cheats trap refused site=%s offset=0x%x machine=%s reason=%s\n",
                    ActionName(trap.action), trap.offset, MachineName(vm).c_str(), OutcomeName(outcome));
}

void DebugSummary() {
    std::printf("DEBUG_SAULO Cheats trap counts (entered/applied) build=%s traps=%zu", g_debug_build, g_traps.size());
    for (int action = SCRIPT_ACTION_HEALTH_FLOOR; action < kDebugActions; ++action)
        std::printf(" %s=%llu/%llu", ActionName(ScriptAction(action)),
                    (unsigned long long)g_debug[size_t(action)].entered.load(),
                    (unsigned long long)g_debug[size_t(action)].applied.load());
    const uint64_t block = g_debug_block.load();
    std::printf(" unknown=%llu live_traps=%zu\n", (unsigned long long)g_debug_unknown.load(),
                block ? LiveTraps(block) : size_t(0));
    std::fflush(stdout);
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
    }
    return Outcome::Unchanged;
}

void DebugXpMultiplier(const VmContext &vm, double from, double to, double max, const char *note) {
    std::printf("DEBUG_SAULO Cheats native XP multiplier %.0fx -> %.0fx (%s) field=_money.pocket_multiplier raw=%.2f->%.2f "
                "max=%.1f player=%s\n",
                std::floor(from), std::floor(to), note, from, to, max, MachineName(vm).c_str());
}

std::atomic<uint64_t> g_debug_damage_logged{0};

void DebugDamage(const VmContext &vm, const DamageHit &hit, int multiplier, const char *source) {
    if (g_debug_damage_logged.fetch_add(1) >= 8) return;
    std::printf("DEBUG_SAULO Cheats damage source=%s target=%s original=%.2f multiplier=%d effective=%.2f "
                "hp_before=%.2f expected_after=%.2f lethal=%s\n",
                source, MachineName(vm).c_str(), hit.damage, multiplier, hit.damage * multiplier, hit.hp,
                hit.scaled, hit.lethal ? "yes" : "no");
}

void DebugLevel(int64_t from, int64_t to, const char *note) {
    std::printf("DEBUG_SAULO Cheats level up %lld -> %lld (%s)\n", (long long)from, (long long)to, note);
}

void DebugPoints(int64_t before, int64_t after) {
    std::printf("DEBUG_SAULO Cheats ability points %lld -> %lld (session bonus %d per tree)\n", (long long)before,
                (long long)after, g_points_bonus.load());
}

} // namespace

extern "C" void script_traps_debug_summary(void) {
    DebugSummary();
}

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
    // DEBUG_SAULO
    g_debug_build = build->build;
    std::atexit(script_traps_debug_summary);
    runtime_cheats_debug_observer(script_traps_debug_summary);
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
    if (!code || regs->r11 < code || trap == g_traps.end() || trap->offset != offset) {
        if (g_debug_unknown.fetch_add(1) == 0)  // DEBUG_SAULO
            std::printf("DEBUG_SAULO Cheats unknown trap opcode at r11=0x%llx block=0x%llx\n",
                        (unsigned long long)regs->r11, (unsigned long long)block);
        return;
    }
    regs->rbx = trap->opcode;
    VmContext vm{};
    vm.machine = regs->r10;
    vm.self = SelfTable(vm.machine);
    vm.top = Load<uint64_t>(vm.machine + kMachineStackTopOffset);
    vm.base = Load<uint64_t>(vm.machine + kMachineStackBaseOffset);
    vm.constants = Load<uint64_t>(regs->rbp + kConstantsFrameOffset);
    vm.resolver_context = regs->rbp + kResolverFrameOffset;
    DebugEntered(*trap, block, vm);  // DEBUG_SAULO
    Outcome outcome = Outcome::OnlineLocked;
    if (!runtime_cheats_online_locked()) outcome = vm.self && vm.top >= vm.base ? Apply(trap->action, vm) : Outcome::Stack;
    DebugOutcome(*trap, outcome, vm);  // DEBUG_SAULO
}
