# 开发规范（AGENTS.md）

## 构建与环境

```bash
source /home/sakura/.espressif/tools/activate_idf_v6.1.sh
idf.py set-target esp32s31
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

- 所有配置写 `sdkconfig.defaults` / `main/Kconfig.projbuild`，不要手改 `sdkconfig`；
  改完 `rm -f sdkconfig sdkconfig.old && idf.py reconfigure`。
- 串口 `/dev/ttyACM0`（115200）。烧录会重启设备。
- 分区表与 SakuraPod 主固件相同偏移（NVS 在 0x9000/0x6000），改分区表会让存档丢失，
  非必要不要动 `partitions.csv`。

## 分层与依赖方向

```
main/main.cpp            唯一装配入口（配置 → deep_worker → 显示 → SD → 触摸 → PMU/按键 → 游戏任务）
main/core/api/           pod_config（NVS 键值，与主固件 config_store 同布局）、pod_audio（单流音频）
main/core/hardware/      显示/触摸/SD/PMU/电池/按键/音频（只依赖 IDF 驱动）
main/core/utils/         deep_worker、task_psram、power_service
main/core/apps/danmaku/  TH08 会话胶水（dm_session.cpp、dm_audio.cpp）
components/danmaku/      引擎本体，不知道面板/IDF，可主机模拟
```

- 没有 LVGL：面板由 TH08 会话独占，用 `display_draw_frame_raw[_async]()` 整帧直写。
- **PSRAM 栈任务里禁止写 flash**：NVS 读写必须走 `deep_worker_call()`（内部大栈任务）。
- 游戏任务 512KB 栈必须用 `task_create_psram_stack()` 起在 PSRAM，固定在 Core0；
  `dm_audio` 任务在 Core1。渲染/音频/DMA 等待别互相阻塞。
- `dm_session.cpp` 的启动/退出里不能重新引入 `lvgl` / `core/ui/*` / 主固件专属模块。

## 资源包

- `components/danmaku/assets/game_pack.bin` 不入库，由 `tools/th08_game_pack.py` 从
  用户自备的 `th08.dat` 生成（瘦包内嵌，全量包放 SD `/sdcard/th08/`）。
- 改了 pack 格式（`th08_game_pack.py`）必须同步 `dm_game.cpp` / `dm_session.cpp` /
  `tools/sim` 并跑 `tools/sim_regression.py`。

## 验证

- 引擎改动：`make -C tools/sim` + `tools/sim/dm_sim` 截图检查 + `tools/sim_regression.py`。
- 固件改动：`idf.py build` 通过，真机 `idf.py flash monitor` 看串口 `danmaku` 日志
  （`fps= render= wait=` 每秒一条，`session end`/`failed` 在退出时）。
- 动手前先看 `docs/th08-unfinished.md` 的现状与待办清单。
