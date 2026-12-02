// Tutorial step 5: extend the record format and interpolate between records.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// The beam now fades while on. Brightness joins the record as channel version 2; replays made
// with version 1 still load. Rendering blends between ticks so slow motion and video export look smooth.
//
// manifest.json: "optionalDependencies": [{ "name": "playback" }] (see step 1)

#include "game.hpp"
#include "playback.hpp" // step 1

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
        w.putBool(v.on);
        w.putF32(v.brightness); // step 5
    }
    // step 5: the version parameter makes the channel accept records of every version, not only its own.
    static bool read(Reader& r, Light& v, uint32_t version) {
        v.on = r.getBool();
        v.brightness = version >= 2 ? r.getF32() : 1.0f; // step 5: version 1 records have no brightness
        return r.ok();
    }
};

namespace {

bool gLocalOn = false;
float gLocalBrightness = 1.0f; // step 5
std::unordered_map<game::ActorId, bool> gRemoteOn;

// step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 2}; // step 5: version 2

} // namespace

void onEnable() {
    // step 4: replay the recorded player's click. Install callbacks here, not in another static's constructor.
    gLightChannel.onRecord([](playback::sdk::Record<Light> const& rec) {
        if (rec.catchUp) {
            return; // step 4: a seek redelivers many records at once; apply state only, no sound
        }
        auto const prev = gLightChannel.latest(rec.actor, rec.tick - 1);
        if (prev && prev->value.on != rec.value.on) {
            game::playSound("flashlight.click", rec.actor);
        }
    });
}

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
    // step 3: one state() call per tick. It also registers gLightChannel, which must happen before a
    // replay starts for records to be delivered. Without Playback it returns nullopt.
    auto const pb = playback::sdk::state();
    // step 3: write every tick. Writing only on change is not simpler: it also needs a write when a
    // recording starts or resumes, or a replay of that recording has no value until the next toggle.
    // One byte per tick is cheap; for large state, write on change plus at recording start.
    if (pb && pb->isRecording) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn, gLocalBrightness}); // step 5
    }
}

void onRenderFrame(float frameAlpha) {
    auto const pb = playback::sdk::state(); // step 4
    for (game::ActorId const actor : game::players()) {
        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        float brightness = actor == game::localPlayer() ? gLocalBrightness : 1.0f; // step 5
        // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
        if (pb && pb->isReplayActive) {
            double const t = playback::sdk::replayTick(*pb, frameAlpha); // step 5
            auto const tick = static_cast<int64_t>(std::floor(t));
            if (auto const rec = gLightChannel.latest(actor, tick)) {
                on = rec->value.on;
                brightness = rec->value.brightness; // step 5
                // step 5: blend toward the next tick's record by the fraction of the tick that has passed.
                auto const next = gLightChannel.latest(actor, tick + 1);
                if (next && next->tick == tick + 1 && next->value.on == on) {
                    float const fraction = static_cast<float>(t - std::floor(t));
                    brightness = std::lerp(brightness, next->value.brightness, fraction);
                }
            }
        }
        game::renderLight(actor, on, brightness); // step 5
    }
}
