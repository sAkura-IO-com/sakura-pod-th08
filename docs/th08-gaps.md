# TH08 还原度差距清单（基于原版数据与旧移植参考）

> 早期审计快照（移植初期）。当前真实进度与已实现范围以 `docs/th08-unfinished.md`
> 开头「最新进度核对」与 `docs/th08.md` 后半的逐轮记录为准。

对照对象：`th08.dat`（24 个 ECL、113 个 ANM、39 个 WAV、37 个 JPG、33 个
msg 对话、18 个 .std 背景脚本）、旧移植 `archive/legacy-th08`、当前
`components/danmaku`。

## 1. 关卡与内容

| 项目 | 原版 | 当前 |
|---|---|---|
| 正式关卡 | 8 面（Stage 4 分 4A/4B，共 9 份 ECL） | 仅 Stage 1、Stage 2 |
| Extra / Last Word | 17 个 Last Word（`ecldata_*.ecl`）、Extra | 无 |
| 符卡练习 | 每面 `ecldata*sp.ecl`，222 张符卡 | 无 |
| 关卡文本 | `stgNtxt.anm`（9 份）+ 关卡标题卡 | 无 |
| 对话 | `msg*.dat` 33 份、`face_*.anm` 30 份、立绘/演出 | 无（到对话直接收尾） |
| 结局/Staff | `end*.end` 14 份、结局 JPG 37 张、Staff | 无 |
| 背景 | `stg1..8bg.anm` + `stageN.std` 动态/3D 感背景脚本 | Stage1/2 静态 2D 贴图，无滚动/动画 |
| BGM | 21 首（每面关卡曲+Boss 曲、结局、Staff） | 3 首（标题、Stage1 曲、Stage2 曲），无 Boss 曲切换 |
| 音效 | 39 个 `se_*.wav` | 9 个 |
| 菜单 | 标题菜单、角色/队伍选择、难度选择、Practice、Replay、Music Room、Options、Result | 自制标题（3 关+设置+退出）、设置页、暂停页、Clear 页 |

Stage 3–8 的 ECL 规模：每面 60–156 子程序 / 1600–3268 条指令；Stage 8 最大
（90KB，156 子程序，2 条时间轴）。

## 2. 玩法系统

- **自机（12 套）**：4 组双人队（灵梦&紫 / 魔理沙&爱丽丝 / 咲夜&蕾米莉亚 /
  妖梦&幽幽子）+ 8 个单人配置；各角色射击、子机、BOMB、擦弹/道具半径不同，
  资源为 `player00..03.anm` + `ply0xa.sht`。当前只有 Reimu 一款通用直线
  2/3 发，自动射击，无子机，animation 为 4 帧循环。
- **人/妖形态与左下「人妖槽」**：射击/低速切换人妖形态（影响弹型、道具价值、
  时间球获取、人妖槽增减），当前只有 SLOW 低速（缩小移动步长+显示判定点）。
- **BOMB**：8 组角色专属 BOMB（含 Last Spell 版、死亡炸弹、多段无敌/消弹/
  伤害形态），当前只有通用清屏+160 伤害。
- **道具（9 类）**：Power、Big Power、满火力转换、Point（小/大，按高度与
  point value 计分，可触发 point extend）、Bomb 碎片、Extend（1UP）、
  擦弹分、**Time Orb**。当前只有 Point / Power 两种。
- **时间系统（TH08 核心）**：Time Orb 加时间、关卡倒计时与「小时钟」0–12、
  Last Spell 需要收集够时间球、Stage 8 夜长 Bonus；当前完全没有。
- **符卡系统**：222 张符卡（ECL op122 内含符卡号/立绘/奖励/日文名/所有者/
  评论），符卡收取（CAPTURE/失败/超时）、奖励分随剩余时间衰减、符卡背景圆环、
  HP 分段与剩余时间显示、符卡历史 222 条；当前只显示占位英文名+单段血条，
  无收取判定/奖励/记录/背景。
- **计分与存档**：原版按 12 角色 × 5 难度记录 HiScore、222 张符卡记录、
  通关记录、练习记录、游戏统计、PlayTime；当前只有单个最高分（`dm_hi`）。
- **练习/Replay**：关卡练习、符卡练习、Last Spell、Replay 录制/回放/列表、
  4 个内置 demo；当前无。
- **暂停/重试**：原版暂停含 Retry/Return to Title 等；当前 Resume/Settings/Quit，
  无中途 Retry。
- **结果画面**：无（只有 STAGE CLEAR + 分数），缺符卡收取、擦弹、点、时间、
  夜 Bonus、关卡 Bonus、各难度纪录。
- **难度**：ECL 难度掩码 Easy/Normal/Hard/Lunatic 已生效；缺 Extra 与
  Last Word 专用流程。
- **输入**：当前单点触控相对拖动 + 自动射击；无手动射击、无形态切换键、
  无多点触控（原版为射击/低速/Bomb + 键盘）。

## 3. ECL 运行时缺口

全关卡 ECL 用到的 opcode 中，当前 `dm_ecl.cpp` 未实现：

- `95` 清敌/得分取消（Stage1/2 现有 4/6 处，全部面共 72 处）
- `114/115/116/117/118/119/120/121/154/167/170/171/172` 激光（Stage3/4B/6/7/8）
- `157` 敌人拖尾（4A/4B）
- `128` 符卡背景/特效、`139/140/174` 特效、`179-181` 时钟特效、`176` 失能

已实现但为近似/忽略：

- `135` 异步上下文（Stage1 18 / Stage2 39 / Stage8 68 处）——当前忽略
- `136/137` 原生回调（Stage2 起，Stage4b 10/30、Stage5 12/14、Stage6/7 15/18、
  Stage8 22/23/24/31…）——当前忽略
- `88/89/125/126` Boss 调用/中断——当前忽略
- `152` rank（动态弹数/弹速）、`158` Boss 血条分段、`82` 保护范围、
  `79-81` 敌机标志（无敌/不可碰撞等）
- 子弹 extra 只处理 `0x40/0x100`（延迟转向/变速），缺 `0x10/0x20/0x400`
  （加速度/旋转/边界反弹）、`0x400000/0x800000` 等
- 符卡 `122/123` 只记名字/计时，无符卡计时器、破产/收取判定

Stage1/2 能运行，但 Stage3–8 需要补激光、异步脚本、中断、原生回调和特效，
否则弹幕/演出会缺失较多。

## 4. 渲染与动画

- 无 ANM 脚本执行器：敌人/Boss/自机/道具/特效/对话框/头像/关卡文字/UI
  都用静态图集或固定帧循环近似；原版各关敌人种类、登场/受击/死亡/爆发
  特效、符卡魔法阵、道具动画均缺失。
- 激光渲染与碰撞完全缺失。
- 背景为 423KB 静态贴图（Stage1/2），原版 `.std` 背景脚本（动态对象、滚动、
  3D 感）未实现；其它 6 套背景未打包（app 分区仅剩 ~1.4MB，需压缩/JPEG
  解码或按需加载）。
- 画面布局 460×460（HUD 覆盖顶部/底部），非原版 640×480 4:3 + 侧边 HUD。

## 5. 其他

- 音频：BGM 整曲循环（无原版 loop 点/淡入淡出）、无 Boss 曲切换、无 Music
  Room、39 个音效只用了 9 个。
- 性能：Normal 下 Stage1 39–61 FPS、Stage2 49–60 FPS；Lunatic 弹幕多时会
  触及 1400 发上限并掉到 30 FPS 以下。
- 存档布局：仅 NVS `dm_hi/dm_diff/dm_bgm/dm_sfx/dm_touch/dm_fps`；无
  replay 文件、无 222 符卡记录、无多角色/难度分表。
- 本地化：符卡名/UI 为英文占位；原版符卡/对话为日文（Shift-JIS），需 CJK
  字库或预烘焙文本。

## 建议优先级

1. **P0 核心玩法**：Time Orb/小时钟/Last Spell 门槛、人妖形态与槽、9 类道具、
   符卡收取/奖励/记录、结果画面、对话与关卡文本、激光、ANM 执行器、子弹
   extras、中断/异步/原生回调。
2. **P1 内容量**：Stage 3–8（含 4A/4B）+ Extra + 符卡练习/Last Word、
   背景压缩加载与 `.std` 背景、Boss BGM 切换与剩余音效、完整标题菜单
   （角色/难度/练习/Replay/Music Room/Options）。
3. **P2 扩展**：12 套自机与专属 BOMB、Replay 录放、多角色/难度存档与统计、
   高弹量/Lunatic 性能优化。

## 2026-12-31 更新

- ECL：24 份原版脚本可直接运行；激光/异步/中断/原生回调/Rank/保护/清敌/
  符卡载荷已实现，Stage 1–8 自动演练 1800 帧无 unsupported。拖尾 157 仍为桩，
  原生回调 4/7/9/11/12/14/16/21/25/27/28/29 仅占位（弹幕变换/巨激光）。
- 自机：`.sht` 射击流全量数据驱动；BOMB 仍为通用炸弹（各角色专属 BOMB、
  死亡炸弹、Last Spell 版未做）；形态切换=SLOW 键（focus），人妖槽已加但
  阈值与演出简化；自机死亡掉 P 规则未对齐原版。
- 道具/时间：9 类道具、Time Orb、点值成长、Point Extend、人妖加成已做；
  Last Spell 判定/夜 Bonus/小时钟演出未做。
- 渲染：仍为提取图集近似（各面 Boss/敌人 ANM、背景动画、符卡背景、魔法阵、
  HUD 原版外观均未做）；中文字形图集只覆盖符卡名/所有者用字。
- 菜单：标题 + 关卡选择 + 设置 + 暂停/结算（简易）；角色选择、难度选择、
  Practice/Spell Practice/Replay/Music Room/Options/Result/Ending 未做。
- 音频：仍为 9 音效 + 3 首 BGM；Boss 曲切换/其余音效/Music Room 未做。

## 2026-12-31 第七轮更新（对话收尾）

- 对话：op3 文本颜色与 4 色多说话人着色（ConfigureAll/Portrait 更新色槽）、
  Selection/ReadSelected 选择肢（FinalA/FinalB，高亮/压灰 + 触屏点选）、
  Skippable/TextboxVisible 已接入；Stage 5 结尾 entry 10 默认映射 entry 1（FinalA）；
  对话音效新增 se_select00（选项移动）与 se_ok00（确认）。原版 TH08 没有配音，
  对话发声只有这两条选择音效。
- 仍未做：Intro(8) 的 intro 立绘、StageResults(9) 结算演出、FadeMusic(12)/FadeScreen(14)
  的淡入淡出、ResumeEcl(6) 的"对话未完即放行时间轴"语义（目前只保留记录）。
