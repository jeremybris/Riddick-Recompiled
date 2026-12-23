// The cheats of the Recomp menu (recomp_menu.cpp): invincibility and unlimited ammo, for the player alone.
//
// The game's objects: a character's object has its RPG object at +0x1E4 and its client data behind +0x184 (0x151630
// finds it, object in eax). In the client data +0xC6E is the player's number, -1 on everybody else, and bit 0x200 of
// +0xC04 is what the engine's own "godmode" console command toggles. The RPG object's stats are at +0x20, +0x18: the
// health is their first 16 bit word.
#include "kernel/kernel.h"
#include "kernel/memory.h"
#include "xdk/hle.h"

// invincible and unlimited_ammo in settings.toml (game_info.cpp)
bool g_invincible = false;
bool g_unlimited_ammo = false;

namespace {

constexpr uint32_t kFindClientData = 0x151630, kPlayerNumber = 0xC6E, kFlags = 0xC04, kGodMode = 0x200;
constexpr uint32_t kRpgObject = 0x1E4, kRounds = 0x1F8, kMagazine = 0x1FA;

uint32_t g_player_rpg = 0;  // the player's RPG object, as last seen

// the client data of the player's object, 0 for anybody else's
uint32_t PlayerData(X86Context& ctx, uint32_t object) {
    if (!object) return 0;
    X86Context kept = ctx;
    ctx.eax = object;
    uint32_t data = kernel::CallGuest(ctx, kFindClientData, {});
    ctx = kept;
    if (!data || kernel::R16(data + kPlayerNumber) == 0xFFFF) return 0;
    g_player_rpg = kernel::R32(object + kRpgObject);
    return data;
}

uint32_t Health(uint32_t object) {  // where it is, 0 for none
    uint32_t p = kernel::R32(object + kRpgObject);
    if (p) p = kernel::R32(p + 0x20);
    return p ? kernel::R32(p + 0x18) : 0;
}

// the engine's god mode for as long as this lives: not left on, as it would go into the saved games
class GodMode {
public:
    explicit GodMode(uint32_t data) : data_(data), before_(kernel::R32(data + kFlags) & kGodMode) {
        kernel::W32(data_ + kFlags, kernel::R32(data_ + kFlags) | kGodMode);
    }
    ~GodMode() { kernel::W32(data_ + kFlags, (kernel::R32(data_ + kFlags) & ~kGodMode) | before_); }

private:
    uint32_t data_, before_;
};

// an empty magazine is full again when the player wants to fire: it may have been emptied before the cheat was on
void FillEmpty(uint32_t item, uint32_t rpg) {
    if (!g_unlimited_ammo || !rpg || rpg != g_player_rpg) return;
    int16_t magazine = int16_t(kernel::R16(item + kMagazine));
    if (magazine > 0 && kernel::R16(item + kRounds) == 0) kernel::W16(item + kRounds, uint16_t(magazine));
}

}  // namespace

// Damage to a character (object, damage, sender). God mode keeps it from dying, at no health left; the health it had
// is given back as well.
X86_EXTERN_FUNC(__imp__sub_0015FBA0);
X86_FUNC(sub_0015FBA0) {
    uint32_t object = kernel::R32(ctx.esp + 4);
    uint32_t data = g_invincible ? PlayerData(ctx, object) : 0;
    uint32_t health = data ? Health(object) : 0;
    if (!health || int16_t(kernel::R16(health)) <= 0) {
        __imp__sub_0015FBA0(ctx, base);
        return;
    }
    uint16_t before = kernel::R16(health);
    GodMode on(data);
    __imp__sub_0015FBA0(ctx, base);
    if (int16_t(kernel::R16(health)) < int16_t(before)) kernel::W16(health, before);
}

// A character's messages (message in the first argument, its type at +0). 0x1068 kills it, unless it is in god mode.
X86_EXTERN_FUNC(__imp__sub_0016C200);
X86_FUNC(sub_0016C200) {
    constexpr uint32_t kKill = 0x1068;
    uint32_t message = kernel::R32(ctx.esp + 4);
    uint32_t data = g_invincible || g_unlimited_ammo ? PlayerData(ctx, ctx.ecx) : 0;
    if (g_invincible && data && message && kernel::R32(message) == kKill) {
        GodMode on(data);
        __imp__sub_0016C200(ctx, base);
        return;
    }
    __imp__sub_0016C200(ctx, base);
}

// Every weapon takes its rounds here (item in ecx; rounds, two more, the shooter's object number, a flag). The item's
// +0x10 is the world, whose virtual at +0x2D4 gives an object by its number.
X86_EXTERN_FUNC(__imp__sub_000FF780);
X86_FUNC(sub_000FF780) {
    if (g_unlimited_ammo) {
        X86Context kept = ctx;
        uint32_t world = kernel::R32(ctx.ecx + 0x10), number = kernel::R32(ctx.esp + 0x10);
        uint32_t shooter = 0;
        if (world) {
            ctx.ecx = world;
            shooter = kernel::CallGuest(ctx, kernel::R32(kernel::R32(world) + 0x2D4), {number});
        }
        ctx = kept;
        if (PlayerData(ctx, shooter)) kernel::W32(ctx.esp + 4, 0);
    }
    __imp__sub_000FF780(ctx, base);
}

// whether a weapon can be fired (item in ecx; the holder's RPG object, the way it is fired)
X86_EXTERN_FUNC(__imp__sub_000FF480);
X86_FUNC(sub_000FF480) {
    FillEmpty(ctx.ecx, kernel::R32(ctx.esp + 4));
    __imp__sub_000FF480(ctx, base);
}
X86_EXTERN_FUNC(__imp__sub_00102390);  // the same for the weapons with magazines
X86_FUNC(sub_00102390) {
    FillEmpty(ctx.ecx, kernel::R32(ctx.esp + 4));
    __imp__sub_00102390(ctx, base);
}
