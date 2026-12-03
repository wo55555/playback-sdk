[English](02-timeline-and-lifecycle.md) | 简体中文

# 专题 2：统一时间轴时钟与会话生命周期

| 难度 | 预计耗时 | 前置条件 | 你将学到 |
| :---: | :---: | --- | --- |
| **入门–进阶** | **10 分钟** | 已阅读 [专题 1](01-compatibility-and-gating.zh-CN.md) | `TimelineClock` 驱动动画/物理/粒子、`SessionTracker` 与 `observeSession()`、`playback::sdk::tick()` 与导出/跳转实战 |

---

## 适用场景与核心思路

如果你的 mod 包含程序化动画（呼吸光效、武器拖尾）、二级物理（披风、弹簧抖动）、粒子发射器，或者需要在视频导出与时间轴跳转时切换渲染策略、清理缓存，单纯依赖系统墙钟或游戏 tick 会在回放中全面失效：

- **为什么不能用 `std::chrono::steady_clock`**：
  - **暂停时**：墙钟仍在走，回放已经定格，披风和粒子却继续疯狂飘动；
  - **慢放 / 快进时**：0.25x 慢放时，墙钟驱动的动画仍以 1x 速度播放，和世界动作严重脱节；
  - **离线视频导出时**：逐帧渲染一帧可能需要 80ms（真实 FPS 仅 12.5），但导出视频的帧率是恒定 60 FPS（每帧精确 `1/60s`）；用墙钟步进会导致导出的视频动画快 5 倍且忽快忽慢；
  - **时间轴跳转（Seek）时**：动画和弹簧系统需要立刻复位，而不是把 30 秒的跳变当成一次巨大的 `dt` 把物理炸飞。

**核心思路**：
1. 用 **`TimelineClock`** 作为唯一时间源：在普通游玩时自动平滑累计真实帧间隔 `realDtSeconds`；在回放和导出时自动切换到 Playback 连续时间轴（`interpolatedTick(frameAlpha) * 0.05s`），并自动给出精确的 `dtSeconds`、`speed`、`paused` 以及不连续跳转标记 `jumped`。
2. 用 **`observeSession()` + `playback::sdk::tick()`** 监听会话状态迁移（录制启停、进入/退出回放、时间轴跳转、导出启停、相机模式切换、HUD 显隐、运行模式切换），无需自己手写一堆 `wasExporting` / `lastSeekGen` 标志位。

> [!NOTE]
> **线程安全边界**：
> - `TimelineClock` 不含任何共享全局状态，**每个消费者或任意线程（包括渲染线程）都可以独立持有一个实例**；
> - `observeSession()`、`SessionSubscription` 和 `playback::sdk::tick()` **仅限 Minecraft 客户端线程调用**。

---

## 开始之前

确保已引入 `#include <playback/sdk/sdk.hpp>`（或单头文件 `playback_sdk.hpp`），并在客户端每 tick 钩子中预留一个调用点：

```cpp
// 在你的客户端 tick 回调中每 tick 调用一次
void onClientTick() {
    playback::sdk::tick();
}
```

> [!IMPORTANT]
> **`playback::sdk::tick()` 一举两得**：在客户端线程每 tick 调用一次 `playback::sdk::tick()`，不仅会向所有活跃的 `observeSession()` 订阅者派发会话生命周期事件，还会在内部自动调用 `registerPendingChannels()`，确保晚加载的 Playback 也能自动完成 [专题 3](03-sync-state-and-effects.zh-CN.md) 中声明式通道的延迟注册。

---

## 分步实战

### 第 1 步：用 `TimelineClock` 驱动动画、物理与拖尾

每次渲染/更新时调用 `TimelineClock::advance(frameAlpha, realDtSeconds)`，得到一个 `ClockStep`：

| `ClockStep` 字段 | 类型 | 含义 |
| --- | --- | --- |
| `timeSeconds` | `double` | 连续时间（秒）：普通游玩时为累计游玩秒数；回放时为回放时间轴位置（`tick * 0.05`） |
| `tick` | `double` | 连续 0-based 回放时间轴 tick（`currentTick + alpha`）；非回放时为 `0.0` |
| `dtSeconds` | `float` | 本步非负时间增量（秒）；暂停、首次初始化、进入/退出回放、Seek、回退或追赶时保证为 `0.0f` |
| `speed` | `float` | 有效播放倍速；非回放为 `1.0f`，回放暂停为 `0.0f` |
| `inReplay` | `bool` | 本步是否来自活跃的回放时间轴 |
| `paused` | `bool` | 回放是否处于暂停状态 |
| `jumped` | `bool` | 是否发生时间轴跳变（进入/退出回放、Seek、时间倒退、或追赶模式） |

下面的代码展示如何同时驱动**周期动画**、**阻尼弹簧物理**和**刀光/粒子拖尾**：

```cpp
#include <cmath>
#include <deque>
#include <playback/sdk/sdk.hpp>

struct Vec3 { float x, y, z; };

class CapeAndTrailController {
public:
    void update(float frameAlpha, float realDtSeconds, Vec3 const& anchorPos, float targetAngle) {
        auto const step = clock_.advance(frameAlpha, realDtSeconds);

        // 1. 发生时间轴不连续跳变（Seek、切换进出回放、倒退、追赶）：
        //    立刻将弹簧对齐到目标位置，并清空残留拖尾，避免跨越半张地图的拉丝
        if (step.jumped) {
            angle_ = targetAngle;
            angularVel_ = 0.0f;
            trail_.clear();
            trail_.push_back(anchorPos);
            return;
        }

        // 2. 暂停时 step.dtSeconds == 0.0f，物理和拖尾自然冻结，但仍可按 step.timeSeconds 读取确定相位
        if (step.dtSeconds > 0.0f) {
            // 阻尼弹簧积分（自动适配慢放、快进和离线 60 FPS 逐帧导出）
            float const stiffness = 40.0f;
            float const damping = 8.0f;
            float const accel = (targetAngle - angle_) * stiffness - angularVel_ * damping;
            angularVel_ += accel * step.dtSeconds;
            angle_ += angularVel_ * step.dtSeconds;

            // 按时间轴时间累积发射粒子或采样拖尾点
            trailAccum_ += step.dtSeconds;
            if (trailAccum_ >= 0.016f) {
                trailAccum_ = 0.0f;
                trail_.push_back(anchorPos);
                if (trail_.size() > 32) {
                    trail_.pop_front();
                }
            }
        }

        // 3. 周期性呼吸发光直接由 step.timeSeconds 计算，回放任意时间点完全确定
        glowIntensity_ = 0.5f + 0.5f * std::sin(static_cast<float>(step.timeSeconds) * 3.0f);
    }

    float angle() const noexcept { return angle_; }
    float glowIntensity() const noexcept { return glowIntensity_; }

private:
    playback::sdk::TimelineClock clock_{};
    float angle_ = 0.0f;
    float angularVel_ = 0.0f;
    float trailAccum_ = 0.0f;
    float glowIntensity_ = 0.0f;
    std::deque<Vec3> trail_;
};
```

> [!TIP]
> 如果你已经在当前帧外层调用过 `auto const pb = playback::sdk::state();`，请使用重载 `clock_.advance(pb, frameAlpha, realDtSeconds)`，避免重复拉取状态快照。

---

### 第 2 步：用 `observeSession()` 监听会话生命周期

`SessionCallbacks` 提供了 10 个可选回调（留空即忽略），按固定且确定的顺序派发：

1. `onRecordingStart()` / `onRecordingStop()`
2. `onReplayEnter()`
3. `onSeek(int64_t tick, uint64_t generation)`
4. `onExportStart()` / `onExportEnd()`
5. `onReplayExit()`
6. `onCameraModeChange(CameraMode previous, CameraMode current)`
7. `onModHudVisibilityChange(bool visible)`
8. `onRunModeChange(RunMode previous, RunMode current)`

`observeSession()` 返回一个 **move-only 的 RAII 句柄 `SessionSubscription`**。将其保存在 mod 单例或子系统成员中，对象析构时会自动退订；也可以随时调用 `sub.unsubscribe()`（即使在回调内部调用也是安全的）。

---

### 第 3 步：实战范例 — 导出自动切高画质 + 跳转/退出清理特效池

典型需求：
- 开始离线视频导出时，自动关闭动态分辨率/LOD 降质并切到高画质粒子；导出结束后恢复用户原本的画质设置；
- 发生时间轴跳转或退出回放时，立即清空自研粒子/拖尾/屏幕滤镜对象池，防止旧片段的残留特效串场。

```cpp
#include <playback/sdk/sdk.hpp>

class CustomVfxManager {
public:
    void init() {
        namespace pb = playback::sdk;

        pb::SessionCallbacks cb{};

        // 导出期间强制高质量渲染，关闭自适应降质
        cb.onExportStart = [this]() {
            savedQualityLevel_ = currentQualityLevel_;
            savedDynamicLod_ = dynamicLodEnabled_;
            currentQualityLevel_ = 3; // Ultra
            dynamicLodEnabled_ = false;
        };

        cb.onExportEnd = [this]() {
            currentQualityLevel_ = savedQualityLevel_;
            dynamicLodEnabled_ = savedDynamicLod_;
        };

        // 时间轴跳转、进入/退出回放时清空自研特效池与残影缓存
        cb.onReplayEnter = [this]() { clearAllActiveEffects(); };
        cb.onSeek = [this](int64_t /*tick*/, uint64_t /*generation*/) { clearAllActiveEffects(); };
        cb.onReplayExit = [this]() { clearAllActiveEffects(); };

        // 相机模式切换（例如从自由视角切回第一人称）时刷新本地视图缓存
        cb.onCameraModeChange = [this](pb::CameraMode /*prev*/, pb::CameraMode curr) {
            onCameraViewChanged(curr);
        };

        // 必须保存返回的 SessionSubscription！丢弃返回值会立刻析构退订
        sessionSub_ = pb::observeSession(std::move(cb));
    }

    void shutdown() {
        sessionSub_.unsubscribe();
    }

    void onClientTick() {
        // 每 tick 驱动所有 observeSession() 订阅者并自动重试注册待注册通道
        playback::sdk::tick();
    }

private:
    void clearAllActiveEffects();
    void onCameraViewChanged(playback::sdk::CameraMode curr);

    int currentQualityLevel_ = 1;
    int savedQualityLevel_ = 1;
    bool dynamicLodEnabled_ = true;
    bool savedDynamicLod_ = true;

    playback::sdk::SessionSubscription sessionSub_{};
};
```

> [!TIP]
> 如果你不想使用全局 `observeSession()` 链表（例如想把追踪器完全封装在独立组件或离线单测里，按需手动传入 `State`），可以直接实例化 **`SessionTracker`** 并调用 `tracker.update(stateSnapshot, callbacks)`，行为与 `observeSession()` 完全一致，且构造函数同样保证静态初始化安全（不会在静态构造期查询 `state()`）。

---

## 常见误区与排坑

> [!WARNING]
> **误区 1：忘记保存 `observeSession()` 的返回值**
>
> `observeSession()` 标记了 `[[nodiscard]]`。如果你忽略其返回的 `SessionSubscription` 临时对象，该临时对象在语句结束时立即析构并调用 `unsubscribe()`，你的任何回调都不会触发。

> [!WARNING]
> **误区 2：只在渲染线程调用 `playback::sdk::tick()`**
>
> `playback::sdk::tick()` 内部会调用 `registerPendingChannels()` 并操作全局订阅链表，**必须在客户端线程调用**。渲染线程如果要推进动画，只需在渲染线程独立持有一个 `TimelineClock` 实例调用 `clock.advance(...)` 即可。

> [!IMPORTANT]
> **误区 3：忘记处理 `step.jumped == true`**
>
> 当用户把进度条从 `01:30` 拖回 `00:10`，或突然跳到 `05:00` 时，`TimelineClock` 会把 `step.dtSeconds` 置为 `0.0f` 并把 `step.jumped` 置为 `true`。如果你的平滑插值器或粒子池没有在 `step.jumped` 时执行瞬时对齐/清空，就会看到上一时间点的旧粒子或旧状态残留在新画面里。

---

## 使用 `FakePlayback` 验证

下面演示如何用 `FakePlayback` 验证 `TimelineClock` 的慢放/暂停/跳转行为，以及 `observeSession()` 的导出与跳转回调：

```cpp
#include <cassert>
#include <cmath>
#include <playback/sdk/sdk.hpp>
#include <playback/sdk/testing.hpp>

void testTimelineAndLifecycle() {
    namespace pb = playback::sdk;
    pb::testing::FakePlayback fake;

    // --- 1. 验证 TimelineClock ---
    pb::TimelineClock clock;

    // 普通游玩：累计 realDtSeconds
    auto s1 = clock.advance(0.0f, 0.016f);
    assert(!s1.inReplay && !s1.jumped);
    assert(std::abs(s1.dtSeconds - 0.016f) < 1e-5f);

    // 进入回放：首帧 jumped == true，dtSeconds == 0
    fake.setReplay(true);
    fake.setCurrentTick(20); // 1.0s
    fake.setTickAlpha(0.0f);
    fake.setReplaySpeed(0.5f);
    auto s2 = clock.advance(0.0f, 0.016f);
    assert(s2.inReplay && s2.jumped && s2.dtSeconds == 0.0f);
    assert(std::abs(s2.timeSeconds - 1.0) < 1e-5);

    // 正常推进半个 tick（0.025s），即便墙钟经过了 0.1s（如导出慢帧）也严格按时间轴推进
    fake.setTickAlpha(0.5f);
    auto s3 = clock.advance(0.0f, 0.100f);
    assert(!s3.jumped && !s3.paused);
    assert(std::abs(s3.dtSeconds - 0.025f) < 1e-5f);

    // 暂停：dtSeconds == 0，speed == 0
    fake.setReplay(true, /*paused=*/true);
    auto s4 = clock.advance(0.0f, 0.016f);
    assert(s4.paused && s4.dtSeconds == 0.0f && s4.speed == 0.0f);

    // --- 2. 验证 observeSession() + tick() ---
    int exportStarts = 0;
    int exportEnds = 0;
    int seeks = 0;

    pb::SessionCallbacks cb{};
    cb.onExportStart = [&]() { ++exportStarts; };
    cb.onExportEnd = [&]() { ++exportEnds; };
    cb.onSeek = [&](int64_t /*tick*/, uint64_t /*gen*/) { ++seeks; };
    auto sub = pb::observeSession(std::move(cb));

    pb::tick(); // 建立初始回放基线

    fake.bumpSeekGeneration();
    fake.setCurrentTick(100);
    pb::tick();
    assert(seeks == 1);

    fake.setExporting(true);
    pb::tick();
    assert(exportStarts == 1);

    fake.setExporting(false);
    pb::tick();
    assert(exportEnds == 1);
}
```

---

## 下一步

- 上一篇：[专题 1：兼容门控、HUD、输入与相机让权](01-compatibility-and-gating.zh-CN.md)
- 下一篇：[专题 3：声明式状态同步与一次性事件](03-sync-state-and-effects.zh-CN.md) — 当你的 mod 存在纯客户端状态或客户端发起的特效应随录像保存时，用 `Schema<T>` 与 `LocalVar`/`ActorVar`/`GlobalVar`/`Effect` 零样板接入。
