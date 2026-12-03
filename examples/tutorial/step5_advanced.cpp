// Tutorial step 5: extend the record format and interpolate between records.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// The beam now fades while on. Brightness joins the record as channel version 2; replays made
// with version 1 still load. Rendering blends between ticks so slow motion and video export look smooth.
//
// manifest.json: "optionalDependencies": [{ "name": "playback" }] (see step 1)

#include "game.hpp"
#include "playback_sdk.hpp" // step 1

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>

namespace {

// step 3: what one record holds.
struct Light {
    bool on = false;
    float brightness = 1.0f; // step 5: added in channel version 2
};

} // namespace

// step 3: how a record is stored. Keep the byte layout fixed once released (step 5 shows how to extend it).
template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) {
        w.boolean(v.on);
        w.f32(v.brightness); // step 5
    }
    // step 5: the version parameter makes the channel accept records of every version, not only its own.
    static bool read(Reader& r, Light& v, uint32_t version) {
        v.on = r.boolean();
        v.brightness = version >= 2 ? r.f32() : 1.0f; // step 5: version 1 records have no brightness
        return r.ok();
    }
};

namespace {

bool gLocalOn = false;
float gLocalBrightness = 1.0f; // step 5
std::unordered_map<game::ActorId, bool> gRemoteOn;

// step 3: a static StateChannel is safe; it registers itself on first use and needs no cleanup.
playback::sdk::StateChannel<Light> gLightChannel{
    "flashlight:light",
    2, // step 5: version 2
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
        gLocalBrightness = 1.0f; // step 5
        game::playSound("flashlight.click", game::localPlayer());
    }
}

// step 5: other players need no channel: Playback replays FlashlightPacket to this handler.
// Write them to the channel too only if they had state the packet does not carry.
void onFlashlightPacket(game::FlashlightPacket const& packet) {
    gRemoteOn[packet.actor] = packet.on;
    if (!playback::sdk::isCatchingUp()) { // step 2: false without Playback
        game::playSound("flashlight.click", packet.actor);
    }
}

void onClientTick() {
    if (gLocalOn) {
        gLocalBrightness = (std::max)(0.2f, gLocalBrightness - 0.1f); // step 5: the beam fades while on
    }
    // step 3: registerPendingChannels() registers gLightChannel on the client thread before a replay starts.
    playback::sdk::registerPendingChannels();
    auto const pb = playback::sdk::state();
    if (pb && pb->isRecording()) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn, gLocalBrightness}); // step 5
    }
}

void onRenderFrame(float frameAlpha) {
    auto const pb = playback::sdk::state(); // step 4
    for (game::ActorId const actor : game::players()) {
        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        float brightness = actor == game::localPlayer() ? gLocalBrightness : 1.0f; // step 5
        if (pb && pb->isReplaying()) {
            if (auto const s = gLightChannel.sample(actor, pb->interpolatedTick(frameAlpha))) {
                on = s->current.value.on;
                brightness = s->current.value.brightness; // step 5
                // step 5: blend from the previous tick's record within the current tick; alpha is in [0, 1).
                if (s->previous && s->previous->value.on == on) {
                    brightness = std::lerp(s->previous->value.brightness, brightness, s->alpha);
                }
            }
        }
        game::renderLight(actor, on, brightness); // step 5
    }
}
