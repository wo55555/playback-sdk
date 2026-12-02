[English](integration.md) | 简体中文

# 集成指南

本文档是 `playback.hpp`（`include/playback/sdk/playback.hpp`）的完整参考，所有 C++ 类型均位于 `namespace playback::sdk`。

如果是首次接入，建议先阅读 [分步教程](tutorial.zh-CN.md)。仅在变化时写入的完整示例见 [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp) 和 [examples/flashlight/main.cpp](../examples/flashlight/main.cpp)。

## 引入方式与加载顺序

直接将 `include/playback/sdk/playback.hpp` 复制到你的 mod 源码目录（或通过 xmake 包引入）。`playback.hpp` 原样内嵌了 `abi.h`，C++ mod 只需这一个头文件，也无需链接 `playback.dll`。

建议在 mod 的 LeviLamina `manifest.json` 中把 Playback 声明为可选依赖，这样玩家安装了 Playback 时它会先于你的 mod 加载，未安装时你的 mod 依然能正常启动（当需要最低 Playback 版本时可附加 `version` 范围）：

```json
"optionalDependencies": [{ "name": "playback" }]
```

## 通道生命周期与自动注册

直接将 `Channel<T>` 定义为静态或全局对象即可。构造函数不会访问 `playback.dll`；析构函数在注销前会检查进程是否正在退出以及 `playback.dll` 是否仍已加载，因此静态通道在启动和退出阶段都安全，不需要手动释放或挪到堆上。

```cpp
playback::sdk::Channel<MyState> gChannel{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) { /* ... */ },
    .onReset = []() { /* ... */ },
}};
```

- **通道命名**：建议加上你的 mod ID 前缀。名称不能为空，且长度不得超过 `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH`（64）字节。
- **在定义处传入回调**：通过构造参数 `ChannelCallbacks<T>`（即 `Channel<T>::Callbacks`）直接指定 `.onRecord` 和 `.onReset`，不要在另一个静态对象的构造函数里调用 `onRecord()` / `onReset()`，以免踩到静态初始化顺序问题。`onRecord()` 和 `onReset()` 成员函数仍保留用于运行时替换回调。
- **自动注册**：首次调用 `write()`、`latest()`、`sample()`、`hasRecords()`、`range()`、`state()` 或 `isCatchingUp()` 时，SDK 会自动尝试注册待注册的通道。
- **回放前触发注册**：Playback 只会向当前已注册的通道投递记录。请在进入世界或每个客户端 tick 调用一次 `playback::sdk::state()`（或任意通道方法），确保哪怕是只读回放的 mod 也能在回放开始前完成注册。
- **重试策略**：当 `status()` 为 `ChannelStatus::NotLoaded` 或 `ChannelStatus::Rejected` 时，注册尝试最多每秒重试一次；为 `ChannelStatus::Unsupported` 时会停止重试，直到调用 `reset()`。如需主动触发一次注册或检查状态，仍可调用 `ensureRegistered()`。
- **不要在回调内销毁或重置通道**：禁止在 `onRecord` 或 `onReset` 内部销毁通道或调用 `reset()`。

## 序列化

可以通过特化 `Codec<T>`，或在构造 `Channel<T>` 时传入 `EncodeFn` 与 `DecodeFn`（或 `VersionedDecodeFn`）可调用对象来提供编解码器：

```cpp
template <>
struct playback::sdk::Codec<MyState> {
    static void write(Writer& w, MyState const& v) {
        w.putBool(v.aiming);
        w.putU16(v.ammo);
        w.putF32(v.reloadProgress);
        w.putString(v.weaponId);
    }

    static bool read(Reader& r, MyState& out) {
        out.aiming = r.getBool();
        out.ammo = r.getU16();
        out.reloadProgress = r.getF32();
        out.weaponId = r.getString();
        return r.ok();
    }
};
```

`Writer` 以小端字节序编码整数与 IEEE 754 浮点数（`putBool`、`putU8`/`putI8` 至 `putU64`/`putI64`、`putF32`、`putF64`、`putString`、`putBytes`）。`Reader` 按对应类型读取并维护粘滞的 `ok()` 标志；若业务校验不通过，可在 `read()` 内调用 `r.fail()`。

`decode` 返回 `true` 后，`Channel<T>` 还会检查 `reader.done()`。如果还有未读完的尾部字节，该记录会被丢弃并使 `decodeErrors()` 加 1。

## 录制数据

### 实体 ID

调用 `write(actorRuntimeId, value)` 时传入该状态所属实体在实时游戏中的运行时 ID；全局或非实体状态传 `0`。

只有使用本地录制玩家运行时 ID 写入的记录会在回放时改写为 `recordedPlayerRuntimeId`。非玩家实体（其他玩家、生物、掉落物、投射物等）因为 Playback 重放原始生成包，在回放世界中（包括快照重载之后）会保持录制时的原运行时 ID。

例外情况是服务端用新的运行时 ID 重新生成了该实体（例如实体离开视野后又回到视野内），重新生成前后的记录会带有不同的运行时 ID。Playback 内部因此按 `ActorUniqueID` 追踪实体。

写入负载字节内部的 ID 永远不会被改写。不要把本地玩家的运行时 ID 放进负载，应直接传给 `write()` 的实体 ID 参数；如果负载内部必须引用其他实体，请存储其 `ActorUniqueID`。

### 写入频率与大小限制

对于只有几个字节的小记录，在录制期间每 tick 写入一次最简单，也能保证每个 tick 都有值。对于较大的负载，建议仅在状态变化时写入，并在开始录制或恢复录制时补写一次初始值：

```cpp
void recordTick(int64_t actorId, MyState const& live) {
    auto const st = playback::sdk::state();
    bool const recording = st && st->isRecording && !st->isRecordingPaused;
    if (!recording) {
        hasSnapshot = false;
        return;
    }
    if (!hasSnapshot || live != lastWritten) {
        if (gChannel.write(actorId, live)) {
            lastWritten = live;
            hasSnapshot = true;
        }
    }
}
```

单条记录上限为 `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE`（16384 字节），且 Playback 对每个 tick 跨所有通道的待刷新记录总数上限为 4096 条。若通道未注册、当前未录制、录制已暂停、`Writer::ok()` 为 `false`、编码结果超过 16384 字节，或当前 tick 待刷新队列已满 4096 条，`write()` 会返回 `false`。

## 版本管理

每个通道都在构造 `Channel<T>` 时指定一个 `uint32_t` 格式版本号。写入的记录总是标记为当前通道版本，投递到回放端的每条 `Record<T>` 都在 `record.version` 中携带它写入时的版本号。

- **严格版本 `Codec<T>`**：实现两参 `static bool read(Reader&, T&)` 时，只解码版本号与 `channel.version()` 相等的记录；其他版本的记录会被丢弃并计入 `decodeErrors()`。
- **多版本 `Codec<T>`**：实现三参 `static bool read(Reader&, T&, uint32_t recordedVersion)` 时，无论记录版本号是多少都会传入 `read()`，从而可以把旧版布局迁移到当前结构体。返回 `false` 即可拒绝不支持的版本（例如更新的版本），被拒绝的记录会被丢弃并计入 `decodeErrors()`。若两个 `read` 重载同时存在，优先使用三参版本。
- **函数对象构造**：`DecodeFn`（`bool(Reader&, T&)`）按严格版本过滤；`VersionedDecodeFn`（`bool(Reader&, T&, uint32_t)`）接收所有版本。直接传 `nullptr` 或泛型变参 lambda 会产生重载二义性，请显式传入 `DecodeFn{}` 或 `VersionedDecodeFn{}`。

需要修改负载格式时，递增通道版本号、在 `write()` 中按新格式写出，并在三参 `read()` 中保留对旧版本的解析，即可让旧录像继续生效：

```cpp
struct WeaponState {
    uint16_t ammo = 0;
    float spread = 0.0f; // v2 新增字段
};

template <>
struct playback::sdk::Codec<WeaponState> {
    static void write(Writer& w, WeaponState const& v) {
        w.putU16(v.ammo);
        w.putF32(v.spread);
    }

    static bool read(Reader& r, WeaponState& out, uint32_t recordedVersion) {
        if (recordedVersion == 1) {
            out.ammo = r.getU16();
            out.spread = 0.0f;
            return r.ok();
        }
        if (recordedVersion == 2) {
            out.ammo = r.getU16();
            out.spread = r.getF32();
            return r.ok();
        }
        return false; // 拒绝未知或更新的版本
    }
};

playback::sdk::Channel<WeaponState> gWeaponChannel{"mymod:weapon", 2};
```

## 在回放中接收记录

### 内置按实体存储

默认情况下（`storeRecords() == true`），`Channel<T>` 会按实体保存解码后的记录，并按 tick 升序排列（同一 tick 内保持到达顺序）：

- `hasRecords(actorRuntimeId)`：检查该实体是否已有记录。
- `latest(actorRuntimeId, tick)`：返回 `std::optional<Record<T>>`，即不晚于 `tick` 的最新记录。
- `sample(actorRuntimeId, t)`：按连续回放时间 `t`（如 `replayTick(*st, frameAlpha)`）返回 `std::optional<Sample<T>>`；当 `t` 为负数或 NaN，或者该实体在 `floor(t)` 及之前没有记录时返回 `std::nullopt`：
  - `Sample<T>::current`：`Record<T> const&`，不晚于 `floor(t)` 的最新记录（与 `latest(actor, floor(t))` 相同），用于离散状态。
  - `Sample<T>::previous`：`Record<T> const*`，仅当 `current.tick == floor(t)` 时指向它之前的最新记录；若 `current` 来自更早的 tick（说明该 tick 内无变化，应保持原值）或 `current` 是该实体的首条记录，则为 `nullptr`。
  - `Sample<T>::alpha`：`float`，取值 `[0, 1)`，等于 `t - floor(t)`。
  - **指针生命周期**：`current` 和 `previous` 直接指向通道内部存储，只在下一次记录投递、重置、`clearStore()` 或通道析构之前有效；如需跨帧保留请自行复制。
- `range(actorRuntimeId, fromTick, toTick)`：返回闭区间 `[fromTick, toTick]` 内的全部记录。
- `clearStore()`：清空已存记录，但不注销通道。

如果你自己维护存储，可调用 `setStoreRecords(false)` 并在 `onRecord` 中自行处理。

### 回调、追赶记录与重置

每条 `Record<T>` 包含五个字段：`tick`、`actor`、`catchUp`、`value` 和 `version`。

```cpp
playback::sdk::Channel<MyState> gChannel{"mymod:state", 1, {
    .onRecord = [](playback::sdk::Record<MyState> const& rec) {
        if (rec.catchUp) {
            return; // 跳转追赶重建状态时，跳过音效与粒子
        }
        if (rec.value.justFired) {
            playShotSound(rec.actor);
        }
    },
    .onReset = []() {
        activeAnimations.clear(); // 回放加载、停止或向后跳转时清理派生状态
    },
}};
```

- **执行顺序**：启用 `storeRecords()` 时，记录先写入内置存储再调用 `onRecord`。触发重置时，先清空内置存储并递增 `resetCount()`，再调用 `onReset`。
- **不重载快照的向前跳转**：不会调用 `onReset`。`tick < target` 的记录带有 `rec.catchUp == true`，`tick == target` 的记录带有 `rec.catchUp == false`。
- **向后跳转或重载快照的向前跳转**：先调用 `onReset`，再以 `rec.catchUp == true` 投递 `tick < target` 的记录，最后以 `rec.catchUp == false` 投递 `target` 处的记录。
- **回放加载与结束**：回放加载和停止时也会触发 `onReset`，适合在此清理派生缓存、进行中的动画或插值历史。
- **追赶时跳过一次性效果**：当 `rec.catchUp` 为 `true` 时，不要触发音效、粒子、弹窗等一次性效果。
- **注册过晚**：如果投递发生时通道尚未注册，这些记录会被跳过，直到下一次向后跳转重建时才会再次投递。
- **异常安全**：`decode`、`onRecord` 或 `onReset` 中抛出的异常都会在跨越 C ABI 边界前被捕获，并计入 `decodeErrors()`。

### 在 `onRecord` 之外检测跳转追赶

当 Playback 正在快速重放自定义包和记录以追赶跳转目标（包括应用快照以及回放刚加载时的初始快照）时，`State::isCatchingUp` 与快捷函数 `playback::sdk::isCatchingUp()` 为 `true`。

追赶期间执行的代码是在重建状态：状态修改照常应用，但音效、粒子、打开界面、聊天和提示消息等一次性效果应当跳过。

在 `onRecord` 回调内部，`isCatchingUp()` 与 `record.catchUp` 一致。没有 `Record` 可读的地方（最典型的是 LeviLamina 自定义包处理器）请直接使用 `isCatchingUp()`，因为 Playback 录制的自定义包在追赶时也会重放到 mod 自己的处理器中：

```cpp
void onCustomPacket(MyPacket const& pkt) {
    applyPacketState(pkt);
    if (!playback::sdk::isCatchingUp()) {
        playSound(pkt.soundId);
    }
}
```

一次跳转可能跨越多个渲染帧，期间 `isCatchingUp()` 在帧与帧之间（包括渲染回调中）都保持 `true`。未加载 Playback，或运行在 `PlaybackCompatState` 仍为 80 字节的旧版 Playback 上时（`isCatchingUp` 位于偏移 80 字节处，新结构共 88 字节），`isCatchingUp()` 返回 `false`。

## 回放时间轴与插值

调用 `playback::sdk::state()` 获取当前 `State`，并用 `replayTick()`（或 `replaySeconds()`）驱动动画时间：

- `replayClockTick`：世界时钟 tick，与 `replayPartial`、`seekGeneration` 原子发布。做动画计时请通过 `replayTick()` 使用它，不要直接读 `currentTick`。
- `currentTick` 与 `totalTicks`：编辑器播放头 tick 与总 tick 数（非回放时 `currentTick` 为 `0`）。跳转时 `currentTick` 会立刻跳到目标位置，且在预览冻结轨道期间也会继续推进。
- `replayTimeSeconds`：播放头时间（秒），视频导出期间不平滑。
- `hasReplayPartial` 与 `replayPartial`：
  - 预览模式下 `hasReplayPartial` 为 `true`，`replayPartial` 在每个 tick 内按 `replaySpeed` 从 `0` 递增到 `1`；暂停时（`isReplayPaused == true`）保持不变，插值结果随之停住。
  - 视频导出模式下（`isExporting == true`），Playback 也会发布当前帧的帧内进度，`replayTick()` 无需修改即可工作。继续将渲染钩子的 `frameAlpha` 传给 `replayTick(st, frameAlpha)` 或 `replaySeconds(st, frameAlpha)`，可在旧版 Playback 返回 `hasReplayPartial == false` 时平滑回退。
- `replayTick(State const& s, float frameAlpha = 0.0f)`：非回放时返回 `0.0`，回放时返回 `max(0.0, replayClockTick - 1 + partial)`；当 `hasReplayPartial` 为 `true` 时 `partial` 取截断到 `[0, 1]` 的 `replayPartial`，否则取截断到 `[0, 1]` 的 `frameAlpha`。
- `replaySeconds(State const& s, float frameAlpha = 0.0f)`：返回 `replayTick(s, frameAlpha) / 20.0`。
- `isReplayPaused` 与 `replaySpeed`：暂停时 `replayTick()` 与插值结果都会保持不变；按帧增量推进的效果应乘以 `replaySpeed` 并在暂停时冻结。
- `seekGeneration`：在回放开始、回放结束、重载快照的跳转（所有向后跳转和部分长距离向前跳转）以及批量追赶结束时递增；短距离向前跳转不会递增。管理状态请依赖 `onReset` 和 `Record::catchUp`，`seekGeneration` 仅用来清空插值历史。

### 记录归属 tick 与平滑过渡

在客户端第 `N` 个 tick 且在 Playback 的 tick 末尾刷新之前调用 `write()` 得到的记录归属 tick `N`；在刷新后的渲染帧里写入的记录归属 tick `N + 1`。回放时，tick `N` 的记录会在 `replayClockTick` 从 `N` 推进到 `N + 1` 之前投递。渲染中的实体姿态位于 `(replayClockTick - 1) + partial`，与 `replayTick()` 和 `Record::tick` 在同一时间轴上（tick `N` 录制的状态从 `N` 起生效）。

渲染时推荐使用 `Channel::sample(actor, replayTick(*st, frameAlpha))`，平滑值的计算方式为：

```cpp
float value = std::lerp(s->previous ? s->previous->value : s->current.value, s->current.value, s->alpha);
```

这种插值落后 1 tick，与原版实体一致，因为回放到此刻时只有不晚于 `floor(t)` 的记录已经投递。如果 `floor(t)` 这一 tick 没有写入记录（例如仅在变化时写入产生的空档），`s->current` 来自更早的 tick 且 `s->previous` 为 `nullptr`，数值会在空档期间保持不变，不会跨空档漂移。暂停时 `replayTick()` 固定不变，插值结果也会停住。也可以在负载中记录更精细的时刻（例如 tick 内毫秒偏移），再与 `replayTick()` 对比。

## 在回放中驱动渲染与 HUD

在渲染钩子或 HUD 钩子读取实时玩法变量前，先检查 `State`：

- `isReplayActive`：为 `true` 时处于回放中，应从通道读取状态而不是读实时玩家/实体状态。
- `followedActorRuntimeId`：当前画面所呈现视角的实体运行时 ID。无论来自跟随模式还是第一/第三人称相机关键帧，预览和视频导出时都会填写。
- `recordedPlayerRuntimeId`：录制玩家在回放世界中的实体运行时 ID。
- `isFirstPersonFollow`：画面呈现某个实体的第一人称视角时为 `true`（跟随模式或第一人称相机关键帧，导出时同样有效）。
- `isThirdPersonFollow` 与 `isFreecam`：分别表示第三人称跟随和自由视角。
- `shouldShowModHud` 与 `isHideHudActive`：指示是否应当绘制 mod HUD。
- `isExporting` 与 `isPreviewing`：分别表示视频导出模式和预览模式。

按实体渲染时应查询该实体自身的运行时 ID；只有第一人称视角模型或跟随对象的 HUD 才应使用 `followedActorRuntimeId`：

```cpp
bool getEntityState(int64_t entityRuntimeId, MyState& out, float frameAlpha = 0.0f) {
    auto const st = playback::sdk::state();
    if (!st || !st->isReplayActive) {
        return false; // 使用实时实体状态
    }
    if (auto const s = gChannel.sample(entityRuntimeId, playback::sdk::replayTick(*st, frameAlpha))) {
        out = s->current.value;
        return true;
    }
    return false;
}

bool getFirstPersonState(MyState& out, float frameAlpha = 0.0f) {
    auto const st = playback::sdk::state();
    if (!st || !st->isReplayActive || !st->isFirstPersonFollow) {
        return false; // 使用本地玩家实时第一人称/HUD 状态
    }
    if (auto const s = gChannel.sample(st->followedActorRuntimeId, playback::sdk::replayTick(*st, frameAlpha))) {
        out = s->current.value;
        return true;
    }
    return false;
}
```

## 线程模型

所有 SDK 函数（`available`、`state`、`isCatchingUp`、`replayTick`、`replaySeconds`）、所有 `Channel<T>` 成员函数以及所有回调（`onRecord`、`onReset`）都必须在 Minecraft 客户端线程上调用。这包括运行在客户端线程上的渲染钩子，但不包括后台渲染线程或工作线程。SDK 内部不加锁。

## 未安装 Playback 时的行为

当 `playback.dll` 未加载时：

- `available()` 和 `isCatchingUp()` 返回 `false`。
- `state()` 返回 `std::nullopt`。
- `ensureRegistered()`、`write()` 和 `hasRecords()` 返回 `false`。
- `latest()` 和 `sample()` 返回 `std::nullopt`；`range()` 返回空 `std::vector`。

可通过 `Channel<T>::status()` 排查通道状态：

| `ChannelStatus` | 含义 |
| --- | --- |
| `NotLoaded` | `playback.dll` 尚未加载，或通道尚未尝试注册。最多每秒重试一次。 |
| `Unsupported` | `playback.dll` 已加载，但版本过旧不包含通道导出函数。停止重试直到调用 `reset()`。 |
| `Rejected` | Playback 拒绝了注册（通道名为空、超过 64 字节或重名）。最多每秒重试一次。 |
| `Registered` | 通道已成功注册并生效。 |

`available()` 只检查 `playback_get_compat_state`，因此在旧版 Playback 上它可能返回 `true`，而 `channel.status()` 为 `ChannelStatus::Unsupported`。

## 已知限制：向后跳转时的自定义包状态

仅靠自定义包处理器构建的客户端状态在向后跳转时不会收到重置信号（只有通道会收到 `onReset`）。如果某个位于跳转目标之后的自定义包写入了一条状态，而目标之前没有更早的包覆盖它，这条较晚的状态在回退后可能会残留。凡是需要干净回退的状态，请放进 `Channel<T>` 录制，或绑定到 Playback 快照会自动恢复的实体数据上。

## 使用 FakePlayback 进行单元测试

在单元测试可执行文件中包含 `playback/sdk/testing.hpp`。`playback::sdk::testing::FakePlayback` 利用 RAII 在作用域内接管 C ABI 查找，无需启动游戏即可测试录制、回放、跳转、重置与异常路径。

`FakePlayback::writes()` 会按 Playback 实际保存的方式保存每条记录：使用本地玩家实时 ID 写入的记录，在 `writes()` 中会记录在录制玩家的回放实体 ID（即 `setLocalPlayer()` 的第二个参数）下。

```cpp
#include "playback/sdk/playback.hpp"
#include "playback/sdk/testing.hpp"
#include <cassert>

void testStateRoundTrip() {
    playback::sdk::testing::FakePlayback fake;
    fake.setLocalPlayer(/*liveRuntimeId=*/100, /*replayRuntimeId=*/500);
    playback::sdk::Channel<MyState> ch{"mymod:state", 1};

    fake.setRecording(true);
    fake.setCurrentTick(40);
    assert(ch.write(100, MyState{true, 30, 0.0f, "rifle"}));
    assert(fake.writes().size() == 1 && fake.writes()[0].actor == 500);

    fake.setRecording(false);
    fake.setReplay(true);
    fake.setCurrentTick(40);
    fake.advanceTick(); // 投递 tick 40 并将时钟推进到 41；replayTick() == 40.0

    auto const st = playback::sdk::state();
    assert(st.has_value());
    auto const s = ch.sample(st->recordedPlayerRuntimeId, playback::sdk::replayTick(*st));
    assert(s.has_value() && s->current.actor == 500 && s->current.value.aiming && s->current.value.ammo == 30);

    fake.reset();
    assert(!ch.hasRecords(500));
    assert(ch.resetCount() == 1);
}
```

常用 `FakePlayback` 控制接口：

- `setLocalPlayer(liveRuntimeId, replayRuntimeId)`：设置 `recordedPlayerRuntimeId`，并在 `writes()` 中把以 `liveRuntimeId` 写入的记录改写到 `replayRuntimeId` 下。
- `setCurrentTick(tick)`：同时设置 `currentTick` 和 `replayClockTick`。
- `advanceTick(catchUp = false)`：投递当前 `replayClockTick`（`N`）对应的记录，再将时钟推进到 `N + 1`，与真实 Playback 投递顺序一致（若要一次性投递全部已录记录，例如模拟批量追赶，可使用 `replayAll(catchUp)`）。
- `setReplayPartial(std::optional<float>)`：设置 `hasReplayPartial` 和 `replayPartial`（传入 `std::nullopt` 可模拟 `hasReplayPartial == false` 的旧版 Playback）。
- `setLoaded(false)`：模拟未安装 Playback。
- `setSupported(false)`：模拟缺少通道导出的旧版 Playback（`ChannelStatus::Unsupported`）。
- `setRejectRegistrations(true)`：强制注册失败（`ChannelStatus::Rejected`）。
- `deliver(...)` 与 `deliverRaw(...)`：手动投递任意记录、旧/新版本号、截断字节或 `catchUp = true`。投递追赶记录期间，`onRecord` 内的 `isCatchingUp()` 也会自动为 `true`。
- `state().isCatchingUp = true`：在 `onRecord` 之外测试自定义包处理器或渲染回调的追赶行为。
- `setReportedStateSize(80)`：模拟尚未包含 `isCatchingUp` 的旧版 Playback（传入 `std::nullopt` 恢复完整的 88 字节结构）。
- `setShutdownInProgress(true)` / `setPlaybackModuleLoaded(false)`：模拟进程退出或 `playback.dll` 已卸载，测试通道安全析构。
- `writes()`、`clearWrites()`、`isChannelRegistered(name)`、`registeredChannelCount()`：检查已录制数据与注册状态。

## 排错清单

- **`status()` 为 `ChannelStatus::Unsupported`**：已安装的 `playback.dll` 版本过旧，未导出通道接口，请升级 Playback。
- **`status()` 为 `ChannelStatus::Rejected`**：通道名为空、超过 `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH`（64 字节）或与另一个通道重名。若冲突通道后续被注销，自动注册会以每秒一次的频率重试并恢复。
- **回放时收不到任何记录**：
  - 确认在回放经过这些 tick 之前已经调用过 `state()` 或任意通道方法，使自动注册及时完成；错过的记录只能在下一次向后跳转重建时再次收到。
  - 检查 `decodeErrors()`：非零表示版本不匹配（两参解码器）、被三参版本解码器拒绝、`Codec::read()` 返回 `false`、存在未读完的尾部字节（`!reader.done()`），或回调中抛出了异常。
  - 确认查询使用的是回放实体 ID（本地录制玩家的记录对应 `state()->recordedPlayerRuntimeId`；非玩家实体保持原运行时 ID，除非服务端重新生成了该实体）。
- **`write()` 返回 `false`**：检查通道是否已注册、`state()->isRecording` 是否为 `true`、`state()->isRecordingPaused` 是否为 `false`、`Writer::ok()` 是否为 `true`、序列化长度是否超过 `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE`（16384 字节），以及当前 tick 待刷新队列是否已满 4096 条。
