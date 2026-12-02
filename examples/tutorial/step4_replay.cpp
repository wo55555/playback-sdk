// Tutorial step 4: show the recorded light in replays.
// The local player's light is client-side only (never sent to the server).
// Other players' lights arrive in FlashlightPacket from the server.
//
// Playback delivers records to the channel, which keeps them in a store sorted by tick.
// On a backward seek, Playback resets the channel (which empties the store) and redelivers records as
// catch-up, so a mod that only reads the store has nothing to clear.
//
// manifest.json: "optionalDependencies": [{ "name": "playback" }] (see step 1)

#include "game.hpp"
#include "playback.hpp" // step 1

#include <cmath>
#include <cstdint>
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

void onRenderFrame(float frameAlpha) {
    auto const pb = playback::sdk::state(); // step 4
    for (game::ActorId const actor : game::players()) {
        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
        if (pb && pb->isReplayActive) {
            auto const tick = static_cast<int64_t>(std::floor(playback::sdk::replayTick(*pb, frameAlpha)));
            if (auto const rec = gLightChannel.latest(actor, tick)) {
                on = rec->value.on;
            }
        }
        game::renderLight(actor, on);
    }
}
