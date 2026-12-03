[English](README.md) | 简体中文

# playback-sdk

面向 Playback（Minecraft Bedrock Windows x64 与 Android / Linux 的 LeviLamina 客户端录像 mod）的纯头文件 C++20 SDK 与稳定 V1 C ABI。只需将生成的单个头文件 `dist/playback_sdk.hpp` 复制到你的 mod 源码中，无需链接任何库；玩家也无需额外下载 SDK。

## 你的 mod 需要接入吗？

在动手写代码之前，先对照以下三个层级判断你的功能需要做到哪一步。

### 1. 无需修改

Playback 会自动录制客户端收到的所有网络包（包括 LeviLamina 自定义包），并在回放时原样交给对应 mod 的包处理器；原版同步的实体数据也会一起回放。以下场景不需要写任何 SDK 代码：

- **仅靠自定义包同步并展示的状态**：状态由自定义包下发、客户端只负责渲染，例如 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `TeamColorPacket`。
- **由原版实体数据推导的视觉效果**：根据手持物品、潜行标志、装备等原版同步数据渲染的效果（见 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `renderTorchGlow`）。
- **纯服务端逻辑**：回放不会运行服务端代码，真正被录制下来的是服务端发往客户端的数据包和实体状态（见 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `onServerPlayerJoin`）。

### 2. 只需一行代码

如果自定义包处理器里包含一次性效果（播放音效、生成粒子、打开界面、弹出聊天或提示），用 `isCatchingUp()` 把一次性效果包起来即可：

```cpp
if (!playback::sdk::isCatchingUp()) {
    playSound(packet.soundId, packet.actor);
}
```

状态更新本身仍然要无条件执行。如果不加这层判断，回放跳转时会把目标时间之前的自定义包快速重放一遍，导致所有音效或弹窗瞬间堆在一起触发。

### 3. 语义通道（`StateChannel<T>` 与 `EventChannel<T>`）

对于只存在于本地客户端、从未通过网络同步的数据，按语义选择通道类型：

- **`playback::sdk::StateChannel<T>`**（`PLAYBACK_CHANNEL_STATE`）：持久的实体或全局状态（如手电筒开关与亮度、第一人称动画状态、HUD 模式）。Playback 会在每个回放分块（chunk）边界自动为每个 `(channel, actor)` 拍摄最新负载快照，并在通道晚加入（late-join）时自动补发活跃状态；支持 `writeIfChanged()` 去重、`latest()` / `latestAt()` / `range()` 查询与帧间插值 `sample()`（及对应的 `*Global` 全局接口）。
- **`playback::sdk::EventChannel<T>`**（`PLAYBACK_CHANNEL_EVENT`）：边沿触发的一次性事件（如音效、粒子、闪光、冲击）。不会在分块边界拍摄快照，默认自动静默丢弃跳转追赶期间的事件（`deliverCatchUp = false`），且默认零历史内存开销（按需开启 `retainHistory = true` 后可通过 `history()` / `globalHistory()` 查询）。

## 快速上手

```cpp
#include "playback_sdk.hpp"

struct Light {
    bool on = false;
    bool operator==(Light const&) const = default;
};

template <>
struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.boolean(v.on); }
    static bool read(Reader& r, Light& v) { v.on = r.boolean(); return r.ok(); }
};

playback::sdk::StateChannel<Light> gLight{"mymod:light", 1};

// 请在每个客户端 tick 调用（不要只在录制时调用），以便录制停止时
// writeIfChanged() 能自动清空去重缓存。
// 请传入实时本地玩家的实体运行时 ID；回放时 Playback 会将其重映射为
// State::recordedPlayerRuntimeId。
void onClientTick(int64_t localPlayer, bool liveOn) {
    gLight.writeIfChanged(localPlayer, {liveOn});
}

bool renderOn(int64_t actor, bool liveOn, float frameAlpha) {
    if (auto const pb = playback::sdk::state(); pb && pb->isReplaying()) {
        if (auto const s = gLight.sample(actor, pb->interpolatedTick(frameAlpha))) {
            return s->current.value.on;
        }
    }
    return liveOn;
}
```

## 安装方式

### 单头文件引入（推荐）

直接从 `https://github.com/wo55555/playback-sdk` 复制 `dist/playback_sdk.hpp` 到你的 mod 源码目录。该文件由 `scripts/generate_single_header.py` 从 `include/playback/sdk/abi.h` 与 `include/playback/sdk/playback.hpp` 自动生成，C++ mod 只需这一个文件。

- `dist/playback_sdk.hpp`：生成的自包含单头文件 C++20 SDK（`playback::sdk` + 内联 V1 C ABI）。
- `include/playback/sdk/abi.h`：规范的 C99/C++ V1 C ABI 头文件（`PlaybackApiV1`、`playback_acquire_api`），供 C 或 FFI 调用方使用。
- `include/playback/sdk/playback.hpp`：模块化 C++20 SDK 头文件（直接 `#include "abi.h"`）。
- `include/playback/sdk/testing.hpp`：提供 `playback::sdk::testing::FakePlayback`，用于脱离游戏运行单元测试。

### xmake

将本仓库添加为 xmake 包仓库（包配置位于 `packages/p/playback-sdk/xmake.lua`）并声明依赖：

```lua
add_repositories("playback-sdk https://github.com/wo55555/playback-sdk")
add_requires("playback-sdk")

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
| `registerPendingChannels()` | 空操作（客户端线程） |
| `StateChannel::write()` / `writeIfChanged()` / `hasAnyRecords()` / `hasRecords(actor)` / `isRegistered()` | `false` |
| `StateChannel::latest(actor)` / `latestGlobal()` / `latestAt(actor, tick)` / `latestGlobalAt(tick)` / `sample(actor, t)` / `sampleGlobal(t)` | `std::nullopt` |
| `StateChannel::range(actor, from, to)` | 空 `std::vector` |
| `StateChannel::clearRecords()` | 清空本地缓存（为空时无操作） |
| `EventChannel::write()` / `hasAnyHistory()` / `hasHistory(actor)` / `isRegistered()` | `false` |
| `EventChannel::history(actor)` / `globalHistory()` | 空 `std::vector` |
| `StateChannel::status()` / `EventChannel::status()` | `ChannelStatus::NotLoaded` |

## 文档与示例

- [分步教程](docs/tutorial.zh-CN.md)：从一个未接入 Playback 的手电筒 mod 出发，逐步完成追赶静默、录制、回放、插值与 v1 到 v2 格式迁移。
- [集成指南](docs/integration.zh-CN.md)：`StateChannel` 与 `EventChannel`、分块基线快照、晚加入补发、SBO `Writer`/`Reader`、实体 ID、版本管理、时间轴与插值、单元测试与排错。
- [C ABI 参考](docs/abi.zh-CN.md)：`playback_acquire_api`、`PlaybackApiV1`、`PlaybackState`、`PlaybackRecord`、`PlaybackChannelDesc`、内存生命周期与兼容性规则。
- 示例代码：[examples/tutorial/](examples/tutorial/)、[examples/flashlight/Flashlight.hpp](examples/flashlight/Flashlight.hpp)、[examples/flashlight/main.cpp](examples/flashlight/main.cpp)。

## 许可证

本 SDK 采用 MIT 许可证，详见 [LICENSE](LICENSE)。Playback 本体采用 AGPL-3.0 许可证；仅使用本 SDK 的 mod 不会链接 Playback。
