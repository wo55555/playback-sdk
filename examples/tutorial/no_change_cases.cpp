// Mods that need no Playback integration at all. Compiled to check the snippets, never run.
//
// Playback records every packet the client receives, including mods' custom packets, and replays them
// to the same handlers. Entities and their vanilla-synced data (held items, flags, equipment) are
// replayed too. A mod only needs the SDK for state that exists on the client alone, or for one-shot
// effects that must not fire during a seek (step 2).

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace no_change {

using ActorId = int64_t;

// Stand-ins for game APIs; declared only.
std::string_view heldItem(ActorId actor);
bool isSneaking(ActorId actor);
void renderNameplateColor(ActorId actor, uint32_t rgb);
void renderGlow(ActorId actor, float strength);
void sendToClient(ActorId player, uint32_t rgb);

// Case 1: state fully synced by a custom packet and only displayed.
// The packet is recorded and replayed to this handler, and a seek replays it again to rebuild the map.
// Nothing here is a one-shot effect, so applying it again during catch-up is harmless.
// After a backward seek, an entry stays at its later value until the actor's next replayed packet.
struct TeamColorPacket {
    ActorId actor = 0;
    uint32_t rgb = 0;
};

inline std::unordered_map<ActorId, uint32_t> teamColors;

void onTeamColorPacket(TeamColorPacket const& packet) {
    teamColors[packet.actor] = packet.rgb;
}

void renderTeamColor(ActorId actor) {
    if (auto const it = teamColors.find(actor); it != teamColors.end()) {
        renderNameplateColor(actor, it->second);
    }
}

// Case 2: visuals derived from vanilla-synced entity data.
// The held item and sneak flag come from vanilla packets that Playback replays, so the replay entity
// reports the recorded values and this code renders them unchanged.
void renderTorchGlow(ActorId actor) {
    if (heldItem(actor) == "minecraft:torch") {
        renderGlow(actor, isSneaking(actor) ? 0.5f : 1.0f);
    }
}

// Case 3: server-only logic.
// A replay never runs server code. What the server decided reaches clients as packets or entity
// data, and those are recorded; clients see the outcome in the replay as they did live.
void onServerPlayerJoin(ActorId player, std::string const& team) {
    sendToClient(player, team == "red" ? 0xFF0000u : 0x0000FFu);
}

} // namespace no_change
