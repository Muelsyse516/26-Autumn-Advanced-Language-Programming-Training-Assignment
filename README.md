# The World in Windows

南开大学软件学院 · 2026 秋季《高级语言编程实训》期末大作业（C++17 / Qt 6 Widgets）。

一款**打破第四面墙、以真实桌面 Qt 窗口边框本身作为物理机关**的手绘铅笔速写本风格多窗口解谜游戏。

![主页面](./verify_shots/00_title.png)

## 核心玩法与特色

- **0px 无边框纯纸窗口**：全系列窗口采用无厚度边框的自绘冷压速写纸与半透明描图纸，拼贴严丝合缝、叠窗零遮挡；
- **拖动窗口四边改写物理世界**：
  - **窗底电梯**：上拉窗口底边框，同步托举主角与重木箱上高台；
  - **裁刺成桥**：将窗口底边抬升至尖刺上方，直接把尖刺裁切到窗外，踩着窗口底边框安全过坑；
  - **窗边拨箱**：向内收缩窗口左右边，隔墙把远处木箱拨到压力按钮上开启闸门；
  - **双窗折纸空间**：将东楼与西楼两扇独立窗口上下错位磁吸拼合，跨窗搬运木箱并重新对齐楼层；
  - **窄条琥珀反重力窗**：自由拉窄半透明琥珀描图纸，将重木箱精准悬顶压住天花板按钮；
- **100% 零系统字库的纯手绘笔画字引擎**由 [Handwriting.cpp](./src/render/Handwriting.cpp) 逐笔绘制 145 个可见字形。

## 关卡预览

| 关卡手账目录 | 第 1 关 · 裁切世界 |
| :---: | :---: |
| ![目录](./verify_shots/00_chapters.png) | ![第1关](./verify_shots/01_crop.png) |

| 第 3 关 · 折纸大楼 | 第 4 关 · 悬顶之重 | 第 5 关 · 终幕 |
| :---: | :---: | :---: |
| ![第3关](./verify_shots/03_fold.png) | ![第4关](./verify_shots/04_suspend.png) | ![第5关](./verify_shots/05_windows.png) |

| 第 6 关 · 错尺 | 第 7 关 · 倒影双井 | 第 8 关 · 四窗转盘 |
| :---: | :---: | :---: |
| ![第6关](./verify_shots/06_scale.png) | ![第7关](./verify_shots/07_mirror.png) | ![第8关](./verify_shots/08_hub.png) |

## 基本操作

| 操作 | 按键 / 鼠标 |
| :--- | :--- |
| 移动 / 跳跃 | `A / D`（或 `← / →`）移动，`W / ↑ / 空格` 跳跃 |
| 移动窗口 | 左键按住纸面空白处自由拖曳 |
| 缩放窗口边框 | 左键拖曳可缩放纸页内侧 `10 px` 四边或四角 |
| 切关 / 重置 / 返回主页 | `1`–`8` 切关 · `R` 重置 · `Esc` 返回主页（主页按 `Esc` 退出） |

## 直接试玩（Windows）

解压 [dist/TheWorldInWindows-Windows.zip](./dist/TheWorldInWindows-Windows.zip) 后，直接双击 `TheWorldInWindows.exe` 即可运行（纯 GUI 程序，已内置 Qt 6.5.3 / MinGW 运行库，不弹终端窗）。

## 源码构建与自动化验证

- **构建环境**：Qt 6.5.3（MinGW 11.2 64-bit）、C++17、Windows WinMM / User32
- **Qt Creator**：直接打开 [TheWorldInWindows.pro](./TheWorldInWindows.pro)，选择 `Desktop Qt 6.5.3 MinGW 64-bit` 套件编译运行；
- **命令行构建**：
  ```powershell
  qmake TheWorldInWindows.pro
  mingw32-make -j4
  ```
- **自动化物理与视觉验证**：
  ```powershell
  .\release\TheWorldInWindows.exe --verify verify_shots
  ```
  验证完成后会在 `verify_shots/verify.log` 记录八关通关、物理边界与界面检查，并导出合成验证截图。

## 目录结构

```text
.
├── TheWorldInWindows.pro       # Qt 6 / C++17 工程文件与自动部署配置
├── levels/
│   └── windows_levels.json     # 八关数据驱动配置文件
├── src/
│   ├── main.cpp                # 程序入口与 --verify 自动化验证套件
│   ├── core/                   # 类型契约、关卡数据模型与 JSON 加载器
│   ├── physics/                # 60Hz 固定步长多窗扫掠物理、裁刺、木箱与跨缝引擎
│   ├── render/                 # 粗粝素描铅笔渲染器与纯手绘笔画字引擎（Handwriting）
│   ├── ui/                     # 无边框纸页窗口、手绘主页面与多窗控制器
│   └── audio/                  # WinMM 内存合成纸面与机关音效
├── verify_shots/               # 自动化验收实机合成截图与字形表
└── dist/
    └── TheWorldInWindows-Windows.zip  # Windows 独立可运行发布包
```
