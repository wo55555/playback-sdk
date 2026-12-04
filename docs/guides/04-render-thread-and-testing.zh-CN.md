[English](04-render-thread-and-testing.md) | 简体中文

# 专题 4：跨线程渲染快照桥与离线单元测试

| 难度 | 预计耗时 | 前置条件 | 你将学到 |
| :---: | :---: | --- | --- |
| **进阶–高级** | **15 分钟** | 已阅读 [专题 1](01-compatibility-and-gating.zh-CN.md)–[专题 3](03-sync-state-and-effects.zh-CN.md) | 线程边界总表、`RenderMirror<T>` 无锁快照桥、用 `FakePlayback` 覆盖全部真实回放边界条件 |

---

## 适用场景与核心思路

在 Minecraft Bedrock 等多线程渲染架构中，**逻辑更新运行在客户端线程，而画面提交、着色器常量上传或 ImGui 渲染往往运行在独立的渲染线程**。直接从渲染线程调用 `LocalVar::sample()` 或 `StateChannel::sample()` 会触发数据竞争（Data Race），因为在客户端线程同时可能正在接收 Playback 的回放记录或执行 `onReset`。

与此同时，如果每次改代码都要启动游戏、进存档、录一段回放、再拖动进度条导出验证，迭代周期会非常长。

**核心思路**：
1. 用 **`RenderMirror<T>`** 作为客户端线程与渲染/后台线程之间的快照桥：客户端线程负责采样并 `publish()`，渲染线程随时无锁 `load()` / `tryLoad()` 读取一致快照；
2. 用 **[include/playback/sdk/testing.hpp](../../include/playback/sdk/testing.hpp)** 提供的 **`FakePlayback`**，在纯 C++ 进程内几毫秒跑完无 Playback 降级、录制去重、插值、分块基线跳转、晚加入补发、格式迁移与导出策略测试。

---

## 线程边界总览

先明确整个 Playback SDK 的线程安全模型：

| API 分组 | 可调用线程 | 并发特性 |
| --- | --- | --- |
| `available()`、`state()`、`runMode()`、`shouldRenderModHud()`、`shouldPlayEffects()`、`allowsPlayerInput()`、`allowsCameraControl()`、`viewActorId()` | **任意线程** | 纯只读、无锁 |
| `TimelineClock`（独立实例） | **任意线程**（每个线程/消费者各自持有一个实例） | 无共享全局状态 |
| `RenderMirror<T>::load()`、`tryLoad()`、`hasValue()`、`version()` | **任意线程**（支持多读者并发） | `kLockFree == true` 时无锁 seqlock；否则互斥锁 |
| `RenderMirror<T>::publish()`、`clear()` | **客户端线程**（单写者） | 与任意读者线程并发安全 |
| `playback::sdk::tick()`、`observeSession()`、`SessionSubscription` | **仅限客户端线程** | 非线程安全 |
| `LocalVar<T>`、`ActorVar<T>`、`GlobalVar<T>`、`Effect<T>`、`StateChannel<T>`、`EventChannel<T>`、`registerPendingChannels()` | **仅限客户端线程** | 非线程安全 |

---

## 开始之前

- 生产代码引入 `#include <playback/sdk/sdk.hpp>`（或单头文件 `playback_sdk.hpp`）；
- 单元测试额外引入 `#include <playback/sdk/testing.hpp>`（仅需在测试目标中引入，无需链接任何额外库）。

---

## 分步实战

### 第 1 步：用 `RenderMirror<T>` 架设无锁跨线程快照桥

`RenderMirror<T>` 会根据类型 `T` 在编译期自动选择存储实现，并通过静态常量 **`RenderMirror<T>::kLockFree`** 暴露结果：

```cpp
static constexpr bool kLockFree =
    std::is_trivially_copyable_v<T> && std::is_default_constructible_v<T>;
```

- **当 `kLockFree == true`（推荐）**：底层采用原子 64 位字数组的 **seqlock** 实现。客户端线程 `publish()`/`clear()` 永不阻塞，渲染线程 `load()`/`tryLoad()` 无锁读取并自动重试撕裂读，保证拿到的永远是完整一致的快照。
- **当 `kLockFree == false`**（例如结构体里包含 `std::string` 或 `std::vector`）：自动无缝回退为 `std::mutex` 保护的槽位，接口完全一致。

下面示范一个标准的“客户端发布 -> 渲染线程消费”模式，利用 `version()` 跳过未变化的 GPU 缓冲上传：

```cpp
#include <cstdint>
#include <playback/sdk/sdk.hpp>

// 平凡可拷贝 + 默认可构造 -> 自动走无锁 seqlock 路径
struct FlashlightRenderSnapshot {
    bool enabled = false;
    bool showHud = true;
    float brightness = 0.0f;
    float yawDeg = 0.0f;
    uint32_t colorRgb = 0xFFFFFFu;
};

static_assert(playback::sdk::RenderMirror<FlashlightRenderSnapshot>::kLockFree);

namespace my_mod {

playback::sdk::RenderMirror<FlashlightRenderSnapshot> gRenderMirror{};

// --- 客户端线程：在每帧/每 tick 更新后发布快照 ---
void publishToRenderThread(int64_t liveLocalActorId, FlashlightState const& liveLocal, float frameAlpha) {
    namespace pb = playback::sdk;

    auto const st = pb::state();
    int64_t const viewedActor = st ? pb::viewActorId(*st, liveLocalActorId) : liveLocalActorId;
    FlashlightState const effective = (viewedActor != 0)
        ? gLocalFlashlight.resolve(viewedActor, liveLocal, frameAlpha)
        : FlashlightState{};

    gRenderMirror.publish(FlashlightRenderSnapshot{
        .enabled = effective.enabled,
        .showHud = st ? pb::shouldRenderModHud(*st) : true,
        .brightness = effective.brightness,
        .yawDeg = effective.yawDeg,
        .colorRgb = effective.colorRgb,
    });
}

// --- 客户端线程：退出世界或重置时清空快照 ---
void onWorldUnload() {
    gRenderMirror.clear();
}

// --- 渲染线程：无锁读取快照，并利用 version() 避免冗余 GPU 上传 ---
void onRenderFrame() {
    static uint64_t lastUploadedVersion = 0;

    uint64_t const ver = gRenderMirror.version();
    if (ver != lastUploadedVersion) {
        if (auto snap = gRenderMirror.tryLoad()) {
            uploadUniformBuffer(*snap);
            lastUploadedVersion = ver;
        } else {
            // 快照已被 clear()，停用相关着色器管线
            disableFlashlightPass();
            lastUploadedVersion = ver;
            return;
        }
    }

    // 也可以在不需要区分“空与默认值”的场景直接调用 load()（空时返回 T{}）
    FlashlightRenderSnapshot const current = gRenderMirror.load();
    if (current.enabled) {
        submitFlashlightDrawCall(current);
    }
}

} // namespace my_mod
```

> [!IMPORTANT]
> **单写者约束**：`RenderMirror<T>` 的无锁 seqlock 路径假定**只有一个写者线程**（客户端线程）调用 `publish()` 与 `clear()`，允许任意数量的渲染/工作线程并发读取。不要从多个线程同时调用 `publish()`。

---

### 第 2 步：使用 `FakePlayback` 搭建全覆盖离线单元测试

`playback::sdk::testing::FakePlayback` 是一个 RAII 进程内桩对象：构造时通过内部 override 接管所有 SDK 调用，析构时自动恢复，确保各个测试用例之间完全隔离。

建议在你的测试套件中覆盖以下 **7 类关键场景**，它们几乎囊括了真实回放环境中的所有边界条件：

| # | 测试场景 | 使用的 `FakePlayback` API | 验证重点 |
| :-: | --- | --- | --- |
| 1 | **未安装 Playback 降级** | `setLoaded(false)` / `setSupported(false)` | 门控返回安全默认值、`resolve()` 返回实时值、`sync()` 返回 `false` |
| 2 | **录制与去重** | `setRecording(true)`、`setLocalPlayer(live, replay)`、`writes()` | 相同值不重复落盘、本地玩家 ID 映射到回放玩家 ID |
| 3 | **子 tick 帧间插值** | `deliverTick()`、`setCurrentTick()`、`setTickAlpha()` | 浮点线性插值、角度最短弧跨越 `±180°`、非有限值保护 |
| 4 | **分块基线快照与任意跳转** | `captureChunkBaseline()`、`seekToChunk(chunkIdx, targetTick)` | 跳转后状态完整重建、基线与追赶期间 `onReplayChange` / `Effect` 保持静默 |
| 5 | **晚加入注册补发** | 先录制并 `seekToChunk` / `deliverTick`，再构造新通道并调用 `playback::sdk::tick()` | 晚注册的通道能立刻补收到当前活跃回放状态 |
| 6 | **旧录像格式版本迁移** | 用 `Writer` 构造旧版字节流，调用 `deliver(name, tick, actor, oldVersion, bytes)` | `Schema<T>` 的 `.since(v, fallback)` 准确填充默认值 |
| 7 | **导出、HUD 与跨线程桥** | `setExporting()`、`setShowModHud()`、`setCameraMode()`、`RenderMirror<T>` | 导出画质回调、HUD 显隐、无锁 `publish()`/`tryLoad()`/`version()` |

下面是一个可直接运行的综合测试示例，演示分块跳转、晚加入补发与跨线程 `RenderMirror<T>` 验证：

```cpp
#include <cassert>
#include <cmath>
#include <thread>
#include <playback/sdk/sdk.hpp>
#include <playback/sdk/testing.hpp>

struct LampState {
    bool on = false;
    float power = 0.0f;
    bool operator==(LampState const&) const = default;
};

template <>
struct playback::sdk::Schema<LampState> {
    static constexpr uint32_t version = 2;
    static constexpr auto fields = std::tuple{
        field(&LampState::on),
        field(&LampState::power).lerp().since(2, 1.0f),
    };
};

void runFullIntegrationUnitTests() {
    namespace pb = playback::sdk;
    pb::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/101, /*replayRuntimeId=*/505);

    int liveEdgeSounds = 0;
    int slashReplays = 0;

    pb::LocalVar<LampState> lamp{
        "demo:lamp",
        pb::VarOptions<LampState>{
            .onReplayChange = [&](int64_t actorId, LampState const& prev, LampState const& curr) {
                assert(actorId == 505);
                if (prev.on != curr.on) {
                    ++liveEdgeSounds;
                }
            },
        }
    };

    pb::Effect<> slash{"demo:slash", [&](int64_t /*actorId*/) { ++slashReplays; }};
    pb::tick(); // 注册全部通道

    // === 阶段 A：录制两段分块（Chunk 0 @ tick 0，Chunk 1 @ tick 20）===
    fake.setRecording(true);

    fake.setCurrentTick(0);
    size_t const chunk0 = fake.captureChunkBaseline();

    fake.setCurrentTick(5);
    assert(lamp.sync(101, LampState{true, 0.5f}));
    assert(!lamp.sync(101, LampState{true, 0.5f})); // 自动去重
    slash.trigger(101);                             // 本地播放 + 录制（slashReplays == 1）

    fake.setCurrentTick(20);
    size_t const chunk1 = fake.captureChunkBaseline(); // 此时基线记录了 LampState{true, 0.5f}

    fake.setCurrentTick(25);
    assert(lamp.sync(101, LampState{true, 1.0f}));
    fake.setRecording(false);

    // === 阶段 B：跳转到 Chunk 1 的 tick 25 ===
    // Chunk 1 基线和中间追赶记录不会触发 onReplayChange 或 Effect 回调
    slashReplays = 0;
    liveEdgeSounds = 0;
    fake.setReplay(true);
    assert(fake.seekToChunk(chunk1, /*targetTick=*/25));
    assert(slashReplays == 0);   // tick 5 的事件不在 Chunk 1
    assert(liveEdgeSounds == 0); // 基线交付不触发边沿音效

    auto at25 = lamp.sampleLocal();
    assert(at25.has_value() && at25->on && std::abs(at25->power - 1.0f) < 1e-5f);

    // === 阶段 C：跳转回 Chunk 0 的 tick 5（恰好命中 tick 5，非追赶）===
    assert(fake.seekToChunk(chunk0, /*targetTick=*/5));
    assert(slashReplays == 1); // tick == targetTick 作为正常帧派发

    // === 阶段 D：验证晚加入注册的通道自动补发当前活跃状态 ===
    lamp.unregister(); // 释放同名通道，模拟回放已开始后才延迟注册的场景
    {
        pb::LocalVar<LampState> lateJoined{"demo:lamp"};
        pb::tick(); // 延迟注册时 FakePlayback 自动补发活跃状态（带 CATCH_UP | BASELINE）
        auto lateVal = lateJoined.sampleLocal();
        assert(lateVal.has_value() && lateVal->on && std::abs(lateVal->power - 0.5f) < 1e-5f);
    }

    // === 阶段 E：验证 RenderMirror<T> 多线程发布与无锁读取 ===
    pb::RenderMirror<LampState> mirror;
    static_assert(decltype(mirror)::kLockFree);

    std::atomic<bool> stop{false};
    std::thread reader([&]() {
        while (!stop.load(std::memory_order_acquire)) {
            if (auto snap = mirror.tryLoad()) {
                // 不应读到撕裂状态：只要 on == true，power 必定在 [0.5, 1.0]
                if (snap->on) {
                    assert(snap->power >= 0.49f && snap->power <= 1.01f);
                }
            }
        }
    });

    for (int i = 0; i < 1000; ++i) {
        mirror.publish(LampState{true, (i % 2 == 0) ? 0.5f : 1.0f});
    }
    stop.store(true, std::memory_order_release);
    reader.join();
    assert(mirror.version() == 1000);
}
```

---

## 常见误区与排坑

> [!WARNING]
> **误区 1：在渲染线程直接调用 `LocalVar::sample()` / `ActorVar::sample()`**
>
> 尽管 `state()` 和门控函数是线程安全的，但通道内部的样本缓存表并非线程安全。正确模式始终是：**客户端线程 `resolve()` 后 `RenderMirror::publish()`，渲染线程只读 `RenderMirror::load()` / `tryLoad()`**。

> [!WARNING]
> **误区 2：往无锁 `RenderMirror<T>` 里塞入 `std::string` 却误以为是无锁的**
>
> 当结构体包含非平凡成员时，`RenderMirror<T>` 仍可正常工作（自动回退为互斥锁），但不再无锁。如果你对渲染线程延迟极其敏感，建议把跨线程快照设计为纯 POD（用定长 `std::array<char, N>` 或句柄 ID 代替 `std::string`），并用 `static_assert(playback::sdk::RenderMirror<MySnap>::kLockFree);` 在编译期锁定无锁契约。

> [!TIP]
> **误区 3：单测之间共用静态通道导致旧状态残留**
>
> 在编写单元测试时，优先把 `LocalVar`/`ActorVar`/`GlobalVar`/`Effect` 定义在测试函数局部作用域内（在 `FakePlayback` 之后声明，确保通道先于 `FakePlayback` 析构并完成反注册），避免测试用例之间互相污染。

---

## 延伸阅读与完整源码

恭喜你完成全部 4 篇 Playback SDK 专题指南！接下来你可以直接参考仓库中的完整可编译示例与测试代码：

- **端到端声明式综合示例**：[examples/high_level/main.cpp](../../examples/high_level/main.cpp) — 展示门控、`TimelineClock`、`observeSession()`、`Schema<T>`、`LocalVar`/`ActorVar`/`GlobalVar`/`Effect` 与 `RenderMirror<T>` 的完整协同。
- **声明式与运行时单元测试套件**：[tests/high_level_tests.cpp](../../tests/high_level_tests.cpp) — 涵盖所有边界条件、并发 seqlock 压测与版本迁移测试。
- **核心通道接口逐步骤实战**：[分步教程](../tutorial.zh-CN.md)
- **完整参考文档**：[集成指南](../integration.zh-CN.md) · [C ABI 参考](../abi.zh-CN.md)

---

## 导航

- 上一篇：[专题 3：声明式状态同步与一次性事件](03-sync-state-and-effects.zh-CN.md)
- 返回目录：[Playback SDK 专题学习中心](README.zh-CN.md)
