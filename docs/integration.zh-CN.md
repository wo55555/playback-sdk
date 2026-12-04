[English](integration.md) | 简体中文

# 集成指南

本文档是 V1 C++20 SDK 的完整参考（包含完整 SDK 的 `dist/playback_sdk.hpp` / `include/playback/sdk/sdk.hpp`，以及核心通道接口 `include/playback/sdk/playback.hpp`），所有 C++ 类型均位于 `namespace playback::sdk`。

如果是首次接入，推荐先浏览 [学习中心与专题指南](guides/README.zh-CN.md)（指南 01–04）和 [examples/high_level/main.cpp](../examples/high_level/main.cpp) 了解声明式与运行时工作流，或阅读 [分步教程](tutorial.zh-CN.md) 掌握底层核心通道原语。结合使用 `StateChannel`（`writeIfChanged`）与 `EventChannel` 的完整示例见 [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) 与 [examples/flashlight/main.cpp](../examples/flashlight/main.cpp)。

## 引入方式与加载顺序

直接将 `dist/playback_sdk.hpp` 复制到你的 mod 源码目录（或通过 xmake 包引入）。`dist/playback_sdk.hpp` 由 `include/playback/sdk/abi.h`、`playback.hpp`、`schema.hpp`、`runtime.hpp`、`sync.hpp` 与 `sdk.hpp` 生成（完整包含 V1 C ABI、核心通道接口与声明式和运行时接口），C++ mod 只需这一个头文件，也无需链接 Playback。

建议在 mod 的 LeviLamina `manifest.json` 中把 Playback 声明为可选依赖，这样玩家安装了 Playback 时它会先于你的 mod 加载，未安装时你的 mod 依然能正常启动：

```json
"optionalDependencies": [{ "name": "playback" }]
```

## 线程安全与客户端线程约定

| API 类别 | 线程安全性 | 是否触发注册？ | 说明 |
| --- | --- | --- | --- |
| `available()`、`state()`、`isRecording()`、`isReplaying()`、`isCatchingUp()` | **无锁且线程安全**（任意线程） | **否**（纯只读） | 可安全在渲染线程、后台线程或客户端 tick 中调用 |
| 运行时策略查询（`runMode()`、`shouldRenderModHud()`、`shouldPlayEffects()`、`allowsPlayerInput()`、`allowsCameraControl()`、`viewActorId()`） | **无锁且线程安全**（任意线程） | **否**（纯只读） | 基于 `state()` 构建；未安装 Playback 时返回安全的实时默认值 |
| `RenderMirror<T>::load()`、`tryLoad()`、`hasValue()`、`version()` | **线程安全**（`kLockFree` 为真时使用无锁 seqlock，否则互斥锁） | **否** | 可安全在渲染线程或后台线程读取 |
| `TimelineClock::advance()`、`TimelineClock::reset()` | **单消费者 / 任意线程** | **否** | 不持有任何共享全局状态；每个消费者或线程可独立拥有实例 |
| `tick()`、`observeSession()` | **仅限客户端线程** | `tick()` 会调用 `registerPendingChannels()` | `observeSession()` 仅注册节点；由 `tick()` 驱动通道注册与生命周期回调 |
| `registerPendingChannels()`、`channel.ensureRegistered()`、`channel.unregister()` | **仅限客户端线程** | 是（`unregister()` 为注销） | 禁止在后台线程或渲染线程调用 |
| `write()`、`writeIfChanged()`、`resetWriteCache()` 及 `LocalVar`/`ActorVar`/`GlobalVar`/`Effect`（`sync()`、`sample()`、`resolve()`、`trigger()`、`recordOnly()`） | **仅限客户端线程** | 是（`sync`/`sample`/`resolve`/`trigger`/`write*`） | 底层依赖非线程同步的客户端线程通道存储 |
| `RenderMirror<T>::publish()`、`clear()` | **仅限客户端线程**（写入端） | **否** | 在客户端线程解析后发布快照，供渲染或后台线程读取 |
| 通道查询（`latest()`、`latestAt()`、`sample()`、`range()`、`hasRecords()`、`history()`、`hasHistory()` 等） | **仅限客户端线程** | 是 | 通道内部存储无锁，由客户端线程更新 |
| 通道与生命周期回调（`onRecord`、`onEvent`、`onReset`、`onReplayChange`、`Effect` 处理器、`SessionCallbacks`） | **在客户端线程触发** | — | 通道回调内抛出的异常会被 SDK 捕获并计入 `callbackErrors()` |

> **重要提示**：由于 `state()`、`available()`、`isRecording()`、`isReplaying()` 和 `isCatchingUp()` 是纯只读查询，调用它们**不会**触发任何通道注册。

## 选择 `StateChannel<T>` 还是 `EventChannel<T>`

V1 将“持久状态”与“一次性事件”明确拆分为两种语义通道：

| 特性 | `StateChannel<T>`（`PLAYBACK_CHANNEL_STATE`） | `EventChannel<T>`（`PLAYBACK_CHANNEL_EVENT`） |
| --- | --- | --- |
| 适用场景 | 持续/持久状态（手电筒开关与亮度、动画姿态、武器状态、HUD 模式） | 边沿触发的一次性效果（音效、粒子、闪光、冲击） |
| 分块边界快照 | 是——在每个分块边界自动为 `(channel, actor)` 拍摄最新快照 | 否——事件绝不在分块边界快照 |
| 晚加入补发 | 是——注册时立即以 `isBaseline = true, isCatchUp = true` 补发活跃状态 | 否 |
| 跳转追赶行为 | 正常投递以完整重建按实体保存的时间线 | 默认静默丢弃（`deliverCatchUp = false`） |
| 内置存储 | 按实体排序的时间线（`latest()`、`latestAt()`、`sample()`、`range()`） | 默认关闭（`retainHistory = false`，零内存开销；开启后可用 `history()`） |
| 去重写入 | `writeIfChanged(actor, value)` / `writeIfChanged(value)`（要求 `T` 满足 `std::equality_comparable`） | 无（使用 `write(actor, value)` / `write(value)`） |

## 通道生命周期、注册与纯回调通道

直接将 `StateChannel<T>` 和 `EventChannel<T>` 定义为静态或全局对象即可。构造函数不访问 Playback（仅链入模块本地侵入式链表）；析构函数在调用 `unregisterChannel` 前会检查 `!processShuttingDown() && playbackLoaded()`，因此在启动、进程退出和动态卸载时都安全。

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

- **通道命名**：加上你的 mod ID 前缀。名称必须为非空合法 UTF-8，长度不超过 `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH`（64）字节，且在活跃通道间唯一。
- **在定义处传入选项**：通过构造参数 `StateChannelOptions<T>`（`StateChannel<T>::Options`）或 `EventChannelOptions<T>`（`EventChannel<T>::Options`）指定回调与开关，避免静态初始化顺序问题；运行时也可通过 `setOnRecord()`、`setOnEvent()`、`setOnReset()`、`setDeliverCatchUp()`、`setRetainHistory()` 修改。
- **客户端线程惰性自动注册**：首次在客户端线程调用 `ensureRegistered()`、`registerPendingChannels()`、`write()`、`writeIfChanged()`、`hasAnyRecords()`、`hasRecords()`、`latest()`、`latestGlobal()`、`latestAt()`、`latestGlobalAt()`、`sample()`、`sampleGlobal()`、`range()`、`hasAnyHistory()`、`hasHistory()`、`history()` 或 `globalHistory()` 时自动注册。
- **纯回调通道**：由于 `state()` 不再自动注册通道，仅依赖回调接收数据的通道（例如在回放前从未调用 `write()` 或 `history()` 的 `EventChannel`，或仅使用 `onRecord` 的 `StateChannel`）必须在客户端线程主动触发注册。请在客户端初始化或客户端 tick 中调用 `playback::sdk::registerPendingChannels()`（注册当前模块内所有待注册通道）或 `channel.ensureRegistered()`。
- **晚加入补发**：如果在回放已经进行期间通过 `ensureRegistered()` 或 `registerPendingChannels()` 注册 `StateChannel`，Playback 会在返回前同步把当前活跃状态以 `isBaseline = true, isCatchUp = true` 投递给 `onRecord` 并写入通道本地存储。
- **重试策略**：`status()` 为 `ChannelStatus::NotLoaded` 或 `ChannelStatus::Rejected` 时最多每秒重试一次；为 `ChannelStatus::Unsupported` 时停止重试，直到调用 `unregister()` 或测试 API 覆盖变更。
- **`unregister()` 与清空缓冲**：调用 `unregister()` 会向 Playback 注销通道（在进程退出或 Playback 已卸载时自动安全跳过），把 `status()` 重置为 `NotLoaded` 并清除重试计时器，同时清空本地记录/历史缓冲及 `writeIfChanged()` 去重缓存。调用 `clearRecords()` / `clearHistory()` 则仅清空本地缓冲而不注销通道。
- **禁止在回调内销毁或注销**：不要在 `onRecord`、`onEvent` 或 `onReset` 中销毁通道或调用 `unregister()`。
- **`writeIfChanged()` 语义**：返回 `false` 既可能是值未变化被刻意跳过，也可能是当前未录制、录制已暂停、通道未注册或编码失败。请**每个客户端 tick 都调用 `writeIfChanged()`**（不要套在 `if (isRecording())` 里），这样录制停止或重新开始时会自动清空去重缓存（`resetWriteCache()`）。

## 序列化（SBO `Writer` 与 `Reader`）

特化 `Codec<T>` 或在构造通道时传入显式编解码可调用对象：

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

- **`Writer`（SBO）**：内置 256 字节栈上内联缓冲区（`Writer::kInlineCapacity = 256`，`alignas(8)`），仅在负载超过 256 字节时才惰性溢出到堆上 `std::vector<uint8_t>`，常规小记录**零堆分配**。支持 `boolean`、`u8`/`u16`/`u32`/`u64`、`i8`/`i16`/`i32`/`i64`、`f32`、`f64`、`varuint`（LEB128）、`varint`（ZigZag LEB128）、`bytes(span)` / `bytes(ptr, len)`、`string(string_view)`、`data()`、`size()`、`empty()`、`view()`、`clear()`、`ok()`、`overflowed()`（超过 `Writer::kMaxSize` = `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` = 16384 字节时置位）、`usingHeap()`。
- **`Reader`**：对应读取方法以及 `bytesView()`、`stringView()`、`skip(n)`、`fail()`、`remaining()`、`position()`、`ok()`、`eof()`、`done()`。
  - `eof()` 仅检查游标位置（`position() == size`），**不检查** `ok()`。
  - `done()` 表示 `ok() && eof()`（所有读取均成功且没有剩余未读字节）。
  - `read()` 返回 `true` 后，`StateChannel` 和 `EventChannel` 会自动检查 `reader.done()`；存在未读尾部字节会拒收该记录并递增 `decodeErrors()`。

## 格式版本迁移

- **两参 `Codec<T>::read(Reader&, T&)`**：仅解码 `channelVersion` 等于当前通道 `version()` 的记录，版本不匹配会递增 `decodeErrors()`。
- **三参 `Codec<T>::read(Reader&, T&, uint32_t recordedVersion)`**：所有版本的记录都会传入，以便新版本 mod 兼容旧录像；遇到不支持的未来版本返回 `false`。若同时定义两参和三参版本，自动优先选用三参版本。写入始终打上当前通道的 `version()`。

## 查询状态、时间轴插值、`Sample<T>` 与记录查询

```cpp
if (auto const pb = playback::sdk::state(); pb && pb->isReplaying()) {
    double const t = pb->interpolatedTick(frameAlpha);
    if (auto const s = gState.sample(actorId, t)) {
        float value = s->current.value.progress;
        if (s->previous) {
            value = std::lerp(s->previous->value.progress, value, s->alpha);
        }
    }
}
```

### `State::interpolatedTick(fallbackAlpha)` 与 `hasTickAlpha()`

- `State::interpolatedTick(float fallbackAlpha = 0.0f)` 返回连续的 0-based 时间轴 tick（`static_cast<double>(currentTick) + alpha`），可直接传给 `StateChannel::sample()`。
- 当 `pb->hasTickAlpha()` 为 `true`（Playback 为当前帧设置了 `PLAYBACK_STATE_HAS_TICK_ALPHA`）时，优先使用 Playback 提供的 `pb->tickAlpha`。
- 当 `pb->hasTickAlpha()` 为 `false` 时，回退使用 `fallbackAlpha`（NaN 视作 `0.0`，范围裁剪到 `[0, 1]`）。在渲染钩子中传入原版游戏的 `frameAlpha`，可在 Playback 未提供 `tickAlpha` 时保持平滑的帧间子 tick 插值。

### `Sample<T>` 语义

`StateChannel::sample(actor, interpolatedTick)` / `sampleGlobal(interpolatedTick)` 返回 `std::optional<Sample<T>>`（若 `interpolatedTick < 0.0` 或不存在 `tick <= floor(interpolatedTick)` 的记录则返回 `std::nullopt`）：

- `current`（`Record<T> const&`）：该实体满足 `record.tick <= floor(interpolatedTick)` 的最新存储记录。
- `previous`（`Record<T> const*`）：严格早于 `current.tick` 的上一条记录，**仅当 `current.tick == floor(interpolatedTick) && !current.isBaseline` 时才填充**；其余情况（跨越无变化保持区间或分块/晚加入基线跳变）均为 `nullptr`，避免错误插值。
- `alpha`（`float`）：始终是**当前单个 tick 区间 `[floor(t), floor(t) + 1)` 内的子 tick 小数部分**（范围 `[0, 1)`），**不是**跨越 `previous->tick` 与 `current.tick` 多 tick 间隔的归一化比例。
- **生命周期**：`current` 和 `previous` 指向通道内部存储，在下一次记录投递、重置、`clearRecords()`、`unregister()` 或通道析构前保持有效。

### 状态与事件记录查询（仅限客户端线程）

- `StateChannel`：
  - `hasAnyRecords()` / `hasRecords(actor)`
  - `latest(actor)` / `latestGlobal()`：返回最新存储记录的副本（`std::optional<Record<T>>`）。
  - `latestAt(actor, tick)` / `latestGlobalAt(tick)`：返回满足 `record.tick <= tick` 的最新记录副本。
  - `range(actor, fromTick, toTick)`：返回**闭区间 `[fromTick, toTick]`** 内所有存储记录的副本（`std::vector<Record<T>>`；若 `fromTick > toTick` 则为空）。
- `EventChannel`：
  - `hasAnyHistory()` / `hasHistory(actor)`
  - `history(actor)` / `globalHistory()`：按 tick 顺序返回保留事件历史的副本（`std::vector<Record<T>>`）；当 `retainHistory() == false`（默认）时始终为空。
  - `clearHistory()`：清空保留的事件历史而不注销通道。

## HUD 可见性控制（`shouldShowModHud()` 与 `isHudHidden()`）

绝大多数 mod 在 HUD 渲染入口只需一行判断：

```cpp
void onRenderHud() {
    if (auto const pb = playback::sdk::state(); pb && !pb->shouldShowModHud()) {
        return;
    }
    // 渲染 mod HUD 覆盖层...
}
```

- **`shouldShowModHud()`**（`PLAYBACK_STATE_SHOW_MOD_HUD`）：推荐用于控制第三方 mod HUD 的总开关。非回放/导出期间恒为 `true`；回放/导出期间仅在 Playback 允许显示 mod HUD 时为 `true`（例如第一人称相机且开启了 mod HUD 且未隐藏 HUD）。
- **`isHudHidden()`**（`PLAYBACK_STATE_HIDE_HUD_ACTIVE`）：仅表示回放编辑器中的“隐藏 HUD”开关是否开启，不包含 `shouldShowModHud()` 的相机模式规则。

| 场景 | `isReplaying()` | `isHudHidden()` | `shouldShowModHud()` | mod 是否应渲染 HUD？ |
| --- | --- | --- | --- | --- |
| 非回放 / 非导出 | `false` | `false` | `true` | 是 |
| 回放中，第一人称且允许显示 mod HUD | `true` | `false` | `true` | 是 |
| 回放中，第一人称且编辑器开启“隐藏 HUD” | `true` | `true` | `false` | 否 |
| 回放中，自由相机或第三人称 | `true` | `false` 或 `true` | `false` | 否 |
| 视频导出中，隐藏 HUD 或非 HUD 相机 | `true` | `false` 或 `true` | `false` | 否 |

## 实体 ID 与全局记录（`kGlobalActorId`）

调用 `write(actorRuntimeId, value)` 或 `writeIfChanged(actorRuntimeId, value)` 时传入实体的实时运行时 ID。对于不绑定特定实体的世界全局数据，可传入 `playback::sdk::kGlobalActorId`（`0`），或直接调用单参数重载 `write(value)` / `writeIfChanged(value)` 与全局查询接口（`latestGlobal()`、`latestGlobalAt(tick)`、`sampleGlobal(t)`、`globalHistory()`）。

本地录制玩家的写入在回放时会被 Playback 自动映射为 `state()->recordedPlayerRuntimeId`；非玩家实体保持原运行时 ID（除非服务端重新生成）。

## 诊断计数（`decodeErrors()` 与 `callbackErrors()`）

- **`decodeErrors()`**：以下情况会递增：原始记录头或缓冲区非法、两参解码器遇到版本不匹配、三参版本解码器拒绝该版本（返回 `false`）、`Reader` 失败或抛异常、存在未读尾部字节（`!reader.done()`），或存储解码结果时抛异常。
- **`callbackErrors()`**：用户传入的 `onRecord`、`onEvent` 或 `onReset` 回调抛出未捕获异常时递增（由 SDK trampoline 在跨出 C ABI 边界前捕获）。
- **`resetCount()`**：累计收到的回放重置通知次数。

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
    assert(rec && rec->isBaseline && rec->value.aiming && rec->value.ammo == 30);
}
```

常用 `FakePlayback` 控制方法：

- `setRecording(active, paused)` / `setReplay(active, paused)` / `setExporting(b)` / `setPreviewing(b)` / `setCatchingUp(b)` / `setCameraMode(mode)`
- `setCurrentTick(tick)` / `setTickAlpha(std::optional<float>)` / `setLocalPlayer(liveId, replayId)`
- `captureChunkBaseline()` / `seekToChunk(chunkIndex, targetTick)`：模拟分块边界基线快照（`PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP`）与分块增量回放
- 晚加入补发：在回放状态已投递后注册 `StateChannel`，会自动以 `BASELINE | CATCH_UP` 立即补发活跃状态
- `deliverTick(tick, catchUp)` / `advanceTick(catchUp)` / `replayAll(catchUp)` / `deliver(...)` / `deliverRaw(...)` / `reset()`
- `setLoaded(false)` / `setSupported(false)` / `setRejectRegistrations(true)` / `setReportedStateSize(size)` / `setShutdownInProgress(true)` / `setPlaybackModuleLoaded(false)`

## API 速查表

### 顶层函数（`namespace playback::sdk`）

| 符号 | 线程安全性 | 核心语义 |
| --- | --- | --- |
| `available()` | 无锁、任意线程 | 兼容版本 Playback 运行时已加载时返回 `true`；不注册通道 |
| `state()` | 无锁、任意线程 | 返回 `std::optional<State>` 快照；不注册通道 |
| `isRecording()`、`isReplaying()`、`isCatchingUp()` | 无锁、任意线程 | `state()` 的便捷判断；不注册通道 |
| `registerPendingChannels()` | 仅限客户端线程 | 为本模块中所有未注册通道尝试注册（遵守 1 秒重试节流） |

### `State`

| 成员 / 方法 | 核心语义 |
| --- | --- |
| `isRecording()`、`isRecordingPaused()` | 录制状态（暂停期间 `isRecording()` 仍为 `true`） |
| `isReplaying()`、`isReplayPaused()` | 回放状态（编辑器回放或视频导出） |
| `isExporting()`、`isCameraPreviewing()` | 是否正在导出视频 / 编辑器相机与时间轴预览是否开启 |
| `shouldShowModHud()`、`isHudHidden()` | 推荐的 mod HUD 总开关 vs 编辑器“隐藏 HUD”原始开关 |
| `isCatchingUp()`、`hasTickAlpha()` | 是否处于跳转/晚加入追赶状态 / `tickAlpha` 是否有效 |
| `isFreecam()`、`isFirstPerson()`、`isThirdPerson()`、`cameraMode` | 当前回放相机模式 |
| `currentTick`、`tickAlpha`、`interpolatedTick(fallbackAlpha = 0.0f)` | 0-based 时间轴 tick 与子 tick 小数（`currentTick + alpha`） |
| `playheadTick`、`totalTicks`、`replaySpeed`、`replayTimeSeconds` | 编辑器播放头、总 tick 数、倍速与秒数时间 |
| `followedActorRuntimeId`、`recordedPlayerRuntimeId`、`seekGeneration` | 跟随实体 ID、录制的本地玩家 ID、单调递增的跳转代数 |

### `StateChannel<T>` 与 `EventChannel<T>`（仅限客户端线程）

| 通道类型 | 主要方法与语义 |
| --- | --- |
| 共有 | `ensureRegistered()`、`unregister()`、`write([actor,] value)`、`setOnReset(cb)`、`status()`、`isRegistered()`、`name()`、`version()`、`resetCount()`、`decodeErrors()`、`callbackErrors()` |
| `StateChannel<T>` | `writeIfChanged([actor,] value)`、`resetWriteCache()`、`setOnRecord(cb)`、`clearRecords()`、`hasAnyRecords()`、`hasRecords(actor)`、`latest(actor)` / `latestGlobal()`、`latestAt(actor, tick)` / `latestGlobalAt(tick)`、`sample(actor, t)` / `sampleGlobal(t)`、`range(actor, fromTick, toTick)` |
| `EventChannel<T>` | `setOnEvent(cb)`、`setDeliverCatchUp(bool)` / `deliverCatchUp()`、`setRetainHistory(bool)` / `retainHistory()`、`clearHistory()`、`hasAnyHistory()`、`hasHistory(actor)`、`history(actor)` / `globalHistory()` |

## 声明式与运行时 API 速查表

声明式与运行时头文件（`include/playback/sdk/schema.hpp`、`runtime.hpp`、`sync.hpp`，已聚合在 `sdk.hpp` 与 `dist/playback_sdk.hpp` 中）直接构建在核心通道接口（`playback.hpp`）之上，提供声明式序列化、策略查询、时间轴与会话工具、同步变量和跨线程快照。关于专题讲解（指南 01–04）与完整示例，请参阅 [学习中心](guides/README.zh-CN.md)、[专题指南 3：声明式状态同步与一次性效果](guides/03-sync-state-and-effects.zh-CN.md) 与 [examples/high_level/main.cpp](../examples/high_level/main.cpp)。

### 策略与运行环境查询（`runtime.hpp`）

| 符号 | 线程安全性 | 核心语义 |
| --- | --- | --- |
| `RunMode` | 值类型 | `Live`、`Recording`、`RecordingPaused`、`Replay`、`ReplayPaused`、`Preview`、`Exporting` |
| `runMode()` / `runMode(State const&)` | 无锁、任意线程 | 将 `State` 映射为 `RunMode`（Playback 未加载时默认返回 `RunMode::Live`） |
| `shouldRenderModHud()` / `shouldRenderModHud(State const&)` | 无锁、任意线程 | 返回 `s.shouldShowModHud()`（未加载 Playback 时为 `true`） |
| `shouldPlayEffects()` / `shouldPlayEffects(State const&)` | 无锁、任意线程 | 返回 `!s.isCatchingUp()`（未加载 Playback 时为 `true`） |
| `allowsPlayerInput()` / `allowsPlayerInput(State const&)` | 无锁、任意线程 | 返回 `!s.isReplaying() && !s.isExporting()`（未加载 Playback 时为 `true`） |
| `allowsCameraControl()` / `allowsCameraControl(State const&)` | 无锁、任意线程 | 返回 `!s.isReplaying() && !s.isExporting() && !s.isCameraPreviewing()`（未加载时为 `true`） |
| `viewActorId(liveLocalActorId)` / `viewActorId(State const&, liveLocalActorId)` | 无锁、任意线程 | 非回放返回 `liveLocalActorId`，第一/三人称回放返回 `followedActorRuntimeId`，自由相机返回 `0` |

### 时间轴与会话生命周期（`runtime.hpp`）

| 符号 | 线程安全性 | 主要成员与核心语义 |
| --- | --- | --- |
| `ClockStep` | 值类型 | `timeSeconds`、`tick`、`dtSeconds`、`speed`、`inReplay`、`paused`、`jumped` |
| `TimelineClock` | 单消费者 / 任意线程 | `kTicksPerSecond`（`20.0`）、`kSecondsPerTick`（`0.05`）、`advance([pbState,] frameAlpha, realDtSeconds)`、`reset()` |
| `SessionCallbacks` | 结构体 | `onRecordingStart`、`onRecordingStop`、`onReplayEnter`、`onReplayExit`、`onSeek(tick, generation)`、`onExportStart`、`onExportEnd`、`onCameraModeChange(prev, curr)`、`onModHudVisibilityChange(visible)`、`onRunModeChange(prev, curr)` |
| `SessionTracker` | 调用方持有 | 状态跃迁边沿检测器：`update([current,] callbacks)`、`reset()`、`lastRunMode()` |
| `observeSession(callbacks)` / `SessionSubscription` | 仅限客户端线程 | 注册由 `tick()` 驱动的 `SessionCallbacks` 观察者；只可移动的 RAII 句柄，提供 `active()`、`unsubscribe()` |
| `tick()` | 仅限客户端线程 | 调用 `registerPendingChannels()` 并向活跃的 `observeSession()` 订阅者派发 `SessionTracker` 转换事件 |

### 声明式 Schema 与插值（`schema.hpp`）

| 符号 | 核心语义 |
| --- | --- |
| `Schema<T>` | 特化定义 `static constexpr auto fields = std::tuple{ field(&T::m), ... };`（或 `static auto fields()`），以及可选 `version`（默认 `1`）和 `minVersion`（默认 `1`）；自动生成 `Codec<T>` |
| `field(&T::member)`（`FieldSpec`） | `.since(version [, defaultValue])`、`.step()`（`BlendMode::Step`，默认）、`.lerp()`（`BlendMode::Linear`）、`.lerpAngleDeg()`（`BlendMode::AngleDeg`）、`.lerpAngleRad()`（`BlendMode::AngleRad`）、`.varint()`（非 `bool` 整数使用 LEB128/ZigZag） |
| 内置 `Codec<T>` | 内置支持 `bool`、定长整数（`u8`..`u64`、`i8`..`i64`）、`float`、`double`、`std::string`、枚举、`std::array<T, N>`、`std::vector<T>`、`std::optional<T>` 与所有 `Schema<T>` 结构体 |
| `Lerp<T>`、`lerpAngleDeg`、`lerpAngleRad`、`blend(prev, curr, alpha)` | 为自定义类型特化 `Lerp<T>::blend(prev, curr, alpha)`（内置支持 `float`/`double`）。`blend()` 优先使用 `Lerp<T>`，其次按字段执行 `Schema<T>` 插值，否则返回 `curr`。 |

### 同步变量、一次性效果与渲染镜像（`sync.hpp`）

使用模式详见 [专题指南 3：声明式状态同步与一次性效果](guides/03-sync-state-and-effects.zh-CN.md)。

| 符号 | 线程安全性 | 主要方法与选项 |
| --- | --- | --- |
| `LocalVar<T>` | 仅限客户端线程 | 本地玩家客户端状态（回放时重映射为 `recordedPlayerRuntimeId`）。`VarOptions<T>`（`onReplayChange(actorId, prev, curr)`、`onReset()`、`interpolate = true`）；`sync(liveLocalActorId, liveValue)`、`sample(actorId, frameAlpha = 0.0f)`、`sampleLocal(frameAlpha = 0.0f)`、`resolve(actorId, liveValue, frameAlpha = 0.0f)`、`resolveLocal(liveValue, frameAlpha = 0.0f)`、`channel()`、`ensureRegistered()`、`unregister()` |
| `ActorVar<T>` | 仅限客户端线程 | 按实体同步的客户端状态（`VarOptions<T>`）；`sync(actorId, liveValue)`、`sample(actorId, frameAlpha = 0.0f)`、`resolve(actorId, liveValue, frameAlpha = 0.0f)`、`channel()`、`ensureRegistered()`、`unregister()` |
| `GlobalVar<T>` | 仅限客户端线程 | 挂载在 `kGlobalActorId` 的世界全局状态（`GlobalVarOptions<T>`：`onReplayChange(prev, curr)`、`onReset()`、`interpolate = true`）；`sync(liveValue)`、`sample(frameAlpha = 0.0f)`、`resolve(liveValue, frameAlpha = 0.0f)`、`channel()`、`ensureRegistered()`、`unregister()` |
| `Effect<T>` / `Effect<void>` | 仅限客户端线程 | 基于 `EventChannel` 的一次性效果（`EffectOptions`：`onReset()`、`deliverCatchUp = false`、`retainHistory = false`）；`trigger([actorId,] event)` / `triggerGlobal(...)`、`recordOnly([actorId,] event)` / `recordOnlyGlobal(...)`、`channel()`、`ensureRegistered()`、`unregister()` |
| `RenderMirror<T>` | 写入：客户端线程；读取：任意线程 | 跨线程快照桥梁（当 `T` 可平凡复制且可默认构造时 `kLockFree` 使用无锁原子 seqlock，否则互斥锁回退）；`publish(value)`、`clear()`、`hasValue()`、`load()`、`tryLoad()`、`version()` |

## 排错清单

- **`status() == ChannelStatus::Unsupported`**：Playback 已加载，但 `playback_acquire_api(PLAYBACK_API_VERSION)` 返回 `NULL` 或不兼容的 `PlaybackApiV1` 表，请升级 Playback。
- **`status() == ChannelStatus::Rejected`**：通道名为空、超过 64 字节或与已有通道重名。
- **纯回调通道从未触发回调**：`state()` 不会自动注册通道，请在客户端线程调用 `playback::sdk::registerPendingChannels()` 或 `channel.ensureRegistered()`。
- **`write()` / `writeIfChanged()` 返回 `false`**：确认当前处于未暂停的录制状态、`Writer::ok()` 为 `true` 且 `!Writer::overflowed()`；对于 `writeIfChanged()`，未变化的值会被刻意去重，直到值改变、录制结束或调用 `resetWriteCache()`（请每个客户端 tick 都调用 `writeIfChanged()`）。
- **`decodeErrors()` 非零**：两参解码器遇到版本不匹配、三参版本解码器拒绝版本、`Reader` 越界/非法布尔/非法 varuint、存在未读尾部字节（`!reader.done()`），或解码器抛出异常。
- **`callbackErrors()` 非零**：`onRecord`、`onEvent` 或 `onReset` 回调中抛出了未捕获异常。
