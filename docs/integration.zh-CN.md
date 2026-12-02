[English](integration.md) | 简体中文

# 集成指南（V1）

本文档是 V1 C++20 SDK（`dist/playback_sdk.hpp` 或 `include/playback/sdk/playback.hpp`）的完整参考，所有 C++ 类型均位于 `namespace playback::sdk`。

如果是首次接入，建议先阅读 [分步教程](tutorial.zh-CN.md)。结合使用 `StateChannel`（`writeIfChanged`）与 `EventChannel` 的完整示例见 [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) 与 [examples/flashlight/main.cpp](../examples/flashlight/main.cpp)。

## 引入方式与加载顺序

直接将 `dist/playback_sdk.hpp` 复制到你的 mod 源码目录（或通过 xmake 包引入）。`dist/playback_sdk.hpp` 由 `include/playback/sdk/abi.h` 与 `include/playback/sdk/playback.hpp` 生成，C++ mod 只需这一个头文件，也无需链接 Playback。

建议在 mod 的 LeviLamina `manifest.json` 中把 Playback 声明为可选依赖，这样玩家安装了 Playback 时它会先于你的 mod 加载，未安装时你的 mod 依然能正常启动：

```json
"optionalDependencies": [{ "name": "playback" }]
```

## 选择 `StateChannel<T>` 还是 `EventChannel<T>`

V1 将“持久状态”与“一次性事件”明确拆分为两种语义通道：

| 特性 | `StateChannel<T>`（`PLAYBACK_CHANNEL_STATE`） | `EventChannel<T>`（`PLAYBACK_CHANNEL_EVENT`） |
| --- | --- | --- |
| 适用场景 | 持续/持久状态（手电筒开关与亮度、动画姿态、武器状态、HUD 模式） | 边沿触发的一次性效果（音效、粒子、闪光、冲击） |
| 分块边界快照 | 是——在每个分块边界自动为 `(channel, actor)` 拍摄最新快照 | 否——事件绝不在分块边界快照 |
| 晚加入补发 | 是——注册时立即以 `baseline = true, catchUp = true` 补发活跃状态 | 否 |
| 跳转追赶行为 | 正常投递以完整重建按实体保存的时间线 | 默认静默丢弃（`deliverCatchUp = false`） |
| 内置存储 | 按实体排序的时间线（`latest()`、`sample()`、`range()`） | 默认关闭（`retainHistory = false`，零内存开销） |
| 去重写入 | `writeIfChanged(actor, value)`（要求 `T` 满足 `std::equality_comparable`） | 无（使用 `write(actor, value)` / `write(value)`） |

## 通道生命周期与自动注册

直接将 `StateChannel<T>` 和 `EventChannel<T>` 定义为静态或全局对象即可。构造函数不访问 Playback；析构函数在调用 `unregisterChannel` 前会检查 `!processShuttingDown() && playbackLoaded()`，因此在启动、进程退出和动态卸载时都安全。

```cpp
playback::sdk::StateChannel<MyState> gState{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) { /* ... */ },
    .onReset = []() { /* ... */ },
}};

playback::sdk::EventChannel<MySound> gSound{"mymod:sound", 1, {
    .onEvent = [](playback::sdk::Record<MySound> const& rec) { /* 仅在非追赶期间触发 */ },
    .onReset = []() { /* ... */ },
}};
```

- **通道命名**：加上你的 mod ID 前缀。名称不能为空，且长度不超过 `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH`（64）字节。
- **在定义处传入回调**：通过构造参数 `StateChannelCallbacks<T>` / `EventChannelCallbacks<T>` 指定回调，避免静态初始化顺序问题；运行时也可通过 `onRecord()` / `onEvent()` / `onReset()` 修改。
- **自动注册**：首次调用 `write()`、`writeIfChanged()`、`latest()`、`sample()`、`hasRecords()`、`range()`、`state()`、`isRecording()`、`isReplaying()` 或 `isCatchingUp()` 时自动注册。
- **重试策略**：`status()` 为 `NotLoaded` 或 `Rejected` 时最多每秒重试一次；为 `Unsupported` 时停止重试，直到调用 `unregister()` 或测试覆盖变更。
- **禁止在回调内销毁或注销**：不要在 `onRecord`、`onEvent` 或 `onReset` 中销毁通道或调用 `unregister()`。

## 序列化（SBO `Writer` 与 `Reader`）

特化 `Codec<T>` 或在构造通道时传入编解码可调用对象：

```cpp
template <>
struct playback::sdk::Codec<MyState> {
    static void write(Writer& w, MyState const& v) {
        w.boolean(v.aiming);
        w.varuint(v.ammo);
        w.f32(v.reloadProgress);
        w.string(v.weaponId);
    }

    static bool read(Reader& r, MyState& out) {
        out.aiming = r.boolean();
        out.ammo = static_cast<uint32_t>(r.varuint());
        out.reloadProgress = r.f32();
        out.weaponId = r.string();
        return r.ok();
    }
};
```

- **`Writer`（SBO）**：内置 256 字节栈上内联缓冲区（`alignas(8)`），仅在负载超过 256 字节时才惰性溢出到堆上 `std::vector<uint8_t>`，常规小记录**零堆分配**。支持 `boolean`、`u8`/`u16`/`u32`/`u64`、`i8`/`i16`/`i32`/`i64`、`f32`、`f64`、`varuint`（LEB128）、`varint`（ZigZag LEB128）、`bytes(span)`、`string(string_view)`、`data()`、`size()`、`view()`、`clear()`、`ok()`、`overflowed()`（超过 `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` = 16384 字节时置位）。
- **`Reader`**：对应读取方法以及 `bytesView()`、`stringView()`、`skip(n)`、`remaining()`、`eof()`、`done()`、`ok()`、`fail()`。`read()` 返回 `true` 后，通道还会检查 `reader.done()`，存在未读尾部字节会拒收并递增 `decodeErrors()`。

## 格式版本迁移

- **两参 `Codec<T>::read(Reader&, T&)`**：仅解码版本号等于当前通道版本的记录，不匹配会递增 `decodeErrors()`。
- **三参 `Codec<T>::read(Reader&, T&, uint32_t recordedVersion)`**：所有版本的记录都会传入，以便新版本 mod 兼容旧录像；遇到不支持的版本返回 `false`。若同时定义两参和三参版本，自动优先选用三参版本。

## 查询状态、相机模式与时间轴插值

```cpp
if (auto const pb = playback::sdk::state(); pb && pb->isReplayActive()) {
    double const t = pb->interpolatedWorldTick(frameAlpha);
    if (auto const s = gState.sample(actorId, t)) {
        float value = s->current.value.progress;
        if (s->previous) {
            value = std::lerp(s->previous->value.progress, value, s->alpha);
        }
    }
}
```

- `State` 提供 `isRecording()`、`isRecordingPaused()`、`isReplayActive()`、`isReplayPaused()`、`isExporting()`、`isPreviewing()`、`shouldShowModHud()`、`isHideHudActive()`、`hasTickAlpha()`、`isCatchingUp()`、`isFreecam()`、`isFirstPerson()`、`isThirdPerson()` 以及 `interpolatedWorldTick(fallbackAlpha = 0.0f)`。
- 顶层快捷函数：`available()`、`state()`、`isRecording()`、`isReplaying()`、`isCatchingUp()`。
- `StateChannel::latest(actor)` 返回该实体最新投递的记录；`latest(actor, tick)` 返回 `r.tick <= tick` 的最新记录。
- `StateChannel::sample(actor, interpolatedTick)` 返回 `Sample<T>{current, previous, alpha}`，仅当 `current.tick == floor(interpolatedTick)` 且 `!current.baseline` 时填充 `previous`，避免跨越状态保持区间或分块基线跳变进行错误插值。

## 实体 ID

调用 `write(actorRuntimeId, value)` 或 `writeIfChanged(actorRuntimeId, value)` 时传入实体的实时运行时 ID（省略参数则默认 `0`，表示全局数据）。本地录制玩家的记录会在回放时映射为 `state()->recordedPlayerRuntimeId`；非玩家实体保持原运行时 ID（除非服务端重新生成）。

## 使用 `FakePlayback` 做单元测试

在测试中包含 `playback/sdk/testing.hpp`。`playback::sdk::testing::FakePlayback` 通过 RAII 在进程内实现 `PlaybackApiV1`：

```cpp
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"
#include <cassert>

void testStateAndChunkSeek() {
    playback::sdk::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/100, /*replayRuntimeId=*/500);
    playback::sdk::StateChannel<MyState> ch{"mymod:state", 1};

    fake.setRecording(true);
    fake.setCurrentTick(40);
    assert(ch.writeIfChanged(100, MyState{true, 30, 0.0f, "rifle"}));
    size_t const chunk = fake.captureChunkBaseline();

    fake.setRecording(false);
    fake.setReplay(true);
    assert(fake.seekToChunk(chunk, 40));

    auto const st = playback::sdk::state();
    assert(st.has_value());
    auto const rec = ch.latest(st->recordedPlayerRuntimeId);
    assert(rec && rec->baseline && rec->value.aiming && rec->value.ammo == 30);
}
```

常用 `FakePlayback` 控制方法：

- `setRecording(active, paused)` / `setReplay(active, paused)` / `setExporting(b)` / `setPreviewing(b)` / `setCatchingUp(b)` / `setCameraMode(mode)`
- `setCurrentTick(tick)` / `setTickAlpha(std::optional<float>)` / `setLocalPlayer(liveId, replayId)`
- `captureChunkBaseline()` / `seekToChunk(chunkIndex, targetTick)`：模拟分块边界基线快照（`PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP`）与分块增量回放
- 晚加入补发：在回放状态已投递后注册 `StateChannel`，会自动以 `BASELINE | CATCH_UP` 立即补发活跃状态
- `deliverTick(tick, catchUp)` / `advanceTick(catchUp)` / `replayAll(catchUp)` / `deliver(...)` / `deliverRaw(...)` / `reset()`
- `setLoaded(false)` / `setSupported(false)` / `setRejectRegistrations(true)` / `setReportedStateSize(size)` / `setShutdownInProgress(true)` / `setPlaybackModuleLoaded(false)`

## 排错清单

- **`status() == ChannelStatus::Unsupported`**：Playback 已加载，但 `playback_acquire_api(PLAYBACK_API_VERSION)` 返回 `NULL` 或不兼容的 `PlaybackApiV1` 表，请升级 Playback。
- **`status() == ChannelStatus::Rejected`**：通道名为空、超过 64 字节或与已有通道重名。
- **`write()` / `writeIfChanged()` 返回 `false`**：确认当前处于未暂停的录制状态、`Writer::ok()` 为 `true` 且 `!Writer::overflowed()`；对于 `writeIfChanged()`，未变化的值会被刻意去重，直到值改变、录制结束或调用 `resetWriteCache()`。
- **`decodeErrors()` 非零**：版本不匹配（两参解码器）、被三参版本解码器拒绝、`Reader` 越界/非法布尔/非法 varuint、存在未读尾部字节（`!reader.done()`），或回调中抛出了异常。
