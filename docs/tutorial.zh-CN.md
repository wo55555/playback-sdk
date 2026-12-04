[English](tutorial.md) | 简体中文

# 分步教程：让 Mod 完整支持回放

本教程以一个客户端手电筒 mod 为例，从完全未接入 Playback 的原始代码（`Step 0`）出发，一步步加上追赶静默、录制、回放、帧间插值与数据格式版本迁移（`Step 5`），最后在 `Step 6` 用声明式与运行时接口把同一份 v2 实现精简到约 25 行代码。

Step 0–5 都是 [examples/tutorial/](../examples/tutorial/) 下完整可编译的源文件，直接引入生成的单头文件 `dist/playback_sdk.hpp`，配合极简游戏桩 [game.hpp](../examples/tutorial/game.hpp) 运行。每一步都有对应的可运行测试目标（由 [tests/tutorial.cpp](../tests/tutorial.cpp) 构建），Step 6 则衔接完整的高级接口示例 [examples/high_level/main.cpp](../examples/high_level/main.cpp)：

```bash
xmake run tutorial-step0       # 一直到 tutorial-step5
xmake run high-level-example   # 完整的声明式与运行时接口示例
```

所有教程步骤都会跑同一段 10 tick 时间轴：手电筒在第 3 tick 打开、第 7 tick 关闭，同时包含本地玩家（`kLocal`，回放时对应 `kReplayPlayer`）和另一名由 `FlashlightPacket` 同步的玩家（`kRemote`）。

## 教程路线图

| 步骤 | 新增内容 | 关键 API | 可运行 `xmake` 目标 |
| --- | --- | --- | --- |
| **Step 0** | 未接入 Playback 的原始手电筒 mod（基线） | 无 | `tutorial-step0` |
| **Step 1** | 引入单头文件 SDK 并声明可选依赖 | `dist/playback_sdk.hpp`、`manifest.json` | `tutorial-step1` |
| **Step 2** | 跳转追赶期间静默开关音效连发 | `isCatchingUp()`、`shouldPlayEffects()` | `tutorial-step2` |
| **Step 3** | 录制本地玩家手电筒状态 | `Codec<T>`、`StateChannel<T>`、`registerPendingChannels()`、`state()`、`write()` | `tutorial-step3` |
| **Step 4** | 回放本地状态并还原开关音效 | `.onRecord`、`latestAt()`、`sample()`、`interpolatedTick()` | `tutorial-step4` |
| **Step 5** | 数据格式迁移（v1 -> v2）与帧间插值 | 版本化 `Codec::read`、`std::lerp` | `tutorial-step5` |
| **Step 6** | 使用声明式与运行时接口简化 v2 实现 | `Schema<T>`、`Lerp<T>`、`LocalVar<T>`、`tick()` | `high-level-example` |

> [!TIP]
> Step 0–5 使用核心通道接口（`StateChannel<T>`、`Codec<T>`、`sample()`）实现手电筒 mod，帮助你彻底理解 Playback 录制、分块快照与回放的底层机制。**Step 6** 将展示如何用声明式与运行时接口（`Schema<T>`、`LocalVar<T>`）把同一份 v2 实现压缩到约 25 行代码；如果你想直接上手声明式同步，也可以跳转到 [专题指南 3：声明式状态同步与一次性效果](guides/03-sync-state-and-effects.zh-CN.md)。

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

> [!TIP]
> `playback::sdk::shouldPlayEffects()` 是对 `!playback::sdk::isCatchingUp()` 的语义化封装（未安装 Playback 时同样返回 `true`），在新代码中更推荐使用，意图更直观。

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
    playback::sdk::registerPendingChannels();
    auto const pb = playback::sdk::state();
    if (pb && pb->isRecording()) {
        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
    }
}
```

为什么要调用 `registerPendingChannels()`：`playback::sdk::state()` 是纯只读查询，不会注册任何通道。在客户端线程中调用 `registerPendingChannels()` 可以确保静态通道在回放开始前就已向 Playback 完成注册，哪怕本次会话里还从未调用过 `write()`。

> [!TIP]
> 如果 `Light` 定义了 `operator==`，可以直接改为在**每个客户端 tick**（不要仅在录制期间）调用 `gLightChannel.writeIfChanged(game::localPlayer(), Light{gLocalOn})`，这样不仅能自动按需去重，还能在录制停止或重新开始时自动清空去重缓存（详见 [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp)）。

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

这里有两个关键机制：

- **为什么要过滤 `rec.isCatchUp` 和 `rec.isBaseline`**：跳转时间轴时，Playback 会快速补发目标时间之前的历史记录（`isCatchUp`），也会在分块边界注入状态基线快照（`isBaseline`）以保证任意跳转后的状态完整。过滤掉这两类记录可以避免跳转和跨分块时瞬间爆发一连串开关音效。
- **实体 ID 自动映射**：Playback 会自动把录制时的本地玩家运行时 ID 映射到回放实体（`kReplayPlayer`），因此 `gLightChannel.sample(actor, ...)` 会精准命中被录制的玩家，同时不影响其他由 `FlashlightPacket` 驱动的远端玩家。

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

`s->previous->value.on == on` 这个条件用于避免跨越开关瞬间的错误插值：只要手电筒保持开启（或保持关闭），亮度就能在慢放和视频导出中平滑渐变；一旦发生开/关切换，亮度会立刻跳变到目标值，不会跨开关边沿出现过渡拖影。

## Step 6：使用 `Schema<T>` 与 `LocalVar<T>` 简化实现

理解 Step 3–5 的核心通道模型后，就可以用声明式与运行时接口中的 `Schema<Light>`、`Lerp<Light>` 和 `LocalVar<Light>`，一次性替代手写的 `Codec<Light>`、`StateChannel<Light>`、`registerPendingChannels()`、`latestAt()`、`sample()` 与 `std::lerp` 样板代码：

```cpp
struct Light {
    bool on = false;
    float brightness = 1.0f;
    bool operator==(Light const&) const = default;
};

template <>
struct playback::sdk::Schema<Light> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&Light::on),
        field(&Light::brightness).since(2, 1.0f).lerp(),
    };
};

// 可选：覆盖默认逐字段插值，使亮度在开关切换瞬间立即跳变而不跨边沿过渡。
template <>
struct playback::sdk::Lerp<Light> {
    static Light blend(Light const& prev, Light const& curr, float alpha) noexcept {
        return prev.on == curr.on
            ? Light{curr.on, Lerp<float>::blend(prev.brightness, curr.brightness, alpha)}
            : curr;
    }
};

playback::sdk::LocalVar<Light> gLight{
    "flashlight:light",
    {
        .onReplayChange = [](int64_t actor, Light const& prev, Light const& curr) {
            if (prev.on != curr.on) {
                game::playSound("flashlight.click", actor);
            }
        },
    }
};

void onClientTick() {
    if (gLocalOn) {
        gLocalBrightness = (std::max)(0.2f, gLocalBrightness - 0.1f);
    }
    playback::sdk::tick();
    gLight.sync(game::localPlayer(), Light{gLocalOn, gLocalBrightness});
}

void onRenderFrame(float frameAlpha) {
    for (game::ActorId const actor : game::players()) {
        Light const live = actor == game::localPlayer()
            ? Light{gLocalOn, gLocalBrightness}
            : Light{gRemoteOn[actor], 1.0f};
        Light const light = gLight.resolve(actor, live, frameAlpha);
        game::renderLight(actor, light.on, light.brightness);
    }
}
```

Step 5 的所有能力都完整保留，而代码量大幅减少：

- `Schema<Light>` 自动生成 v2 的 `Codec<Light>`（通过 `.since(2, 1.0f)` 兼容 v1 旧录像并回退为 `1.0f`），`LocalVar<Light>` 也会自动读取 `Schema<Light>::version`。
- `Lerp<Light>` 保留了与 Step 5 完全一致的开关边沿保护；如果不需要 `prev.on == curr.on` 的跨字段条件，仅靠 `brightness` 上的 `.lerp()` 就能自动插值，连 `Lerp<Light>` 也不必特化。
- `onReplayChange` 只在正常向前播放且状态变化时触发（自动过滤追赶与基线记录），并直接传入 `prev` 和 `curr`。
- `playback::sdk::tick()` 统一处理 `registerPendingChannels()` 与会话观察者；`sync()` 借助 `operator==` 自动去重；`resolve()` 对被录制玩家返回插值后的回放值，对远端玩家或非回放状态自动回退到 `live`。

如果想直接运行一个包含 `TimelineClock`、`Effect<void>`、`observeSession()` 与 `RenderMirror<T>` 的完整进阶示例，可以查看 [examples/high_level/main.cpp](../examples/high_level/main.cpp) 并执行：

```bash
xmake run high-level-example
```

## 下一步

- **[学习中心与专题指南](guides/README.zh-CN.md)**（指南 01–04）：系统掌握完整的声明式与运行时接口（`shouldRenderModHud()`、`TimelineClock`、`observeSession()`、`LocalVar<T>` / `ActorVar<T>` / `GlobalVar<T>`、`Effect<T>` 与 `RenderMirror<T>`）。
- **[集成指南](integration.zh-CN.md)**：查阅声明式与运行时接口及核心通道接口的完整参考，包括线程安全规则、`EventChannel<T>`、分块基线快照、晚加入补发、使用 `FakePlayback` 编写单元测试与常见排错。
- **[C ABI 参考](abi.zh-CN.md)**：`playback_acquire_api`、`PlaybackApiV1`、结构体布局、内存生命周期以及面向 C / Rust / FFI 调用方的兼容性规则。
