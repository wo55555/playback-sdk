#pragma once

// A tiny stand-in for the game, so every tutorial step compiles and can be tested without Minecraft.
// The game calls the mod's entry points (declared at the bottom); tests observe the sound and light sinks.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace game {

using ActorId = int64_t;

enum class Key { Flashlight };

// The mod's own custom packet: the server tells clients that another player's light changed.
struct FlashlightPacket {
    ActorId actor = 0;
    bool    on    = false;
};

struct PlayedSound {
    std::string name;
    ActorId     actor = 0;
};

struct RenderedLight {
    ActorId actor      = 0;
    bool    on         = false;
    float   brightness = 1.0f;
};

struct World {
    ActorId                    localPlayer = 0;
    std::vector<ActorId>       players;
    std::vector<PlayedSound>   sounds;
    std::vector<RenderedLight> lights; // cleared at the start of every frame
};

inline World& world() {
    static World w;
    return w;
}

inline ActorId localPlayer() { return world().localPlayer; }

inline std::vector<ActorId> const& players() { return world().players; }

inline void playSound(std::string_view name, ActorId at) { world().sounds.push_back({std::string(name), at}); }

inline void renderLight(ActorId actor, bool on, float brightness = 1.0f) {
    world().lights.push_back({actor, on, brightness});
}

} // namespace game

// Implemented by the mod, called by the game on the client thread.
void onEnable();
void onKeyPress(game::Key key);
void onFlashlightPacket(game::FlashlightPacket const& packet);
void onClientTick();
void onRenderFrame(float frameAlpha);
