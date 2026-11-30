# Paper Atlas

南开大学软件学院《高级语言编程实训》课程项目。游戏用 C++17 和 Qt 6 Widgets 实现。拖动真实的桌面窗口就能改变关卡边界，让两层楼接通，或用琥珀窗改变角色和木箱的重力方向。

## Windows 试玩

下载并解压 [PaperAtlas-Windows.zip](dist/PaperAtlas-Windows.zip)，运行其中的 `PaperAtlas.exe`。压缩包内含 Qt 和 MinGW 运行库。

这一版启动后直接进入第二关。按 `1`、`2`、`3` 切关，`R` 重置，`Esc` 返回主页。用 `A/D` 或左右方向键移动，空格、`W` 或上方向键跳跃。拖纸面空白处移动窗口，拖可调整的纸边改变大小。

## 三章地图

| 关卡 | 玩法 |
| --- | --- |
| [1 · 货运升降台 / Freight Lift](verify_shots/01_freight_lift.png) | 抬高窗底把人和箱子一起送上高台，用左窗边把箱子送到按钮上。 |
| [2 · 调车场 / Switchyard](verify_shots/02_switchyard.png) | 左右两窗有五层货道。去程送箱、回程取货，重新对接楼层后才能抵达地下旗台。 |
| [3 · 重力交换站 / Gravity Exchange](verify_shots/03_gravity_exchange.png) | 在两扇地图窗之间调度琥珀窗。避开顶刺起吊木箱，在东窗完成换吊，再从下层返回旗台。 |

## 编译与验证

在 Qt Creator 打开 [TheWorldInWindows.pro](TheWorldInWindows.pro)，使用 Desktop Qt 6.5.3 MinGW 64-bit（MinGW 11.2）构建。地图位于 [levels/windows_levels.json](levels/windows_levels.json)。

在解压后的试玩目录打开 PowerShell，运行以下命令，等待验证程序走完三关。输出目录包含通关日志和地图预览图。

```powershell
Start-Process .\PaperAtlas.exe -ArgumentList '--verify', 'verify_shots' -Wait
Get-Content .\verify_shots\verify.log
```
