[English](tutorial.md) | 简体中文

# 分步教程（V1）

本教程以一个客户端手电筒 mod 为例，从完全未接入 Playback 的原始代码（`step0`）出发，一步步加上追赶静默、录制、回放、帧间插值与数据格式版本迁移（`step5`）。

每一步都是 [examples/tutorial/](../examples/tutorial/) 下完整可编译的源文件，直接引入生成的单头文件 `dist/playback_sdk.hpp`，配合极简游戏桩 [game.hpp](../examples/tutorial/game.hpp) 运行。每一步都有对应的可运行测试目标（由 [tests/tutorial.cpp](../tests/tutorial.cpp) 构建）：

```bash
xmake run tutorial-step0   # 一直到 tutorial-step5
```

所有步骤都会跑同一段 10 tick 时间轴：手电筒在第 3 tick 打开、第 7 tick 关闭，同时包含本地玩家（`kLocal`，回放时对应 `kReplayPlayer`）和另一名由 `FlashlightPacket` 同步的玩家（`kRemote`）。

> **想用更简洁的 L2 高级 SDK 路径？** 下方的 Step 0–5 演示的是底层 L1 基础（`Codec<T>`、`StateChannel<T>`、`sample()`、`std::lerp`）。如果你想跳过手写编解码与插值样板代码，可以直接阅读 [专题指南 3：声明式状态同步与一次性效果](guides/03-sync-state-and-effects.zh-CN.md) 并参考 [examples/high_level/main.cpp](../examples/high_level/main.cpp)（`xmake run high-level-example`），用 `Schema<T>`、`LocalVar<T>` 与 `Effect<T>` 自动完成 `Codec`、`sample()`、`lerp()` 与回放边沿回调。

## Step 0：原始 mod

源码：[examples/tutorial/step0_original.cpp](../examples/tutorial/step0_original.cpp)。

本地玩家的手电筒是纯客户端状态（`gLocalOn`，按按键切换，从不发给服务端）；其他玩家的手电筒通过服务端下发的自定义包 `FlashlightPacket` 同步到 `gRemoteOn`。

直接放进回放会发生什么问题：

- Playback 会自动录制自定义包 `FlashlightPacket`，所以其他玩家的灯光本来就能回放。
- 回放跳转时，Playback 会一口气重放目标时间之前的自定义包来重建状态，`onFlashlightPacket` 会把一路上的开关音效瞬间播出来。
- 本地玩家的开关从未走网络包，Playback 完全看不到它。

## Step 1：引入单头文件 SDK

源码：[examples/tutorial/step1_dependency.cpp](../examples/tutorial/step1_dependency.cpp)。

将 `dist/playback_sdk.hpp` 复制到 mod 源码目录并包含它：

```diff
 #include "game.hpp"
+#include "playback_sdk.hpp" // step 1
```

在 `manifest.json` 中把 Playback 声明为可选依赖：

```json
{
    "name": "flashlight",
    "entry": "flashlight.dll",
    "version": "1.0.0",
    "type": "native",
    "platform": "client",
    "optionalDependencies": [{ "name": "playback" }]
}
```

## Step 2：在跳转追赶时静默一次性效果

源码：[examples/tutorial/step2_catch_up.cpp](../examples/tutorial/step2_catch_up.cpp)。

在 `onFlashlightPacket` 中用 `!playback::sdk::isCatchingUp()` 包住音效播放：

```diff
 void onFlashlightPacket(game::FlashlightPacket const& packet) {
     gRemoteOn[packet.actor] = packet.on;
-    game::playSound("flashlight.click", packet.actor);
+    if (!playback::sdk::isCatchingUp()) { // step 2: 未安装 Playback 时为 false
+        game::playSound("flashlight.click", packet.actor);
+    }
 }
```

## Step 3：使用 `StateChannel<T>` 录制本地状态

源码：[examples/tutorial/step3_record.cpp](../examples/tutorial/step3_record.cpp)。

定义 `Light`，使用 `Writer::boolean` / `Reader::boolean` 特化 `Codec<Light>`，声明静态 `playback::sdk::StateChannel<Light>` 并在录制期间每个客户端 tick 写入：

```cpp
struct Light {
    bool on = false;
};

template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.boolean(v.on); }
    static bool read(Reader& r, Light& v) {
        v.on = r.boolean();
        return r.ok();
    }
};

playback::sdk::StateChannel<Light> gLightChannel{"flashlight:light", 1};

void onClientTick() {
    auto const pb = playback::sdk::state();
    if (pb && pb->isRecording()) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
    }
}
```

> **提示**：如果 `Light` 定义了 `operator==`，可以直接改为在**每个客户端 tick**（不要仅在录制期间）调用 `gLightChannel.writeIfChanged(game::localPlayer(), Light{gLocalOn})`，这样不仅能自动按需去重，还能在录制停止或重新开始时自动清空去重缓存（详见 [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp)）。

## Step 4：在回放中读取本地状态并还原开关音效

源码：[examples/tutorial/step4_replay.cpp](../examples/tutorial/step4_replay.cpp)。

在 `gLightChannel` 定义处添加 `.onRecord` 回调（跳过 `rec.isCatchUp` 和 `rec.isBaseline`），并在 `onRenderFrame` 中使用 `pb->interpolatedTick(frameAlpha)` 采样：

```cpp
playback::sdk::StateChannel<Light> gLightChannel{
    "flashlight:light",
    1,
    {
        .onRecord = [](playback::sdk::Record<Light> const& rec) {
            auto const prev = gLightChannel.latestAt(rec.actorRuntimeId, rec.tick - 1);
            if (!rec.isCatchUp && !rec.isBaseline && prev && prev->value.on != rec.value.on) {
                game::playSound("flashlight.click", rec.actorRuntimeId);
            }
        },
    }
};

void onRenderFrame(float frameAlpha) {
    auto const pb = playback::sdk::state();
    for (game::ActorId const actor : game::players()) {
        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        if (pb && pb->isReplaying()) {
            if (auto const s = gLightChannel.sample(actor, pb->interpolatedTick(frameAlpha))) {
                on = s->current.value.on;
            }
        }
        game::renderLight(actor, on);
    }
}
```

## Step 5：格式版本迁移（v1 -> v2）与帧间插值

源码：[examples/tutorial/step5_advanced.cpp](../examples/tutorial/step5_advanced.cpp)。

将通道版本升至 `2`，使用 `Writer::f32` / `Reader::f32` 新增 `brightness` 字段，并通过三参版本化 `read(Reader&, Light&, uint32_t version)` 兼容 v1 旧录像；在渲染时对当前单个 tick 区间 `[floor(t), floor(t) + 1)` 内的 `s->previous` 与 `s->current` 做平滑插值（`s->alpha` 表示当前帧在该单个 tick 内的进度）：

```cpp
template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) {
        w.boolean(v.on);
        w.f32(v.brightness);
    }
    static bool read(Reader& r, Light& v, uint32_t version) {
        v.on = r.boolean();
        v.brightness = version >= 2 ? r.f32() : 1.0f;
        return r.ok();
    }
};
```

在 `onRenderFrame` 中：

```cpp
if (pb && pb->isReplaying()) {
    if (auto const s = gLightChannel.sample(actor, pb->interpolatedTick(frameAlpha))) {
        on = s->current.value.on;
        brightness = s->current.value.brightness;
        if (s->previous && s->previous->value.on == on) {
            brightness = std::lerp(s->previous->value.brightness, brightness, s->alpha);
        }
    }
}
```

## 下一步

- 前往 [学习中心与专题指南](guides/README.zh-CN.md)（指南 01–04）并结合 [examples/high_level/main.cpp](../examples/high_level/main.cpp)，了解如何使用声明式 L2 高级接口（`Schema<T>`、`LocalVar<T>`、`ActorVar<T>`、`GlobalVar<T>`、`Effect<T>`、`TimelineClock`、`observeSession()`、`RenderMirror<T>`）。
- 继续阅读 [集成指南](integration.zh-CN.md)，查阅完整的 L1 与 L2 参考、线程安全规则、`EventChannel<T>`、纯回调通道所需的 `registerPendingChannels()`、`writeIfChanged()`、HUD 可见性（`shouldShowModHud()`）、分块基线快照、晚加入补发以及使用 `FakePlayback` 编写单元测试。
