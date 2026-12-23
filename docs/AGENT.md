# Barline Agent 协作指南（CLI 与 MCP）

这份说明同时面向**用户**和 **AI 助手**。通过命令行工具 `barline-cli.exe` 或 MCP（Model Context Protocol），AI 助手可以直接读写 Barline 工程、分析调性与和弦、修改音符、切换音色、试听测量和导出乐谱。

- **程序开着时**：`barline-cli` 和 MCP 通过本机命名管道直接操作当前打开的工程，界面实时更新，每一步都会记入撤销历史并标注操作者。
- **程序没开时**：加上 `--file <工程路径>`，工具会直接读写 `.barline` 文件（也支持只读打开 `.mid`）。

---

## 一、接入 AI 助手

把下面示例里的 `<安装目录>` 替换为实际存放 `barline-cli.exe` 的目录。

### 1. Claude Code

```powershell
claude mcp add barline -- "<安装目录>\barline-cli.exe" mcp
```

如果要离线操作某个固定工程文件，可在末尾加上 `--file`：

```powershell
claude mcp add barline -- "<安装目录>\barline-cli.exe" mcp --file "D:\music\song.barline"
```

### 2. Codex（`config.toml`）

在 Codex 的配置文件 `config.toml` 中加入：

```toml
[mcp_servers.barline]
command = "<安装目录>\\barline-cli.exe"
args = ["mcp"]
```

离线模式示例：

```toml
[mcp_servers.barline]
command = "<安装目录>\\barline-cli.exe"
args = ["mcp", "--file", "D:\\music\\song.barline"]
```

### 3. 其他 MCP 客户端

任何支持 stdio 的 MCP 客户端（如 Claude Desktop、Cursor 等）都可以使用如下配置：

```json
{
  "mcpServers": {
    "barline": {
      "command": "<安装目录>\\barline-cli.exe",
      "args": ["mcp"]
    }
  }
}
```

接入后，客户端还会自动获取内置文档资源 `barline://guide` 和工程总览资源 `barline://project/overview`。

---

## 二、两种协作模式

在 Barline 中，用户可以决定 AI 助手的修改如何生效（仅用户可切换，AI 不能自己切换）：

1. **直接模式（`direct`）**
   - AI 的每一次修改直接作用于当前工程，界面立即刷新。
   - 历史记录中会标注来源（例如 `agent:claude-code`）。
   - 直接模式下，AI 只能撤销/重做自己做的最近一步，不能越权撤销用户的修改。
2. **草稿模式（`draft`）**
   - AI 的修改会进入一条独立的草稿分支，不会改动主工程。
   - 界面上可以对比“原版”和“草稿”，由用户试听后决定**采用**或**放弃**。
   - 若用户同时改了同一条轨道，采用时会按轨道做三方合并并提示冲突，由用户决定保留哪一版。
   - 离线 `--file` 模式始终是直接模式。

---

## 三、命令一览

所有命令同时作为 MCP 工具和 CLI 子命令存在（共 47 条，其中 3 条仅限用户调用）。

### 读取与分析
- `get_overview`：获取标题、当前文件、有没有未保存的修改、版本号 `revision`、小节数、时长、速度/拍号/调号/标记、草稿状态及每条轨的摘要。**每次操作前先调用。**
- `get_notes`：按 `[from_bar, to_bar]` 读取指定轨道的 NoteText 音符文本（可加 `with_ids: true` 获取 `#id`）。
- `analyze`：估计调性、半小节和弦进行以及轨道统计（音域、最大复音数、每小节音符数、活跃小节）。
- `get_history`：查看最近的撤销历史和当前位置。
- `search_sounds`：搜索已安装音色，返回 `{library, preset}` 和音域 `low`/`high`。
- `render_preview`：把指定小节试渲染为 WAV，返回整体响度（LUFS）、真峰值、分轨峰值/RMS、超音域音符、静音轨和削波警告。
- `screenshot`：截取 Barline 窗口画面（仅在程序窗口打开时可用）。

### 曲目信息与速度/调号
- `set_song`：修改标题、副标题、作曲、编曲。
- `set_tempo` / `remove_tempo`：添加、修改或删除速度事件（BPM）。不能删除 `1:1` 处的初始速度。
- `set_time_signature`：在指定小节开头设置拍号。
- `set_key`：在指定小节开头设置调号（如 `"C"`、`"Am"`、`"Bb major"`、`"F# minor"`）。
- `add_marker` / `remove_marker`：添加或删除段落标记。
- `set_master`：设置总输出增益（`-60..12` dB）。

### 轨道与混音
- `add_track` / `remove_track` / `move_track` / `update_track`：新建、删除、排序轨道，或修改轨名、家族、颜色、打击乐标志和记谱参数（谱号、谱表数、移调半音数）。
- `set_sound`：为轨道技法指定音色 `{library, preset}`。
- `add_articulation` / `rename_articulation` / `remove_articulation`：增加、改名或删除演奏技法（删除正在使用的技法时需传 `move_to`）。
- `set_mix`：调整轨音量（dB）、声像（`-1..1`）、混响发送（`0..1`）、静音和独奏。

### 音符编辑
- `write_notes`：写入 NoteText 音符文本。`mode: "add"` 追加；`mode: "replace"` 替换 `[from_bar, to_bar]`（新音符起点必须在该范围内）。
- `delete_notes`：按小节范围、`ids`、`pitches` 的交集删除音符。
- `update_notes`：批量移调、改力度（`velocity_set` / `velocity_add` / `velocity_scale`）、平移（`shift_beats`）、缩放时值或换技法。
- `quantize`：量化到网格（如 `"1/8"`、`"1/16"`、`"1/8T"`），支持 `strength`、`swing`、`ends`。
- `humanize`：按固定随机种子对时间和力度做人性化抖动（同 `seed` 结果一致）。
- `copy_notes`：把一段音符复制到另一轨道或小节，支持移调与 `add`/`replace`。

### 事务与历史
- `batch`：把多条编辑命令（也可混入 `get_notes`/`analyze`）合并为一个原子事务和一个撤销步骤，任意一步失败整体回滚；`dry_run: true` 只预览不提交。
- `undo` / `redo`：撤销或重做。
- `checkpoint` / `restore_checkpoint`：给当前状态打检查点并按名恢复（作为一条新的可撤销步骤）。

### 工程文件与导出
- `new_project` / `open_project` / `save_project`：新建、打开、保存 `.barline` 工程（有未保存修改时，AI 不能直接替换当前工程）。
- `import_midi` / `export_midi`：导入（`new` 或 `append`）或导出标准 MIDI 文件。
- `export_audio`：导出 `wav`、`wav32`、`flac` 或 `mp3`，可导出分轨（`stems: true`）和峰值归一化。
- `export_score`：导出五线谱（`staff`）或简谱（`jianpu`），支持 `pdf`、`svg`、`musicxml`（仅五线谱），可选分谱与和弦标记。

### 窗口控制与建议
- `transport`：控制播放、停止、切换或跳转小节（除非用户想听，AI 不要主动播放）。
- `suggest_sound_download`：缺少合适音色时向用户提出免费音源下载建议；AI **不能**自行开始下载。

### 仅限用户调用（不暴露给 MCP）
- `set_agent_mode`：切换 `direct` / `draft`。
- `accept_draft`：采用草稿（有冲突时需用 `take_draft` / `take_main` 指定）。
- `discard_draft`：放弃草稿。

---

## 四、音符文本格式（NoteText）

每行一个音符或和弦，小节号和拍号都**从 1 开始**，拍单位是当前拍号的分母（如 3/4 拍中每小节 3 拍）：

```text
# 注释行和空行会被忽略
17:2.5 E5 0.5 v96              # 小节:拍  音高  时值(拍)  力度(1..127，默认 96)
17:3 A3+C4+E4 1 v80 @轮指      # 用 + 写和弦；@ 后接技法名或索引
18:1 G5 1/3                    # 支持分数时值（如三连音 1/3）
18:2 C4 120t                   # 也可直接写 tick 时值
```

- `get_notes` 返回 `with_ids: true` 时，每行末尾会附带 `#<id>`，且不会合并和弦，方便随后传给 `update_notes` 或 `delete_notes`。
- 音名支持升降号（如 `C#4`、`Bb3`、`F#5`），八度遵循 `C4 = 60`。

---

## 五、完整例子

### 例子 1：在第 9～12 小节加一条长笛副旋律

1. 先读取工程总览，记下 `revision`：
   `get_overview {}`
2. 分析该段和弦与调性：
   `analyze {"from_bar": 9, "to_bar": 12}`
3. 查找长笛音色（确认 `low`/`high` 音域）：
   `search_sounds {"query": "长笛", "limit": 5}`
4. 用 `batch` 一次完成建轨并写入音符（假设 `revision` 为 5，音色返回 `{"library":"sf2:default","preset":"0:73"}`）：

```json
{
  "base_revision": 5,
  "label": "添加长笛副旋律（9-12 小节）",
  "steps": [
    {
      "op": "add_track",
      "args": {
        "name": "长笛副旋律",
        "family": "winds",
        "sound": { "library": "sf2:default", "preset": "0:73" },
        "notes": "9:1 G5 1 v78\n9:2 F5 1 v76\n9:3 E5 2 v82\n10:1 D5 1.5 v74\n10:2.5 E5 0.5 v72\n10:3 C5 2 v80\n11:1 A5 1 v84\n11:2 G5 1 v80\n11:3 F5 2 v78\n12:1 E5 4 v72"
      }
    },
    {
      "op": "set_mix",
      "args": { "track": "长笛副旋律", "gain_db": -3, "pan": -0.2, "reverb": 0.25 }
    }
  ]
}
```

5. 试渲染检查响度、削波与音域：
   `render_preview {"from_bar": 9, "to_bar": 12}`

### 例子 2：把钢琴轨第 1～16 小节整体升高大二度并量化

先调用 `get_overview` 获取最新 `revision`（假设为 8），再用 `batch` 原子执行：

```json
{
  "base_revision": 8,
  "label": "钢琴 1-16 小节升大二度并量化到 1/16",
  "steps": [
    {
      "op": "update_notes",
      "args": { "track": "钢琴", "from_bar": 1, "to_bar": 16, "transpose": 2 }
    },
    {
      "op": "quantize",
      "args": { "tracks": ["钢琴"], "from_bar": 1, "to_bar": 16, "grid": "1/16", "strength": 0.85 }
    }
  ]
}
```

如果第 1～16 小节同时需要调号跟着移调，可在同一 `batch` 里再加一步 `set_key`。

### 例子 3：检查全曲音域并处理缺失音色

1. 获取总览，确认每条轨的 `pitch_range`：
   `get_overview {}`
2. 分段做 `analyze`，核对有没有超过目标乐器舒适音域的乐句，或用 `render_preview` 查看程序直接给出的超音域音符警告：
   `render_preview {"from_bar": 1, "to_bar": 16}`
3. 若发现某个音符超出音域（例如长笛出现了 `B3`），先用 `get_notes {"track": "长笛", "from_bar": 1, "to_bar": 16, "with_ids": true}` 找到对应 `#id`，再调用 `update_notes {"track": "长笛", "ids": [1234], "transpose": 12}` 移高八度。
4. 如果当前没有合适的音色（例如想要竖琴但 `search_sounds {"query": "harp"}` 没找到），调用：

```json
{
  "query": "harp",
  "reason": "第 9-16 小节分解和弦需要更自然的拨弦竖琴音色。"
}
```

程序会把建议展示给用户，由用户决定是否下载。

---

## 六、命令行用法

```powershell
# 查看帮助 / 全部命令 / 单个命令详情
.\barline-cli.exe
.\barline-cli.exe ops
.\barline-cli.exe ops --json --pretty
.\barline-cli.exe help write_notes

# 查看 Barline 是否正在运行及当前打开的工程
.\barline-cli.exe status --pretty

# 调用命令（参数名中的下划线可写作连字符）
.\barline-cli.exe get_overview --file "D:\music\song.barline" --pretty
.\barline-cli.exe get_notes --file "D:\music\song.barline" --track 1 --from-bar 1 --to-bar 4 --text
.\barline-cli.exe write_notes --file "D:\music\song.barline" --track "钢琴" --mode add --text @notes.txt
.\barline-cli.exe quantize --file "D:\music\song.barline" --tracks 1,2 --grid 1/16 --strength 0.8
.\barline-cli.exe batch --file "D:\music\song.barline" --args @steps.json
```

常用参数规则：
- `--key-name` 自动映射到 `key_name`。
- 数字、布尔（`true`/`false`/`--flag`/`--no-flag`）、数组（`a,b,c` 或 JSON `[...]`）、对象（JSON `{...}`）会按命令 schema 自动转换。
- `--args @file.json` 或 `--args -`（stdin）可传入完整 JSON 参数对象；后续 `--key value` 会覆盖同名字段。
- `--text @notes.txt` 或 `--notes @notes.txt` 会按 UTF-8 读取音符文本文件。
- 程序窗口开着时，从命令行和 MCP 进来的操作一律按 Agent 记录：`--client my-agent` 的名字会出现在历史里，不写则显示为“命令行”。切换模式、采用或放弃草稿只能由用户在窗口里点。
- 用 `--file` 直接处理文件时，不加 `--client` 视为用户本人，加上后按 Agent 记录。
- 退出码：`0` 成功，`1` 命令执行失败，`2` 用法错误，`3` 无法连接到运行中的 Barline。

---

## 七、常见问题

**Q：提示“无法连接到正在运行的 Barline”怎么办？**
- 确认 Barline 主程序正在运行，并且设置中允许 Agent 访问。
- 如果只是离线处理文件，请加上 `--file "D:\music\song.barline"`。

**Q：为什么 `--file` 传了 `.mid` 文件后不能直接修改？**
- MIDI 文件缺少 Barline 的工程元数据（如技法、混音与撤销信息），所以 `.mid` 以只读模式打开。先调用 `save_project` 指定一个 `.barline` 路径保存，再继续编辑。

**Q：为什么编辑时提示 `base_revision` 不一致？**
- 这说明你读取工程之后，用户或其他工具又修改了它。重新调用 `get_overview` / `get_notes` 确认最新状态，再带上新的 `base_revision` 提交。

**Q：为什么 `file` 模式下保存失败，提示“已被外部修改”？**
- `barline-cli` 在保存前会比对文件的大小、修改时间和 SHA-256 哈希，防止悄悄覆盖你在其他编辑器或另一窗口里的修改。请重新打开该文件，或用 `save_project` 另存为新路径。

**Q：为什么 `render_preview` / `screenshot` / `transport` 返回“当前环境不支持”？**
- `screenshot`、`transport` 和 `suggest_sound_download` 需要打开 Barline 窗口。渲染和导出在 `--file` 模式下也能用。
