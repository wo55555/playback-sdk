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
| `PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` | `64u` | 通道名最大 UTF-8 字节长度（不含结尾 NUL 字节）。 |
| `PLAYBACK_MOD_DATA_MAX_RECORD_SIZE` | `16384u` | 单条记录负载的最大字节数。 |

## 唯一导出入口点

```c
PLAYBACK_API PlaybackApiV1 const* playback_acquire_api(uint32_t requestedVersion);
```

当 `requestedVersion == PLAYBACK_API_VERSION` 时返回静态不可变的 `PlaybackApiV1` 函数表指针；版本不支持时返回 `NULL`。返回的表归 Playback 所有，在 Playback 卸载前始终有效。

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

- **`getState`**：将当前 Playback 状态的一致快照拷贝到 `outState`。
  - **线程安全**（无锁 seqlock），可在任意线程调用。
  - 调用前请清零 `*outState` 并设置 `outState->structSize = sizeof(PlaybackState)`（传 `outState->structSize == 0` 也会按完整 `sizeof(PlaybackState)` 处理）。
  - 拷贝 `min(callerSize, sizeof(PlaybackState), playbackSupportedSize)` 字节，并将实际写入字节数回写到 `outState->structSize`。
  - 若 `outState` 为 `NULL`，或非零的 `outState->structSize` 小于头部所需大小，则返回 `false`。
- **`registerChannel`**：仅在**客户端线程**注册 mod 数据通道。
  - 校验 `desc != NULL`、`desc->structSize >= sizeof(PlaybackChannelDesc)`、`desc->reserved0 == 0`、合法的 `desc->kind`、对 `desc->name` 做严格 UTF-8 校验（`1..PLAYBACK_MOD_DATA_MAX_NAME_LENGTH` 字节，即 1..64 字节；非法 UTF-8 会被拒绝），以及通道名在所有活跃通道中的唯一性。
  - 成功返回非零通道句柄；输入非法或重名时返回 `0`。
  - **晚加入追赶补发**：若在回放活跃期间注册 `PLAYBACK_CHANNEL_STATE` 通道，Playback 会在 `registerChannel` 返回句柄前，在 `PLAYBACK_STATE_CATCHING_UP` 置位的情况下，同步向 `desc->onRecord` 投递所有当前活跃状态条目（标志为 `PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP`）。对于这些晚加入补发记录，`record->tick` 为该状态**最后一次写入时的 tick**（未必是分块起始 tick）。
  - Playback 会在内部拷贝 `desc->name`；调用方须确保 `desc->userData` 在 `unregisterChannel()` 返回前保持有效。严禁异常穿透 C ABI 边界。
- **`unregisterChannel`**：仅在**客户端线程**注销已注册通道句柄。
  - 传入 `0` 或未知句柄为空操作。
  - 返回后，Playback 不再调用该通道的任何回调。
  - 禁止在 `onRecord` 或 `onReset` 回调中调用，进程退出期间或 Playback 卸载后也不得调用。
- **`writeRecord`**：仅在**客户端线程**向当前录制 tick 追加一条记录。
  - `actorRuntimeId`：实时实体运行时 ID（Playback 会将本地玩家重映射为其回放实体运行时 ID `recordedPlayerRuntimeId`），全局记录传 `0`。
  - `data` / `size`：负载字节（`size <= PLAYBACK_MOD_DATA_MAX_RECORD_SIZE`；仅当 `size == 0` 时 `data` 可为 `NULL`）。Playback 在返回前拷贝缓冲区。
  - 同一 tick 内对同一 `(channel, actor)` 的多次写入会**按写入顺序全部保留**；而 `PLAYBACK_CHANNEL_STATE` 通道在分块（chunk）边界拍摄的基线快照仅保留最新负载。
  - 若未处于活跃录制状态、录制已暂停（`PLAYBACK_STATE_RECORDING_PAUSED`）、句柄无效或参数非法（`size > 16384` 或 `size > 0 && data == NULL`），返回 `false`。

## 枚举与结构体

### `PlaybackStateFlags`

| 标志位 | 值 | 说明 |
| --- | --- | --- |
| `PLAYBACK_STATE_NONE` | `0u` | 无标志位激活。 |
| `PLAYBACK_STATE_RECORDING` | `1u << 0` | 录制会话活跃中。录制暂停期间该标志仍保持置位，请同时检查 `PLAYBACK_STATE_RECORDING_PAUSED`。 |
| `PLAYBACK_STATE_RECORDING_PAUSED` | `1u << 1` | 当前录制会话已暂停；置位期间 `writeRecord()` 会拒绝写入。 |
| `PLAYBACK_STATE_REPLAY_ACTIVE` | `1u << 2` | 回放会话已加载且活跃中（编辑器回放或视频导出）。 |
| `PLAYBACK_STATE_REPLAY_PAUSED` | `1u << 3` | 回放模拟播放当前已暂停。 |
| `PLAYBACK_STATE_EXPORTING` | `1u << 4` | 正在进行回放视频/帧导出。 |
| `PLAYBACK_STATE_PREVIEWING` | `1u << 5` | 回放编辑器相机/时间轴预览播放活跃中（区别于常规自由编辑回放）。 |
| `PLAYBACK_STATE_SHOW_MOD_HUD` | `1u << 6` | 应当渲染第三方 mod HUD 覆盖层。在非回放/导出时始终置位；回放期间仅在允许显示 mod HUD 时置位（例如第一人称相机且启用了 mod HUD）。 |
| `PLAYBACK_STATE_HIDE_HUD_ACTIVE` | `1u << 7` | 回放编辑器的“隐藏 HUD”开关已启用（独立于 `PLAYBACK_STATE_SHOW_MOD_HUD` 的视角规则）。 |
| `PLAYBACK_STATE_HAS_TICK_ALPHA` | `1u << 8` | `PlaybackState::tickAlpha` 包含当前帧有效的 `[0, 1)` 子 tick 插值比例。 |
| `PLAYBACK_STATE_CATCHING_UP` | `1u << 9` | 在跳转快进追赶期间 **以及** `registerChannel()` 内部的同步晚加入状态补发期间置位。消费方应跳过一次性效果（音效、粒子、屏幕闪光）。 |

#### `PLAYBACK_STATE_SHOW_MOD_HUD` 与 `PLAYBACK_STATE_HIDE_HUD_ACTIVE` 对照

大多数只需控制自身 HUD 显隐的 mod 只需检查 `PLAYBACK_STATE_SHOW_MOD_HUD`（或在 C++ 中调用 `State::shouldShowModHud()`）。

| 会话 / 相机状态 | `SHOW_MOD_HUD` | `HIDE_HUD_ACTIVE` | 建议行为 |
| --- | --- | --- | --- |
| 非回放与非导出状态（空闲 / 录制） | 置位（`1`） | 未置位（`0`） | 正常渲染 mod HUD。 |
| 回放第一人称视角、启用了 mod HUD 且未开启“隐藏 HUD” | 置位（`1`） | 未置位（`0`） | 渲染 mod HUD。 |
| 回放自由视角 / 第三人称，或回放设置禁用了 mod HUD | 未置位（`0`） | 未置位（`0`）或置位（`1`） | 隐藏 mod HUD。 |
| 回放 / 导出中开启了编辑器的“隐藏 HUD”开关 | 未置位（`0`） | 置位（`1`） | 隐藏 mod HUD；`HIDE_HUD_ACTIVE` 直接反映该开关状态。 |

### `PlaybackCameraMode`

| 值 | 枚举项 | 说明 |
| --- | --- | --- |
| `0u` | `PLAYBACK_CAMERA_NONE` | 未处于回放相机模式（非回放或未初始化）。 |
| `1u` | `PLAYBACK_CAMERA_FREECAM` | 自由视角回放编辑器相机。 |
| `2u` | `PLAYBACK_CAMERA_FIRST_PERSON` | 附着在 `followedActorRuntimeId` 上的第一人称相机。 |
| `3u` | `PLAYBACK_CAMERA_THIRD_PERSON` | 附着在 `followedActorRuntimeId` 上的第三人称相机。 |

### `PlaybackState`（72 字节，零填充）

| 偏移 | 大小 | 字段 | 类型 | 说明 |
| --- | --- | --- | --- | --- |
| `0` | `4` | `structSize` | `uint32_t` | 输入为调用方缓冲区大小（`0` 按 `sizeof(PlaybackState)` 处理）；输出回写实际拷贝字节数。 |
| `4` | `4` | `apiVersion` | `uint32_t` | Playback 填充的 API 版本号（`PLAYBACK_API_VERSION`，即 `1u`）。 |
| `8` | `4` | `flags` | `uint32_t` | `PlaybackStateFlags` 位掩码。 |
| `12` | `4` | `cameraMode` | `uint32_t` | 当前 `PlaybackCameraMode`（非回放时为 `PLAYBACK_CAMERA_NONE`）。 |
| `16` | `4` | `playheadTick` | `int32_t` | 0-based 编辑器时间轴 UI 播放头 tick（非回放时为 `0`）。 |
| `20` | `4` | `totalTicks` | `int32_t` | 已加载录像的总 tick 数（非回放时为 `0`）。 |
| `24` | `4` | `replaySpeed` | `float` | 当前有效回放倍速（非回放时为 `0.0f`）。 |
| `28` | `4` | `tickAlpha` | `float` | 与 `currentTick` 配对的 `[0, 1)` 子 tick 插值比例；`PLAYBACK_STATE_HAS_TICK_ALPHA` 置位时有效。 |
| `32` | `8` | `replayTimeSeconds` | `double` | 播放头位置，单位秒（非回放时为 `0.0`）。 |
| `40` | `8` | `currentTick` | `int64_t` | Playback 的 **0-based 时间轴 tick**（并非 Minecraft `Level::getTime()`）：录制时为已录制 tick 计数，回放时为与 `tickAlpha` 配对的回放模拟 tick（与 `PlaybackRecord::tick` 同坐标系），空闲时为 `0`。 |
| `48` | `8` | `followedActorRuntimeId` | `int64_t` | 回放相机当前跟随的实体在回放世界中的运行时 ID（非回放或无跟随时为 `0`）。 |
| `56` | `8` | `recordedPlayerRuntimeId` | `int64_t` | 本地录制玩家在回放世界中的运行时 ID（非回放或无记录时为 `0`）。 |
| `64` | `8` | `seekGeneration` | `uint64_t` | 每次跳转、重启或退出回放时单调递增；常规正向回放期间保持不变（可用于检测时间轴跳变）。 |

#### `playheadTick` 与 `currentTick` 对比

- **`playheadTick`**（`int32_t`）是回放编辑器进度条上的 **0-based 时间轴 UI 播放头位置**（非回放时为 `0`，录制期间同样为 `0`）。
- **`currentTick`**（`int64_t`）是 Playback 的 **0-based 模拟/录制时间轴 tick**（不是 Minecraft `Level::getTime()`），与 `PlaybackRecord::tick` 使用同一套坐标：
  - **录制期间**：等于已录制的 tick 计数（`0, 1, 2, ...`）。
  - **回放期间**：等于与 `tickAlpha` 配对用于帧间插值的回放模拟 tick（`currentTick + tickAlpha`）。
  - **空闲期间**：`0`。

#### 各会话状态下所有字段的精确取值

| 字段 | 空闲（Idle） | 录制（Recording） | 回放（Replay） |
| --- | --- | --- | --- |
| `structSize` | `72`（传入完整缓冲区时） | `72` | `72` |
| `apiVersion` | `1u` | `1u` | `1u` |
| `flags` | `PLAYBACK_STATE_SHOW_MOD_HUD` | `RECORDING` \| `SHOW_MOD_HUD`（可选 \| `RECORDING_PAUSED`） | `REPLAY_ACTIVE` \| 对应回放/HUD/alpha/catch-up 标志 |
| `cameraMode` | `PLAYBACK_CAMERA_NONE`（`0u`） | `PLAYBACK_CAMERA_NONE`（`0u`） | `FREECAM` / `FIRST_PERSON` / `THIRD_PERSON` |
| `playheadTick` | `0` | `0` | 0-based 编辑器时间轴 UI 播放头 |
| `totalTicks` | `0` | `0` | 已加载录像的总 tick 数 |
| `replaySpeed` | `0.0f` | `0.0f` | 当前有效回放倍速 |
| `tickAlpha` | `0.0f` | `0.0f` | `HAS_TICK_ALPHA` 置位时为 `[0, 1)`，否则为 `0.0f` |
| `replayTimeSeconds` | `0.0` | `0.0` | 播放头时间（秒） |
| `currentTick` | `0` | 已录制 tick 计数 | 与 `tickAlpha` 配对的回放模拟 tick |
| `followedActorRuntimeId` | `0` | `0` | 当前跟随实体的回放运行时 ID（无则为 `0`） |
| `recordedPlayerRuntimeId` | `0` | `0` | 本地录制玩家的回放运行时 ID（无则为 `0`） |
| `seekGeneration` | 保持不变（上次退出回放时递增） | 保持不变 | 跳转或重启回放时递增；正常正向播放期间不变 |

### `PlaybackChannelKind` 与 `PlaybackRecordFlags`

- **`PLAYBACK_CHANNEL_STATE`（`0u`）**：连续/保留型状态通道。Playback 会在每个回放分块边界为每个 `(channel, actor)` 拍摄最新负载快照，并在通道于回放中途注册（晚加入）时以 `PLAYBACK_RECORD_BASELINE | PLAYBACK_RECORD_CATCH_UP` 同步补发活跃状态。
- **`PLAYBACK_CHANNEL_EVENT`（`1u`）**：边沿触发的一次性事件通道（音效、粒子、冲击）；不在分块边界快照，也不在晚加入时补发。
- **`PLAYBACK_RECORD_NONE`（`0u`）**：常规正向回放投递。
- **`PLAYBACK_RECORD_CATCH_UP`（`1u << 0`）**：跳转快进追赶期间或晚加入状态补发期间投递；应跳过一次性效果。
- **`PLAYBACK_RECORD_BASELINE`（`1u << 1`）**：来自分块边界状态基线快照或晚加入状态补发。

### `PlaybackRecord` 与 `PlaybackChannelDesc`

```c
typedef struct PlaybackRecord {
    uint32_t       structSize;
    uint32_t       flags;          /* PlaybackRecordFlags 位掩码 */
    int64_t        tick;           /* 0-based Playback 时间轴 tick（与 PlaybackState::currentTick 同坐标系）：
                                      常规记录为录制 tick，分块基线快照为分块起始 tick，
                                      晚加入状态补发为最后一次写入时的 tick */
    int64_t        actorRuntimeId; /* 回放世界实体运行时 ID；全局记录为 0 */
    uint32_t       channelVersion; /* 写入方格式版本号 */
    uint32_t       size;           /* 负载字节长度（0..PLAYBACK_MOD_DATA_MAX_RECORD_SIZE） */
    uint8_t const* data;           /* 借用负载指针（size == 0 时可为 NULL） */
} PlaybackRecord;

typedef void (*PlaybackRecordFn)(void* userData, PlaybackRecord const* record);
typedef void (*PlaybackResetFn)(void* userData);

typedef struct PlaybackChannelDesc {
    uint32_t         structSize; /* 必须为 sizeof(PlaybackChannelDesc) */
    uint32_t         kind;       /* PlaybackChannelKind */
    uint32_t         version;    /* 写入方格式版本号 */
    uint32_t         reserved0;  /* 必须为 0 */
    char const*      name;       /* 以 NUL 结尾的合法 UTF-8，1..PLAYBACK_MOD_DATA_MAX_NAME_LENGTH 字节，唯一 */
    void*            userData;   /* 透传给 onRecord 与 onReset 的调用方指针 */
    PlaybackRecordFn onRecord;   /* 可选（只写通道可为 NULL） */
    PlaybackResetFn  onReset;    /* 可选（可为 NULL） */
} PlaybackChannelDesc;
```

## 所有权、生命周期与线程模型

- **`writeRecord`**：Playback 在返回前复制 `data[0..size)`。
- **`registerChannel`**：Playback 在调用期间内部复制 `name`。`userData` 必须至少有效至 `unregisterChannel` 返回。
- **`onRecord`**：`record` 与 `record->data[0..record->size)` 为借用指针，仅在回调期间有效；若需在回调外保留，请复制负载字节。
- **线程模型**：`getState` 线程安全（无锁 seqlock）。`registerChannel`、`unregisterChannel`、`writeRecord`、`onRecord` 与 `onReset` 仅在 Minecraft 客户端线程运行。
- **禁止异常穿透**：绝不允许 C++ 异常或 panic 跨过 `onRecord` 或 `onReset` 边界传播进 Playback。

## 仅追加兼容性承诺

在 `PLAYBACK_API_VERSION == 1` 内：

- 现有结构体字段的布局、偏移、类型与语义不变。
- 新字段仅追加至结构体末尾，并通过 `structSize` 门控。
- 现有 `PlaybackApiV1` 函数签名不变；未来扩展通过 `PlaybackApiV1::structSize` 追加新函数指针，或向 `playback_acquire_api` 传入更高版本号。
