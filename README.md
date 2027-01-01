# SakuraPod TH08 独立固件

把 [SakuraPod](https://github.com/sAkura-IO-com/sakura-pod) 里的 **TH08（東方永夜抄）弹幕游戏**
单独拆出来的固件项目：去掉了 LVGL、应用列表、音乐播放器和其它应用，只保留 TH08
所需的弹幕引擎、会话胶水和硬件驱动，**开机直接进入游戏标题页**。

面向硬件 **FakePodNano Pro V1（ESP32-S31）**：460×460 QSPI AMOLED、CST820 触摸、
CS43131 + I2S 音频、AXP2101 PMU、双硬件按键、SD 卡、16MB Octal PSRAM。

- 弹幕引擎：`components/danmaku/`（自研 ECL/ANM/子弹/对话框实现，纯 C++ 无 IDF 依赖）
- 固件装配：`main/main.cpp`（显示/触摸/SD/PMU/按键 → 启动游戏任务）
- 会话胶水：`main/core/apps/danmaku/`（面板独占、双缓冲、60Hz 步进、SD 资源流式读取、音频混音）
- 主机模拟器：`tools/sim/`（不用烧录就能出画面/跑回归）
- 进度与差距：`docs/th08.md`、`docs/th08-unfinished.md`、`docs/th08-gaps.md`

> 本项目是非官方、非商业的爱好者作品。TH08 原作及其素材版权归 ZUN /
> 上海アリス幻樂団 所有；仓库**不包含**任何原版文件或提取出的素材，
> 详见 `THIRD_PARTY_NOTICES.md`。

## 快速开始

环境：ESP-IDF 6.1（`esp32s31` 目标），Python 3。

```bash
# 1. 从你自己合法取得的 th08.dat 生成资源包（不入库）
#    瘦包内嵌进固件（约 3.8MB，flash XIP 直接运行）
python3 tools/th08_game_pack.py th08.dat --out components/danmaku/assets/game_pack.bin
#    想要全量包（立绘/背景/结局 CG，约 26MB）放 SD：
python3 tools/th08_game_pack.py th08.dat --out /path/to/game_pack.bin --full

# 2. 编译烧录
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

没有 `game_pack.bin` 也能编译（引擎会报缺少资源包）；把全量包放到 SD 卡
`/sdcard/th08/game_pack.bin` 即可不用重烧固件地迭代资源。

### SD 卡上的可选数据

| 路径 | 用途 |
| --- | --- |
| `/sdcard/th08/game_pack.bin` | 全量资源包（优先于内嵌瘦包；立绘/背景/结局 CG 按需流式读取） |
| `/sdcard/th08/thbgm.dat` | BGM 原文件，按偏移流式播放；也可放 `/sdcard/thbgm.dat` |

没有 SD 卡时用内嵌瘦包运行（弹幕/ECL/音效正常，立绘和分面背景降级），BGM 缺失
时只有音效。

## 操作

- **触摸**：任意位置拖动移动自机；右下 `SLOW` 低速/精确移动（显示判定点）；
  左下 `BOMB` 放炸弹；右上暂停（`RESUME` / `SETTINGS` / `QUIT`）
- **上键（PMU 电源键）**：短按暂停/继续，长按退出游戏（固件随后重启回标题）
- **下键（GPIO61）**：短按/长按炸弹
- 自动射击；残机 3、炸弹 3、火力 0–128%；擦弹计分

会话退出（标题 `EXIT` / 上键长按）后任务会整机 `esp_restart()`，回到标题页。

## 存档与配置

`main/core/api/pod_config.c` 直接读写 NVS 命名空间 `config`，键名和格式与
SakuraPod 主固件的 `config_store` 完全一致：

- `dm_hi`（最高分）、`dm_diff` / `dm_bgm` / `dm_sfx` / `dm_touch` / `dm_fps`（设置）
- `dm_save`（CRC32 存档 blob：分数 / 符卡收集 / 通关记录）
- `volume`（u8 0–30，音频输出档位，读不到用默认 16）

分区表偏移也与主固件保持一致（`nvs` 0x9000/0x6000），所以刷过主固件的设备换刷
本固件后存档仍在。

## 主机模拟器与回归

引擎不依赖 IDF，可以直接在电脑上跑：

```bash
make -C tools/sim
tools/sim/dm_sim components/danmaku/assets/game_pack.bin \
  --frames 3600 --shots 300,900,1800,3000 --prefix /tmp/dm
# --autoplay / --title / --tap 帧,x,y / --drag 帧0,x0,y0,帧1,x1,y1
python3 tools/sim_regression.py [pack_path]
```

## 目录结构

```
CMakeLists.txt / partitions.csv / sdkconfig.defaults
components/
  danmaku/                TH08 引擎（dm_game / dm_ecl / dm_anm / dm_gfx / dm_shots / dm_save）
  esp_lcd_qspi_amoled/    QSPI AMOLED 面板驱动（Espressif）
  esp_lcd_touch/          touch 组件（Espressif）
  esp_lcd_touch_cst820/   CST820 驱动（Espressif）
main/
  main.cpp                固件入口：初始化硬件 → 起游戏任务
  Kconfig.projbuild       QSPI 时钟档位、PMU 按键/充电开关
  core/hardware/          display / touch / sd_card / power(axp2101,battery,button) / audio(cs43131,eq)
  core/api/               pod_config（NVS）、pod_audio（单流音频）
  core/utils/             deep_worker（内部大栈做 NVS 写）、task_psram、power_service（持屏）
  core/apps/danmaku/      dm_session.cpp、dm_audio.cpp
tools/                    th08_game_pack.py、th08_ecl.py、sim_regression.py、sim/
docs/                     th08.md（架构/移植记录）、th08-unfinished.md（现状与待办）、th08-gaps.md
```

## 许可

原创代码 MIT（© 2026 sAkura-IO），硬件驱动与引擎语义参考的第三方声明见
`THIRD_PARTY_NOTICES.md` 与 `LICENSES/`。
