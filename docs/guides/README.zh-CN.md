[English](README.md) | 简体中文

# Playback SDK 专题学习中心

欢迎来到 **Playback SDK** 专题文档中心。无论你开发的是 HUD 悬浮窗、相机与快捷键工具、自定义视觉特效，还是带复杂跨线程渲染管线的客户端 mod，本系列指南都将帮助你以**最小接入成本**实现与 Playback 录制、回放、慢放、跳转和离线视频导出的无缝兼容。

> [!TIP]
> **大多数 mod 并不需要注册任何录制通道。** 如果你的 mod 只是绘制 HUD、接管相机/热键，或在收到自定义网络包时播放音效与粒子，直接阅读 [专题 1：兼容门控、HUD、输入与相机让权](01-compatibility-and-gating.zh-CN.md)，通常只需 5 分钟和几行代码即可完成适配。

---

## 按你的 Mod 类型选择接入路径

根据你的 mod 行为，直接定位推荐的接入方式与最低接入成本：

| 你的 Mod 类型 / 典型功能 | 推荐专题 | 核心 API | 接入成本 |
| --- | --- | --- | --- |
| **HUD / ImGui 悬浮窗 / 键鼠显示** | [专题 1](01-compatibility-and-gating.zh-CN.md) | `shouldRenderModHud()`、`viewActorId()` | 零通道，约 3–10 行代码 |
| **Freecam / Zoom / 快捷键 / 输入拦截** | [专题 1](01-compatibility-and-gating.zh-CN.md) | `allowsPlayerInput()`、`allowsCameraControl()`、`runMode()` | 零通道，约 3–10 行代码 |
| **自定义包触发音效、粒子、屏幕闪烁** | [专题 1](01-compatibility-and-gating.zh-CN.md) | `shouldPlayEffects()` | 零通道，1 行守卫 |
| **程序化动画、弹簧/披风物理、粒子拖尾** | [专题 2](02-timeline-and-lifecycle.zh-CN.md) | `TimelineClock`、`ClockStep`、`observeSession()` | 零通道，统一时间轴驱动 |
| **导出画质切换 / 跳转时清理本地状态池** | [专题 2](02-timeline-and-lifecycle.zh-CN.md) | `SessionCallbacks`、`SessionSubscription`、`tick()` | 零通道，事件驱动生命周期 |
| **本地玩家纯客户端状态**（不发包的开关、姿势、蓄力等） | [专题 3](03-sync-state-and-effects.zh-CN.md) | `Schema<T>`、`LocalVar<T>` | 声明式通道，自动插值与迁移 |
| **每实体或世界全局客户端视觉状态**（光环、着色、天气覆写） | [专题 3](03-sync-state-and-effects.zh-CN.md) | `ActorVar<T>`、`GlobalVar<T>` | 声明式通道，自动去重与采样 |
| **客户端主动发起的一次性特效**（不走网络包的粒子/音效） | [专题 3](03-sync-state-and-effects.zh-CN.md) | `Effect<T>` / `Effect<void>` | 声明式事件通道，录制回放合一 |
| **渲染线程 / 后台线程读取同步状态** | [专题 4](04-render-thread-and-testing.zh-CN.md) | `RenderMirror<T>`（POD 无锁 seqlock） | 跨线程快照桥，零数据竞争 |
| **脱离游戏做自动化回归测试** | [专题 4](04-render-thread-and-testing.zh-CN.md) | `testing::FakePlayback` | 纯进程内单测，覆盖全链路 |
| **C 语言 / Rust / 其他 FFI 语言接入** | [C ABI 参考](../abi.zh-CN.md) | `PlaybackApiV1`、`playback_acquire_api` | 直接对接稳定 V1 C ABI |

---

## SDK 组件结构

Playback SDK 按职责划分为清晰的头文件组件，底层依托稳定 V1 C ABI。你可以直接引入单头文件分发包（`dist/playback_sdk.hpp`），或从 `include/playback/sdk/` 按需包含模块化头文件：

```text
+-------------------------------------------------------------------------+
|  单头文件分发包（dist/playback_sdk.hpp）                                 |
|  或模块化总入口（include/playback/sdk/sdk.hpp，C++20）                    |
+-------------------------------------------------------------------------+
                                   │ 包含
+-------------------------------------------------------------------------+
|  声明式同步与运行时工具（C++20，namespace playback::sdk）                 |
|  ├── runtime.hpp : RunMode、兼容门控、TimelineClock、SessionTracker、    |
|  │                 observeSession()、tick()                             |
|  ├── schema.hpp  : Schema<T>、field()、内置 Codec<T>、Lerp<T>、blend()  |
|  └── sync.hpp    : LocalVar<T>、ActorVar<T>、GlobalVar<T>、             |
|                    Effect<T>、RenderMirror<T>                           |
+-------------------------------------------------------------------------+
                                   │ 构建于
+-------------------------------------------------------------------------+
|  核心通道接口（include/playback/sdk/playback.hpp）                        |
|  ├── State、available()、state()、isRecording()、isReplaying()、         |
|  │   isCatchingUp()、registerPendingChannels()                          |
|  └── StateChannel<T>、EventChannel<T>、Codec<T>、Writer、Reader         |
+-------------------------------------------------------------------------+
                                   │ 动态解析 (playback.dll / libplayback.so)
+-------------------------------------------------------------------------+
|  稳定 V1 C ABI（include/playback/sdk/abi.h）                             |
|  ├── PlaybackApiV1、PlaybackState、PlaybackChannelDesc、PlaybackRecord  |
|  └── 跨编译器、跨语言 ABI 边界，支持前向/后向字段扩展                      |
+-------------------------------------------------------------------------+
|  离线测试桩（include/playback/sdk/testing.hpp）                           |
|  └── FakePlayback（纯进程内 RAII 模拟环境，无需启动游戏即可测试）          |
+-------------------------------------------------------------------------+
```

> [!NOTE]
> **零强依赖设计**：所有 SDK 头文件均为 header-only，不会在编译或链接期绑定 `playback.lib`。运行时通过 `GetModuleHandleW(L"playback.dll")`（Windows）或 `dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY)`（Linux/Android）按需发现 Playback；当玩家未安装 Playback 时，所有 API 自动退化为安全默认值且开销接近于零。

---

## 渐进式学习路径

推荐按以下顺序逐步阅读，每篇专题都配有可直接复制的 C++20 实战代码与 `FakePlayback` 离线测试方法：

| 顺序 | 文档 | 难度 | 预计耗时 | 核心主题 |
| :---: | --- | :---: | :---: | --- |
| **01** | [专题 1：兼容门控、HUD、输入与相机让权](01-compatibility-and-gating.zh-CN.md) | 入门 | 5 分钟 | 零通道兼容、`RunMode`、HUD/音效/输入/相机守卫与 `viewActorId()` |
| **02** | [专题 2：统一时间轴时钟与会话生命周期](02-timeline-and-lifecycle.zh-CN.md) | 入门–进阶 | 10 分钟 | `TimelineClock` 抗慢放/暂停/导出、`SessionTracker` 与 `observeSession()` |
| **03** | [专题 3：声明式状态同步与一次性事件](03-sync-state-and-effects.zh-CN.md) | 进阶 | 15 分钟 | `Schema<T>`、零样板版本迁移、子 tick 插值、`LocalVar`/`ActorVar`/`GlobalVar`/`Effect` |
| **04** | [专题 4：跨线程渲染快照桥与离线单元测试](04-render-thread-and-testing.zh-CN.md) | 进阶–高级 | 15 分钟 | 线程边界、`RenderMirror<T>` 无锁快照桥、`FakePlayback` 全场景单测 |

### 配套教程与完整参考

- **从零改造手电筒 Mod（核心通道接口实战）**：[分步教程](../tutorial.zh-CN.md) — 对比 `step0` 到 `step5` 每一步的可运行 diff。
- **端到端声明式综合示例**：[examples/high_level/main.cpp](../../examples/high_level/main.cpp) — 组合兼容门控、`TimelineClock`、`Schema<T>`、`LocalVar<T>`、`Effect<T>` 与 `RenderMirror<T>` 的完整范例。
- **声明式与运行时测试套件**：[tests/high_level_tests.cpp](../../tests/high_level_tests.cpp) — 覆盖全部声明式同步与运行时工具的 `FakePlayback` 单元测试。
- **完整参考文档**：[集成指南](../integration.zh-CN.md) · [C ABI 参考](../abi.zh-CN.md)。

---

## 快速开始

如果你还不确定从哪开始，建议从 [专题 1：兼容门控、HUD、输入与相机让权](01-compatibility-and-gating.zh-CN.md) 出发。
