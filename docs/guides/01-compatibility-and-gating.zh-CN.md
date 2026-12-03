[English](01-compatibility-and-gating.md) | 简体中文

# 专题 1：兼容门控、HUD、输入与相机让权

| 难度 | 预计耗时 | 前置条件 | 你将学到 |
| :---: | :---: | --- | --- |
| **入门** | **5 分钟** | C++20 客户端 mod 工程（如 LeviLamina 插件） | 零通道接入、可选依赖配置、6 个线程安全门控函数、HUD/相机/自定义包实战模板 |

---

## 适用场景与核心思路

很多客户端 mod 在回放期间出现异常，并不是因为缺少自定义录制数据，而是**在错误的时间做了正确的事**：

- 在自由视角（Freecam）或视频导出时，仍然把 ImGui 悬浮窗或状态条画在了画面上；
- 在回放编辑器里，mod 自己的快捷键、Zoom 缩放或 Freecam 逻辑与 Playback 抢夺键盘鼠标和相机控制权；
- 在回放时间轴拖动跳转（Seek）时，Playback 会快速重放中间的网络包以重建世界状态，mod 的自定义包回调把一路上的音效和粒子瞬间炸满屏幕；
- 在第一人称回放视角下，HUD 依然去读取本地玩家（实际已被替换为幽灵相机实体）的血量/装备，而不是当前相机附身的角色。

**核心思路**：以上问题全部属于**兼容门控（Compatibility Gating）**，无需注册任何通道、无需改动录像文件格式，只需调用 `playback::sdk` 提供的 6 个纯只读策略函数即可完整解决。

> [!NOTE]
> **线程安全**：本专题介绍的全部 6 个门控查询函数（`runMode()`、`shouldRenderModHud()`、`shouldPlayEffects()`、`allowsPlayerInput()`、`allowsCameraControl()`、`viewActorId()`）以及 `state()`、`available()` 均为**纯只读、无锁、任意线程安全**，可在客户端线程、渲染线程或输入钩子中直接调用。

---

## 开始之前

### 1. 在 `manifest.json` 中声明可选依赖

将 `playback` 声明为 `optionalDependencies`，确保 Playback 先于你的 mod 加载，同时在未安装 Playback 的环境中也能正常启动：

```json
{
  "name": "my-client-mod",
  "entry": "my-client-mod.dll",
  "type": "native",
  "optionalDependencies": [
    { "name": "playback" }
  ]
}
```

### 2. 引入 SDK 头文件

使用整合头文件或单头文件分发包（[dist/playback_sdk.hpp](../../dist/playback_sdk.hpp)）：

```cpp
#include <playback/sdk/sdk.hpp> // 或直接 #include "playback_sdk.hpp"
```

### 3. 了解未安装 Playback 时的安全默认值

当玩家未安装 Playback、或 Playback 版本不兼容时，所有门控函数都会自动退化为普通游玩的安全默认值，你**不需要**手动写 `if (playback::sdk::available())` 分支：

| 函数 | 未安装 Playback 时返回值 | 回放/导出期间的语义 |
| --- | :---: | --- |
| `runMode()` | `RunMode::Live` | 返回 `Live` / `Recording` / `RecordingPaused` / `Replay` / `ReplayPaused` / `Preview` / `Exporting` |
| `shouldRenderModHud()` | `true` | 仅当允许显示第三方 mod HUD 时返回 `true`（已综合相机视角、隐藏 HUD 开关与导出策略） |
| `shouldPlayEffects()` | `true` | 等价于 `!s.isCatchingUp()`；跳转追赶/晚加入补发期间返回 `false` |
| `allowsPlayerInput()` | `true` | 回放或导出期间返回 `false`（`!isReplaying() && !isExporting()`） |
| `allowsCameraControl()` | `true` | 回放、导出或相机预览期间返回 `false`（`!isReplaying() && !isExporting() && !isCameraPreviewing()`） |
| `viewActorId(liveLocalActorId)` | `liveLocalActorId` | 非回放返回 `liveLocalActorId`；第一/第三人称回放返回 `followedActorRuntimeId`；自由视角或未跟随任何实体返回 `0` |

> [!TIP]
> **高频路径复用单次快照**：如果你在同一个渲染帧里需要同时判断多个策略，可以先调用一次 `auto const pb = playback::sdk::state();`，再把 `*pb` 传给接受 `State const&` 的重载（如 `shouldRenderModHud(*pb)`、`viewActorId(*pb, localId)`），只触发一次底层快照读取并保证同一帧内的状态一致。

---

## 分步实战

### 场景 A：ImGui / HUD 悬浮窗 Mod

典型需求：在自由视角和隐藏 HUD 时自动隐藏悬浮窗；在第一人称/第三人称回放附身某位玩家时，显示**被跟随角色**的数据而不是本地空壳玩家的数据。

```cpp
#include <playback/sdk/sdk.hpp>

void renderArmorAndStatusHud(int64_t liveLocalActorId) {
    namespace pb = playback::sdk;

    // 读取一次状态快照，供本帧内所有门控共享
    auto const st = pb::state();

    // 1. 统一 HUD 可见性门控（Playback 未安装时默认为 true）
    if (st && !pb::shouldRenderModHud(*st)) {
        return;
    }

    // 2. 解析当前相机正在观察的角色 ID
    //    - 普通游玩 / 录制中：返回 liveLocalActorId
    //    - 第一人称 / 第三人称回放：返回正在跟随的角色 ID
    //    - 自由视角（Freecam）：返回 0
    int64_t const targetActorId = st
        ? pb::viewActorId(*st, liveLocalActorId)
        : liveLocalActorId;

    if (targetActorId == 0) {
        // 自由视角下没有附身角色，跳过角色专属面板
        return;
    }

    drawActorStatusPanel(targetActorId);
}
```

### 场景 B：Freecam / Zoom / 快捷键 Mod

典型需求：在回放编辑器与视频导出期间，把输入与相机控制权完全让给 Playback；如果需要在 UI 中显示当前运行阶段，可以使用 `runMode()`。

```cpp
#include <playback/sdk/sdk.hpp>

bool onModHotkeyPressed(int keyCode) {
    namespace pb = playback::sdk;

    // 回放或导出期间不拦截按键，将快捷键交还给 Playback 编辑器
    if (!pb::allowsPlayerInput()) {
        return false;
    }

    handleCustomHotkey(keyCode);
    return true;
}

void applyZoomCameraOverride(float& fovDegrees) {
    namespace pb = playback::sdk;

    // 回放、导出或相机预览期间，不要覆写 FOV / 相机位姿
    if (!pb::allowsCameraControl()) {
        return;
    }

    if (gZoomKeyHeld) {
        fovDegrees *= 0.35f;
    }
}

char const* currentModeLabel() {
    using playback::sdk::RunMode;
    switch (playback::sdk::runMode()) {
    case RunMode::Live:            return "Live";
    case RunMode::Recording:       return "Recording";
    case RunMode::RecordingPaused: return "Recording (Paused)";
    case RunMode::Replay:          return "Replay";
    case RunMode::ReplayPaused:    return "Replay (Paused)";
    case RunMode::Preview:         return "Camera Preview";
    case RunMode::Exporting:       return "Exporting";
    }
    return "Unknown";
}
```

### 场景 C：含音效、粒子或屏幕闪烁的自定义包处理器

Playback 会自动录制并重放服务端下发的自定义网络包。但在用户拖动时间轴跳转（Seek）时，Playback 会开启追赶模式（`isCatchingUp() == true`）一口气重放中间的包来还原状态。

正确的做法是：**始终更新逻辑状态，但仅在 `shouldPlayEffects()` 为 `true` 时触发一次性视听表现**。

```cpp
#include <playback/sdk/sdk.hpp>

void onCustomSpellPacket(int64_t actorId, uint8_t spellType, bool active) {
    // 1. 持续状态必须无条件更新（即使在跳转追赶期间）
    gActorSpellState[actorId] = active ? spellType : 0;

    // 2. 一次性音效、粒子爆发、屏幕震动仅在非追赶模式下播放
    if (playback::sdk::shouldPlayEffects()) {
        if (active) {
            playSpellCastSound(actorId, spellType);
            spawnSpellBurstParticles(actorId, spellType);
        }
    }
}
```

---

## 常见误区与排坑

> [!WARNING]
> **误区 1：用原始 `isHudHidden()` 代替 `shouldRenderModHud()`**
>
> `State::isHudHidden()` 只反映回放编辑器里的“隐藏 HUD”开关，**不包含**相机模式（例如自由视角下应隐藏第一人称 HUD）和导出配置规则。请始终优先使用 `shouldRenderModHud()` 控制第三方 mod HUD 的显隐。

> [!WARNING]
> **误区 2：第一人称回放时遗漏 `viewActorId()`**
>
> 在回放世界中，本地客户端玩家并不是被录制下来的角色本体；如果你直接从 `LocalPlayer` 读数据画准星、装备栏或蓄力条，在第一人称附身观战时会显示空值或错误数据。把读取入口统一改为 `viewActorId(liveLocalActorId)`，即可同时兼容普通游玩、第一/第三人称附身和自由视角。

> [!IMPORTANT]
> **误区 3：在 `shouldPlayEffects() == false` 时跳过状态更新**
>
> 追赶（Catch-up）的本质就是“快进重建状态，但不播放沿途的瞬时特效”。如果你在自定义包回调开头就写 `if (!shouldPlayEffects()) return;`，跳转时间轴后你的 mod 状态会永久错乱。务必只门控音效、粒子、动画触发等一次性表现。

---

## 使用 `FakePlayback` 验证

你可以在不启动游戏的情况下，用 [include/playback/sdk/testing.hpp](../../include/playback/sdk/testing.hpp) 里的 `FakePlayback` 完整验证门控逻辑：

```cpp
#include <cassert>
#include <playback/sdk/sdk.hpp>
#include <playback/sdk/testing.hpp>

void testCompatibilityGating() {
    namespace pb = playback::sdk;

    // 1. 未加载 Playback 时的默认行为
    {
        pb::testing::FakePlayback fake;
        fake.setLoaded(false);

        assert(pb::runMode() == pb::RunMode::Live);
        assert(pb::shouldRenderModHud());
        assert(pb::shouldPlayEffects());
        assert(pb::allowsPlayerInput());
        assert(pb::allowsCameraControl());
        assert(pb::viewActorId(1001) == 1001);
    }

    // 2. 回放 + 第一人称附身 + 追赶 + 隐藏 Mod HUD
    {
        pb::testing::FakePlayback fake;
        fake.setReplay(true);
        fake.setCameraMode(pb::CameraMode::FirstPerson);
        fake.setFollowedActor(2002);
        fake.setShowModHud(false);
        fake.setCatchingUp(true);

        assert(pb::runMode() == pb::RunMode::Replay);
        assert(!pb::shouldRenderModHud());
        assert(!pb::shouldPlayEffects());
        assert(!pb::allowsPlayerInput());
        assert(!pb::allowsCameraControl());
        assert(pb::viewActorId(1001) == 2002);

        // 切换到自由视角时，viewActorId 返回 0
        fake.setCameraMode(pb::CameraMode::Freecam);
        assert(pb::viewActorId(1001) == 0);

        // 进入导出模式
        fake.setExporting(true);
        assert(pb::runMode() == pb::RunMode::Exporting);
    }
}
```

---

## 下一步

- 上一篇：[Playback SDK 专题学习中心](README.zh-CN.md)
- 下一篇：[专题 2：统一时间轴时钟与会话生命周期](02-timeline-and-lifecycle.zh-CN.md) — 用 `TimelineClock` 解决慢放/暂停/导出动画失真，用 `observeSession()` 响应录制、跳转与导出生命周期事件。
