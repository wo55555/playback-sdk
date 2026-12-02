[English](abi.md) | 简体中文

# C ABI 参考（V1）

本文档规定 `include/playback/sdk/abi.h` 中声明的 V1 C ABI，面向不经过 C++ 封装、直接从 C、Rust 或其他语言调用 Playback 的开发者。`dist/playback_sdk.hpp` 原样内联了 `abi.h`（由 `scripts/generate_single_header.py` 生成并由单元测试校验一致性）。

## 运行时加载 Playback

不要在编译期链接 `playback.dll` 或 `libplayback.so`。Playback 是可选运行时依赖，仅暴露一个 C 入口点：`playback_acquire_api`。

### Windows（`playback.dll`）

1. 调用 `GetModuleHandleW(L"playback.dll")`。如果返回 `NULL`，表示 Playback 未加载。
2. 用 `GetProcAddress` 解析 `playback_acquire_api`。
3. 调用 `playback_acquire_api(PLAYBACK_API_VERSION)`。
4. 校验 `api != NULL && api->apiVersion == PLAYBACK_API_VERSION && api->structSize >= sizeof(PlaybackApiV1)`，并确认所有需要的函数指针非 `NULL`。

### Android / Linux（`libplayback.so`）

1. 调用 `dlopen("libplayback.so", RTLD_NOLOAD | RTLD_LAZY)`。如果返回 `NULL`，表示 Playback 未加载。
2. 用 `dlsym(handle, "playback_acquire_api")` 解析入口函数。
3. 调用 `playback_acquire_api(PLAYBACK_API_VERSION)` 并校验返回的 `PlaybackApiV1 const*`。
4. 调用 `dlclose(handle)` 释放 `RTLD_NOLOAD` 增加的引用计数。

## 常量

| 宏 | 值 | 说明 |
| --- | --- | --- |
| `PLAYBACK_API_VERSION` | `1u` | 传给 `playback_acquire_api` 的 V1 ABI 版本号。 |
| `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` | `64u` | 通道名最大字节长度（不含结尾 NUL 字节）。 |
| `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` | `16384u` | 单条记录负载的最大字节数。 |

## 唯一导出入口点

```c
PLAYBACK_API PlaybackApiV1 const* playback_acquire_api(uint32_t requestedVersion);
```

当 `requestedVersion == PLAYBACK_API_VERSION` 时返回静态不可变的 `PlaybackApiV1` 函数表指针；版本不支持时返回 `NULL`。

### `PlaybackApiV1`

```c
typedef struct PlaybackApiV1 {
    uint32_t structSize;
    uint32_t apiVersion;
    bool     (*getState)(PlaybackState* outState);
    uint32_t (*registerChannel)(PlaybackChannelDesc const* desc);
    void     (*unregisterChannel)(uint32_t channelHandle);
    bool     (*writeRecord)(uint32_t channelHandle, int64_t actorRuntimeId, void const* data, uint32_t size);
} PlaybackApiV1;
```

- **`getState`**：向 `outState` 拷贝最多 `outState->structSize` 字节的当前状态，并将实际写入字节数回写到 `outState->structSize`。调用前请清零 `*outState` 并设置 `outState->structSize = sizeof(PlaybackState)`（传 `0` 按完整大小处理）。**线程安全**（无锁 seqlock）。
- **`registerChannel`**：在客户端线程注册通道。返回非零句柄；输入非法（`desc == NULL`、`structSize` 过小、`reserved0 != 0`、非法 `kind`、通道名为空或超过 64 字节）或重名时返回 `0`。若在活跃回放期间注册 `PLAYBACK_CHANNEL_STATE` 通道，Playback 可能立即以 `PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP` 补发当前活跃状态。
- **`unregisterChannel`**：在客户端线程注销已注册句柄。禁止在 `onRecord` / `onReset` 回调中调用，进程退出或 Playback 已卸载时不得调用。
- **`writeRecord`**：在客户端线程向当前录制 tick 追加一条记录。传入实时实体运行时 ID（全局数据传 `0`）。未录制、录制暂停、句柄无效、`size > 16384` 或 `size > 0 && data == NULL` 时返回 `false`。

## 枚举与结构体

### `PlaybackStateFlags`

| 标志位 | 值 | 说明 |
| --- | --- | --- |
| `PLAYBACK_STATE_NONE` | `0u` | 无标志位。 |
| `PLAYBACK_STATE_RECORDING` | `1u << 0` | 正在录制。 |
| `PLAYBACK_STATE_RECORDING_PAUSED` | `1u << 1` | 录制已暂停。 |
| `PLAYBACK_STATE_REPLAY_ACTIVE` | `1u << 2` | 回放会话活跃中。 |
| `PLAYBACK_STATE_REPLAY_PAUSED` | `1u << 3` | 回放已暂停。 |
| `PLAYBACK_STATE_EXPORTING` | `1u << 4` | 正在导出视频。 |
| `PLAYBACK_STATE_PREVIEWING` | `1u << 5` | 正在预览时间轴。 |
| `PLAYBACK_STATE_SHOW_MOD_HUD` | `1u << 6` | 应当显示 mod HUD 界面。 |
| `PLAYBACK_STATE_HIDE_HUD_ACTIVE` | `1u << 7` | 隐藏 HUD 模式已启用。 |
| `PLAYBACK_STATE_HAS_TICK_ALPHA` | `1u << 8` | `tickAlpha` 包含有效的 `[0, 1)` 子 tick 插值比例。 |
| `PLAYBACK_STATE_CATCHING_UP` | `1u << 9` | 正在跳转追赶重建状态，应跳过一次性效果。 |

### `PlaybackCameraMode`

| 值 | 枚举项 | 说明 |
| --- | --- | --- |
| `0u` | `PLAYBACK_CAMERA_NONE` | 未处于回放相机模式。 |
| `1u` | `PLAYBACK_CAMERA_FREECAM` | 自由视角。 |
| `2u` | `PLAYBACK_CAMERA_FIRST_PERSON` | 第一人称视角跟随。 |
| `3u` | `PLAYBACK_CAMERA_THIRD_PERSON` | 第三人称视角跟随。 |

### `PlaybackState`（72 字节，零填充）

| 偏移 | 大小 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- | --- |
| `0` | `4` | `structSize` | `uint32_t` | 调用方结构体大小（`0` 按完整大小处理）；返回时回写实际写入字节数。 |
| `4` | `4` | `apiVersion` | `uint32_t` | ABI 版本（`1u`）。 |
| `8` | `4` | `flags` | `uint32_t` | `PlaybackStateFlags` 位掩码。 |
| `12` | `4` | `cameraMode` | `uint32_t` | `PlaybackCameraMode` 枚举值。 |
| `16` | `4` | `playheadTick` | `int32_t` | 编辑器播放头 tick（非回放时为 `0`）。 |
| `20` | `4` | `totalTicks` | `int32_t` | 录像总 tick 数（非回放时为 `0`）。 |
| `24` | `4` | `replaySpeed` | `float` | 当前有效回放倍速。 |
| `28` | `4` | `tickAlpha` | `float` | `[0, 1)` 内的帧内插值比例；`HAS_TICK_ALPHA` 置位时有效。 |
| `32` | `8` | `replayTimeSeconds` | `double` | 播放头时间（秒）。 |
| `40` | `8` | `worldTick` | `int64_t` | 与 `tickAlpha` 配对的世界模拟 tick。 |
| `48` | `8` | `followedActorRuntimeId` | `int64_t` | 当前跟随的实体运行时 ID（无则为 `0`）。 |
| `56` | `8` | `recordedPlayerRuntimeId` | `int64_t` | 本地录制玩家在回放世界中的实体运行时 ID（非回放时为 `0`）。 |
| `64` | `8` | `seekGeneration` | `uint64_t` | 每次跳转、重启或退出回放单调递增的代数。 |

### `PlaybackChannelKind` 与 `PlaybackRecordFlags`

- **`PLAYBACK_CHANNEL_STATE`（`0u`）**：在每个回放分块边界为每个 `(channel, actor)` 拍摄最新负载快照，并在通道晚加入时以 `PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP` 补发。
- **`PLAYBACK_CHANNEL_EVENT`（`1u`）**：边沿触发的一次性事件；不在分块边界快照，也不在晚加入时补发。
- **`PLAYBACK_RECORD_NONE`（`0u`）**：常规回放投递。
- **`PLAYBACK_RECORD_CATCH_UP`（`1u << 0`）**：跳转快进追赶期间投递；应跳过一次性效果。
- **`PLAYBACK_RECORD_BASELINE`（`1u << 1`）**：来自分块边界状态基线快照或晚加入补发。

### `PlaybackRecord` 与 `PlaybackChannelDesc`

```c
typedef struct PlaybackRecord {
    uint32_t       structSize;
    uint32_t       flags;          /* PlaybackRecordFlags 位掩码 */
    int64_t        tick;           /* 录制的世界 tick（基线快照为分块起始 tick） */
    int64_t        actorRuntimeId; /* 回放世界实体运行时 ID；全局记录为 0 */
    uint32_t       channelVersion; /* 写入方格式版本号 */
    uint32_t       size;           /* 负载字节长度 */
    uint8_t const* data;           /* 负载指针（size == 0 时可为 NULL） */
} PlaybackRecord;

typedef void (*PlaybackRecordFn)(void* userData, PlaybackRecord const* record);
typedef void (*PlaybackResetFn)(void* userData);

typedef struct PlaybackChannelDesc {
    uint32_t         structSize;
    uint32_t         kind;      /* PlaybackChannelKind */
    uint32_t         version;   /* 写入方格式版本号 */
    uint32_t         reserved0; /* 必须为 0 */
    char const*      name;      /* UTF-8，1..PLAYBACK_MOD_DATA_MAX_NAME_LENGTH 字节 */
    void*            userData;
    PlaybackRecordFn onRecord;
    PlaybackResetFn  onReset;
} PlaybackChannelDesc;
```

## 所有权、生命周期与线程模型

- **`writeRecord`**：Playback 在返回前复制 `data[0..size)`。
- **`registerChannel`**：Playback 在调用期间复制 `name` 与描述符内容。`userData` 必须至少有效至 `unregisterChannel` 返回。
- **`onRecord`**：`record` 与 `record->data[0..record->size)` 仅在回调期间有效。
- **线程模型**：`getState` 线程安全（无锁 seqlock）。`registerChannel`、`unregisterChannel`、`writeRecord`、`onRecord` 与 `onReset` 仅在 Minecraft 客户端线程运行。
- **禁止异常穿透**：绝不允许 C++ 异常或 panic 跨过 `onRecord` 或 `onReset` 边界传播进 Playback。

## 仅追加兼容性承诺

在 `PLAYBACK_API_VERSION == 1` 内：

- 现有结构体字段的布局、偏移、类型与语义不变。
- 新字段仅追加至结构体末尾，并通过 `structSize` 门控。
- 现有 `PlaybackApiV1` 函数签名不变；未来扩展通过 `PlaybackApiV1::structSize` 追加新函数指针，或向 `playback_acquire_api` 传入更高版本号。
