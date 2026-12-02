[English](README.md) | 简体中文

# playback-sdk

面向 Playback（Minecraft Bedrock Windows x64 的 LeviLamina 客户端录像 mod）的纯头文件 C++20 SDK 与稳定 C ABI。只需将单个头文件 `playback.hpp` 复制到你的 mod 源码中，无需链接任何库；玩家也无需额外下载 SDK。

## 你的 mod 需要接入吗？

在动手写代码之前，先对照以下三个层级判断你的功能需要做到哪一步。

### 1. 无需修改

Playback 会自动录制客户端收到的所有网络包（包括 LeviLamina 自定义包），并在回放时原样交给对应 mod 的包处理器；原版同步的实体数据也会一起回放。以下场景不需要写任何 SDK 代码：

- **仅靠自定义包同步并展示的状态**：状态由自定义包下发、客户端只负责渲染，例如 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `TeamColorPacket`；又如 TACZ 中其他玩家的第三人称瞄准动作，因为同步包已被录制，零改动即可正常回放。
- **由原版实体数据推导的视觉效果**：根据手持物品、潜行标志、装备等原版同步数据渲染的效果（见 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `renderTorchGlow`）。
- **纯服务端逻辑**：回放不会运行服务端代码，真正被录制下来的是服务端发往客户端的数据包和实体状态（见 [no_change_cases.cpp](examples/tutorial/no_change_cases.cpp) 中的 `onServerPlayerJoin`）。

### 2. 只需一行代码

如果自定义包处理器里包含一次性效果（播放音效、生成粒子、打开界面、弹出聊天或提示），用 `isCatchingUp()` 把一次性效果包起来即可：

```cpp
if (!playback::sdk::isCatchingUp()) {
    playSound(packet.soundId, packet.actor);
}
```

状态更新本身仍然要无条件执行。如果不加这层判断，回放跳转时会把目标时间之前的所有自定义包快速重放一遍，导致所有音效或弹窗瞬间堆在一起触发。

### 3. 使用通道

如果某项状态只存在于本地客户端、从未通过网络同步（例如本地玩家由按键驱动的第一人称动画，或仅本地生效的手电筒开关），就需要用 `playback::sdk::Channel<T>` 显式录制并在回放时读取。

## 快速上手

```cpp
#include "playback.hpp"
struct Light { bool on = false; };
template <> struct playback::sdk::Codec<Light> {
    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
    static bool read(Reader& r, Light& v) { v.on = r.getBool(); return r.ok(); }
};
playback::sdk::Channel<Light> gLight{"mymod:light", 1};
void onClientTick(int64_t localPlayer, bool liveOn) {
    if (auto const pb = playback::sdk::state(); pb && pb->isRecording) gLight.write(localPlayer, {liveOn});
}
bool renderOn(int64_t actor, bool liveOn, float frameAlpha) {
    if (auto const pb = playback::sdk::state(); pb && pb->isReplayActive)
        if (auto const s = gLight.sample(actor, playback::sdk::replayTick(*pb, frameAlpha))) return s->current.value.on;
    return liveOn;
}
```

## 安装方式

### 单头文件引入（推荐）

直接从 `https://github.com/wo55555/playback-sdk` 复制 `include/playback/sdk/playback.hpp` 到你的 mod 源码目录。该文件已完整内嵌 C ABI，C++ mod 只需这一个文件。

- `include/playback/sdk/playback.hpp`：自包含的 C++20 SDK（`playback::sdk`）。
- `include/playback/sdk/abi.h`：独立的 C99/C++ C ABI 头文件，供 C 或其他语言 FFI 直接调用。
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

玩家不需要安装 SDK，它以纯头文件形式直接编译进你的 mod DLL。Playback 始终是可选运行时依赖，SDK 通过 `GetModuleHandleW` 和 `GetProcAddress` 动态查找导出函数，不跨越 DLL 边界传递 C++ 类型或异常。

在 mod 的 LeviLamina `manifest.json` 中将 Playback 声明为可选依赖，这样玩家安装了 Playback 时它会先于你的 mod 加载，未安装时你的 mod 也能正常启动：

```json
"optionalDependencies": [{ "name": "playback" }]
```

当 `playback.dll` 未加载时，所有 SDK 调用都是安全的空操作：

| 调用 | 未安装 Playback 时的返回值 |
| --- | --- |
| `available()` / `isCatchingUp()` | `false` |
| `state()` | `std::nullopt` |
| `Channel::write()` / `Channel::hasRecords()` / `Channel::isRegistered()` | `false` |
| `Channel::latest()` / `Channel::sample()` | `std::nullopt` |
| `Channel::range()` | 空 `std::vector` |
| `Channel::status()` | `ChannelStatus::NotLoaded` |

## 文档与示例

- [分步教程](docs/tutorial.zh-CN.md)：从一个未接入 Playback 的手电筒 mod 出发，逐步完成追赶静默、录制、回放、插值与 v1 到 v2 格式迁移。
- [集成指南](docs/integration.zh-CN.md)：通道生命周期、自动注册、回调、实体 ID、版本管理、时间轴与插值、单元测试、已知限制与排错。
- [C ABI 参考](docs/abi.zh-CN.md)：导出函数、结构体布局、内存生命周期以及仅追加的二进制兼容承诺，供 C 或 FFI 调用方使用。
- 示例代码：[examples/tutorial/](examples/tutorial/)、[examples/flashlight/Flashlight.hpp](examples/flashlight/Flashlight.hpp)、[examples/flashlight/main.cpp](examples/flashlight/main.cpp)。

## 许可证

本 SDK 采用 MIT 许可证，详见 [LICENSE](LICENSE)。Playback 本体采用 AGPL-3.0 许可证；仅使用本 SDK 的 mod 不会链接 Playback。
