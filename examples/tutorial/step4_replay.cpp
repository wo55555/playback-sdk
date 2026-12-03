// Tutorial step 4: show the recorded light in replays.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// Playback delivers records to StateChannel, which keeps them in a per-actor store sorted by tick.
// On a seek, Playback resets the channel (clearing the store), delivers chunk baselines, and redelivers
// records as catch-up, so a mod that reads the store has nothing to clear manually.
//
// manifest.json: "optionalDependencies": [{ "name": "playback" }] (see step 1)

#include "game.hpp"
#include "playback_sdk.hpp" // step 1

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
    static void write(Writer& w, Light const& v) { w.boolean(v.on); }
    static bool read(Reader& r, Light& v) {
        v.on = r.boolean();
        return r.ok();
    }
};

namespace {

bool gLocalOn = false;
std::unordered_map<game::ActorId, bool> gRemoteOn;

// step 3: a static StateChannel is safe; it registers itself on first use and needs no cleanup.
playback::sdk::StateChannel<Light> gLightChannel{
    "flashlight:light",
    1,
    {
        // step 4: replay the recorded player's click. Catch-up / baseline records stay silent.
        .onRecord = [](playback::sdk::Record<Light> const& rec) {
            auto const prev = gLightChannel.latestAt(rec.actorRuntimeId, rec.tick - 1);
            if (!rec.isCatchUp && !rec.isBaseline && prev && prev->value.on != rec.value.on) {
                game::playSound("flashlight.click", rec.actorRuntimeId);
            }
        },
    }
};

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
    // step 3: registerPendingChannels() registers gLightChannel on the client thread before a replay starts.
    playback::sdk::registerPendingChannels();
    auto const pb = playback::sdk::state();
    if (pb && pb->isRecording()) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
    }
}

void onRenderFrame(float frameAlpha) {
    auto const pb = playback::sdk::state(); // step 4
    for (game::ActorId const actor : game::players()) {
        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
        if (pb && pb->isReplaying()) {
            if (auto const s = gLightChannel.sample(actor, pb->interpolatedTick(frameAlpha))) {
                on = s->current.value.on;
            }
        }
        game::renderLight(actor, on);
    }
}
