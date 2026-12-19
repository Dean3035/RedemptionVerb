<div align="center">

# RedemptionVerb（救赎混响）

**原生全中文 Windows x64 VST3 多引擎混响插件**  
*专为现代音乐制作与混音打造 · 4 大底层 DSP 引擎 × 8 种声学空间 × 64 个实战中文预设*

[简体中文](README.md) · [English](README_EN.md) · [使用速查手册](USAGE.md)

[![Release](https://img.shields.io/github/v/release/Dean3035/RedemptionVerb?label=Release&color=f5c518)](https://github.com/Dean3035/RedemptionVerb/releases/latest)
[![Platform](https://img.shields.io/badge/Platform-Windows%20x64-00d8ff)](https://github.com/Dean3035/RedemptionVerb/releases/latest)
[![Format](https://img.shields.io/badge/Format-VST3-00d8ff)](https://github.com/Dean3035/RedemptionVerb/releases/latest)
[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](LICENSE)

[**⬇️ 下载 Windows 64 位一键安装包 (v1.0.0)**](https://github.com/Dean3035/RedemptionVerb/releases/latest)

<br>

<img src="docs/ui-preview.png" alt="RedemptionVerb 主界面预览（大厅 Hall）" width="100%">

</div>

---

## 插件定位

**RedemptionVerb（救赎混响）** 是由 **Redemption Studio (RS)** 打造的开源全中文 VST3 混响插件，基于 **C++20 + JUCE 8** 编写，采用高对比度赛博朋克矢量 HUD 界面。

它聚焦音乐人与混音师在日常编曲中真正高频的痛点：
- **零语言门槛**：从引擎名、旋钮、预设到悬停大白话教学提示，全界面原生中文，边调音边理解混响声学原理。
- **一套外壳统一控制 4 大引擎、8 种空间**：所有空间模式均完成响度匹配与 RT60 衰减标尺对齐，切换空间采用 **20 ms 双槽零爆音余弦淡变**，盲听对比顺滑不跳电平。
- **所见即所得的混音监测**：实时原声/混响双频谱、可拖拽高低切滤波、18 柱分段 LED 尾音动态矩阵、智能自动闪避表与竖向相位安全监测，一眼避开混浊与低频反相。

---

## 特色模式界面预览

<table>
  <tr>
    <td width="50%" align="center">
      <img src="docs/ui-preview-shimmer.png" alt="仙气 Shimmer 模式界面" width="100%"><br>
      <sub><b>仙气 Shimmer · 极光八度云层</b>：环路移调（+12st / +7st / 双声部 ±7c）+ 高八度青光泛音灯柱</sub>
    </td>
    <td width="50%" align="center">
      <img src="docs/ui-preview-nonlin.png" alt="门限 Nonlin 模式界面" width="100%"><br>
      <sub><b>门限 Nonlin · 80s 爆发军鼓</b>：经典 AMS RMX16 平台残响 + 15 ms 陡峭切断 + 复古染色</sub>
    </td>
  </tr>
</table>

---

## 4 大核心混响引擎 × 8 种空间模式

| 底层引擎架构 | 空间模式 | 声学特性 | 推荐场景 |
| :--- | :--- | :--- | :--- |
| **1. Jon Dattorro 8 字形金属板** | **板式 Plate** | 瞬态极密、中高频顺滑贴耳、零早期离散回声 | 流行主唱、军鼓、80s 合成器 |
| **2. 8 通道 Hadamard FDN**<br>*(现代反馈延迟网络)* | **房间 Room** | 短距自然早期反射、紧致有空气感 | 鼓组总线粘合、说唱人声、吉他、立式钢琴 |
| | **混响室 Chamber** | 温暖致密的中频包裹感（参考经典混响室） | R&B / Neo-Soul 人声、电钢、浑厚军鼓 |
| | **大厅 Hall** | 宽阔音乐厅纵深，自然大气 | 抒情副歌、电音副歌、弦乐、电吉他 Solo |
| | **教堂 Cathedral** | 宏大石质穹顶长残响与温润高频吸收 | 史诗弦乐、管风琴、电影钢琴、副歌推浪 |
| | **深空 Space** | 4 级超密扩散云层、弱化墙面边界 | Dream-Pop / Ambient 铺底、后摇音墙 |
| **3. FDN + 双窗 Hann OLA 环路移调** | **仙气 Shimmer** | `+12st` / `+7st` / `双声部 (±7c)` 圣光泛音 + 9 kHz 护耳低通 | 氛围云层、电钢/吉他升华、间奏铺底 |
| **4. 4 级 FIR 扩散 + 128 路抽头平台** | **门限 Nonlin** | 80s 平台能量残响 + 15 ms 陡峭切断 | 80s 爆发军鼓、电子打击、复古门限人声、转场冲击 |

---

## 核心功能亮点

- **64 个有据可查的实战中文出厂预设**：按「**8 大轨道与曲风用途 × 每类 8 个**」（流行人声、电子人声与切片、鼓组与打击、吉他与弦乐、钢琴与键盘、电子合成器、氛围与转场、发送轨专用）组织，支持按**轨道用途**与**混响类型**双维浏览；选中任意预设底部即给出声学调音依据，同时支持保存/管理个人 `.rvpreset` 用户预设。
- **实时干/湿双频谱 + 独立 12 / 24 / 36 dB/oct 高低切**：青色原声曲线、黄色混响曲线、白色滤波曲线同屏显示；直接拖动准星圆点切频并同步写入 DAW 自动化。
- **18 柱赛博分段 LED 尾音动态**：播放音频时实时滚动呈现原声与尾音消散轨迹；暂停或调参时自动进入流动光波预览。
- **智能自动闪避（Smart Ducking）+ 竖向相位安全监测**：干声响起自动压低混响、停顿瞬间丝滑浮出；右侧竖向相位条清晰标示 `+1` 安全 / `0` 宽广 / `-1` 反相警告，配合过载灯与内置软限幅守护输出。
- **三档年代染色与节拍同步预延迟**：`清澈` / `温暖` / `复古` 一键切换质感；预延迟支持自由毫秒与宿主 BPM 节拍同步。
- **为高效混音打磨的细节体验**：
  - 刚加载默认 `干湿比 = 0%`（零打扰纯原声）；
  - 顶栏 **15 ms 无爆音一键旁通**、**A/B 实时快照对比**（含预设名同步）、发送轨专用 **「锁干湿」**；
  - 双击旋钮下方数值框直接键盘输入（支持 `8.5k`、`180Hz`、`45ms`、`3.2s`、`35%` 等格式），`Shift` 拖动精调、双击旋钮复位；
  - **`85% ~ 200%` 六档纯矢量高分屏缩放**（全局持久化），关闭插件窗口自动停止 UI/FFT 刷新实现零图形开销；
  - 音频回调线程严格零堆分配、零锁、零文件 I/O，全实时线程安全。

更多操作与 64 个预设完整清单，请参阅 [**使用速查手册 (USAGE.md)**](USAGE.md)。

---

## 一键下载与 Windows VST3 安装说明

### 运行环境要求
- **操作系统**：Windows 10 / Windows 11（64 位 x64）
- **支持宿主**：Ableton Live 12（重点测试验证）、Cubase、FL Studio、Reaper、Studio One、Bitwig Studio 等所有支持 **VST3** 的 64 位 DAW

### 安装步骤
1. 前往 [**GitHub Releases 最新版本页面**](https://github.com/Dean3035/RedemptionVerb/releases/latest) 下载安装程序：`RedemptionVerb_v1.0.0_Win64_Setup.exe`。
2. 如正在运行 DAW，请先关闭或从轨道移除旧版实例，再双击运行安装向导（需管理员权限以写入系统 VST3 目录）。
3. 默认安装路径为标准 Windows VST3 目录：
   ```text
   C:\Program Files\Common Files\VST3\RedemptionVerb.vst3
   ```
4. 打开 DAW 并执行「重新扫描插件」，在 **VST3 → `RedemptionAudio` → `RedemptionVerb`** 下即可加载使用。

> **用户数据与预设目录**（升级或卸载均不会删除你的个人预设）：
> - 自建预设：`%APPDATA%\RedemptionAudio\RedemptionVerb\UserPresets\*.rvpreset`
> - 界面缩放配置：`%APPDATA%\RedemptionAudio\RedemptionVerb\ui_settings.json`

---

## 从源码构建（开发者）

### 环境准备
- Windows 10 / 11 (x64)
- **Visual Studio 2022**（勾选「使用 C++ 的桌面开发」，MSVC 支持 C++20）
- **CMake** `>= 3.22`、**Ninja**、**Git**
- *（可选）* Python 3（安装 `numpy`、`matplotlib`）用于运行全套离线 DSP QA 与声学图表检验
- *（可选）* Inno Setup 6 用于重新打包 Windows 安装程序

> 首次配置时，CMake 会通过 `FetchContent` 自动拉取并本地缓存固定版本 **JUCE `8.0.18-security`** 至 `.deps/` 目录。

### 方式一：标准 CMake 构建 VST3
```powershell
git clone https://github.com/Dean3035/RedemptionVerb.git
cd RedemptionVerb

# 在 Visual Studio 2022 x64 Native Tools 命令行中执行：
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target RedemptionVerb_VST3
```
构建产物位于 `build\RedemptionVerb_artefacts\Release\VST3\RedemptionVerb.vst3`。

### 方式二：使用仓库一键脚本（自动加载 VS 2022 环境 + 离线 QA）
```powershell
# 编译 Release VST3 并执行完整离线 DSP 体检（不触碰系统 VST3 目录）
powershell -ExecutionPolicy Bypass -File tools\build_and_test.ps1 -Stage v1.0

# 可选：部署到系统 VST3 目录（部署前请关闭 DAW）
powershell -ExecutionPolicy Bypass -File tools\build_and_test.ps1 -Stage v1.0 -Deploy

# 可选：打包 Windows x64 安装程序至 dist/
powershell -ExecutionPolicy Bypass -File tools\build_installer.ps1
```

---

## 开源协议

本项目基于 **GNU General Public License v3.0 (GPL-3.0)** 开源发布，完整条款见 [LICENSE](LICENSE)。  
本项目使用的 JUCE 8 框架亦遵循 GPL-3.0 开源条款；如需在闭源商业产品中复用本代码或 JUCE，请遵守对应开源协议与 JUCE 官方授权要求。

---

<div align="center">
Made with ❤️ by <b>Redemption Studio (RS)</b>
</div>
