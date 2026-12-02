[English](tutorial.md) | 简体中文

# 分步教程

本教程以一个客户端手电筒 mod 为例，从完全未接入 Playback 的原始代码（`step0`）出发，一步步加上追赶静默、录制、回放、帧间插值与数据格式版本迁移（`step5`）。

每一步都是 [examples/tutorial/](../examples/tutorial/) 下完整可编译的源文件，直接引入单头文件 `playback.hpp`，配合极简游戏桩 [game.hpp](../examples/tutorial/game.hpp) 运行。每一步都有对应的可运行测试目标（由 [tests/tutorial.cpp](../tests/tutorial.cpp) 构建）：

```bash
xmake run tutorial-step0   # 一直到 tutorial-step5
```

所有步骤都会跑同一段 10 tick 时间轴：手电筒在第 3 tick 打开、第 7 tick 关闭，同时包含本地玩家（`kLocal`，回放时对应 `kReplayPlayer`）和另一名由 `FlashlightPacket` 同步的玩家（`kRemote`）。

## Step 0：原始 mod

源码：[examples/tutorial/step0_original.cpp](../examples/tutorial/step0_original.cpp)。

本地玩家的手电筒是纯客户端状态（`gLocalOn`，按按键切换，从不发给服务端）；其他玩家的手电筒通过服务端下发的自定义包 `FlashlightPacket` 同步到 `gRemoteOn`。

```cpp
#include "game.hpp"

#include <unordered_map>

namespace {

bool gLocalOn = false;
std::unordered_map<game::ActorId, bool> gRemoteOn;

} // namespace

void onEnable() {}

void onKeyPress(game::Key key) {
    if (key == game::Key::Flashlight) {
        gLocalOn = !gLocalOn;
        game::playSound("flashlight.click", game::localPlayer());
    }
}

void onFlashlightPacket(game::FlashlightPacket const& packet) {
    gRemoteOn[packet.actor] = packet.on;
    game::playSound("flashlight.click", packet.actor);
}

void onClientTick() {}

void onRenderFrame(float /*frameAlpha*/) {
    for (game::ActorId const actor : game::players()) {
        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
        game::renderLight(actor, on);
    }
}
```

直接放进回放会发生什么问题：

- Playback 会自动录制自定义包 `FlashlightPacket`，所以其他玩家的灯光本来就能回放。
- 回放跳转时，Playback 会一口气重放目标时间之前的自定义包来重建状态，`onFlashlightPacket` 会把一路上的开关音效全在瞬间播出来。
- 本地玩家的开关从未走网络包，Playback 完全看不到它。

**本步之后的回放效果：** 其他玩家的灯光依靠录制的自定义包正常回放；录制玩家自己的灯一直不亮；跳转时会把目标位置之前的所有开关音效一次性全播出来。

**如何验证（`xmake run tutorial-step0`）：** 检查未安装 Playback 时实时游戏正常、录制阶段没有写入任何记录、回放时 `kRemote` 的灯和音效正常而 `kReplayPlayer` 始终熄灭且无声，以及向后跳转时会重播 `kRemote` 的开关音效。

## Step 1：引入 SDK

源码：[examples/tutorial/step1_dependency.cpp](../examples/tutorial/step1_dependency.cpp)。

把 `include/playback/sdk/playback.hpp` 复制到 mod 源码目录（它内嵌了 C ABI，只需这一个文件）并包含它：

```diff
 #include "game.hpp"
+#include "playback.hpp" // step 1
 
 #include <unordered_map>
```

在 mod 的 LeviLamina `manifest.json` 中把 Playback 声明为可选依赖：

```json
{
    "name": "flashlight",
    "entry": "flashlight.dll",
    "version": "1.0.0",
    "type": "native",
    "platform": "client",
    "optionalDependencies": [{ "name": "playback" }]
}
```

原因：在 `optionalDependencies` 中声明 `"playback"` 可以让已安装的 Playback 优先加载，同时未安装 Playback 时你的 mod 仍能照常加载。不需要链接 `playback.dll`，玩家也无需下载 SDK。

**本步之后的回放效果：** 无论是否安装 Playback，行为都与原始 mod 完全一致。

**如何验证（`xmake run tutorial-step1`）：** 在引入 `playback.hpp` 后运行与 step 0 相同的断言，确认未加载 Playback 时 `playback::sdk::state()` 返回 `std::nullopt`，实时玩法不受影响。

## Step 2：在跳转追赶时静默一次性效果

源码：[examples/tutorial/step2_catch_up.cpp](../examples/tutorial/step2_catch_up.cpp)。

在 `onFlashlightPacket` 中用 `!playback::sdk::isCatchingUp()` 包住音效播放：

```diff
 void onFlashlightPacket(game::FlashlightPacket const& packet) {
     gRemoteOn[packet.actor] = packet.on;
-    game::playSound("flashlight.click", packet.actor);
+    if (!playback::sdk::isCatchingUp()) { // step 2: false without Playback
+        game::playSound("flashlight.click", packet.actor);
+    }
 }
```

原因：跳转以及回放加载初始快照期间，Playback 会快速重放录制的自定义包并把 `isCatchingUp()` 置为 `true`。`gRemoteOn[packet.actor] = packet.on` 仍然照常执行以恢复状态，但音效、粒子、界面弹窗等一次性效果会被跳过。未安装 Playback 时，`isCatchingUp()` 恒为 `false`。

如果你的 mod 没有纯客户端状态，改到这里就够了。

**本步之后的回放效果：** 跳转后其他玩家的灯光依然能正确恢复，但不再乱响开关音效。

**如何验证（`xmake run tutorial-step2`）：** 模拟向后跳转到第 5 tick（期间设置 `fake.state().isCatchingUp = true`），检查 `kRemote` 的灯已恢复点亮，同时 `clicks(kRemote)` 为 `0`。

## Step 3：录制本地玩家的灯光

源码：[examples/tutorial/step3_record.cpp](../examples/tutorial/step3_record.cpp)。

定义记录结构体 `Light`，特化 `playback::sdk::Codec<Light>`，声明一个静态 `Channel<Light>`，并在每个客户端 tick 录制期间写入本地灯光状态：

```diff
 namespace {
 
+// step 3: what one record holds.
+struct Light {
+    bool on = false;
+};
+
+} // namespace
+
+// step 3: how a record is stored. Keep the byte layout fixed once released (step 5 shows how to extend it).
+template <>
+struct playback::sdk::Codec<Light> {
+    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
+    static bool read(Reader& r, Light& v) {
+        v.on = r.getBool();
+        return r.ok();
+    }
+};
+
+namespace {
+
 bool gLocalOn = false;
 std::unordered_map<game::ActorId, bool> gRemoteOn;
 
+// step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
+playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1};
+
 } // namespace
```

```diff
-void onClientTick() {}
+void onClientTick() {
+    // step 3: one state() call per tick. It also registers gLightChannel, which must happen before a
+    // replay starts for records to be delivered. Without Playback it returns nullopt.
+    auto const pb = playback::sdk::state();
+    // step 3: write every tick. Writing only on change is not simpler: it also needs a write when a
+    // recording starts or resumes, or a replay of that recording has no value until the next toggle.
+    // One byte per tick is cheap; for large state, write on change plus at recording start.
+    if (pb && pb->isRecording) {
+        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
+    }
+}
```

原因：

- 静态 `Channel` 是安全的：构造函数不会调用 `playback.dll`，首次使用（包括调用 `state()`）时自动注册，进程退出时析构函数会自动跳过注销。
- 每 tick 调用一次 `state()` 可以确保 `gLightChannel` 在回放开始前就完成注册，即使本次会话只回放不录制也能收到记录。
- 写入时传入 `game::localPlayer()`，Playback 会在保存时把它映射为回放世界里的 `recordedPlayerRuntimeId`。
- 1 字节的记录每 tick 写入开销极小，也不必额外处理“录制刚开始时补写初始值”；如果单条状态较大，则改为仅在变化时和录制开始时写入（参见 [examples/flashlight/Flashlight.hpp](../examples/flashlight/Flashlight.hpp)）。

**本步之后的回放效果：** 录像文件里现在每个 tick 都保存了本地玩家的灯光状态，但回放画面里还不会显示它。

**如何验证（`xmake run tutorial-step3`）：** 检查 `fake.writes()` 录下了 10 条记录（tick 0 到 9），每条的实体 ID 都已映射为 `kReplayPlayer`，且解码值与 `kTimeline[tick]` 一致；回放时 `kReplayPlayer` 仍保持熄灭且无声。

## Step 4：在回放中渲染灯光并重播音效

源码：[examples/tutorial/step4_replay.cpp](../examples/tutorial/step4_replay.cpp)。

在定义通道时直接传入 `.onRecord` 回调，在开关状态变化时重播音效，并在 `onRenderFrame` 中调用 `gLightChannel.sample()` 读取回放状态：

```diff
 // step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
-playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1};
-
+playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1, {
+    // step 4: replay the recorded player's click. A seek redelivers many records at once as catch-up; no sound for those.
+    .onRecord = [](playback::sdk::Record<Light> const& rec) {
+        auto const prev = gLightChannel.latest(rec.actor, rec.tick - 1);
+        if (!rec.catchUp && prev && prev->value.on != rec.value.on) {
+            game::playSound("flashlight.click", rec.actor);
+        }
+    },
+}};
 } // namespace
```

```diff
-void onRenderFrame(float /*frameAlpha*/) {
+void onRenderFrame(float frameAlpha) {
+    auto const pb = playback::sdk::state(); // step 4
     for (game::ActorId const actor : game::players()) {
-        bool const on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
+        bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
+        // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
+        if (pb && pb->isReplayActive) {
+            if (auto const s = gLightChannel.sample(actor, playback::sdk::replayTick(*pb, frameAlpha))) {
+                on = s->current.value.on;
+            }
+        }
         game::renderLight(actor, on);
     }
 }
```

原因：

- 在通道定义处传入 `.onRecord` 可以避开静态初始化顺序问题。通道会先把记录存入内置存储再触发 `onRecord`，因此用 `gLightChannel.latest(rec.actor, rec.tick - 1)` 就能和上一 tick 对比，只在非追赶状态且开关变化时播音效。
- 对没有通道记录的实体（例如由 `FlashlightPacket` 驱动的其他玩家），`sample(actor, replayTick(*pb, frameAlpha))` 返回 `std::nullopt`，它们继续沿用 `gRemoteOn`；对 `kReplayPlayer`，则取 `s->current.value.on`。
- 向后跳转时，Playback 会先重置通道（自动清空内置存储），再以 `rec.catchUp == true` 重新投递目标之前的记录。只要 mod 只从通道内置存储读状态，就不需要自己写 `onReset` 清理逻辑。

**本步之后的回放效果：** 录制玩家的灯光和开关音效都能正常回放；向后跳转时状态会静默重建，mod 无需手动清理任何数据。

**如何验证（`xmake run tutorial-step4`）：** 通过 `fake.advanceTick()` 逐 tick 推进回放，检查 `kReplayPlayer` 在 10 个 tick 中的亮灭完全匹配 `kTimeline`、正常回放播放 2 次音效、`fake.reset()` 清空旧记录，以及追赶投递后第 5 tick（亮）和第 8 tick（灭）状态准确恢复且音效次数为 `0`。

## Step 5：帧间平滑插值与格式版本升级

源码：[examples/tutorial/step5_advanced.cpp](../examples/tutorial/step5_advanced.cpp)。

现在让手电筒开启后每 tick 衰减 `0.1f` 亮度直到 `0.2f`。在 `Light` 中加入 `brightness`，把通道版本升为 `2`，将 `Codec<Light>::read` 改为带 `uint32_t version` 参数的三参版本以兼容旧 v1 录像，并在渲染时用 `std::lerp` 从 `s->previous` 过渡到 `s->current`：

```diff
 #include "game.hpp"
 #include "playback.hpp" // step 1
 
+#include <algorithm>
+#include <cmath>
+#include <cstdint>
 #include <unordered_map>
```

```diff
 // step 3: what one record holds.
 struct Light {
     bool on = false;
+    float brightness = 1.0f; // step 5: added in channel version 2
 };
 
 } // namespace
 
 // step 3: how a record is stored. Keep the byte layout fixed once released (step 5 shows how to extend it).
 template <>
 struct playback::sdk::Codec<Light> {
-    static void write(Writer& w, Light const& v) { w.putBool(v.on); }
-    static bool read(Reader& r, Light& v) {
+    static void write(Writer& w, Light const& v) {
+        w.putBool(v.on);
+        w.putF32(v.brightness); // step 5
+    }
+    // step 5: the version parameter makes the channel accept records of every version, not only its own.
+    static bool read(Reader& r, Light& v, uint32_t version) {
         v.on = r.getBool();
+        v.brightness = version >= 2 ? r.getF32() : 1.0f; // step 5: version 1 records have no brightness
         return r.ok();
     }
 };
 
 namespace {
 
 bool gLocalOn = false;
+float gLocalBrightness = 1.0f; // step 5
 std::unordered_map<game::ActorId, bool> gRemoteOn;
 
 // step 3: a static channel is safe; it registers itself on first use and needs no cleanup.
-playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 1, {
+playback::sdk::Channel<Light> gLightChannel{"flashlight:light", 2, { // step 5: version 2
```

```diff
 void onKeyPress(game::Key key) {
     if (key == game::Key::Flashlight) {
         gLocalOn = !gLocalOn;
+        gLocalBrightness = 1.0f; // step 5
         game::playSound("flashlight.click", game::localPlayer());
     }
 }
 
+// step 5: other players need no channel: Playback replays FlashlightPacket to this handler.
+// Write them to the channel too only if they had state the packet does not carry.
 void onFlashlightPacket(game::FlashlightPacket const& packet) {
```

```diff
 void onClientTick() {
+    if (gLocalOn) {
+        gLocalBrightness = (std::max)(0.2f, gLocalBrightness - 0.1f); // step 5: the beam fades while on
+    }
     // step 3: one state() call per tick. It also registers gLightChannel, which must happen before a
     // replay starts for records to be delivered. Without Playback it returns nullopt.
     auto const pb = playback::sdk::state();
     // step 3: write every tick. Writing only on change is not simpler: it also needs a write when a
     // recording starts or resumes, or a replay of that recording has no value until the next toggle.
     // One byte per tick is cheap; for large state, write on change plus at recording start.
     if (pb && pb->isRecording) {
-        gLightChannel.write(game::localPlayer(), Light{gLocalOn});
+        gLightChannel.write(game::localPlayer(), Light{gLocalOn, gLocalBrightness}); // step 5
     }
 }
 
 void onRenderFrame(float frameAlpha) {
     auto const pb = playback::sdk::state(); // step 4
     for (game::ActorId const actor : game::players()) {
         bool on = actor == game::localPlayer() ? gLocalOn : gRemoteOn[actor];
+        float brightness = actor == game::localPlayer() ? gLocalBrightness : 1.0f; // step 5
         // step 4: in a replay, actors with records (the recorded player) use them; others keep live state.
         if (pb && pb->isReplayActive) {
             if (auto const s = gLightChannel.sample(actor, playback::sdk::replayTick(*pb, frameAlpha))) {
                 on = s->current.value.on;
+                brightness = s->current.value.brightness; // step 5
+                // step 5: blend from the previous tick's record, one tick behind like entities; alpha is how far
+                // this frame is into the tick.
+                if (s->previous && s->previous->value.on == on) {
+                    brightness = std::lerp(s->previous->value.brightness, brightness, s->alpha);
+                }
             }
         }
-        game::renderLight(actor, on);
+        game::renderLight(actor, on, brightness); // step 5
     }
 }
```

原因：

- `sample()` 返回 `current`（不晚于 `floor(t)` 的最新记录）、`previous`（仅当 `current.tick == floor(t)` 时指向它之前的最新记录；若 `current` 来自更早的 tick 表示该 tick 内无变化应保持原值，或 `current` 是该实体的首条记录，则为 `nullptr`）以及 `alpha`（`[0, 1)` 内的帧内比例）。从 `previous` 插值到 `current` 落后 1 tick，与原版实体一致，因为 Playback 在时钟从 `N` 推进到 `N + 1` 前才投递第 `N` tick 的记录。加上 `s->previous && s->previous->value.on == on` 可以避免在开关切换瞬间把亮灭两种状态混在一起。
- 给 `Codec<Light>::read` 加上 `uint32_t version` 参数后，通道会把所有版本的记录都交给 `read()` 处理，而不会丢弃旧版本；v1 记录因此默认以满亮度 `1.0f` 载入。

**本步之后的回放效果：** 亮度在 tick 之间平滑过渡；在加入亮度字段之前录制的旧录像（v1）依然可以满亮度正常加载。

**如何验证（`xmake run tutorial-step5`）：** 使用 `fake.advanceTick()` 按真实投递顺序推进回放，在每个半 tick（`tick + 0.5`）检查亮度：打开前为 `1.0`，第 `3.5` tick 保持 `0.9`（不跨开灯瞬间插值），第 `4.5`、`5.5`、`6.5` tick 分别为 `0.85`、`0.75`、`0.65`（落后 1 tick，在第 `3->4`、`4->5`、`5->6` tick 之间插值），关闭后回到 `1.0`；同时投递一条 1 字节的 v1 记录（`putBool(true)`），验证解码为亮起且 `brightness == 1.0f`。

## 下一步

继续阅读 [集成指南](integration.zh-CN.md)，了解通道选项、仅变化写入模式、实体 ID 规则、时间轴细节、使用 `FakePlayback` 写单元测试以及已知限制。
