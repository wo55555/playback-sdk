// Tutorial step 2: no click storm when seeking a replay.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// Playback records FlashlightPacket and replays it to onFlashlightPacket, so other players' lights
// already work in a replay. After a seek, Playback replays every packet up to the new position at once
// to rebuild state ("catch-up"); the state must still be applied, but one-shot effects must not play.
//
// manifest.json: "optionalDependencies": [{ "name": "playback" }] (see step 1)

#include "game.hpp"
#include "playback_sdk.hpp" // step 1

#include <unordered_map>

namespace {

bool gLocalOn = false;
std::unordered_map<game::ActorId, bool> gRemoteOn;

} // namespace

void onEnable() {}

void onKeyPress(game::Key key) {
    if (key == game::Key::Flashlight) {
        gLocalOn = !gLocalOn;
        game::playSound("flashlight.click", game::localPlayer());
    }
}

void onFlashlightPacket(game::FlashlightPacket const& packet) {
    gRemoteOn[packet.actor] = packet.on;
    if (!playback::sdk::isCatchingUp()) { // step 2: false without Playback
        game::playSound("flashlight.click", packet.actor);
    }
}

void onClientTick() {}

void onRenderFrame(float /*frameAlpha*/) {
    for (game::ActorId const actor : game::players()) {
        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        game::renderLight(actor, on);
    }
}
