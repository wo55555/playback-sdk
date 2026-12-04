[English](README.md) | 简体中文

# playback-sdk

面向 Playback（Minecraft Bedrock Windows x64 与 Android / Linux 的 LeviLamina 客户端录像 mod）的纯头文件 C++20 SDK 与稳定 V1 C ABI。只需将生成的单个头文件 `dist/playback_sdk.hpp` 复制到你的 mod 源码中，无需链接任何库；玩家也无需额外下载 SDK。

> [!NOTE]
> `v1.0.0-alpha.1` 为 SemVer 预发布版本：V1 C ABI（[`abi.h`](include/playback/sdk/abi.h)）已冻结并与 Playback 保持同步，高层 C++20 辅助接口（`schema.hpp`、`runtime.hpp`、`sync.hpp`）在 `1.0.0` 正式版之前的 alpha/beta 阶段仍可能会继续打磨易用性。详见 [CHANGELOG.md](CHANGELOG.md) 与 [GitHub Releases](https://github.com/wo55555/playback-sdk/releases)。

## 你的 mod 需要接入吗？

在动手写代码之前，先对照以下三种接入程度判断你的功能需要做到哪一步。

### 1. 无需修改

Playback 会自动录制客户端收到的所有网络包（包括 LeviLamina 自定义包），并在回放时原样交给对应 mod 的包处理器；原版同步的实体数据也会一起回放。以下场景不需要写任何 SDK 代码：

- **仅靠自定义包同步并展示的状态**：状态由自定义包下发、客户端只负责渲染，例如 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `TeamColorPacket`。
- **由原版实体数据推导的视觉效果**：根据手持物品、潜行标志、装备等原版同步数据渲染的效果（见 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `renderTorchGlow`）。
- **纯服务端逻辑**：回放不会运行服务端代码，真正被录制下来的是服务端发往客户端的数据包和实体状态（见 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `onServerPlayerJoin`）。

### 2. 只需一行代码

如果自定义包处理器里包含一次性效果（播放音效、生成粒子、打开界面、弹出聊天或提示），用 `shouldPlayEffects()`（或 `!isCatchingUp()`）把一次性效果包起来即可：

```cpp
if (playback::sdk::shouldPlayEffects()) {
    playSound(packet.soundId, packet.actor);
}
```

状态更新本身仍然要无条件执行。如果不加这层判断，回放跳转时会把目标时间之前的自定义包快速重放一遍，导致所有音效或弹窗瞬间堆在一起触发。

对于 HUD、输入、相机和当前观察实体等常见开关，`runtime.hpp` 还提供了一行式无锁策略查询（未安装 Playback 时均安全返回默认值）：

- `shouldPlayEffects()`：控制一次性音效、粒子、弹窗等是否播放（`!isCatchingUp()`）。
- `shouldRenderModHud()`：控制第三方 mod HUD 覆盖层是否渲染（同时尊重相机模式与编辑器“隐藏 HUD”开关）。
- `allowsPlayerInput()`：控制是否允许实时玩家输入（`!isReplaying() && !isExporting()`）。
- `allowsCameraControl()`：控制 mod 是否可直接接管相机（`!isReplaying() && !isExporting() && !isCameraPreviewing()`）。
- `viewActorId(liveLocalActorId)`：返回相机当前正在观察的实体 ID（非回放返回 `liveLocalActorId`，第一/三人称回放返回 `followedActorRuntimeId`，自由相机返回 `0`）。

### 3. 声明式同步与核心通道

对于只存在于本地客户端、从未通过网络同步的数据，可以通过通道接入录制与回放。推荐使用**声明式与运行时接口**减少样板代码，或在需要完全手动控制时直接使用底层的**核心通道接口**：

- **声明式接口（`schema.hpp`、`runtime.hpp`、`sync.hpp`——推荐）**：直接构建在 `StateChannel<T>` 与 `EventChannel<T>` 之上：
  - `Schema<T>` + `field(&T::member)`：自动生成 `Codec<T>`，声明式支持版本演进（`.since(v, fallback)`）、变长整数（`.varint()`）以及逐字段帧间插值 `Lerp<T>` / `blend()`（`.lerp()`、`.lerpAngleDeg()`、`.lerpAngleRad()`）。
  - `LocalVar<T>`、`ActorVar<T>`、`GlobalVar<T>`：高级同步状态变量，提供 `sync()`、`sample()`、`resolve()`、自动子 tick `blend()` 以及 `onReplayChange` 边沿回调。
  - `Effect<T>` / `Effect<void>`：高级一次性效果，提供 `trigger()`、`recordOnly()` 与自动追赶静默。
  - `TimelineClock`、`observeSession()` / `tick()`：统一的实时/回放时间步长与会话生命周期切换回调。
  - `RenderMirror<T>`：从客户端线程向渲染或后台线程发布快照的线程安全桥梁（当 `T` 可平凡复制且可默认构造时使用无锁 seqlock）。
- **核心通道接口（`playback.hpp`——需要完全手动控制时使用）**：
  - **`playback::sdk::StateChannel<T>`**（`PLAYBACK_CHANNEL_STATE`）：持久的实体或全局状态（如手电筒开关与亮度、第一人称动画状态、HUD 模式）。Playback 会在每个回放分块（chunk）边界自动为每个 `(channel, actor)` 拍摄最新负载快照，并在通道晚加入（late-join）时自动补发活跃状态；支持 `writeIfChanged()` 去重、`latest()` / `latestAt()` / `range()` 查询与帧间插值 `sample()`（及对应的 `*Global` 全局接口）。
  - **`playback::sdk::EventChannel<T>`**（`PLAYBACK_CHANNEL_EVENT`）：边沿触发的一次性事件（如音效、粒子、闪光、冲击）。不会在分块边界拍摄快照，默认自动静默丢弃跳转追赶期间的事件（`deliverCatchUp = false`），且默认零历史内存开销（按需开启 `retainHistory = true` 后可通过 `history()` / `globalHistory()` 查询）。

## 快速上手

```cpp
#include "playback_sdk.hpp"

struct Light {
    bool on = false;
    float brightness = 1.0f;
    bool operator==(Light const&) const = default;
};

template <>
struct playback::sdk::Schema<Light> {
    static constexpr auto fields = std::tuple{
        field(&Light::on),
        field(&Light::brightness).lerp(),
    };
};

playback::sdk::LocalVar<Light> gLight{"mymod:light"};

// 请在每个客户端 tick 调用（不要只在录制时调用），以便及时注册通道，
// 并在录制停止时自动清空写入去重缓存。
void onClientTick(int64_t localPlayer, Light const& live) {
    playback::sdk::tick();
    gLight.sync(localPlayer, live);
}

Light renderLight(int64_t actor, Light const& live, float frameAlpha) {
    return gLight.resolve(actor, live, frameAlpha);
}
```

## 安装方式

### 单头文件引入（推荐）

直接从 `https://github.com/wo55555/playback-sdk` 复制 `dist/playback_sdk.hpp` 到你的 mod 源码目录。该文件由 `scripts/generate_single_header.py` 从 `include/playback/sdk/abi.h`、`playback.hpp`、`schema.hpp`、`runtime.hpp`、`sync.hpp` 与 `sdk.hpp` 自动生成，C++ mod 只需这一个文件。

- `dist/playback_sdk.hpp`：生成的自包含单头文件 C++20 SDK（包含完整的 `playback::sdk` 声明式与运行时接口、核心通道接口以及内联 V1 C ABI）。
- `include/playback/sdk/sdk.hpp`：模块化 C++20 聚合头文件（包含 `playback.hpp`、`schema.hpp`、`runtime.hpp` 与 `sync.hpp`）。
- `include/playback/sdk/playback.hpp`：核心通道 C++20 接口（`State`、`Writer`、`Reader`、`Codec`、`StateChannel`、`EventChannel`；内含 `abi.h`）。
- `include/playback/sdk/schema.hpp`：声明式 `Schema<T>`、内置 `Codec<T>` 特化、`Lerp<T>` 与 `blend()`。
- `include/playback/sdk/runtime.hpp`：运行时辅助工具（`RunMode`、策略查询函数、`TimelineClock`、`SessionTracker`、`observeSession()` 与 `tick()`）。
- `include/playback/sdk/sync.hpp`：高层同步原语（`LocalVar<T>`、`ActorVar<T>`、`GlobalVar<T>`、`Effect<T>` 与 `RenderMirror<T>`）。
- `include/playback/sdk/abi.h`：规范的 C99/C++ V1 C ABI 头文件（`PlaybackApiV1`、`playback_acquire_api`），供 C 或 FFI 调用方使用。
- `include/playback/sdk/testing.hpp`：提供 `playback::sdk::testing::FakePlayback`，用于脱离游戏运行单元测试。

### xmake

将本仓库添加为 xmake 包仓库（包配置位于 `packages/p/playback-sdk/xmake.lua`）并声明依赖：

```lua
add_repositories("playback-sdk https://github.com/wo55555/playback-sdk")
add_requires("playback-sdk 1.0.0-alpha.1") -- v1.0.0-alpha.1 预发布版本

target("my-mod")
    set_languages("c++20")
    add_packages("playback-sdk")
```

## 未安装 Playback 时的行为

玩家不需要安装 SDK，它以纯头文件形式直接编译进你的 mod 二进制中。Playback 始终是可选运行时依赖，SDK 通过唯一导出入口 `playback_acquire_api(PLAYBACK_API_VERSION)` 动态获取函数表：

- **Windows**：`GetModuleHandleW(L"playback.dll")` + `GetProcAddress`
- **Android / Linux**：`dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY)` + `dlsym`

不跨越动态库边界传递任何 C++ 类型或异常。

在 mod 的 LeviLamina `manifest.json` 中将 Playback 声明为可选依赖，这样玩家安装了 Playback 时它会先于你的 mod 加载，未安装时你的 mod 也能正常启动：

```json
"optionalDependencies": [{ "name": "playback" }]
```

当 Playback 未加载时，所有 SDK 调用都是安全的空操作：

| 调用 | 未安装 Playback 时的返回值 |
| --- | --- |
| `available()` / `isRecording()` / `isReplaying()` / `isCatchingUp()` | `false` |
| `state()` | `std::nullopt` |
| `runMode()` | `RunMode::Live` |
| `shouldRenderModHud()` / `shouldPlayEffects()` / `allowsPlayerInput()` / `allowsCameraControl()` | `true` |
| `viewActorId(liveLocalActorId)` | `liveLocalActorId` |
| `TimelineClock::advance(alpha, realDt)` | `dtSeconds = realDt`、`speed = 1.0f`、`inReplay = false` |
| `registerPendingChannels()` / `tick()` | 空操作（客户端线程；`tick()` 会在 `RunMode::Live` 下更新 `observeSession()`） |
| `LocalVar::sample()` / `ActorVar::sample()` / `GlobalVar::sample()` | `std::nullopt` |
| `LocalVar::resolve()` / `ActorVar::resolve()` / `GlobalVar::resolve()` | `liveValue` |
| `Effect::trigger()` | 执行本地回调（`shouldPlayEffects()` 为 `true`），`channel().write()` 返回 `false` |
| `StateChannel::write()` / `writeIfChanged()` / `hasAnyRecords()` / `hasRecords(actor)` / `isRegistered()` | `false` |
| `StateChannel::latest(actor)` / `latestGlobal()` / `latestAt(actor, tick)` / `latestGlobalAt(tick)` / `sample(actor, t)` / `sampleGlobal(t)` | `std::nullopt` |
| `StateChannel::range(actor, from, to)` | 空 `std::vector` |
| `StateChannel::clearRecords()` | 清空本地缓存（为空时无操作） |
| `EventChannel::write()` / `hasAnyHistory()` / `hasHistory(actor)` / `isRegistered()` | `false` |
| `EventChannel::history(actor)` / `globalHistory()` | 空 `std::vector` |
| `StateChannel::status()` / `EventChannel::status()` | `ChannelStatus::NotLoaded` |

## 学习路径

按你的学习方式选择最合适的入口：

| 入口文档 | 适合人群 / 场景 | 内容概览 |
| --- | --- | --- |
| [**专题指南**](docs/guides/README.zh-CN.md)（推荐） | 按功能快速接入 | 指南 01–04：运行模式与门控策略、时间轴与会话生命周期、声明式状态同步与一次性效果、渲染线程镜像与单元测试。 |
| [**分步教程**](docs/tutorial.zh-CN.md) | 跟着实例动手学 | 从未接入 Playback 的手电筒 mod 出发，逐步实现追赶静默、录制、回放、插值、v1 到 v2 迁移，并用 `Schema<T>` + `LocalVar<T>` 精简代码。 |
| [**集成指南**](docs/integration.zh-CN.md) | 完整 C++20 参考 | 涵盖声明式与运行时接口及核心通道接口的完整参考：分块基线快照、晚加入补发、SBO `Writer`/`Reader`、实体 ID、版本演进、线程模型、测试与排错。 |
| [**C ABI 参考**](docs/abi.zh-CN.md) | C / Rust / FFI 调用方 | `playback_acquire_api`、`PlaybackApiV1`、`PlaybackState`、`PlaybackRecord`、`PlaybackChannelDesc`、内存生命周期与二进制兼容性规则。 |

- **可运行示例**：[examples/high_level/main.cpp](examples/high_level/main.cpp)（声明式与运行时接口综合示例）、[examples/tutorial/](examples/tutorial/)（Step 0–5 源码）、[examples/flashlight/](examples/flashlight/)（[Flashlight.hpp](examples/flashlight/Flashlight.hpp)、[main.cpp](examples/flashlight/main.cpp)）。
- **项目文档**：[贡献指南](CONTRIBUTING.md)（架构设计、设计不变量、本地 MSVC/`clang-cl` 构建测试以及单头文件重新生成流程）与 [更新日志](CHANGELOG.md)（各版本发布说明与变更记录）。

## 许可证

本 SDK 采用 MIT 许可证，详见 [LICENSE](LICENSE)。Playback 本体采用 AGPL-3.0 许可证；仅使用本 SDK 的 mod 不会链接 Playback。
