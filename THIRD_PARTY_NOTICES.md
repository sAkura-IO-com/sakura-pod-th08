# 版权与第三方声明（THIRD_PARTY_NOTICES）

**SakuraPod TH08（独立固件）** 是 [SakuraPod](https://github.com/sAkura-IO-com/sakura-pod)
主固件里 TH08 弹幕游戏的独立固件项目：把弹幕引擎、会话胶水和必要的硬件驱动
单独拆成一个"开机即游戏"的固件（无 LVGL / 应用列表 / 音乐播放器）。

本项目原创代码以 MIT 许可发布，版权归 sAkura-IO 所有，全文见根目录 `LICENSE`。
部分硬件驱动与语义参考改写自下列开源项目，版权归原作者所有；许可全文见
`LICENSES/` 与各组件目录内的 `license.txt`。

## 1. 本项目原创部分（© 2026 sAkura-IO，MIT）

- `components/danmaku/`：自研的 TH08 弹幕引擎（ECL / ANM / 子弹 / 对话框）
- `main/main.cpp`、`main/core/apps/danmaku/`、`tools/sim/`：会话胶水与主机模拟器
- `tools/th08_*.py`、`tools/sim_regression.py`：资源包生成与回归脚本
- `main/core/api/pod_config.c`、`pod_audio.c`、`main/core/utils/power_service.c`：
  为本固件编写的极简配置/单流音频/持屏持有层
- `docs/`、`README.md` 等文档

## 2. 衍生自 NightPlayer_FakePodNano（硬件驱动与通用能力）

- 上游仓库：<https://gitee.com/ZYFDroid/night-player-fake-pod-nano>
- 作者 / 版权：ZYFDroid，`Copyright (c) 2026 ZYFDroid`
- 上游许可：MIT + Unlicense 混合许可，逐文件声明见上游 `LICENSING.md` / `REUSE.toml`

`main/core/hardware/`（显示/触摸/SD/PMU/电池/按键/音频处理与 CS43131 驱动）、
`main/core/utils/deep_worker.c`、`task_psram.c` 等源自上游 **Unlicense 部分**（已进入
公有领域，见 `LICENSES/Unlicense.txt`），本项目在此致谢。

`main/core/hardware/audio/eq.c` 文件头保留上游 `SPDX-FileCopyrightText: 2026 ZYFDroid` /
`SPDX-License-Identifier: Unlicense` 声明。

本项目对其所做的修改（2026，sAkura-IO）：剔除 LVGL 依赖与 UI 层、单流音频化、
整帧直写接口与独立启动装配。

## 3. 衍生自 eagler-touhou（TH08 引擎语义参考）

- 上游仓库：<https://github.com/YomotsuHisami/eagler-touhou>
- 上游提交：`359b897b56455250fc42a37093256ed47ba998b4`（2026-12-13），目录 `ports/th08/` 与 `common/`
- 作者 / 版权：`Copyright (c) 2026 YomotsuHisami`
- 许可：MIT，全文见 `LICENSES/eagler-touhou-MIT.txt`（其中 thprac 相关部分
  `Copyright (c) 2022 Ack`，同 MIT）

`components/danmaku/`（自研弹幕引擎）、`main/core/apps/danmaku/` 与 `tools/sim/`
为按行为重写的独立实现，上游源码仅作为 ECL / ANM 语义对照参照（其中 ANM 执行器
语义参照自 `AnmExecutor.cpp`）。本仓库不包含上游源码快照。

## 4. 東方 Project / 東方永夜抄 ～ Imperishable Night（TH08）

- 原作「東方永夜抄 ～ Imperishable Night」及其全部游戏素材（程序、图形、
  音乐、音效、文本、脚本数据等）的版权归 **ZUN（上海アリス幻樂団 /
  Team Shanghai Alice）** 所有。
- 本项目是**非官方、非商业的爱好者作品**，与 ZUN / 上海アリス幻樂団
  没有任何关联，也未获其授权或认可。
- **本仓库不包含任何原版游戏文件或由原版素材提取的数据**：
  `th08.dat`、`thbgm.dat` 以及由它们生成的
  `components/danmaku/assets/game_pack.bin` 均已列入 `.gitignore`，
  不随仓库分发。`tools/th08_game_pack.py` 仅在本地从用户合法取得的
  `th08.dat` 中提取资源。
- 运行 TH08 需要玩家**自备从合法途径（如自购）取得的原版《东方永夜抄》数据文件**，
  对这些数据的使用受原作者条款约束。
- 仓库内的 TH08 运行时代码（`components/danmaku/`、`main/core/apps/danmaku/`、
  `tools/sim/` 等）是为嵌入式设备重新实现的代码，不包含原版游戏代码，许可为 MIT。

## 5. 仓库内第三方组件

| 路径 | 组件 | 许可 / 版权 |
| --- | --- | --- |
| `components/esp_lcd_qspi_amoled/` | AMOLED 面板驱动 | Apache-2.0（© Espressif Systems，见 `license.txt`） |
| `components/esp_lcd_touch/` | 触摸组件 | Apache-2.0（© Espressif Systems，见 `license.txt`） |
| `components/esp_lcd_touch_cst820/` | CST820 触摸驱动 | Apache-2.0（© 2015-2023 Espressif Systems） |

## 6. 外部依赖（不随本仓库分发，构建时获取）

- ESP-IDF 6.1（Apache-2.0）
- `cmake_utilities`（`esp_lcd_qspi_amoled` 的构建依赖，Apache-2.0，
  由 IDF Component Manager 从 Espressif 组件注册表拉取）
