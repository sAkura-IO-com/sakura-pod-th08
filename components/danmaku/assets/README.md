# danmaku/assets

`game_pack.bin` 不随仓库分发（原版素材版权归 ZUN / 上海アリス幻樂団 所有）。
在仓库根目录用自己合法取得的 `th08.dat` 生成：

```bash
python3 tools/th08_game_pack.py th08.dat --out components/danmaku/assets/game_pack.bin
```

生成的瘦包（约 3.8MB）会被 `components/danmaku/CMakeLists.txt` 以 BINARY 方式
内嵌进固件（缺失时也能编译，运行时报告缺少资源包）。
