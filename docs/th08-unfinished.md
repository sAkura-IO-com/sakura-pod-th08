# TH08 移植现状审计与未完成清单（2026-12-31）

---

## 最新进度核对（2027-01，主机模拟器验证；真机借出中未烧录验证）

> 下文第 1、2 节保留初次审计时的历史快照供追溯，**当前真实进度以本节与已勾选状态为准**。
> 所有勾选项均已通过 `tools/sim_regression.py`、长帧通关跑测及 ASan/UBSan 内存检查；**尚未在 ESP32-S3 真机上烧录运行**。

### 里程碑提交（远端分支 `backup/main-20261215`）
- `da033aa` 初次进度审计文档；`b4138db` P0 主体修复（SD 包与回退、variant 映射、跨面继承、移除 200 秒强清假通关、op15/op75/op82、子机基础）。
- `29248d6` 第一批 P1：弹幕/敌机/道具/激光池扩容、`.sht` ShotProfile（判定点/擦弹/决死窗口/收道具磁吸/点值）、CRC32 NVS 存档（`deep_worker` 内写 flash）与 HISTORY 界面。
- `f1b7b5f` 第二批 P1：18 槽共享链子弹 `extras`、补齐 ECL 指令与原生回调（黑暗遮罩/连闪/染色/震屏/符卡背景/使魔编队/横幅控制/世界暂停等）、4A/4B（按队伍）与 6A/6B（按第5面分支位 `0x1800`）切关、Boss 显示名修正、正常收卡判定。
- `a811c4e` 音频与资源架构：原版 46 逻辑音效（`sound_definitions` + 36 个原始样本）与 16 复音、同 ID 合并与声像；`thbgm.fmt` 修正并支持 `intro` 循环点；9 面独立背景 `bgr_0..8` 打包；SD 紧凑常驻子包 + `fce_*`/`bgr_*`/`endcg_*` 流式加载（`DmPackReader` 回调）；修复 `dm_audio::start` 误包在 `AUTOSTART` 内导致正式游玩无声、`logo_ram` 65KB 退出泄漏、`Clear` 叠对话等问题。
- `516b331` 原版精确 Boss 生命周期与死亡状态机（`EnemyPhases`/`EnemyDeath` mode 0–3、`death_sub`、`switch_main` 保留局部变量与中断表）及剩余对话指令（`ResumeEcl` `ignore_wait`、`StageResults` 结算与加时、`Intro`、`StageEnd`、`FadeMusic` 淡出、`FadeScreen`）。
- 结局与 Staff 里程碑：6A/6B 通关进入对应原版结局（`end00a/b/c` 等 12 个故事入口按 `Ending::setup` 规则选择：续关次数/惩罚位决定好坏结局），链式 `@F` 进入 `staff00` / `staff00b` Staff Roll，支持原版 `.end` 文本（中文 CJK 点阵显示）、`endcg_*` 30 张 CG 流式展示、`staff01.anm` 提取的 `staff_anm` 字卡包（13 张紧致裁剪原卡精灵 + 8 条原脚本，在 15 个 `AnmVm` 槽位按原版 `@a` 参数播放，`PAGE`/`@R`/`@F` 自动清槽），以及音乐切换/淡出、淡入淡出、点按加速推进、SKIP 回标题。

### 实测数据（主机模拟器）
- **指令覆盖率**：24 个 `.ecl` 中出现的 **147 种 ECL opcode 覆盖率 100%**（均有实现分发）；时间轴 **12 种 opcode 100%**；消息脚本 **23 种 `MessageOpcode`（0..22）100%**。
- **回归与长测**：`sim_regression.py` 全量包 **111 项全过**（瘦包 102 项全过，新增 6B 通关→Clear→结局真路径检查）；主线 1 / 2 / 3 / 4A / 4B / 5 / 6A / 6B / EX 在 Normal（`--diff 2`）autoplay 下均靠真实战斗在 9.3k–25.6k 帧通关（无 200 秒强清假通关）。
- **音频**：39 个单声道 PCM `se_*` 全部有正常峰值（无静音），声像左右分离与同 ID 合并经 ASan+pthreads 专项测试通过；BGM `fseek` 循环点跳转经钩子实测通过。
- **真机 PSRAM 预算模拟**：模拟 12.0 MiB 可用 PSRAM 上限下，`load_pack` 从全量 SD 包构建约 **6.66 MiB** 常驻子包；跨 9 面切关与立绘/背景流式后总占用稳定在约 **9.5–10.45 MiB** 无累积增长，`game_shutdown()` 后 PSRAM 分配严格归零（有/无 SD 两路径均零泄漏）。瘦包内置在 flash XIP 不占 PSRAM，作为回退保底。
- **打包产物大小**：全量 SD 包约 **26.2 MB**（放 `/sdcard/th08/game_pack.bin`；BGM 从 SD 上已有的 `/sdcard/th08/thbgm.dat` 或 `/sdcard/thbgm.dat` 流式播放，不重复进包）；内嵌瘦包 `components/danmaku/assets/game_pack.bin` 约 **3.5 MB**（flash XIP 直接运行）。

### 当前仍未完成 / 近似实现 / 待真机验证清单
1. **真机实机验证（最大未决项）**：固件烧录启动、PSRAM 实际剩余与最大连续块、帧率/掉帧、QSPI 屏 RGB565 字节序与色彩、触屏点击/拖动/SLOW/BOMB 手感与物理按键映射、喇叭实际音质与破音/音量平衡（模拟器无声输出无法听音）。
2. **音频细节近似**：
   - `sound_definitions` 的音量原值（`-5000..0` 刻度）映射到 float 混音采用线性 `(vol+5000)/5000`，未使用原版对数 dB 精确衰减曲线，需真机听感微调；
   - 39 个 WAV 中 10 个立体声混为单声道、1 个 44100Hz 重采样至 22050Hz，其余 28 个原生 22050Hz 单声道；
   - **Music Room（音乐鉴赏室）尚未实现**（包内 BGM 标题名表与播放循环已具备，但未做音乐列表 UI 与解锁持久化）。
3. **各面背景动态层**：目前 9 面使用从 `stgNbg` 贴图静态合成的 460×460 背景 + 符卡魔法阵/暗角/染色/震动；原版 `.std` 脚本驱动的多层 3D 卷动地形、云层/水面/竹林动态场景尚未实现。
4. **部分 ECL / 弹幕参数为近似实现**（虽有 opcode 分发但语义简化）：激光（laser）部分曲线/擦弹判定细节、个别子弹 `extras` 的特定分裂/反弹边界参数、少数原生回调像素级后处理效果（原版着色器 → 我们的色染/遮罩近似）、精简 ANM VM 未覆盖的冷僻动画指令；符卡非符台词字体为 12px 点阵而非原版美术字。
5. **存档细项**：核心记录（最高分、符卡收集/尝试计数、路线通关、难度/路线解锁、设置项）已持久化；Music Room 解锁状态、按每张符卡细分的最佳纪录页（HISTORY 目前为 SPELLS/SCORES 汇总分页）、原版续关次数上限与续关扣分惩罚细则仍有简化。
6. **练习与菜单细节**：SPELL PRACTICE 目前按面进入该面符卡循环练习，未做原版逐张符卡列表（含收卡率显示）选择页；EXTRA 选择页有 EXTRA 与 Last Word 1–6 入口，但未在按钮上绘制每张 Last Word 的解锁条件文字说明。

### 如何生成并放置资源包
- 在仓库根目录（需已解包原版 `th08.dat`）执行：
  - 生成内嵌瘦包（编译进固件）：`python3 tools/th08_game_pack.py th08.dat --out components/danmaku/assets/game_pack.bin`
  - 生成 SD 全量包：`python3 tools/th08_game_pack.py th08.dat --full --out /path/to/game_pack.bin`
- 将全量包拷贝到 SD 卡 **`/sdcard/th08/game_pack.bin`**；BGM 音乐文件放 **`/sdcard/th08/thbgm.dat`**（程序也兼容 `/sdcard/thbgm.dat`）。
- 若 SD 无全量包或 PSRAM 不足以安全放下常驻子包，会自动回退到固件内嵌瘦包运行（弹幕/ECL/音效照常，回退立绘与静态背景兜底）。

---


审计对象：`backup/main-20261215` @ `53b3a6b`（工作区干净，已与
`origin/backup/main-20261215` 同步）。

验证环境：仅主机模拟器 `tools/sim/dm_sim`（本机无 ESP-IDF、无设备，未做任何
真机/构建验证）。资源包：

| 包 | 路径 | 大小 | 条目 |
|---|---|---|---|
| 瘦包（内嵌固件） | `components/danmaku/assets/game_pack.bin` | 3,440,856 B | 296 |
| 全量包 | `/mnt/usbdisk/th08-full-pack.bin` | 10,407,012 B | 755 |

复现命令（本轮实际跑过）：

```bash
# 1) 24 变体 × 4 难度 × 1200 帧：全部 exit 0、0 unsupported
for d in 0 1 2 3; do for v in 1 2 3 4 5 6 7 8 104 11 12 13 14 15 16 17 18 21 22 23 24 25 26; do
  ./tools/sim/dm_sim /mnt/usbdisk/th08-full-pack.bin --stage $v --diff $d --autoplay --frames 1200 --prefix /tmp/x; done; done

# 2) 1–8/4B 面 40000 帧长跑（结果见下文 P0-5）
./tools/sim/dm_sim /mnt/usbdisk/th08-full-pack.bin --stage N --diff 2 --autoplay --frames 40000 --prefix /tmp/LN
```

---

## 一、已验证可用的部分（简述）

- **ECL**：24 份原版 ECL 全部打包并可加载；96 次（24 变体 × 4 难度）1200 帧回归
  全部 exit 0、无 `unsupported ECL op`。Stage 1/2 在自动演练下真正击败 Boss 通关
  （gframe 6695 / 8337）。
- **对话**：33 份 `msg*.dat` → DLG1；立绘（19 个 `face_*.anm`）、文字四色、
  Selection/ReadSelected（FinalA/B）、Skippable/TextboxVisible、两个选择音效已接。
- **标题卡**：9 张 `stgNtxt.anm` 在 full 包中，560 帧开场播放并可跳过；Stage 3
  实测能正确显示「Stage 3 / 吞食历史者的望乡」。
- **敌人/Boss ANM**：16 张 enm 图集 + ANM 解释器（54–62 指令、姿态/卫星/朝向），
  有图集时替代占位精灵。
- **系统**：`.sht` 射击流（8 份）、9 类道具/Time Orb/点值/Extend、人妖槽与阈值、
  符卡表 222 条（真实中文字形）、BOMB 8 角色×人/妖+Last、死亡炸弹 8 帧窗口、
  分面 BGM（21 首曲表）、11 个音效、角色/难度/关卡/Extra/Practice 选择页、
  暂停/结算/Game Over 页。
- **资源包**：ECL 24、ANM 25（16 enm + 9 标题卡）、face 19、DLG 33、SHT 8、
  SFX 11、符卡表 222、CJK 图集（1421 字）。

---

## 二、P0 阻断性问题 / 明确 Bug（有复现证据）

### P0-1 全量包 10.4 MB 超过 SD 加载上限，真机永远只能用瘦包（已完成，已推送）
`main/core/apps/danmaku/dm_session.cpp:112` 只在 `length < 8 * 1024 * 1024` 时
加载 `/sdcard/th08/game_pack.bin`。full 包 10,407,012 B 必被拒，回退内嵌瘦包
（3,440,856 B，**没有** `anm_*`/`fce_*`/标题卡）。
后果：真机上 ANM 动画、对话立绘、关卡标题卡全部不生效（模拟器直接吃绝对路径，
所以一直没暴露）。修的时候还要核算 PSRAM（10.4 MB 包 + 2×423 KB 帧缓冲 + Game 状态）。

### P0-2 Extra / Last Word 的 ECL 映射整体错位（已完成，已推送）
`components/danmaku/src/dm_ecl.cpp:2696` `ecl_blob_index()`：
`variant 21..26 → blob 17..22`，而 17 是 `ecldata8sp`、18..22 才是
`al/rm/sk/ym/yy`，`ecldata_yk`（23）永远取不到。
模拟器实测（`tl@.../total` 的 total = 文件字节数）：

| variant | 菜单显示 | 实际加载 | total |
|---|---|---|---|
| 21 | ALICE | ecldata8sp | 74456 |
| 22 | REMILIA | ecldata_al | 6864 |
| 23 | SAKUYA | ecldata_rm | 5924 |
| 24 | YOUMU | ecldata_sk | 6212 |
| 25 | YUYUKO | ecldata_ym | 7492 |
| 26 | YUKARI | ecldata_yy | 9600 |

`stage_anm_for()` 的 Extra 映射（`10 + variant-21`）却是对的，所以 ECL 与敌人图集/
标题还会错配；`dlg_stage` 对 variant>8 没有映射（落到 stage 1 对话）。

### P0-3 符卡练习映射错位，8 面练习不可达（已完成，已推送）
`ecl_blob_index()`：`11..18 → 9..16`，即 `1sp,2sp,3sp,4asp,4bsp,5sp,6sp,7sp`。
- 菜单「SPELL PRACTICE STAGE 8」→ variant 18 → **实际是 ecldata7sp**（实测
  total=70808 = ecldata7sp）。
- `ecldata8sp`（blob 17, total=74456）永远用不到。
- 菜单只有 Stage 1–8 八个按钮：4 面只能进 4A 练习，4B 练习无入口。
- 练习模式也没有真正的练习状态：variant 11 自动跑 496 帧（约 8 秒）就进 Clear，
  没有单符卡重试/收取记录/门槛限制。

### P0-4 时间轴 op15 未处理 → Stage 5 少刷一个终盘 Boss（已完成，已推送）
`step_timeline()`（`dm_ecl.cpp:840`）的 switch 没有 `case 15`（落到 default 忽略）。
全部 24 份 ECL 中 op15 只出现 1 次：`ecldata5.ecl` tl0 `t=7482, args=[0x31, 192, -16, 60000, -2, 100000]`
（sub 0x31 是 `op127 1` 注册的 boss slot 1，60000 HP）。原版语义 op15 与 op0 相同
但无视 gui_blocks_spawn/stop_spawn，这里直接跳过，Stage 5 终盘少一个 Boss。

### P0-5 200 秒全局清场把 3–8 面「通关」变成了假象（已完成，已推送）
`dm_ecl.cpp:2834`：`if (g.frame > 60 * 200 && g.mode == Mode::Playing)` 无条件
despawn 全部敌人。40000 帧长跑结果（diff 2，autoplay）：

| 面 | 进 Clear 时 gframe | 进 Clear 前最后一帧的 Boss HP |
|---|---|---|
| 1 | 6695 | 316（正常击破） |
| 2 | 8337 | 0（正常击破） |
| 3 | 12195 | 994 |
| 4A | 12195 | 12878 |
| 4B(104) | 12285 | 12780 |
| 5 | 12191 | 15687 |
| 6 | 12744 | 59534 |
| 7 | 12745 | 2082 |
| 8 | 12829 | 2632 |

3–8 面全部是在 gframe 越过 12000（200 秒）被强制清场后「通关」的（Stage 5 日志：
gframe 11981 时 Boss 还有 15687 HP，之后一帧内敌人全部消失、op10 放行；Stage 8
同理剩 2632 HP）。原版没有这个 200 秒上限，需要去掉或改为仅调试用；同时说明
自动机火力/阶段流程（op133 阈值等）还没有被真正跑通。

### P0-6 关卡间继承状态被整体清零（已完成，已推送）
`game_start_stage()`（`dm_game.cpp:660`）会重置 `score/lives/bombs/power/graze/
time_orbs/captured_spells/point_value` 等；Clear 页点「继续」→ 下一面走的就是它。
实测 Stage 1 Clear 后 tap 继续到 Stage 2：score 19179310 → 0、power 36 → 0、
graze 139 → 0、TIME 归零。原版跨面保留分数/P/Graze/残机/符卡记录。

### P0-7 op75（4 边界）被误当成 op82（保护半径），op82 反而空操作（已完成，已推送）
`dm_ecl.cpp:1102` 把 op75 写成 `st.protect = f(0)`；`exec_one` 的
`case 79..83: return true`（`:2055`）让 op82 直接空转。
原版 op75 = 存 4 个边界 `[32,48,352,128]`（数据实测都是这组值）用于运动反弹，
op82 = 玩家保护半径。后果：所有用了 op75 的敌方脚本（157 处）在玩家靠近 32 ECL px
内时**停发子弹**（`emit_bullets` 里 `e.protect` 判定）；边界反弹逻辑缺失。

### P0-8 队友配置（team 1–3）的子机不跟随，option 弹从 (0,0) 发出（已完成，已推送）
`dm_shots.cpp:375` 只在 `g.character >= 4`（单人配置）时更新 `p.options[4]`。
但 team 1（魔理沙&爱丽丝，`ply01as`）、team 2（咲夜&蕾米，`ply02as`）、
team 3（妖梦&幽幽子，`ply03a/as`）的 `.sht` 都用到 option 1–4 / option 3
（数据已核对），这些弹与激光起点就是 (0,0)。
另外：
- `update == 5` 的 OptionLaser 也要求 `character >= 4`（`:270`），**team 1 的
  魔理沙 option 激光整套失效**；
- `player.option_angle / orbit_angle` 从未被更新（`:150`、`:165` 只读），
  OptionAimed(6)/OrbitAimed(8) 永远打固定 0 角度；
- 子机轨迹/环绕/角色差异均为固定 4 点布局。

### P0-9 其它可复现的小 bug（已完成，已推送）
- 3–8 面 / 练习 / Extra 开场横幅固定写死成 `STAGE 1 / GHOSTLY EYES`
  （`dm_ecl.cpp:2753`，截图实测 Stage 3 显示 STAGE 1；标题卡后仍显示 150 帧）。
- `kQuotas` 对 variant>8 一律按 4 面取（`dm_game.cpp:690` 的 `variant>8?4:variant`），
  练习/Extra 的 `last_spell_requirement` 显示为 4 面值。
- 标题卡文字排版与原版不同、BGM 署名行被右边缘截断（截图可见）。
- Stage 5 结尾 `dlg` 在 Clear 时仍然 active（dlg=1.1.0.0），Clear 覆盖层与对话
  框叠在同一帧（v1 也出现）。

---

## 三、P1 玩法系统：仍是近似/缺项

### 3.1 ECL 指令：6455 / 38110 条（约 17%）是空操作
按 24 份 ECL 统计（`th08_ecl.py` 读原始字节码）实际出现、但运行时不产生任何效果
的 opcode（count）：

| op | count | 原版语义（legacy 参考） |
|---|---|---|
| 37 | 1708 | 角度归一化 `add_angle(x,0)` |
| 140 / 139 | 1093 / 404 | 参数/普通特效（爆炸、法阵等） |
| 80 / 81 | 702 / 535 | 敌方 flags 开关（无敌/可碰撞/使魔可见等） |
| 124 | 422 | 定位音效（se） |
| 158 | 244 | Boss 血条分段（start/end/color） |
| 128 | 210 | 符卡背景特效（spell_flags |= 1） |
| 83 | 195 | flags2 bit1 |
| 148 / 147 | 188 / 41 | boss_lives / stage_interrupt |
| 113 | 161 | 发射器音效 |
| 173 | 118 | flags bit30 |
| 145 | 107 | flags bit25 |
| 184 | 82 | spell_flags bit 11 |
| 174 / 176 | 38 / 41 | 使魔特效 / 玩家失能(禁止射击) |
| 159 / 165 | 38 / 28 | draw_layer / animation[0] 旋转 |
| 78 / 79 | 33 / 16 | 低伤害 hitbox / flags 组 |
| 157 | 22 | 敌人拖尾 |
| 155 | 19 | 符卡收取标记（bonus 99999990） |
| 181 / 179 | 8 / 2 | 小时钟推进/演出 |

另：`op 37` 不归一化影响角度比较；`op 78/79/80/81/83` 不生效意味着无法做无敌/
不可碰撞；`op154/170` 等激光子指令也只是空实现了参数。

### 3.2 原生回调 0–31
- **未实现（无效果）**：8（使魔编队/环绕同步，14 处）、26（暂停，2 处）、
  30（屏幕特效计数，10 处）、0（蜜斯蒂亚黑暗遮罩，16 处）。
- **被简化成闪屏**：1/17/10/13/15（原版是屏幕遮罩/染色/震动）、22
  （"Spell Resurrection" 宣告，4 处）。
- **空操作**：3/6/20/5（符卡背景开启/切换/关闭）。
- 23 只把 `spell_timer` 清 0，没有原版的 Boss 宣告/收名逻辑。

### 3.3 子弹 / 池容量 / 数值
- extras `0x4000`（换弹型）、`0x1000000`（重新发射）、`0x80000`（音效）在
  `bullet_extras_activate` 中直接 `ex_cur++` 跳过；0x400/0x800/0xc00、
  0x20000、0x400000/0x800000 已实现但为简化版。
- 池容量：`kMaxBullets=1400`（规划 ≥2048）、`kMaxEnemies=48`（原版 128+；
  Stage 8 自动演练已到达 48 个上限，超出的敌机被静默丢弃）、`kMaxLasers=64`
  （原版 256）、`kMaxItems=96`、`kMaxPlayerShots=128`。
- RNG 是 xorshift32（`s_rng=0x12345678` 固定种子），**不是**原版 16 位 LCG；
  数学全部 float，没有 Extended/Scalar 精度层 → 与原版不可能逐帧一致、无法做
  Replay/oracle 对拍。
- 无 `op133` 之外的阶段/阈值对拍；`spell_attempts/captures` 只在 RAM，
  没有持久化，也没有 222 张符卡历史 UI。

### 3.4 时间 / Last Spell / 夜
- `clock_time` 只被重置为 0，从不递增（op179/180/181 空操作）；
- Last Spell 只有 quota 表（`last_spell_requirement`）并在 HUD/结算显示，
  **没有任何触发/判定流程**；
- Stage 8 夜 Bonus 未结算；`total_time_orbs` 只累计不使用；
- `spell_segment_start/end[8]` 字段从未被写入（op158 空操作）→ Boss 血条没有分段；
- 符卡奖励衰减是简化公式（`decay/60` 每帧扣减），Time Orb 奖励公式为近似值。

### 3.5 自机 / BOMB / 死亡
- BOMB：`bomb_profile` 只有时长/伤害/清弹节奏表，没有 8 角色×人/妖 的专属弹幕、
  画面、无敌多段、Multiplier 等；`bomb_kind_for` 细节未逐个核对。
- 死亡：`power -= 32`、`bombs = 3`、清弹、回底 —— 原版的掉 P、残机/续关流程
  没有对齐；死亡炸弹只有 8 帧窗口+耗 2 弹。
- 自机判定/擦弹半径固定，没有按 `.sht` 的 hit/graze/item 半径读取（`ShotProfile`
  只用了 stream 表）。
- 手动射击/手动低速切换、多点触控、键位设置均无（仅触控拖动 + 自动射击 + 按钮）。

### 3.6 菜单流程（已做的入口之外都缺）
- 标题：自定义 6 按钮（GAME START / STAGE SELECT / EXTRA / SPELL PRACTICE /
  SETTINGS / EXIT），没有原版标题动画（`title01.anm` 未打包）、没有 Replay /
  Music Room / Options 页。
- 角色选择：12 格可用，但只有英文占位名；没有队伍/单人配置的说明与解锁规则。
- 练习：只有 8 个关卡按钮，没有 222 张符卡列表/角色筛选/最佳成绩；
  同上 P0-3 的映射问题。
- Extra：6 个按钮，没有 17 个 Last Word 的列表与解锁条件（映射错位见 P0-2）。
- 结算：只有自定义文本「STAGE CLEAR + SCORE/HI/GRAZE/TIME ORBS/CAPTURED/POINT
  VALUE」；没有原版 Result 画面、没有 8×5 记录更新；`msg` 的 StageResults(9)
  指令被忽略。
- 结局/Staff：`*.end` 14 份、37 张 JPG 全未打包，无播放流程。
- 存档：只有 NVS `dm_hi` + `dm_diff/dm_bgm/dm_sfx/dm_touch/dm_fps` 六项；
  没有 12 角色×5 难度高分、符卡/通关/练习/统计存档文件。
- Replay：完全没有（录制/回放/列表/内置 demo）。

---

## 四、P2 内容与呈现缺口

| 项目 | 现状 | 缺失 |
|---|---|---|
| 背景图 | 只打包 `stg1bg`/`stg2bg`（460×460 静态、调暗） | 其余 6 张（`stg3bg`/`stg4abg`/`stg5bg`–`stg8bg`）未打包；3–8 面全部借用 Stage 1 图（Stage 3 截图即是樱花底） |
| `.std` 动态背景 | 无 | 18 份 `stageN.std` 未打包、无解析器（对象/相机/滚动/PNG 材质） |
| 关卡标题卡 | 9 张已用（full 包） | 排版为重新排字，BGM 行被截断；无 loading 过渡 |
| 加载画面 | 无 | 13 个 `loading*.anm` 未打包未使用 |
| 结局/Staff | 无 | `.end` + JPG + staff 滚动 |
| 立绘 | 19 个 face 已打包/已用 | 缺 18 个 `face_*sp`/`cdbg`（练习用）；大立绘与名字条未打包 |
| 原版字体 | 无 | ASCII 用 DejaVuSansMono 8×14，CJK 用 DroidSansFallback 14×14 重新烘焙；未用原版 `ascii.anm`/cp932 像素字体 |
| 音效 | 11 / 39 | 缺 28 个（含全部 ECL `op124` 的定位音效，422 处）；`dm_audio.cpp kSfxCount=11` 需与 `SfxId`/`SFX` 表同步扩 |
| BGM | 21 首曲表、分面切换 | 不解析 loop 点（`thbgm.fmt` 字段 20/24 未读，`parse_bgm_table` 只存 start/total/rate/bps）；整曲硬循环；无淡入淡出；无 Music Room/结局曲解锁 |
| HUD | 自定义顶/底条（SCORE/HI/LIFE/BOMB、POWER/GRAZE/TIME/PT、人妖槽条、单段 Boss 血条 + 名字/符卡名、BONUS/CAPTURE 文本） | 原版 HUD 素材与布局、分段血条/剩余时间、警告「!」/箭头、道具上下指示、魔法阵/符卡背景、屏幕特效（震动/闪白仅 8px 色带） |
| 特效 | `eff_magic` 固定底纹 + 简单粒子/方块激光带 | `op128/139/140/174` 全部空操作：爆炸/魔法阵/符卡背景/精灵激光贴图都没画 |
| 激光 | 自绘色带（6 色 + 中心白条），无 ANM/端点/宽度动画 | 原版激光贴图与动画 |
| 对话残留 | — | `Intro(8)`、`StageResults(9)`、`FadeMusic(12)`、`FadeScreen(14)`、`ResumeEcl(6)` 仅保留记录未执行；op10/11 Halt 简化 |
| 自机池 | 4 张 `pl` 精灵帧 + 4 帧循环 | 12 套自机立绘/动画（`player00..03.anm` 只取 4 帧）、子机精灵、BOMB 立绘 |

资源统计（`th08.dat` 317 个条目）：
- ANM：113 个（这里 full 包只放 25 个：16 enm + 9 标题卡）
- face：37 个（打包 19）
- `.std` 18 / `.end` 14 / JPG 37 / loading 13 / `title01` 1 —— 全部未打包
- SFX 39（打包 11）
- `msg` 33（全部打包 33）、ECL 24（全部打包 24）、`.sht` 8（全部打包 8）

---

## 五、P3 验证 / 工程 / 文档

1. **无真机验证**：本机没有 ESP-IDF/串口设备；所有结论都只是 host sim。
   构建体积、PSRAM/内部 RAM 预算、FPS、30–60 分钟 soak、QSPI 稳定性都未测。
2. **无 oracle 对拍**：规划里的 `tools/oracle/`、`tools/th08_full_pack.py`、
   `tools/th08_pack_verify.py` 均不存在；没有单测；没有状态 trace diff。
3. **模拟器测试盲区**：
   - `tools/sim/main.cpp` 没有 `--character` 选项，所有回归都跑默认 `character=0`
     （灵梦&紫，`ply00a` 不含 option 弹）→ 子机/激光/角色 BOMB 的 bug 从未被跑到
     （P0-8 就是这样漏掉的）；
   - 没有菜单流程脚本断言（只有 `--tap/--drag/--hold` 手动坐标）；
   - 回归只看 exit code / `unsupported` 日志，不检查「Boss 是否真死」「是否
     走到 200s 上限」→ P0-5 被 40000 帧长跑掩盖成「全部通关」。
4. **文档过期**（需要同步）：
   - `docs/th08-checklist.md`：动画槽 54–62 仍标 `[ ]`（已实现）、自机仍写
     「无角色选择 UI」、音频仍写 3 首 BGM/9 音效、关卡标题 `[ ]`、Extra/Practice
     菜单与原生回调说明均不一致；
   - `docs/th08-gaps.md` 与 `docs/th08.md` 前半段仍是 Stage1/2 基线时的描述；
   - `docs/th08-handoff.md` 的标题/菜单/2.3MB 包/曲目表全部过期；
   - `tools/th08_game_pack.py --full` 帮助文字写 ~3.6 MB，实际 10.4 MB。
5. **未提交的决策点**（full-port-plan §16 仍未拍板）：屏幕布局 A/B（现在实际是
   自定义上下 HUD 条，不是原版 640×480 布局）、存档格式是否兼容原版、
   文本语言是否要有中文补丁、Replay 兼容性。

---

## 六、建议的下一批顺序

1. P0-1（放行 full 包并核算 PSRAM）、P0-2/P0-3（variant 映射表改对 + 练习 9 项
   菜单 + Extra 6 项顺序）、P0-4（timeline op15）、P0-5（去掉 200s 强制清场，
   修 Boss 阶段/伤害流程）、P0-6（跨面状态继承）、P0-7（op75/82 语义）、P0-8（子机）。
2. ECL 空操作补全的第一梯队：37/80/81/79/83（伤害与 flags）、158（血条分段）、
   128/139/140（符卡背景与特效）、124/113（音效触发）、179–181（小时钟）。
3. 数值层（原版 RNG + Extended）+ 主机 oracle 对拍；给 sim 加 `--character`。
4. 存档/符卡记录/Last Spell/夜 Bonus；`.std` 背景与 loading；结局/Staff/Replay/
   Music Room/Options；其余 28 个 SFX 与 BGM loop 点；最后再修原版字体与 HUD 素材。
