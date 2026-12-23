<p align="center"><img src="resources/icon.png" width="112" alt=""></p>

# Barline 小节线

支持简谱的 Windows 编曲软件：导入 MIDI，自定义音色，导出五线谱和简谱，还能和 AI Agent 一起编曲。

*A Windows DAW with jianpu (numbered notation): MIDI editing, custom sounds, staff and jianpu score export, and AI agents as arranging partners via CLI/MCP.*

![主界面：多轨时间线和钢琴卷帘](docs/images/window.png)

## 能做什么

- **MIDI 编曲**：导入 MIDI，每条轨有自己的颜色，音符叠在真实波形上。钢琴卷帘能画音符、改力度、量化、移调，所有操作都能撤销。
- **自定义音色**：加载 SoundFont（SF2/SF3）和 SFZ；拖入 WAV、FLAC 会自动识别音高、分配键位。也可以在软件里下载 52 种许可清楚的免费音源，或在线搜索更多。
- **简谱和五线谱**：软件内预览，播放时跟随高亮，点谱上的音符就跳到卷帘。总谱和分谱导出为 PDF、SVG 或 MusicXML，不依赖其他制谱软件。
- **混音和导出**：音量、声像、混响、静音、独奏；导出 WAV、FLAC、MP3，可带分轨和响度归一。
- **Agent 协作**：AI Agent 通过 MCP 或命令行读谱、写音符、换音色、试听渲染、看截图。修改实时出现在界面上，可以逐步撤销；也可以先放进草稿，由你对比试听后决定采用还是放弃。

| 简谱 | 五线谱 |
|---|---|
| ![简谱总谱](docs/images/jianpu.png) | ![五线谱总谱](docs/images/staff.png) |

## 使用

解压后双击 `Barline.exe`，把 MIDI 文件拖进窗口。需要 Windows 10 或 11（64 位），不用安装其他软件。

常用按键：空格播放或停止，Ctrl+Z 撤销，Ctrl+S 保存，Ctrl+滚轮缩放。双击音轨打开钢琴卷帘。

如果你有 Kong Audio 的 ChineeKONG 采样库，在“文件 → 设置”里指定它的文件夹，就能直接使用其中的国乐音色。Barline 只读取，不附带这些采样。

## 接入 Agent

在 Claude Code 里：

```powershell
claude mcp add barline -- "D:\Barline\barline-cli.exe" mcp
```

其他支持 MCP 的客户端，把启动命令设为 `barline-cli.exe mcp`。右侧的 Agent 面板有按你的安装位置写好的配置，可以直接复制。

命令行也能单独处理文件，不用打开窗口：

```powershell
barline-cli.exe export_score --file song.mid --notation jianpu --path D:\song.pdf
```

命令清单和音符写法见 [docs/AGENT.md](docs/AGENT.md)。

## 编译

需要 Visual Studio 2022（C++ 桌面开发）、CMake 3.24 以上、Ninja、Git。

```powershell
powershell -ExecutionPolicy Bypass -File tools\fetch-deps.ps1
tools\dev.cmd cmake -S cmake/deps -B build/deps -G Ninja
tools\dev.cmd cmake --build build/deps
tools\dev.cmd cmake --preset release
tools\dev.cmd cmake --build --preset release
```

程序在 `build\release\bin`。如果找不到编译器，参照 `tools\local.example.cmd` 写一个 `tools\local.cmd`。

## 许可

Barline 自己的源码采用 [MIT 许可](LICENSE)。它链接的第三方库有各自的条款，分发编译好的程序时需要一并遵守：

| 库 | 许可 |
|---|---|
| [JUCE 8](https://github.com/juce-framework/JUCE) | AGPLv3，或 JUCE 商业许可。按 AGPLv3 使用时，编译出的整个程序受 AGPLv3 约束 |
| [Verovio](https://github.com/rism-digital/verovio) | LGPLv3 |
| [FluidSynth](https://github.com/FluidSynth/fluidsynth) | LGPL 2.1 或更高版本 |
| [libsndfile](https://github.com/libsndfile/libsndfile) | LGPL 2.1 或更高版本 |
| Ogg、Vorbis、FLAC、Opus | BSD 类许可 |
| [nlohmann/json](https://github.com/nlohmann/json) | MIT |
| [Catch2](https://github.com/catchorg/Catch2)（仅测试） | BSL 1.0 |
