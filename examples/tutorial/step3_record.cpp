// Tutorial step 3: store the local player's light in recordings.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// Playback cannot see client-only state, so the mod writes it into a mod data channel.
// Nothing reads it back yet; step 4 does.
//
// manifest.json: "optionalDependencies": [{ "name": "playback" }] (see step 1)

#include "game.hpp"
#include "playback.hpp" // step 1

#include <unordered_map>

namespace {

// step 3: what one record holds.
struct Light {
    bool on = false;
};

} // namespace

// step 3: how a record is stored. Keep the byte layout fixed once released (step 5 shows how to extend it).
template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
    static bool read(Reader& r, Light& v) {
        v.on = r.getBool();
        return r.ok();
    }
};

namespace {

bool gLocalOn = false;
std::unordered_map<game::ActorId, bool> gRemoteOn;

// step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1};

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

void onClientTick() {
    // step 3: one state() call per tick. It also registers gLightChannel, which must happen before a
    // replay starts for records to be delivered. Without Playback it returns nullopt.
    auto const pb = playback::sdk::state();
    // step 3: write every tick. Writing only on change is not simpler: it also needs a write when a
    // recording starts or resumes, or a replay of that recording has no value until the next toggle.
    // One byte per tick is cheap; for large state, write on change plus at recording start.
    if (pb && pb->isRecording) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
    }
}

void onRenderFrame(float /*frameAlpha*/) {
    for (game::ActorId const actor : game::players()) {
        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        game::renderLight(actor, on);
    }
}
