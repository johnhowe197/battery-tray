# BatteryTray（无线外设电量托盘）

![任务栏效果](docs/preview.png)

免安装的 Windows 小工具：在任务栏旁显示无线键盘、鼠标、耳机、麦克风等外设的电量。纯 Win32 + C++，无运行时依赖，不联网，不装驱动。

## 用法

双击 `BatteryTray.exe`。设备电量以图标 + 百分比的形式显示在任务栏旁的悬浮条上。

| 操作 | 效果 |
|---|---|
| 左键拖动 | 移动悬浮条位置 |
| 左键双击 | 打开设置窗口 |
| 右键 | 菜单：设置 / 设备列表 / 刷新 / 重置位置 / 退出 |

## 设置

- 设备显示/隐藏、彻底删除与恢复
- 常驻显示百分比
- 刷新间隔：1 / 5 / 10 / 15 / 30 / 60 分钟，默认 15 分钟（写入 `BatteryTray.ini` 的 `[ui] poll_min`）
- 立即刷新、重置位置

配置保存在 exe 同目录的 `BatteryTray.ini`，删除该文件即恢复默认。

## 支持设备

| 设备 | 读取方式 |
|---|---|
| 罗技无线键鼠（Unifying / Lightspeed / Bolt） | HID++ 2.0 |
| 雷柏 MT 系列（MT760 等） | `0xBB` 电量通知帧（推送，缓存上次读数） |
| 蓝牙耳机 / 麦克风 / 其它蓝牙设备 | 系统蓝牙电池属性，耳机仅连接时显示 |

图标按设备名识别：鼠标、键盘、耳机、麦克风（名称含「麦克风/Microphone/Mic」）、手柄，其余用通用图标。

## 已知限制

- 不提供开机自启：程序写注册表启动项会被部分安全策略拒绝。如需自启，请手动在 `shell:startup` 放一个快捷方式。
- 程序未购买代码签名证书，首次运行会触发 SmartScreen「无法识别的应用」，点「更多信息 → 仍要运行」。
- 雷柏官方软件（`RapooOfficeDev`）运行时会独占 HID，读不到雷柏电量。
- 设备休眠时读不到属正常，唤醒后下一次刷新会恢复。

## 编译

依赖 LLVM-MinGW (UCRT)：`winget install MartinStorsjo.LLVM-MinGW.UCRT`

```powershell
pwsh -NoProfile -File .\build.ps1
```

产物在 `build\BatteryTray.exe`。若本机有名为 `CN=johnhowe Local Tools` 的代码签名证书，脚本会自动签名（仅本机有效），没有则跳过。

## 许可

MIT，见 `LICENSE`。

