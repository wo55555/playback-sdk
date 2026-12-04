[English](03-sync-state-and-effects.md) | 简体中文

# 专题 3：声明式状态同步与一次性事件

| 难度 | 预计耗时 | 前置条件 | 你将学到 |
| :---: | :---: | --- | --- |
| **进阶** | **15 分钟** | 已阅读 [专题 1](01-compatibility-and-gating.zh-CN.md) 与 [专题 2](02-timeline-and-lifecycle.zh-CN.md) | 状态/事件原语选型、`Schema<T>` 零样板序列化与版本迁移、帧间插值、`onReplayChange` vs `Effect<T>` |

---

## 适用场景与核心思路

Playback 会自动录制服务端与客户端之间的游戏网络包，但以下四类数据**不会走网络包**，因此 Playback 默认无法知道它们的存在：

1. **本地玩家专属的纯客户端状态**：例如本地按热键切换的战术手电、第一人称动画姿态、本地蓄力进度；
2. **仅客户端推导或本地覆盖的每实体视觉状态**：例如客户端侧实体高亮描边、局部动画混合权重；
3. **世界全局的客户端视觉覆盖**：例如客户端自定义天气滤镜、全局色彩分级、自定义雾效；
4. **纯客户端主动触发的一次性特效**：例如本地触发的音效、冲击波粒子、击杀闪光。

**核心思路**：通过声明式同步接口中的 **`Schema<T>`** 声明数据结构（自动获得编解码、版本演进与子 tick 插值能力），再将状态绑定到 **`LocalVar<T>`**、**`ActorVar<T>`**、**`GlobalVar<T>`** 或 **`Effect<T>`**。录制时写入、回放时自动插值采样，并在 Playback 未安装时透明回退为实时值。

> [!NOTE]
> **线程安全**：`LocalVar<T>`、`ActorVar<T>`、`GlobalVar<T>` 与 `Effect<T>` 的构造函数均为**静态初始化安全**（可定义为全局/命名空间级静态变量），但其读写、采样与回调（`sync`、`sample`、`resolve`、`trigger`、`onReplayChange`、`onReset`）均**仅限客户端线程调用**。如需从渲染线程读取结果，请配合 [专题 4](04-render-thread-and-testing.zh-CN.md) 中的 `RenderMirror<T>`。

---

## 原语选型表

先根据数据归属与语义选出最合适的同步原语：

| 原语 | 适用数据 | 录制去重 | 回放跳转重建 | 子 tick 插值 | 典型例子 |
| --- | --- | :---: | :---: | :---: | --- |
| **`LocalVar<T>`** | 仅属于**本地玩家**的纯客户端状态（Playback 自动映射本地玩家 ID -> 回放玩家 ID） | `T` 支持 `==` 时自动去重 | 自动下发分块基线 | 默认开启 | 本地手电筒、本地第一人称姿势、本地蓄力槽 |
| **`ActorVar<T>`** | 任意实体的每实体客户端状态（按 `actorId` 索引） | `T` 支持 `==` 时自动去重 | 自动下发分块基线 | 默认开启 | 实体发光颜色、客户端动画参数、NPC 状态指示 |
| **`GlobalVar<T>`** | 世界全局的单一状态（内部绑定 `kGlobalActorId` = `0`） | `T` 支持 `==` 时自动去重 | 自动下发分块基线 | 默认开启 | 天气/滤镜覆盖、全局 Boss 阶段视觉、环境光参数 |
| **`Effect<T>`** / **`Effect<void>`** | 瞬时发生的**一次性事件**（带负载或无负载） | 每次 `trigger()` 都记录 | 默认跳过追赶（`deliverCatchUp = false`） | 不适用 | 爆炸粒子、自定义音效、受击屏幕闪烁 |
| **核心通道接口**：`StateChannel<T>` / `EventChannel<T>` | 需要手写位打包字节流、按任意 tick 历史区间检索，或通过 `.channel()` 直接访问底层通道 | 手动选择 `write` / `writeIfChanged` | 完全可控 | 手动调用 `sample()` | 高频紧凑二进制协议、多版本不兼容重构 |

> [!TIP]
> **通道命名规范**：建议采用 `modid:feature` 格式（例如 `"my_mod:flashlight"`、`"my_mod:slash_vfx"`），避免与其他 mod 冲突。每个声明式同步原语都提供 `.channel()` 方法，按需即可访问对应的底层 `StateChannel<T>` / `EventChannel<T>`。

---

## 开始之前

确保：
1. 客户端每 tick 正在调用 `playback::sdk::tick()`（详见 [专题 2](02-timeline-and-lifecycle.zh-CN.md)），这样静态声明的 `LocalVar`/`ActorVar`/`GlobalVar`/`Effect` 会在 Playback 就绪后自动完成注册；
2. 状态结构体尽可能加上 `bool operator==(MyState const&) const = default;`，让 `sync()` 自动走 `writeIfChanged` 去重，显著降低录像文件体积。

---

## 分步实战

### 第 1 步：用 `Schema<T>` 声明数据结构、版本迁移与插值

`schema.hpp` 已内置以下类型的 `Codec<T>`，无需任何手写序列化代码：
- 基础类型：`bool`、`uint8_t`..`uint64_t`、`int8_t`..`int64_t`、`float`、`double`
- 字符串与枚举：`std::string`、任意 `enum` / `enum class`（按底层整数类型编解码）
- 容器与组合：`std::array<T, N>`、`std::vector<T>`（其中 `std::vector<uint8_t>` 自动按原始字节块编码）、`std::optional<T>`、以及任意嵌套特化了 `Schema<U>` 的结构体

为结构体特化 `playback::sdk::Schema<T>` 时，可以通过链式修饰符配置每个字段：
- `.varint()`：对非 `bool` 整数采用 ZigZag/LEB128 变长编码，节省小整数空间；
- `.since(v)` / `.since(v, fallback)`：标记该字段从第 `v` 版引入；解码旧版录像（`recordedVersion < v`）时自动填入 `Member{}` 或 `fallback`，实现**零样板前向演进（v1 -> v2 -> v3）**；
- `.lerp()`：启用线性插值（支持浮点、`Lerp<Member>` 特化或嵌套 `Schema<Member>`）；
- `.lerpAngleDeg()` / `.lerpAngleRad()`：启用最短弧角度插值（分别自动跨越 `±180°` 与 `±π`，防止从 `359°` 到 `1°` 反向绕大圈）；
- `.step()`：阶跃采样（所有字段的默认策略）。

```cpp
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <playback/sdk/sdk.hpp>

enum class BeamMode : uint8_t { Off = 0, Normal = 1, Strobe = 2 };

struct FlashlightState {
    // v1 字段
    bool enabled = false;
    float brightness = 1.0f;
    float yawDeg = 0.0f;

    // v2 新增：光束模式与色温
    BeamMode mode = BeamMode::Normal;
    uint32_t colorRgb = 0xFFFFFFu;

    // v3 新增：可选自定义贴图名
    std::optional<std::string> goboName;

    // 开启 == 后，LocalVar/ActorVar/GlobalVar::sync() 会自动去重
    bool operator==(FlashlightState const&) const = default;
};

template <>
struct playback::sdk::Schema<FlashlightState> {
    static constexpr uint32_t version = 3;    // 当前写入版本
    static constexpr uint32_t minVersion = 1; // 最低兼容读取版本（默认 1）

    static auto fields() {
        using S = FlashlightState;
        return std::tuple{
            field(&S::enabled),                                            // v1，默认 Step
            field(&S::brightness).lerp(),                                  // v1，帧间线性插值
            field(&S::yawDeg).lerpAngleDeg(),                              // v1，最短弧角度插值
            field(&S::mode).since(2, BeamMode::Normal),                    // v2 新增，旧录像回退 Normal
            field(&S::colorRgb).varint().since(2, 0xFFFFFFu),              // v2 新增，变长整数编码
            field(&S::goboName).since(3),                                  // v3 新增，旧录像回退 std::nullopt
        };
    }
};
```

> [!NOTE]
> `fields` 既可以写成 `static constexpr auto fields = std::tuple{ ... };`（当所有 fallback 都是字面量类型时），也可以写成 `static auto fields() { return std::tuple{ ... }; }`（适合包含 `std::string` 等非字面量类型时）。

---

### 第 2 步：条件插值 — 特化 `Lerp<T>`

如果内置的逐字段插值还不够（例如：只有当 `enabled` 在前后两帧都为 `true` 时才对 `brightness` 做渐变，开关瞬间直接跳变），可以特化 `playback::sdk::Lerp<T>`。`blend()` 会优先调用 `Lerp<T>::blend()`：

```cpp
template <>
struct playback::sdk::Lerp<FlashlightState> {
    static FlashlightState blend(
        FlashlightState const& prev,
        FlashlightState const& curr,
        float alpha
    ) {
        FlashlightState out = curr;
        if (prev.enabled && curr.enabled) {
            out.brightness = Lerp<float>::blend(prev.brightness, curr.brightness, alpha);
            out.yawDeg = lerpAngleDeg(prev.yawDeg, curr.yawDeg, alpha);
        }
        return out;
    }
};
```

---

### 第 3 步：接入 `LocalVar<T>`、`ActorVar<T>` 与 `GlobalVar<T>`

静态声明变量后，在**客户端 tick 阶段**调用 `sync(...)`，在**渲染/更新读取阶段**调用 `resolve(...)`（或 `sample(...)`）：

```cpp
#include <playback/sdk/sdk.hpp>

namespace my_mod {

// 1. 本地玩家纯客户端状态（支持边沿变化回调）
playback::sdk::LocalVar<FlashlightState> gLocalFlashlight{
    "my_mod:flashlight",
    playback::sdk::VarOptions<FlashlightState>{
        .onReplayChange = [](int64_t actorId, FlashlightState const& prev, FlashlightState const& curr) {
            // 仅在正常回放（非追赶、非分块基线）且状态真实变化时触发
            if (prev.enabled != curr.enabled) {
                playClickSound(actorId, curr.enabled);
            }
        },
        .onReset = []() {
            clearFlashlightVisualCache();
        },
        .interpolate = true, // 默认即为 true；如需关闭插值可设为 false
    }
};

// 2. 每实体客户端视觉状态
struct AuraState {
    float radius = 0.0f;
    uint32_t argb = 0;
    bool operator==(AuraState const&) const = default;
};

// （省略 AuraState 的 Schema<AuraState> 特化：radius.lerp() + argb）
playback::sdk::ActorVar<AuraState> gActorAura{"my_mod:actor_aura"};

// 3. 世界全局客户端状态（例如客户端自定义雾效强度）
struct FogOverride {
    bool active = false;
    float density = 0.0f;
    bool operator==(FogOverride const&) const = default;
};

// （省略 FogOverride 的 Schema<FogOverride> 特化：active + density.lerp()）
playback::sdk::GlobalVar<FogOverride> gFogOverride{"my_mod:fog_override"};

// --- 客户端每 tick 录制 ---
void onClientTick(int64_t liveLocalActorId, FlashlightState const& liveLocal) {
    playback::sdk::tick();

    // 录制未开启时 sync() 为空操作并返回 false；开启录制且状态变化时写入记录
    gLocalFlashlight.sync(liveLocalActorId, liveLocal);
    gFogOverride.sync(gLiveFogOverride);
}

// --- 渲染/更新时读取最终生效值 ---
FlashlightState getEffectiveFlashlight(int64_t actorId, FlashlightState const& liveLocal, float frameAlpha) {
    // 回放中且 actorId 是被录制的本地玩家时返回自动插值后的回放值；
    // 其他情况（普通游玩、其他实体、或未安装 Playback）透明返回 liveLocal
    return gLocalFlashlight.resolve(actorId, liveLocal, frameAlpha);
}

// 如果已知只需查被录制本地玩家的状态，可直接调用 resolveLocal / sampleLocal：
FlashlightState getRecordedLocalFlashlight(FlashlightState const& liveLocal, float frameAlpha) {
    return gLocalFlashlight.resolveLocal(liveLocal, frameAlpha);
}

} // namespace my_mod
```

---

### 第 4 步：接入一次性事件 `Effect<T>` 与 `Effect<void>`

什么时候用 **`VarOptions<T>::onReplayChange`**，什么时候用 **`Effect<T>`**？

- **用 `onReplayChange`**：音效/特效严格绑定在**状态边沿变化**上（例如手电筒 `enabled` 从 `false` 变为 `true` 时的“咔哒”声）。这样只需一个通道，且分块基线与追赶期间自动静默，不会重复触发。
- **用 `Effect<T>` / `Effect<void>`**：特效是**独立的一次性事件**（例如玩家挥剑的火花、无对应持续状态的瞬时冲击波），每次触发都应被录制并在回放同一时刻重放。

```cpp
#include <playback/sdk/sdk.hpp>

struct SlashVfxEvent {
    float power = 1.0f;
    uint8_t element = 0;
};

template <>
struct playback::sdk::Schema<SlashVfxEvent> {
    static constexpr auto fields = std::tuple{
        field(&SlashVfxEvent::power),
        field(&SlashVfxEvent::element),
    };
};

// 带负载的一次性特效：一套 handler 同时处理实时游玩与回放重演
playback::sdk::Effect<SlashVfxEvent> gSlashVfx{
    "my_mod:slash_vfx",
    [](int64_t actorId, SlashVfxEvent const& ev) {
        spawnSlashParticles(actorId, ev.power, ev.element);
        playSlashSound(actorId, ev.element);
    }
};

// 无负载的一次性特效（Effect<void> 或简写 Effect<>）
playback::sdk::Effect<> gCameraFlash{
    "my_mod:camera_flash",
    [](int64_t /*actorId*/) {
        triggerScreenFlashOverlay();
    }
};

void onLocalPlayerSlash(int64_t liveLocalActorId, float power, uint8_t element) {
    // trigger() 会：
    // 1. 若 shouldPlayEffects() 为 true，立即调用 handler 在本地播放；
    // 2. 若正在录制，同时写入录像文件；
    // 3. 回放时 Playback 自动以相同的 handler 在对应 tick 重放（默认跳过追赶）。
    gSlashVfx.trigger(liveLocalActorId, SlashVfxEvent{power, element});
}

void onGlobalFlashTriggered() {
    gCameraFlash.triggerGlobal();
}
```

> [!TIP]
> 如果本地特效已经在你无法修改的外部代码中播放过了、你只想把它补录进录像，请调用 `recordOnly(actorId, event)` 或 `recordOnlyGlobal(event)`，它只写录像、不会再次调用本地 `handler`。

---

### 直观对比：手动通道 vs 声明式同步

下表展示了同一份 `FlashlightState`（含 v1 -> v2 迁移与帧间插值）在使用手动通道接口与声明式同步接口时的代码量差异：

| 工作项 | 手动通道接口（`playback.hpp`） | 声明式同步接口（`schema.hpp` + `sync.hpp`） |
| --- | --- | --- |
| 序列化 & 版本兼容 | 手写 `Codec<T>::write()` + `Codec<T>::read(r, out, version)`，逐字段判断 `if (version >= 2)` | 特化 `Schema<T>`，一行 `field(&T::x).since(2, fallback)` |
| 录制去重与回放判定 | 手动调用 `writeIfChanged`，回放侧手动校验 `state()->isReplaying()` 与 `recordedPlayerRuntimeId` | `LocalVar<T>::sync()` + `resolve()` 一行闭环 |
| 子 tick 帧间插值 | 手动调用 `channel.sample(actorId, pb->interpolatedTick(alpha))`，判断 `s->previous` 并手写 `std::lerp` / 角度归一化 | 字段标 `.lerp()` / `.lerpAngleDeg()`，`resolve()` 自动混合 |
| 状态边沿变化回调 | 在 `onRecord` 中自行维护 `unordered_map<int64_t, T>`、过滤 `isCatchUp`/`isBaseline` 并在 `onReset` 清空 | 配置 `VarOptions<T>::onReplayChange`，自动维护并过滤 |

---

## 常见误区与排坑

> [!WARNING]
> **误区 1：忘记为状态结构体提供 `operator==` 导致录像膨胀**
>
> `LocalVar`/`ActorVar`/`GlobalVar` 的 `sync()` 通过 `std::equality_comparable<T>` 决定调用 `writeIfChanged()` 还是无条件 `write()`。如果结构体没有 `operator==`，每 tick 都会重复落盘相同字节。给结构体加上 `bool operator==(MyState const&) const = default;` 即可开启自动去重。

> [!WARNING]
> **误区 2：修改已有 `Schema<T>` 字段顺序或删除旧字段**
>
> `Schema<T>` 按 `fields` 元组顺序紧凑写入二进制流（无字段名标签）。升级版本时，**只能追加新字段并标注 `.since(N, fallback)`**；不要重排、删除或改变旧字段的编码宽度（例如把固定宽度整数改成 `.varint()`）。如需破坏性格式重构，请提升 `minVersion` 或新建通道名。

> [!IMPORTANT]
> **误区 3：用 `LocalVar<T>` 存其他玩家的状态**
>
> `LocalVar<T>::sample(actorId)` 在回放时会校验 `actorId == pb->recordedPlayerRuntimeId`，对其他实体一律返回 `std::nullopt`。如果你要同步多个实体各自的状态，请使用 `ActorVar<T>`。

> [!NOTE]
> **按需通过 `.channel()` 访问底层通道**
>
> 每个声明式同步原语（`LocalVar` / `ActorVar` / `GlobalVar` / `Effect`）都提供 `.channel()` 方法，返回底层对应的 `StateChannel<T>&` 或 `EventChannel<T>&`。当需要检查 `decodeErrors()`、查询 `range()` 或读取 `history()` 时，无需重写现有逻辑即可直接访问。

---

## 使用 `FakePlayback` 验证

验证 `LocalVar<T>` 录制去重、跨 ID 映射、帧间插值、`onReplayChange` 以及 v1 旧录像向 v2 迁移：

```cpp
#include <cassert>
#include <cmath>
#include <playback/sdk/sdk.hpp>
#include <playback/sdk/testing.hpp>

void testSyncAndMigration() {
    namespace pb = playback::sdk;
    pb::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/10, /*replayRuntimeId=*/200);

    int toggleCount = 0;
    pb::LocalVar<FlashlightState> var{
        "test:flashlight",
        pb::VarOptions<FlashlightState>{
            .onReplayChange = [&](int64_t actorId, FlashlightState const& prev, FlashlightState const& curr) {
                assert(actorId == 200);
                if (prev.enabled != curr.enabled) {
                    ++toggleCount;
                }
            },
        }
    };
    pb::tick(); // 注册通道

    // 1. 录制（连续两次相同值应自动去重，仅写入 1 条）
    fake.setRecording(true);
    fake.setCurrentTick(5);
    assert(var.sync(10, FlashlightState{true, 0.2f, 350.0f}));
    assert(!var.sync(10, FlashlightState{true, 0.2f, 350.0f})); // 去重

    fake.setCurrentTick(6);
    assert(var.sync(10, FlashlightState{true, 1.0f, 10.0f}));
    fake.setRecording(false);

    // 2. 回放 + 子 tick 插值（350° -> 10° 最短弧中点应为 0°/360°）
    fake.setReplay(true);
    fake.deliverTick(5);
    fake.deliverTick(6);
    fake.setCurrentTick(5);
    fake.setTickAlpha(0.5f);

    auto sampled = var.sampleLocal();
    assert(sampled.has_value());
    assert(std::abs(sampled->brightness - 0.6f) < 1e-4f);
    assert(std::abs(std::fmod(sampled->yawDeg + 360.0f, 360.0f)) < 1e-3f);

    // 3. 模拟旧版 v1 录像载荷（仅含 enabled, brightness, yawDeg），验证 v2/v3 字段自动回退默认值
    pb::Writer w;
    w.boolean(true);
    w.f32(0.8f);
    w.f32(90.0f);
    fake.reset();
    fake.deliver("test:flashlight", /*tick=*/10, /*actorId=*/200, /*channelVersion=*/1, w.bytes());
    fake.setCurrentTick(10);
    fake.setTickAlpha(0.0f);

    auto migrated = var.sampleLocal();
    assert(migrated.has_value());
    assert(migrated->mode == BeamMode::Normal);
    assert(migrated->colorRgb == 0xFFFFFFu);
    assert(!migrated->goboName.has_value());
    (void)toggleCount;
}
```

---

## 下一步

- 上一篇：[专题 2：统一时间轴时钟与会话生命周期](02-timeline-and-lifecycle.zh-CN.md)
- 下一篇：[专题 4：跨线程渲染快照桥与离线单元测试](04-render-thread-and-testing.zh-CN.md) — 把客户端线程同步出的状态安全无锁地发布给渲染线程，并搭建脱离游戏的完整回归测试套件。
