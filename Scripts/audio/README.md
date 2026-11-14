# Huebox 音效

所有声音都由 `gen_sfx.py` 用纯 Python 合成，没有采样，也没有第三方素材，授权完全是自己的。配器参考皮影戏的戏班：

| 乐器 | 合成方法 | 用在 |
|---|---|---|
| 木鱼 / 梆子 | 两三个不谐和的衰减正弦 + 一下短噪声 | 放置、回收、旋转、延迟刻度、菜单、被挡住 |
| 板（拍板） | 带通噪声的“啪” + 短木头共振 | 菜单确认、运行开始 |
| 拨弦（琵琶感） | Karplus-Strong 弦模型 | **颜色** |
| 小锣（音高上扬）/ 大锣（音高下沉） | 不谐和泛音 + 拍频 + 弯音 | 运行开始、撞上玻璃、失败、完成 |
| 小钹 | 高频噪声带 + 金属泛音 | 舞者出招 |
| 磬 | 石磬的几个高泛音 | 完成一个目标 |

**颜色就是和弦**：三原色各对应 A 大三和弦里的一个音，R = A4，G = C#5，B = E5。所以 R[R--] 是一个音，C[-GB] 是两个音（C#5 + E5），W[RGB] 是整个和弦；混合光就是把音叠起来，变色就是换成缺的那几个音。

## 文件和触发时机

| 文件 | 什么时候响 |
|---|---|
| `SFX_UiMove` / `UiConfirm` / `UiBack` | 菜单移动 / 确认 / 返回（跨关卡也不会被切断） |
| `SFX_Place` / `Collect` / `Rotate` | 放下 / 回收 / 旋转模块 |
| `SFX_DelayTick` | 调延迟，音高随秒数升高（0 s 低、8 s 高） |
| `SFX_Denied` | 操作被拒绝（运行中不能改、格子被占、托盘满、延迟到上限） |
| `SFX_RunStart` / `RunReset` | Space 开始 / R 重置 |
| `SFX_Blocked` | 方块闪红（脉冲从没有端口的一面进来），同一帧连发只响一次 |
| `SFX_Color_R/C/W/G/Y/M/B` | 颜色到达接收器（全音量）；混合器混出新颜色（轻）；沙盒里换光源 / 砖的颜色（轻） |
| `SFX_KeyMove` | 钥匙颜色让舞者出招 |
| `SFX_GlassBreak` | 窗棂玻璃碎开 |
| `SFX_Crash` | 舞者撞上没打碎的玻璃、倒下 |
| `SFX_BrickBreak` | 同色的光打开砖 |
| `SFX_Objective` | 完成一个目标（最后一个由完成音效代替） |
| `SFX_BoardComplete` / `LevelComplete` | 一块棋盘完成 / 一关的最后一块完成 |
| `SFX_RunFailed` | 超时失败 |

## 试听和修改

1. 生成（几秒钟）：
   ```
   "D:\Epic Games\UE_5.8\Engine\Binaries\ThirdParty\Python3\Win64\python.exe" -I Scripts\audio\gen_sfx.py --report
   ```
   WAV 写在 `Scripts/audio/wav/`（不进 git），双击就能听。`--report` 会列出每个文件的长度、音量，并检查弦的音准。只想重做几个：`--only Place Color_W`。
2. 改音色：每个声音是脚本里的一个 `cue_...` 函数；音量在 `CUES` 表里（峰值，0–1）。
3. 导入游戏（先关掉编辑器）：
   ```
   "D:\Epic Games\UE_5.8\Engine\Binaries\Win64\UnrealEditor-Cmd.exe" "<项目>\Huebox.uproject" -run=pythonscript -script="<项目>\Scripts\import_audio.py" -unattended -nosplash -nullrhi
   ```
   会覆盖 `Content/Huebox/Audio/` 里的同名资源。
4. 游戏里调总音量：控制台 `hue.SfxVolume 0.5`（0 = 静音，1 = 原音量）。
