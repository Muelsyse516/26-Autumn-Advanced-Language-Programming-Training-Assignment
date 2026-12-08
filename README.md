# The World in Windows

南开大学软件学院 · 2026 秋季《高级语言编程实训》期末大作业（C++17 / Qt 6 Widgets）。

一款**打破第四面墙、以真实桌面 Qt 窗口边框本身作为物理机关**的手绘铅笔速写本风格多窗口解谜游戏。

![主页面](./verify_shots/00_title.png)

## 核心玩法与特色

- **0px 无边框纯纸窗口**：全系列窗口采用无厚度边框的自绘冷压速写纸与半透明描图纸，支持自由拖曳与内侧 `10 px` 边缘裁剪/缩放，拼贴严丝合缝；
- **拖动窗口四边改写物理世界**：
  - **裁刺成桥与窗边借力**（第 01 关）：抬升窗口底边将尖刺裁切到窗外（`< 4×4 px` 判定失效），或收缩窗口推动木箱；
  - **双窗拼合与错位折纸**（第 02、03 关）：两扇独立窗口通过 `2 px` 接缝阈值与 `10 px` 磁吸拼合，支持跨窗通行与推箱；
  - **琥珀反重力透镜**（第 03–07 关）：半透明 `Lens` 描图纸叠加区域会反转重力方向，配合窗口裁剪实现重力交换与悬顶压钮（第 04 关 `Gravity Exchange`）；
  - **激光截断与信号导通**（第 06 关）：利用窗口裁切或木箱遮挡致命红色激光，同时对齐跨缝金色信号激光；
  - **裁剪拓印与跨页盖章**（第 07 关）：使用 `Trace` 描图纸裁剪并组合两窗图案进行拓印，跨页盖章生成实体平台；
  - **正反翻面与联动机关**（第 08 关）：空页靠折痕边按 `F` 翻面、按 `E` 触发拉杆联动，在多页纸间穿行解谜；
- **关卡独立小教学**：第 `03`、`06`、`07`、`08` 关卡片均配备独立 `教学` 按钮（支持鼠标点击或选中后按 `T` 进入）；
- **纯手绘笔画字引擎与合成音效**：[Handwriting.cpp](./src/render/Handwriting.cpp) 逐笔绘制 `226` 个可见字形；[SoundEngine.cpp](./src/audio/SoundEngine.cpp) 内置 16 声道混合器、14 种程序化合成音效及外部 `audio/bgm.mp3` 循环背景音乐。
- **关卡内极简手绘暂停卡片**：点击左上角关卡徽章或按 `Esc` 可冻结物理并呼出暂停卡片，支持「继续 / 重来 / 选关 / 音乐开关 / 返回标题」五项快捷操作。

## 关卡预览

| 关卡目录 | 第 01 关 | 第 04 关 · Gravity Exchange |
| :---: | :---: | :---: |
| ![目录](./verify_shots/00_chapters.png) | ![第01关](./verify_shots/01_crop.png) | ![第04关](./verify_shots/04_scale.png) |

| 第 06 关 | 第 07 关 · 裁剪拓印 | 第 08 关 · 折页翻面 |
| :---: | :---: | :---: |
| ![第06关](./verify_shots/06_hub.png) | ![第07关](./verify_shots/07-formal.png) | ![第08关](./verify_shots/08-formal.png) |

## 基本操作

| 操作 | 按键 / 鼠标 |
| :--- | :--- |
| 移动 / 跳跃 | `A / D`（或 `← / →`）移动，`W / ↑ / 空格` 跳跃 |
| 特殊机关交互 | `F` 翻面（第 08 关），`E` 交互拉杆，右键丢弃拓印（第 07 关） |
| 移动窗口 | 左键按住纸面空白处自由拖曳 |
| 缩放/裁剪窗口 | 左键拖曳可缩放纸页内侧 `10 px` 四边或四角 |
| 切关 / 小教学 / 暂停与辅助 | `1`–`8` 切关 · 目录页 `T` 进入小教学 · `Esc` 或点击左上角徽章呼出暂停卡片 · `R` 重置 · `M` 静音 · `B` 切换背景板 |

## 直接试玩（Windows）

解压 [dist/TheWorldInWindows-Windows.zip](./dist/TheWorldInWindows-Windows.zip) 后，直接双击 `TheWorldInWindows.exe` 即可运行（纯 GUI 程序，已内置 Qt 6.5.3 / MinGW 运行库与 `resources/app_icon.ico` 手绘应用图标）。

## 源码构建与自动化验证

- **构建环境**：Qt 6.5.3（MinGW 11.2 64-bit）、C++17、Windows WinMM / User32
- **Qt Creator**：打开 [TheWorldInWindows.pro](./TheWorldInWindows.pro)，选择 `Desktop Qt 6.5.3 MinGW 64-bit` 套件编译运行；
- **命令行构建**：
  ```powershell
  qmake TheWorldInWindows.pro
  mingw32-make -j4
  ```
- **自动化物理、教学与渲染验证**：
  ```powershell
  .\release\TheWorldInWindows.exe --verify-quick verify_shots
  .\release\TheWorldInWindows.exe --verify-tutorials verify_shots
  ```
  验证完成后会在 `verify_shots/verify.log` 输出各关卡求解、接缝物理、渲染缓存、音频混音及小教学集成测试结果，并导出验证截图。

## 目录结构

```text
.
├── TheWorldInWindows.pro          # Qt 6 / C++17 工程文件与自动部署配置
├── TheWorldInWindows_resource.rc  # Windows 应用图标与版本资源定义
├── resources/
│   └── app_icon.ico               # 手绘主角风格应用图标
├── audio/
│   └── bgm.mp3                    # 外部背景音乐（WinMM MCI 循环播放）
├── levels/
│   └── windows_levels.json        # 第 01–06 关数据驱动配置文件（同时编译进 qrc 内置兜底）
├── src/
│   ├── main.cpp                   # 程序入口与 --verify-quick / --verify-tutorials 验证套件
│   ├── core/                      # 类型契约、关卡数据模型与 JSON/内置关卡加载器
│   ├── physics/                   # 60Hz 固定步长多窗物理、接缝通行、激光、拓印与翻面引擎
│   ├── render/                    # 粗粝素描铅笔渲染器、位图缓存与手绘笔画字引擎（Handwriting）
│   ├── ui/                        # 无边框纸页窗口、标题目录页、背景板与多窗控制器
│   └── audio/                     # WinMM 16声道内存混音合成器与外部 BGM 播放器
├── verify_shots/                  # 自动化验收实机截图与字形表
└── dist/
    └── TheWorldInWindows-Windows.zip  # Windows 独立可运行发布包
```
