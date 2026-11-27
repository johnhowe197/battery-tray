# BatteryTray

在 Windows 任务栏实时显示无线外设电量的小工具。单文件、免安装、可移植。

- 任务栏条上每台**在用**设备一个图标（鼠标 / 键盘 / 耳机 / 手柄），按电量变色
- 电量低于 20% 变黄、低于 5% 变红、充电中为绿色
- 设备休眠或断开自动隐藏，重新使用后 15 秒内回来
- 不联网、不装驱动、不写系统目录

![任务栏效果](docs/preview.png)

## 支持设备

| 设备 | 读取方式 |
|---|---|
| 罗技无线键鼠（Unifying / Lightspeed / Bolt 接收器） | HID++ 2.0（`0x1000` / `0x1004` / `0x1001`） |
| 雷柏 MT 系列（MT760 / MT760 Mini 等） | 接收器 `0xBB` 电量通知帧，常驻监听 |
| 蓝牙耳机 | Windows 蓝牙电池属性，**仅在连接时显示** |
| 其它蓝牙设备 | Windows 蓝牙电池属性 |

说明：设备休眠时读不到属正常；耳机断开后隐藏，避免显示过期电量。

## 使用

双击 `BatteryTray.exe`：

| 操作 | 效果 |
|---|---|
| 悬停 / 右键 | 菜单：设置、设备列表、刷新、开机自启、重置位置、退出 |
| 双击贴片 | 打开设置窗口 |
| 拖动贴片 | 自定义位置（自动记忆） |

设置窗口里可以：

- 勾选要显示的设备（取消勾选即隐藏）
- 常驻显示百分比（默认关闭，仅显示图标）
- 开机自启

配置保存在 exe 同目录的 `BatteryTray.ini`。

## 构建

需要 [LLVM-MinGW (UCRT)](https://github.com/mstorsjo/llvm-mingw)，可一键安装：

```powershell
winget install MartinStorsjo.LLVM-MinGW.UCRT
```

然后：

```powershell
pwsh -NoProfile -File .\build.ps1
```

产物在 `build\BatteryTray.exe`，静态链接，无运行库依赖。

## 已知限制

- 只覆盖上表三类数据源，其它品牌私有协议不在内。
- Windows 只按整副耳机上报一个电量，无法分左右耳。
- 雷柏官方软件运行时独占 HID 通路，此时读不到雷柏电量。
- 未做代码签名，首次运行可能被 SmartScreen 提示。

## 目录

```
src/      main.cpp、app.rc、图标
build.ps1 构建脚本
docs/     设计与复现说明
```

## 许可

MIT，见 [LICENSE](LICENSE)。
