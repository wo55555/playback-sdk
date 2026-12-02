// Tutorial step 1: add the SDK. Behaviour is unchanged, with or without Playback installed.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// step 1: copy dist/playback_sdk.hpp into the mod's source tree; it is the only file needed.
// step 1: declare Playback as optional in the mod's manifest.json so it loads first when installed:
//   {
//       "name": "flashlight",
//       "entry": "flashlight.dll",
//       "version": "1.0.0",
//       "type": "native",
//       "platform": "client",
//       "optionalDependencies": [{ "name": "playback" }]
//   }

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
    game::playSound("flashlight.click", packet.actor);
}

void onClientTick() {}

void onRenderFrame(float /*frameAlpha*/) {
    for (game::ActorId const actor : game::players()) {
        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        game::renderLight(actor, on);
    }
}
