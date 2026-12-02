[English](abi.md) | 简体中文

# C ABI 参考

本文档规定 `include/playback/sdk/abi.h` 中声明的 C ABI，面向不经过 C++ 封装、直接从 C、Rust 或其他语言调用 `playback.dll` 的开发者。`include/playback/sdk/playback.hpp` 原样内嵌了 `abi.h`（由测试强制保证内容一致），因此 C++ mod 只需引入单个文件；`abi.h` 保留给 C 和 FFI 调用方，C ABI 本身完全一致。

## 加载 `playback.dll`

不要在编译期链接 `playback.dll`。Playback 在 Windows x64 上是可选运行时依赖。

运行时按以下步骤加载：

1. 调用 `GetModuleHandleW(L"playback.dll")`。如果返回 `NULL`，表示 Playback 未加载。
2. 使用 `GetProcAddress` 解析所需的导出函数。
3. 逐个检查函数指针是否为 `NULL`。较旧版本的 Playback 可能只导出了 `playback_get_compat_api_version` 和 `playback_get_compat_state`，而没有导出通道相关函数。

## 常量

| 宏 | 值 | 说明 |
| --- | --- | --- |
| `PLAYBACK_COMPAT_API_VERSION` | `1u` | `abi.h` 定义的兼容 ABI 版本号。 |
| `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` | `64u` | 通道名的最大字节长度（不含结尾 NUL 字节）。 |
| `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` | `16384u` | 单条记录负载的最大字节数。 |
| `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` | `0x1u` | `PlaybackModDataRecord.flags` 中的标志位；Playback 在跳转追赶期间投递记录时置位。 |

## 导出函数

所有导出函数均使用 C 调用约定（`extern "C"`）。

### `playback_get_compat_api_version`

```c
uint32_t playback_get_compat_api_version(void);
```

返回当前已加载 `playback.dll` 支持的兼容 API 版本（`PLAYBACK_COMPAT_API_VERSION`，当前为 `1u`）。

### `playback_get_compat_state`

```c
bool playback_get_compat_state(PlaybackCompatState* outState);
```

向 `outState` 写入 Playback 当前的录制与回放状态。

- 调用前将 `*outState` 全部清零，并设置 `outState->structSize = sizeof(PlaybackCompatState)`。
- 如果 `outState->structSize` 为 `0`，Playback 会按完整的 `sizeof(PlaybackCompatState)` 处理。
- 成功时，Playback 最多写入调用方请求的大小，并将实际写入的字节数回写到 `outState->structSize`。
- 若 `outState` 为 `NULL`、`outState->structSize` 非零且过小，或当前无法读取状态，则返回 `false`。

#### `PlaybackCompatState` 字段

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `structSize` | `uint32_t` | 调用方结构体字节大小（`0` 按完整大小处理）；返回时会被改写为实际写入的字节数。 |
| `apiVersion` | `uint32_t` | 已加载 Playback 的兼容 API 版本。 |
| `isRecording` | `uint8_t` | 正在录制时非零。 |
| `isRecordingPaused` | `uint8_t` | 录制已暂停时非零。 |
| `isReplayActive` | `uint8_t` | 处于回放会话中时非零。 |
| `isReplayPaused` | `uint8_t` | 回放已暂停时非零。 |
| `isExporting` | `uint8_t` | 正在导出视频时非零。 |
| `isPreviewing` | `uint8_t` | 正在预览时间轴时非零。 |
| `isFirstPersonFollow` | `uint8_t` | 画面呈现某个实体的第一人称视角时非零：跟随模式或第一人称相机关键帧，预览和导出时都有效。 |
| `isThirdPersonFollow` | `uint8_t` | 以第三人称视角跟随实体时非零。 |
| `isFreecam` | `uint8_t` | 处于自由视角时非零。 |
| `shouldShowModHud` | `uint8_t` | 应当显示 mod HUD 界面时非零。 |
| `isHideHudActive` | `uint8_t` | 隐藏 HUD 模式启用时非零。 |
| `hasReplayPartial` | `uint8_t` | `replayPartial` 有效时非零（当前版本 Playback 在预览和导出模式下均会发布；旧版本在导出模式下可能为 `0`，此时回退到游戏原生渲染 alpha）。 |
| `reserved0` | `uint8_t[4]` | 填充字节，调用前清零。 |
| `currentTick` | `int32_t` | 编辑器播放头所在的 tick（非回放时为 `0`）。跳转时会立即跳到目标位置，并在预览冻结轨道期间继续前进。 |
| `totalTicks` | `int32_t` | 当前回放的总 tick 数。 |
| `replaySpeed` | `float` | 当前回放倍速。 |
| `replayPartial` | `float` | 当 `hasReplayPartial` 非零时表示 `[0.0, 1.0]` 内的帧内插值比例；按 `replaySpeed` 在每个 tick 内递增，暂停时保持不变。与 `replayClockTick`、`seekGeneration` 原子发布。 |
| `replayTimeSeconds` | `double` | 编辑器播放头时间（秒）；视频导出期间不平滑。 |
| `followedActorRuntimeId` | `int64_t` | 当前画面所呈现视角的实体运行时 ID（跟随模式或相机关键帧的对象，预览和导出时都有效）；自由视角时为 0。 |
| `recordedPlayerRuntimeId` | `int64_t` | 录制玩家在回放世界中的实体运行时 ID。 |
| `seekGeneration` | `uint64_t` | 在回放开始、回放结束、触发快照重载的跳转（所有向后跳转和部分长距离向前跳转）以及批量追赶结束时递增；短距离向前跳转不会递增。与 `replayClockTick`、`replayPartial` 原子发布。 |
| `replayClockTick` | `int64_t` | 回放世界时钟 tick，与 `replayPartial`、`seekGeneration` 原子发布。渲染出的实体姿态位于 `(replayClockTick - 1) + partial`。 |
| `isCatchingUp` | `uint8_t` | Playback 正在快速重放自定义包和记录以追赶跳转目标时非零（包括应用快照以及回放加载时的初始快照）。此时应跳过一次性效果。在 `onRecord` 中与 `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` 标志一致。该字段位于偏移 80 字节处；仅支持 80 字节旧结构的 Playback 会返回 `structSize == 80` 且不会写入此字段。 |
| `reserved1` | `uint8_t[7]` | 填充字节，调用前清零。 |

### `playback_compat_register_channel`

```c
uint32_t playback_compat_register_channel(
    char const* name,
    uint32_t version,
    PlaybackModDataCallbacks const* callbacks
);
```

注册一个具名通道并返回非零句柄。

- `name`：以 NUL 结尾的 UTF-8 通道名，不能为空且长度不得超过 `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH`（64）字节。
- `version`：调用方自定义的数据格式版本号，会随该通道写入的每条记录一起保存。
- `callbacks`：必须非 `NULL`。调用前将 `PlaybackModDataCallbacks` 清零，设置 `structSize = sizeof(PlaybackModDataCallbacks)`（至少需覆盖到 `onRecord` 字段）且 `reserved0 = 0`。`onRecord` 和 `onReset` 各自都可以为 `NULL`，为 `NULL` 时跳过对应投递或重置通知。
- 当 `name` 为 `NULL`、为空、超过 64 字节或已被注册，或 `callbacks` 为 `NULL` / `structSize` 不足时，返回 `0`。

#### `PlaybackModDataCallbacks` 字段

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `structSize` | `uint32_t` | 调用方结构体大小（`sizeof(PlaybackModDataCallbacks)`），至少需覆盖到 `onRecord`。 |
| `reserved0` | `uint32_t` | 必须为 `0`。 |
| `userData` | `void*` | 原样传回 `onRecord` 和 `onReset` 的不透明指针。 |
| `onRecord` | `PlaybackModDataRecordFn` | 可选（为 `NULL` 时跳过记录投递）。Playback 向通道投递记录时调用。 |
| `onReset` | `PlaybackModDataResetFn` | 可选（为 `NULL` 时跳过重置通知）。此前投递的记录不再有效时调用。 |

### `playback_compat_unregister_channel`

```c
void playback_compat_unregister_channel(uint32_t channel);
```

注销 `playback_compat_register_channel` 返回的通道句柄。传入 `0` 为空操作。

- Playback 会按投递批次快照回调列表。如果在某个回调内部注销了另一个通道（或释放了其 `userData`），该通道在当前批次剩余部分仍可能被调用。不要在 `onRecord` 或 `onReset` 回调内注销或销毁通道。
- Playback 不会销毁其通道注册表，因此在进程退出或静态对象析构期间调用 `playback_compat_unregister_channel` 是安全的。

### `playback_compat_write`

```c
bool playback_compat_write(
    uint32_t channel,
    int64_t actorRuntimeId,
    void const* data,
    uint32_t size
);
```

向当前录制的 tick 追加一条记录。在客户端第 `N` 个 tick 且在 Playback 的 tick 末尾刷新之前写入的记录归属 tick `N`；在刷新之后的渲染帧中写入的记录归属 tick `N + 1`。

- `channel`：`playback_compat_register_channel` 返回的非零句柄。
- `actorRuntimeId`：该记录所属实体在实时游戏中的运行时 ID，全局数据传 `0`。只有本地录制玩家的运行时 ID 会在回放时被改写为 `recordedPlayerRuntimeId`；非玩家实体（其他玩家、生物、掉落物、投射物等）因为 Playback 重放原始生成包，在回放及快照重载后仍保持原运行时 ID，除非服务端重新生成该实体并分配了新 ID。`data` 负载内部的 ID 永远不会被改写：不要把本地玩家的运行时 ID 放进负载；若负载需引用其他实体，请存储其 `ActorUniqueID`。
- `data`：指向 `size` 字节负载的指针。仅当 `size == 0` 时允许为 `NULL`。
- `size`：负载字节长度，不得超过 `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE`（16384）。
- 在以下情况返回 `false`：当前未在录制、录制已暂停、`channel` 无效、`size > 0` 但 `data` 为 `NULL`、`size` 超过 16384 字节，或当前 tick 待刷新队列已满 4096 条记录。

## 回调签名与 `PlaybackModDataRecord`

```c
typedef void (*PlaybackModDataRecordFn)(void* userData, PlaybackModDataRecord const* record);
typedef void (*PlaybackModDataResetFn)(void* userData);
```

投递与重置规则：

- tick `N` 的记录在 `replayClockTick` 推进到 `N + 1` 之前投递。
- 不重载快照的向前跳转：不调用 `onReset`；`tick < target` 的记录带有 `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` 标志投递，`tick == target` 的记录按普通记录（不带该标志）投递。
- 向后跳转或触发快照重载的向前跳转：先调用 `onReset`，再以 `PLAYBACK_MOD_DATA_FLAG_CATCH_UP` 标志投递 `tick < target` 的记录，`tick == target` 的记录按普通记录投递。
- 回放加载和回放结束时也会调用 `onReset`。
- 若投递发生时通道尚未注册，相关记录会被跳过，直到下一次向后跳转重建时才会再次投递。

#### `PlaybackModDataRecord` 字段

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `structSize` | `uint32_t` | Playback 提供的结构体字节大小。 |
| `flags` | `uint32_t` | 位掩码。跳转追赶 `tick < target` 的记录会置位 `PLAYBACK_MOD_DATA_FLAG_CATCH_UP`（`0x1u`）；此时应跳过音效等一次性效果。 |
| `tick` | `int64_t` | 该记录录制时的 tick。在 tick `N` 录制的状态从 `N` 起生效。 |
| `actorRuntimeId` | `int64_t` | 回放世界中的实体运行时 ID。本地录制玩家的记录使用 `recordedPlayerRuntimeId`；非玩家实体保持原运行时 ID（包括快照重载后），除非服务端重新生成了该实体。负载字节内容永不改写。 |
| `channelVersion` | `uint32_t` | 写入该记录时传给 `playback_compat_register_channel` 的格式版本号。 |
| `size` | `uint32_t` | 负载字节长度。 |
| `data` | `uint8_t const*` | 负载字节指针（`size == 0` 时为 `NULL`）。 |

## `structSize` 与 `apiVersion` 规则

- **调用方提供的结构体（`PlaybackCompatState`、`PlaybackModDataCallbacks`）**：调用前清零整个结构体，设置 `structSize = sizeof(Struct)`，并将保留字段（`reserved0`、`reserved1`）保持为 `0`。`playback_get_compat_state` 将 `structSize == 0` 视为完整大小，并在返回时把实际写入的字节数回写到 `structSize`。`playback_compat_register_channel` 要求 `callbacks->structSize` 至少覆盖到 `onRecord`。
- **Playback 提供的结构体（`PlaybackModDataRecord`）**：读取字段前检查 `record != NULL` 且 `record->structSize >= sizeof(PlaybackModDataRecord)`（或覆盖到你访问的最后一个字段末尾）。
- **`apiVersion`**：`PLAYBACK_COMPAT_API_VERSION` 为 `1u`。`playback_get_compat_api_version()` 和 `PlaybackCompatState.apiVersion` 返回已加载 DLL 的兼容 API 版本。

## 所有权与生命周期

- **`playback_compat_write`**：Playback 在返回前会复制 `data[0..size)`。调用方拥有缓冲区，调用返回后即可释放或复用。
- **`playback_compat_register_channel`**：Playback 在调用期间复制 `name` 字符串和 `PlaybackModDataCallbacks` 结构体。`userData` 按值保存，必须至少有效到 `playback_compat_unregister_channel` 返回（且不能在正在执行的回调批次内释放，因此禁止在回调内注销）。
- **`onRecord` 回调**：`record` 和 `record->data[0..record->size)` 均为借用指针，仅在 `onRecord` 调用期间有效。如需长期保留数据，请在回调返回前自行复制。

## 线程模型

所有导出函数只能在 Minecraft 客户端线程上调用，包括运行在客户端线程上的渲染钩子，但不包括后台渲染线程或工作线程。Playback 也只在 Minecraft 客户端线程上调用 `onRecord` 和 `onReset`。

不要让异常或 panic 跨过 `onRecord` 或 `onReset` 边界传播到 `playback.dll`。

## 仅追加兼容性承诺

在 `PLAYBACK_COMPAT_API_VERSION == 1` 内：

- 现有结构体字段的布局、类型、偏移和语义不会改变。
- 新字段只会追加到结构体末尾，并通过 `structSize` 区分可用范围。
- 现有导出函数的签名不会改变；新功能以新增导出符号的形式提供，由 `GetProcAddress` 检测。
- 用旧头文件编译的调用方传入较小的 `structSize`，只接收它认识的前缀字段；用新头文件编译的调用方运行在旧 `playback.dll` 上时，通过 `structSize` 和 `GetProcAddress` 返回的 `NULL` 识别能力边界。
