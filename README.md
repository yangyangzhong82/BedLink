# BedLink

Minecraft Bedrock 客户端多人联机大厅模组（LeviLamina Client）。无需添加 Xbox 好友、无需端口映射，即可发布本地存档为房间或一键加入他人房间。

设计文档见 [docs/DESIGN.md](docs/DESIGN.md)。

## 构建

```powershell
xmake f -a x64 -m release -p windows --toolchain=clang-cl --target_type=client -y
xmake -y
```

产物输出到 `bin/BedLink/`。

## License

CC0-1.0 © LeviMC (LiteLDev)
