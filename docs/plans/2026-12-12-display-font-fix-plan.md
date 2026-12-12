# MiniCAD 显示、字体与字号问题修复计划（`sa-embed`）

- **制定日期**：2026-12-12
- **文档分工（姊妹计划关系）**：原合集计划已按职责拆分为两份独立计划并并行推进：
  - **本计划（显示、字体与字号修复）**：`docs/plans/2026-12-12-display-font-fix-plan.md` — 负责全部字体解析、SHX 虚拟机/高度口径、钢筋符号、系统 TTF 与糊块、字宽撞字、富文本/编码转义、纸空间 1 号视口、离群空块废图、高版本天正文字、`ACAD_TABLE` 代理与潜伏显示缺陷。
  - **姊妹计划（性能提升与多线程加速）**：`docs/plans/2026-12-12-performance-multithreading-plan.md` — 负责单核算法热点（`Spline`/`BlockEntity`/`InsertEntity`/`HatchEntity`/`BlockTessCache`/跨视口复用）、字体缓存去重与 TTF 三角化性能、Web/WASM `Aborted()` 崩溃与宿主 `embed.html` 熔断、渐进构建 $O(F^2)$ 与只读跳过 `RecordSource`、`SqliteExporter` 体积/面积上限、死 UNC 外参阻塞，以及 `SaDwgTool` 原生多核并行与 Web Worker 多线程演进。
- **适用基线**：
  - 上游 `upstream/main`（`CHMOSE023/MiniCAD`）：`9740e7f`（`v0.8.4` + EXB 导入，2026-11-11）
  - 远端 `origin/sa-embed`（`zhanglongxiao111/MiniCAD`）：`501e7a7`（合入 PR #1 `sa.11`、PR #3 `sa.12`、PR #4 单测修正、PR #2 `sa.13` 新建标注比例）
  - SA-AIAPP 现网打包：`vendor/minicad/93bc7ac-sa.12`（`SaDwgTool.exe` v0.8.4 + `MiniCADWeb` + `SaDwgText`）
- **实测依据**：基于大兴城建真实项目（`D0474_大兴城建`）全量盘点（1,643 文件 / 947 交付图）、24 张分层深度样本（`S01`–`S20`，含 4 对天正原生 vs `_t3` 对照）、60 张高危扫速（累计 84 张）、18 张超清局部复核截图及交叉验证终审结论。
- **阶段声明**：本文件为纯方案与验收计划，暂不改动任何源码；后续按两阶段推进，严格遵循 TDD 与只修根因原则。

---

## 一、上游与远端对账及开工前同步步骤

### 1.1 上游与远端最新提交核查（2026-12-12 实测 `git fetch`）

- **`upstream/main`（`CHMOSE023/MiniCAD`）**：在 `9740e7f` 之后 **0 笔新增提交**，`upstream/dev` 停在 `68df6aa`（0 笔新增），上游仓库开放 PR 为 **0**。
- **`origin/sa-embed`（`zhanglongxiao111/MiniCAD`）**：在本地 `f96523d`（`v0.8.4-sa.10`）之后有 **17 笔提交**至 `501e7a7`，分别为 PR #1（`sa.11` 视图/图层恢复导出）、PR #3（`sa.12` 叠图旋转镜像）、PR #4（俯视旋转单测修正）与 PR #2（`sa.13` 交互新建标注/引线/文字按 `$DIMSCALE` 放大，改动 `src/Core/DimScale.h` 与 `src/Import/CadExchange.cpp`）。经逐行审阅 PR #2 diff，其仅作用于**交互式新建标注/引线/文字**与存盘写回，**不涉及**已有 DWG 图元字体、字号导入或任何已反馈显示问题。
- **结论**：本计划覆盖的全部显示/字体/字号/排版/天正 P0、P1、P2 问题，上游与远端 `sa-embed` **均未修复（0 项已修）**，全部需由我方在 `sa-embed` 分支自修。

### 1.2 显示域全量问题上游对账表

| 编号 | 级别 | 归属阶段 | 问题摘要 | 上游 `upstream/main` 状态 | 远端 `origin/sa-embed` 状态 | 是否自修 | 同步与合入潜在冲突点 |
| --- | :---: | :---: | --- | --- | --- | :---: | --- |
| **F1** | P0 | 阶段一 | `gbenor.shx` 数字 `0` 炸成 8–10× 六边形、`2`/`6` 鼓泡、`()` 变六边形、`extfont.shx` 步进爆炸（`src/Text/Parser/SHXVM.cpp`） | 未修复（无提交） | 未修复 | 是 | 低（上游及 `501e7a7` 均未改动 `src/Text/`） |
| **F2** | P0 | 阶段一 | `gbcbig.shx` 中文精确缩至 1/8 成蚂蚁线；`simplex`/`tssdeng`/`gbenor` 缩 20%–36%（`src/Text/Parser/SHXParser.cpp`） | 未修复（无提交） | 未修复 | 是 | 低（未改动 `src/Text/`） |
| **F3** | P0 | 阶段一 | 结构钢筋 PUA `U+E530..U+E535` 全变 `?`（`src/Text/Font/SHXCompositeFont.cpp`、`src/Text/Font/SHXFont.cpp`） | 未修复（无提交） | 未修复 | 是 | 低 |
| **F5** | P1 | 阶段一 | 系统已装 TTF 与随包字体零命中全退 `GB2312.ttf`（宽 +41% 撑爆图签）+ 小字 TTF 双描边糊块 | 未修复（无提交） | 未修复 | 是 | 中（涉及 `src/Import/CadExchange.cpp`，需在 `501e7a7` 之上修改） |
| **F6** | P1 | 阶段一 | 缺 `hztxt.shx` 退 `TSSDCHN.SHX`（宽 +37.4%）致天正 `_t3` 表逐行撞字 + `TextEntity::GetBoundingBox` 宽框虚胖 1.65× | 未修复（无提交） | 未修复 | 是 | 低 |
| **F7** | P1 | 阶段一 | `MLeaderEntity::Draw` 直接暴露原始控制码 + `\M+nXXXX` 全链路不解码 | 未修复（无提交） | 未修复 | 是 | 低 |
| **V1** | P1 | 阶段一 | 纸空间 `viewport_no=1` 主相机被 `ViewportEntity::ShowsModel` 误作 1:1 模型视口压爆整页 | 未修复（无提交） | 未修复 | 是 | 低 |
| **V2** | P1 | 阶段一 | 离群空块（如 `S16` `±5.92e77` / `S03` `-2.1e10`）拉爆自动 bbox 成 `1×2400` 废图 | 未修复（无提交） | 未修复 | 是 | 低（位于 `apps/SaDwgTool/SceneTessellator.cpp`，与姊妹性能计划同文件需按顺序合入） |
| **F4** | P0 | 阶段二 | 天正高版本原生 `TCH_TEXT`/`TCH_MTEXT` 丢失与 `ACAD_TABLE` proxy `type 29` 跳过（`src/Import/TchCipher.h`、`src/Import/TchText.h`、`src/Import/ProxyGraphics.h`） | 未修复（无提交） | 未修复 | 是 | 中（若上游继续推进天正解析易在 `src/Import/Tch*.h` 交汇，需保持改动自包含并附单测） |
| **L1–L8 / D4** | P2 | 阶段二 | 注释性比例缺失、`TEXT` Aligned/Fit 与 0 字高、块内 0 字高 `MTEXT` 与非均匀缩放、标注/属性/复杂线型/TTF 细部、`WipeClip` 离群遮罩与 `S01` 绘制序、`S13` 绿射线 / `S17` 空白视口 | 未修复（无提交） | 未修复 | 是 | 中（涉及 `src/Import/CadExchange.cpp`、`src/Document/WipeClip.hpp`） |

> 触发边界特别说明：
> - **F1 与 F2 中的 `gbenor.shx` / `gbcbig.shx` 灾难项**仅在装有 AutoCAD/天正系统字体的 Windows 宿主机（`C:\Windows\Fonts\` 含这两个字体）上因 `InitHeadlessFontSystem` 静默命中而触发（纯净 CI / Web-WASM 因无该系统字体、退回 `simplex.shx + TSSDCHN.SHX` 反而避开）；
> - **F2 中 `above + below` 对随包 `simplex.shx`（0.75×）/`tssdeng.shx`（0.636×）的缩水，以及 F3–F7、V1–V2、L1–L8 全部在桌面端 `SaDwgTool` 与 Web/WASM 端双端共通。**

### 1.3 开工前分支同步操作顺序（遵守 `README-EMBED.md`）

正式写代码前，先完成本地基线快进，确保全部修复直接建立在 `501e7a7`（`sa.12` + `sa.13`）之上：

```bash
git fetch upstream --prune --tags
git fetch origin --prune --tags
# 1. 核对 main 与 upstream/main 完全一致（9740e7f），绝不直接向 main 提交
git checkout main && git merge --ff-only upstream/main
test "$(git rev-parse HEAD)" = "$(git rev-parse upstream/main)"
# 2. 将本地 sa-embed 从 f96523d 无冲突快进到 origin/sa-embed (501e7a7)
git checkout sa-embed && git merge --ff-only origin/sa-embed
# 3. 从最新 sa-embed 切特性分支推进（阶段一与阶段二各自独立 PR 合入 sa-embed）
```

---

## 二、跨仓库职责边界

本计划改动高度聚焦于 `MiniCAD` 主仓，宿主仓仅随发版同步产物，严禁在宿主仓拼装字体或 DWG 显示补丁：

| 仓库 | 负责范围 | 精确目标文件 | 说明 |
| --- | --- | --- | --- |
| **主仓：`MiniCAD`（`sa-embed` 分支）** | 全部两阶段 C++ 字体/SHX/TTF/富文本/编码/视口/离群 bbox/天正/代理图形修复、TDD 单元测试与 `.agents/features/` 功能文档同步 | 详见第三节各小节目标文件清单；CI 流水线 `.github/workflows/build-embed.yml` | 唯一 C++ 与 WASM 源码真相源；打标签后由 GitHub Actions 自动产出 Win64 `SaDwgTool.exe` + `MiniCADWeb` + `SaDwgText` + `SHA256SUMS` |
| **宿主仓：`SA-AIAPP`（`dev` 分支，单独 worktree 随发版推进）** | **不改显示逻辑**，仅随 MiniCAD 新标签同步编译产物、切换版本常量并退役旧产物目录 | - 替换 `desktop-electron/vendor/minicad/<新版本>/` 并核验 `SHA256SUMS`，删除旧版 `93bc7ac-sa.12/`（退役即删除）<br>- 更新 `desktop-electron/src/shared/minicadEmbedProtocol.ts` 中的 `MINICAD_EMBED_VERSION`（`electron/main.ts` 与 `electron/minicadToolPath.ts` 自动跟随） | 本计划不触碰宿主仓 `embed.html` 或缩略图调度逻辑（`embed.html` 崩溃熔断由姊妹性能计划负责；两计划可合并同版发版以减少宿主仓重复升级） |

---

## 三、分阶段修复方案

### 架构与工程约束（两阶段共通）

1. **只修根因、严禁滥用兜底**：不得通过“屏蔽 `C:\Windows\Fonts\`”来逃避 `SHXVM`/`SHXParser` Bug；不得放宽单测断言或注水门禁让结果变绿。
2. **单一真相源（SSOT）**：字体名规范化、前缀/路径清洗与回退映射统一收口在 `FontEngine`；`\U+XXXX` 与 `\M+nXXXX` 解码统一收口在 `MiniDWG::Codec`（`src/Serialization/Codec/CodePage.cpp`），由渲染排版、富文本解析与 `SqliteExporter` 共用；纸空间视口有效性判据以 `ViewportEntity::ShowsModel` 为唯一定义。
3. **平台无关边界**：`apps/Common` 内严禁出现 `#ifdef _WIN32`；扩展 Windows 系统字体目录枚举（`%WINDIR%\Fonts\`、`%LOCALAPPDATA%\Microsoft\Windows\Fonts\`）与 Windows 字体注册表查询时，统一通过 `AppPlatform` 虚函数或 `src/Text/Font/` 平台适配层提供，`SaDwgTool` 与桌面端共用同一实现。
4. **文档、编码与多语言同步**：仓库文本统一 UTF-8 无 BOM + LF 换行；用户可见日志使用 `LOG_INFO_TR` / `LOG_WARN_TR` / `LOG_ERROR_TR`（`LOG_*` 格式串禁中文）；凡改动落在 `.agents/features/` `covers` 范围内，同一次 PR 同步更新功能文档并跑通 `.agents/scripts/check-docs.ps1` 与 `tools/i18n_extract.py --check --lint`。

---

### 阶段一：P0/P1 显示止血（消除全部肉眼级灾难缺陷）

本阶段覆盖 **F1、F2、F3、F5、F6、F7、V1、V2** 共 8 项核心缺陷，彻底解决“字形爆炸、中文缩成蚂蚁线、钢筋变问号、系统 TTF 全失灵与糊字、`_t3` 表撞字、控制码外泄、1 号视口压爆整页、`1×2400` 废图”。

#### 1.1 F1（P0）：`SHXVM` 凸度弧与扩展子形修复
- **目标文件**：`src/Text/Parser/SHXVM.cpp`
- **根因证据**：`gbenor.shx` `'0'`（`0x30`）采用 `0x0D` 多段凸度弧，`SHXVM.cpp` 把 `(dx, dy, bulge)` 颠倒读成 `(bg, dx, dy)` 且未在 2 字节 `(0, 0)` 终止，吞掉抬笔指令 `02 08 12 fc` 炸出 8–10× 巨框；`'('`/`')'`/`'2'`/`'6'` 采用 `0x0C` 凸度弧，`EmitBulgeArc` 弦左法线符号写反迫使圆弧反向绕行 ~320°；`0x07 0x00` 扩展子形漏跳 `W, H` 致 `extfont.shx` 步进炸至 `-229.3×`。
- **改动方案**：
  1. `case 0x0D`（约 277–285 行）与 `case 0x0E` 竖排跳过分支（约 161 行）：严格按 AutoCAD SHX 规范改为先读取 2 字节 `(dx, dy)`，遇到 `dx == 0 && dy == 0` 立即 `break`（**绝不误读第 3 字节**）；非零时再校验 `p < end` 读取第 3 字节 `bulge` 并调用 `SHXVM::EmitBulgeArc`。
  2. `SHXVM::EmitBulgeArc`（约 71–78 行）：基于弦左法线 `nx = -diry, ny = dirx`，将圆心偏移符号修正为 `sign = (bulge > 0) ? 1.0 : -1.0`（正凸度逆时针劣弧圆心位于弦左侧），消除 `(` `)` 六边形化与 `2` `6` 顶部鼓泡。
  3. `case 0x07` BigFont 扩展子形分支（约 188–195 行）：`code == 0` 后完整 6 字节参数为 `HI LO DX DY W H`，补齐跳过 `W, H` 两字节并检查边界，避免后续指令错位。

#### 1.2 F2（P0）：`SHXParser` 高度口径与 `gbcbig.shx` `8.0` 基准修正
- **目标文件**：`src/Text/Parser/SHXParser.cpp`、`src/Text/Font/SHXFont.cpp`、`src/Text/Font/SHXCompositeFont.cpp`
- **根因证据**：`SHXParser::ExtractFontMeta` 按 `above + below` 计算名义高度。`gbcbig.shx` Shape 0 尾字节为 `[0, 64, 2, 0]`，每字形经子形 `0x008E`（`04 09 03 66`）乘 `9/102` 后原始步进 `5.823529`、高度 `7.0~7.5`，由 `S14` `118A→118B` 实测间距反算 AutoCAD 基准高度精确为 **`8.000000`**（误差 `0.00007mm`），错除 `0 + 64 = 64.0` 导致全部汉字精确缩至 1/8；同时随包 `simplex.shx`（`21+7=28`）、`tssdeng.shx`（`26+7=33`）与 `gbenor.shx`（`48+12=60`）在双端均被缩小 20%–36%。
- **改动方案**：
  1. `SHXParser::ExtractFontMeta`（约 419–437 行）：改按 AutoCAD 标准仅使用 `above` 作为名义字高基准（停止将 `below` 计入高度分母）。
  2. 对 `BigFont` 中 `above == 0` 的特例（如 `gbcbig.shx` `[0, 64, 2, 0]`）：绝不采用 `below`（`64`）作为高度，按 AutoCAD BigFont 规范取基准高度 `8.0`（并用真实字形实测高度与单测双重锁定，确保 `gbcbig.shx` 归一化步进恢复为 `~0.728` 而非 `0.091`）。
  3. 复核 `SHXCompositeFont::NormFactor` 与 `SHXCompositeFont::GetHeight`，确保主西文字体与大字体统一按 `above` 口径对齐，混排高度偏差 `< 5%`。

#### 1.3 F3（P0）：结构钢筋 PUA `U+E530..U+E535` 映射与西文 SHX 回退
- **目标文件**：`src/Text/Font/SHXFont.cpp`、`src/Text/Font/SHXCompositeFont.cpp`、`src/Text/Font/FontEngine.cpp`、`src/Import/TchDimension.h`
- **根因证据**：`S12`（浩辰/探索者 TSSD 高版本 AC1027）共 67 处钢筋标注存为 UTF-16 私用区 `U+E530`（×15）与 `U+E532`（×52）。打包的 `tssdeng.shx` 与 `minicad_sc.shx` 已内置钢筋形号 `0x82..0x85`（`130..133`，故 `S04A` `%%132` 正常），但缺少 PUA 映射导致落入 `SHXCompositeFont` `ShowsMissingMark` 被强画为 `?`。
- **改动方案**：
  1. 在 `SHXFont::ResolveShxKey` 与 `SHXCompositeFont::PickFontFor` 中建立唯一映射规则：将结构钢筋 PUA 码位 **`U+E530..U+E535`** 统一映射为原始形号 `kRawShapeFlag | (130 + (cp - 0xE530))`，路由顺序优先查主西文字体（如 `tssdeng.shx`），缺失时再落入含 `0x82..0x85` 的 `SHXFallbackChain`（`minicad_sc.shx`）。
  2. 优化 `FontEngine::Resolve`（约 278–280 行）缺失西文 SHX 替代策略：当缺失字体属于国内建筑/结构常用族（如 `yjkeng.shx`、各类 `tssdeng` 变体）时优先替代为随包 `tssdeng.shx`（内置 `130..133` 钢筋及 `140..145` 型钢/上下标），同时评估在 `tools/make_shx_cjk.py` 生成的 `minicad_sc.shx` 中补全 `140..145` 及建筑高频符号 `㎡`（`U+33A1`）、`⌀`（`U+2300`）、`①~⑩`（`U+2460..U+2469`）、`▽`（`U+25BD`）。
  3. 同步核查 `src/Import/TchDimension.h` 硬编码输出的 `⌀`（`U+2300`），确保在 SHX 与 TTF 链路均能命中有效字形。

#### 1.4 F5（P1）：系统 TTF / 随包字体解析重构与小字双描边糊块治理
- **目标文件**：`src/Text/Font/FontEngine.cpp`、`src/Import/CadExchange.cpp`、`apps/SaDwgTool/SceneTessellator.cpp`、`src/Document/DrawContext.hpp`、`apps/SaDwgTool/CpuRasterizer.cpp`
- **根因证据**：`SceneTessellator.cpp` 虽已正确定位 `exeDir/fonts` 并添加 `C:\Windows\Fonts\`，但被六重解析缺陷拦死：`STYLE.Filename` 带 `.ttf` 绕过 `TypefaceOf`、`FindExisting` 不兼容 `.ttf ↔ .ttc` 且不清洗旧盘符/`@`/`@@`/`#` 前缀、`TrueTypeFileOf` 缺 `Microsoft YaHei Light`/`Arial Narrow`/`Noto Sans SC`/`华文细黑`、无扩展名 TTF 被 `CadExchange.cpp` 强加 `.shx` 误判为 SHX、`ScriptFonts` 首位硬排 `GB2312.ttf`（汉字步进 `1.438×H` 宽出 `msyhl.ttc` `+41%` 撑爆图签），加之 `DrawContext.hpp` 与 `CpuRasterizer.cpp` 对小字 TTF 同时画填充三角 + 双侧 1px 轮廓 + 亚像素最长边补线造成粘连黑块。
- **改动方案**：
  1. **文件名清洗（单一入口）**：在 `FontEngine` 查盘前统一剥离旧版绝对路径目录前缀（如 `C:\ACAD12\FONTS\ROMANT.shx` → `ROMANT.shx`）及竖排/修饰前缀（`@`/`@@`/`#`，如 `@GBCBIG.shx` → `GBCBIG.shx`）。
  2. **TTF 家族映射、`.ttc` 兼容与 Windows 字体发现**：
     - `FontEngine::FindExisting` 在直接查盘未果后，若输入带 `.ttf`/`.ttc`/`.otf` 或无扩展名，自动剥离扩展名查 `FontEngine::TrueTypeFileOf` 并互试 `.ttf` / `.ttc` / `.otf`；
     - 补全 `FontEngine::TrueTypeFileOf` 建筑与系统常用项：`Microsoft YaHei Light` → `msyhl.ttc`、`Microsoft YaHei UI` → `msyh.ttc`、`Arial Narrow` → `ARIALN.TTF`、`Noto Sans SC` → `NotoSansSC-UI.ttf`（命中随包字体）、`华文细黑` → `STXIHEI.TTF`、`等线` → `Deng.ttf`、`方正*` 等；
     - 在 Windows 平台适配层（`SaDwgTool` 与桌面端共用）补充 `%WINDIR%\Fonts\` 与 `%LOCALAPPDATA%\Microsoft\Windows\Fonts\`，并在启动/首次缺失时只读查询一次 Windows 字体注册表（`HKLM/HKCU\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts`）缓存「家族名 → 文件名」映射，彻底消除硬编码漏项。
  3. **修正无扩展名 TTF 误判**：`src/Import/CadExchange.cpp`（约 921–955 行）中若存在 `TypefaceOf(st)`（扩展数据中的 TrueType 家族名）或无扩展名名字命中 `FontEngine::TrueTypeFileOf`，优先按 TTF 解析，禁止无脑追加 `.shx`（消除 `S08` `仿宋_GB2312.shx`、`S20` `RTWS YueGothic Trial Regular.shx` 误退 SHX）。
  4. **调整简体中文 TTF 默认回退顺序**：`FontEngine.cpp` `ScriptFonts`（约 32–34 行）调整为 `msyh.ttc` → `simsun.ttc` → `NotoSansSC-UI.ttf` → `GB2312.ttf`，杜绝首选超宽且缺字的 `GB2312.ttf`。
  5. **小字 TTF 双描边糊块治理**：核查 `src/Document/DrawContext.hpp`（约 997–1013 行）与 `apps/SaDwgTool/CpuRasterizer.cpp`（约 451–460 行），在 `SaDwgTool` 离屏 CPU 光栅化路径中对已填充的 TTF 字形移除冗余双侧 1px 轮廓线叠加（保留三角形填充；对亚像素最长边补线按笔画像素尺寸/覆盖阈值节流，避免 8–15px 汉字笔画粘连成黑墨团），同时确保桌面端/Web 端 GPU 渲染行为无回归。

#### 1.5 F6（P1）：`hztxt.shx` 替字宽度方案与 `TextEntity::GetBoundingBox` 修正
- **目标文件**：`src/Text/Font/FontEngine.cpp`、`src/Text/Font/SHXCompositeFont.cpp`、`src/Core/Entity/TextEntity.hpp`
- **根因证据**：24 样本中有 19 张引用 `hztxt.shx`（共 67 次告警）。缺失后替为 `TSSDCHN.SHX` 其步进为 `1.000`（比 `hztxt.shx` 实测步进 `0.728` 宽 **+37.4%**），导致天正 `_t3` 分段混排表（`S05B` `A01`→`A02`、`9DF`→`9E0`）逐行向右砸穿后段数字；且 `TextEntity::GetBoundingBox` 按 `m_text.size() / 1.5f` 估算使每个 UTF-8 汉字宽框虚胖至 `1.65×`。
- **改动方案**：
  1. **字宽对齐方案（合规且无二次失真）**：当且仅当图纸声明窄步进大字体（`hztxt.shx` / `hzdx.shx` / `hzfs.shx`）在本机未找到、被迫回退到 `TSSDCHN.SHX` 时，提供与 `0.73` 步进对齐的合规替代方案（优先方案 A：在 `SHXCompositeFont` 对该替代大字体通道应用 `~0.73` 水平宽比缩放；备选方案 B：通过 `tools/make_shx_cjk.py` 产出步进 `0.73` 的合规窄体单线大字体供替代使用）。若宿主机已安装正版 `hztxt.shx`，则原样按真实字形步进渲染、绝不叠乘缩放。
  2. **`TextEntity::GetBoundingBox` 修正**（`src/Core/Entity/TextEntity.hpp:47-54`）：改为按 UTF-8 码点遍历累加估算宽（CJK/全角字符按 `~0.85`–`1.0`、ASCII 按 `~0.6`，再乘 `m_widthFactor`），消除按字节数粗估导致的 `1.65×` 宽框膨胀，同步提升 SQLite `texts` 包围盒与局部裁剪命中精度。

#### 1.6 F7（P1）：`MLEADER` 富文本渲染与 `\M+nXXXX` 全链路解码
- **目标文件**：`src/Core/Entity/MLeaderEntity.hpp`、`src/Serialization/Codec/CodePage.cpp`、`src/Core/MTextFormat.h`、`src/Text/Layout/TextLayoutEngine.cpp`、`apps/SaDwgTool/SqliteExporter.cpp`
- **根因证据**：`MLeaderEntity::Draw` 误调纯文本 `IDrawSink::EmitMText`，致 `S20` 21 处引线直接画出 `{\fSimSun|b0|i0|c134|p2;...\P...}`；全仓库仅解 `\U+XXXX` 不解 `\M+nXXXX`，致 `S09B` 51 处实体（`瓦数`/`名称`/`数量` 等）直接画出 `\M+2A5CB数`。
- **改动方案**：
  1. `MLeaderEntity::Draw`（`src/Core/Entity/MLeaderEntity.hpp:279-293`）：改用 `IDrawSink::EmitRichMText` 绘制富文本内容（对齐 `MTextEntity`），并让 `IDrawSink::MeasureMTextInkBounds` / `IDrawSink::MeasureMTextWidth` 走富文本/去码宽度度量，使引线下划线与实际渲染宽度严丝合缝。
  2. 在 `MiniDWG::Codec::DecodeUnicodeEscapes`（`src/Serialization/Codec/CodePage.cpp:320-353`）与 `src/Core/MTextFormat.h`（约 223–238 行）、`TextLayoutEngine::DecodeLine`（`src/Text/Layout/TextLayoutEngine.cpp:564-620`）统一接入 AutoCAD `\M+nXXXX` 解码（`n=1..5` 分别对应 CP932 / CP950 / CP949 / CP1361 / CP936；非法码串原样保留不吞字）。
  3. `apps/SaDwgTool/SqliteExporter.cpp` 导出单行 `TEXT` 的 `content` 字段时复用同一 `DecodeUnicodeEscapes`（保留 `raw_content` 原始值），消除 `S14` 130 处检索文本残留 `\U+00D7` 等转义码串的问题。

#### 1.7 V1（P1）：纸空间 1 号主视口排除
- **目标文件**：`src/Core/Entity/ViewportEntity.hpp`、`src/Import/CadExchange.cpp`
- **根因证据**：`S11 Layout[墙身]` 中 `37AA6` 为 `viewport_no=1`（AutoCAD 纸空间主相机视口），因 `ViewportEntity::ShowsModel` 忽略 `m_id == 1` 而误判为 1:1 模型视口，巨幅墙身与 `5400` 标注直接压扁 4 张 1:20 详图。
- **改动方案**：
  1. `ViewportEntity::ShowsModel`（`src/Core/Entity/ViewportEntity.hpp:139-150`）：在函数入口明确加入 `if (m_id == 1) return false;`（遵循 DXF 组码 69 规范：1 号视口恒为纸空间整体视图，绝不投影模型空间），同时保留 `m_id == 0` 浮动视口的既有几何判据，确保历史 DXF 样图无回归。
  2. 核对 `src/Import/CadExchange.cpp`（约 1475–1500 行）视口导入与去重逻辑，保证导入与查询采用同一真相源。

#### 1.8 V2（P1）：离群空块与异常坐标防护（根治 `1×2400` 废图）
- **目标文件**：`apps/SaDwgTool/SceneTessellator.cpp`
- **根因证据**：84 张实测图中有 8 张输出 `1×2400` 废图——`S16` 系 6 个名为 `'ke'` 的空块参照（`1A3/1C3/291B/33A2/2930/2C3F`）插入坐标达 `±5.92e77`，把自动 bbox 拉爆至 `±1.2e62`；`S03` 系单个离群块 `360F6F`（`y=-2.1e10`）拉废整图（`S01`/`S02` 亦被压缩成 `2400×67` / `2400×175`）。
- **改动方案**：
  1. `ComputeLayoutBbox` 跳过不含任何可见实体的空块参照，并过滤含非有限数或超物理合理尺度坐标（例如 `|x|, |y| > 1e12`）的坏实体，同时通过 `LOG_WARN_TR` 输出明确告警（绝不静默吞掉）。
  2. 当用户未显式传入 `--bbox`、且极少数离群实体（占比 `< 0.1%`）导致整体长宽比极端失真（如 `> 50:1`）时，参照 `Editor::ChooseRenderOrigin` 的主图簇分位数思路计算默认视口范围，并在输出 JSON 中附加 `outlier_entities_skipped` 字段供 Agent 显式感知（注：与姊妹性能计划同触及 `apps/SaDwgTool/SceneTessellator.cpp`，两者按独立函数边界拆分，合入零冲突）。

---

### 阶段二：高版本天正文字、表格代理与潜伏显示项收口

本阶段面向未转 `_t3` 的高版本天正原图、原生 `ACAD_TABLE` 以及静态审计发现的结构性字号/排版隐患，确保各类设计院复杂交付图开箱可读。

#### 2.1 F4（P0）：高版本天正 `TCH_TEXT`/`TCH_MTEXT` 与 `ACAD_TABLE` proxy `type 29` 恢复
- **目标文件**：`src/Import/TchCipher.h`、`src/Import/TchText.h`、`src/Import/ProxyGraphics.h`、`tests/Core/TchCipherTests.cpp`、`tests/Core/TchProxyGraphicsTests.cpp`
- **根因证据**：`S05A`（天正原生建筑说明）跳过 640 个原生文字实体（`TCH_TEXT×494`、`TCH_MTEXT×123` 等，报错 `unsupported Tianzheng base layout` ×334 与 `unsupported native text version` ×282）致整页空白；`S09A`（7 表）与 `S13`（2 表）的 `ACAD_TABLE` 因代理图形含 `type 29`（变换/裁剪记录）被整对象丢弃。
- **改动方案**：
  1. **高版本天正文字解码**：使用 `tools/inspect_dwg.cpp`（`MiniCADDwgInspect`）解剖 `S05A` 中失败对象的原始二进制流，与同目录 `_t3` 对照样本 `S05B` 的真实文字、坐标、字高、对齐方式逐字段比对，在 `src/Import/TchCipher.h` 与 `src/Import/TchText.h` 中补齐新版本 `ReadBase` 与 `tv` 布局解码；同步排查 `S10A` 跳过 1,331 个给排水专业对象是否含可恢复的代理图形，无代理图形时给出清晰的汇总诊断。
  2. **`ACAD_TABLE` 代理 `type 29` 支持**：在 `src/Import/ProxyGraphics.h`（约 383–420 行）按 DWG 代理图形规范补齐模型变换矩阵栈（push/pop model transform）与裁剪边界记录支持，使 `S09A` 与 `S13` 共 9 张 `ACAD_TABLE` 完整恢复，不再整对象失败。

#### 2.2 潜伏显示缺陷与 P2 残项收口（L1–L8、离群遮罩与非文字视觉残项）
- **目标文件**：`src/Import/CadExchange.cpp`、`src/Core/Entity/ViewportEntity.hpp`、`src/Core/Draw/TransformDrawSink.hpp`、`src/Document/DrawContext.hpp`、`src/Import/TchDimension.h`、`src/Text/Font/TTFFont.cpp`、`src/Document/TextStyleResolver.h`、`src/Core/Entity/InsertEntity.hpp`、`src/Document/WipeClip.hpp`
- **改动方案**：
  1. **注释性比例（L1 · Annotative）**：解析实体的 `AcDbContextDataManager` / `AcadAnnotative` 扩展字典、头变量 `$CANNOSCALE` 与纸空间视口注释比例（24 样本中已有 9 张检出 `AcadAnnotative` XData），使同一注释性文字/标注在 1:20 详图视口与 1:100 平面视口中按各自比例正确缩放。
  2. **`TEXT` Aligned/Fit 与零字高回退（L2）**：`src/Import/CadExchange.cpp`（约 2794–2812 行）中对 `Aligned(72=3)` / `Fit(72=5)` 按插入点与对齐点间距反算实际字高或宽比；当实体 `Height <= 0` 时回退所引 `TextStyleRecord` 固定字高；补齐 `Normal=(0,0,-1)` OCS 镜像及实体级 `ObliqueAngle`。
  3. **块内 0 字高 `MTEXT` 与非均匀缩放（L3）**：修复 `src/Import/CadExchange.cpp`（约 2814–2839 行）与 `src/Core/Draw/TransformDrawSink.hpp`（约 117–137 行）中当实体 `Height == 0` 且内联 `\H` 时块缩放归零失效的问题；非均匀缩放块（`sx != sy`）区分 Y 轴字高缩放与 X/Y 宽比缩放，避免 `sx=100, sy=1` 时文字放大 100 倍。
  4. **标注、属性、复杂线型、TTF 细部与未解析外参（L4–L8）**：
     - `ResolveDimStyle`（用于 `LEADER`/`TOLERANCE`）纳入 `DIMSCALE`，核查 `src/Import/TchDimension.h` 中 `TCH_DIMENSION2` 避免对已含模型字高的样式二次叠乘 `Scale`；
     - `ATTRIB`/`ATTDEF` 保留实体级 `WidthFactor(41)`，评估补齐 R2018+ 多行 `ATTRIB` 内嵌 `MText` 解析；
     - `DrawContext::EmitLineTypeSymbol`（`src/Document/DrawContext.hpp:1265-1270`）防止带固定字高的样式与 `$LTSCALE` 叠乘失控；
     - `TTFFont::BuildGlyph`（`src/Text/Font/TTFFont.cpp:260`）查字宽前调用 `TtfCodepoint()` 剥离 `kRawShapeFlag`；
     - `src/Document/TextStyleResolver.h`（约 53 行）兼容 MTEXT 内联 `\F,hztxt;`（主字体为空、仅指定大字体）不再返回 `nullptr`；
     - `src/Core/Entity/InsertEntity.hpp`（约 376–393 行）为未解析 XREF 路径文字设置合理世界尺寸上下限，避免大图整图渲染时出现巨幅路径字。
  5. **`WipeClip` 离群遮罩防护与 `S01` 绘制顺序核查**：
     - 在 `src/Document/WipeClip.hpp` 为跨全图离群遮罩设置网格单元安全上限，防止退化为 $O(V \times W)$；
     - 同步复核 `S01` 纸空间 `SORTENTSTABLE` 对 `966DA`（`给排水\nPLUMB`, `id=7626`）与 `WIPEOUT 966D9`（`id=18286`）的绘制顺序解析，确认是否系原图自身序或 `SORTENTSTABLE` 遗漏。
  6. **两处 P2 非文字视觉异常排查（D4）**：
     - 定位并修复 `S13 Layout[索引总平面]` 中密集绿色放射状长线遮蔽整图的几何/视口成因；
     - 定位并修复 `S17` 厂家 DXF 纸空间 `A3`/`A4` 模型视口区完全空白的成因。

---

## 四、TDD 单元测试矩阵与大兴城建真实样本硬验收表

严格遵守“先落失败测试、再改实现、严禁降级或注水门禁”。所有测试通过 `.agents/skills/test/run.ps1` 与 `ctest` 运行，并用与现网 Agent 100% 对齐的口径（非 exe 目录、不传 `--fonts-dir`、`--max-px 2400` 白底）在大兴城建真实样本上做前后对比验收。

### 4.1 单元测试矩阵

| 阶段 | 新增/扩展测试文件 | 对应测试目标 | 必测硬断言 |
| :---: | --- | --- | --- |
| 阶段一 | `tests/Core/TextStyleTests.cpp`（或新增 `tests/Core/ShxParserVmTests.cpp` 登记至 `tests/CMakeLists.txt`） | `MiniCADTests` | 1. 构造 `0x0D`（`(dx,dy,bulge)+` + 2 字节 `(0,0)` + 后续 `0x02`）与 `0x0C`（正/负凸度）字节码，断言包围盒不爆炸、弧中点落在正确法线侧且不吞 `0x02`；<br>2. 构造 `0x07 0x00` 6 字节扩展子形，断言不误执行 `W,H`；<br>3. 构造 `above=21,below=7` 与 BigFont `above=0,below=64` Shape 0，断言名义高度分别为 `21.0` 与 `8.0`；<br>4. 断言 `U+E530..U+E535` 映射出有效钢筋笔画轮廓而非 `?`；<br>5. 断言 `\M+1..5XXXX` 解码、旧盘符与 `@`/`@@`/`#` 前缀清洗、`.ttf ↔ .ttc` 互试与 `msyhl.ttc`/`NotoSansSC-UI.ttf` 命中、`hztxt` 替代宽比对齐及 `TextEntity::GetBoundingBox` 中英宽比误差 `< 15%` |
| 阶段一 | `tests/Core/MLeaderImportTests.cpp`、`tests/Core/LayoutTests.cpp`、`tests/Core/SaDwgToolTests.cpp` | `MiniCADTests`、`SaDwgToolTests` | 1. 含 `{\fSimSun;A\PB}` 的 `MLEADER` 渲染结果不出现 `\`、`{`、`}` 轮廓且产出 2 行，下划线端点贴合实际墨迹边缘；<br>2. `viewport_no=1` 且 `viewCenter != center` 的纸空间主视口 `ShowsModel()` 必须返回 `false`，`viewport_no=0` 浮动视口仍返回 `true`；<br>3. `SqliteExporter` 导出单行 `\U+00D7` 文本的 `content` 为 `×`；<br>4. 含空块参照 `±1e70` 坐标或单个极端离群实体的测试图，`SaDwgTool render` 自动 bbox 产出正常长宽比 PNG（非 `1×2400`）并记告警 |
| 阶段二 | `tests/Core/TchCipherTests.cpp`、`tests/Core/TchProxyGraphicsTests.cpp`、`tests/Core/WipeoutTests.cpp`、`tests/Core/TextStyleTests.cpp` | `MiniCADTchCipherTests`、`MiniCADTchImportTests`、`MiniCADTests` | 1. 覆盖新增天正高版本 `TCH_TEXT`/`TCH_MTEXT` 解码与 `ACAD_TABLE` `type 29` 代理图形恢复；<br>2. 注释性文字在 1:20 与 1:100 双视口下字高比例正确；<br>3. `TEXT` Aligned/Fit、块内 0 字高 `MTEXT`、非均匀缩放块、`ATTRIB WidthFactor` 与复杂线型字高回归断言全绿；<br>4. 跨全图离群 `WIPEOUT` 不退化、不误裁剪正确序之后的实体 |

### 4.2 大兴城建真实样本回归验收硬指标（对比当前基线）

| 验收维度 | 代表样本 | 改前基线（`93bc7ac-sa.12`） | 改后硬性验收标准 | 检验方式 |
| --- | --- | --- | --- | --- |
| SHX `0`/`2`/`6`/`()` 畸变 | `S11`、`S13`、`S14`、`S18`、`S19` | `0` 炸成 8–10× 六边形、`2`/`6` 鼓泡、`()` 六边形 | **0 处畸变**，`1:100` / `50057` / `600-700` / `30m/h.p` / `(m/p)` 字高与邻字一致 | 复渲染 `V01`–`V04` 同区域超清图人工核查 |
| `gbcbig.shx` 中文 1/8 缩水 | `S10A`、`S11`、`S13`、`S14`、`S18`、`S19` | `工 程 名 称`（h=482.27）仅 ~10px（1/8 蚂蚁线） | 汉字实绘高度恢复至名义字高正常比例，与同处英文/数字误差 `< 10%` | 复渲染 `V02`/`V03`/`V04b`/`V16`/`V17` 对比 |
| 结构钢筋 PUA 符号 | `S12`（67 处）、`S04A` 对照 | `S12` 全部显示字面 `?`（`4?12`, `?6@250`） | **67/67 处正确绘出钢筋符号，0 个 `?`**；且 `S04A` `%%132` 保持正常无回归 | 复渲染 `V05`/`V06` 核查 |
| 系统 TTF 命中、图签不越界与小字不糊 | `S01`、`S03`、`S05B`、`S06`、`S14`、`S15` | `SimSun`/`Microsoft YaHei Light`/`Arial Narrow`/`Noto Sans SC` 0% 命中，全退 `GB2312.ttf` | 本机已装系统 TTF 与随包 `NotoSansSC-UI.ttf` **命中率 100%**；`S01` 图签不再越界压线；`S01`/`S03`/`S09A` 8–15px 小字清晰不糊块 | 检查 `--verbose` stderr 日志 + `V13`/`V14`/`S03` 复看 |
| `_t3` 做法表撞字 | `S05B` | `A01` 砸穿 `A02` 3.3 字，整表逐行重影 | 复渲染 `V07` 同区域，**各行中英文段边界清晰、无逐行砸穿重影**；SQLite 宽框误差 `< 15%` | 复渲染 `V07` 核查 + SQLite 抽验 |
| `MLEADER` 与 `\M+2` 解码 | `S20`（21 处）、`S09B`（51 处）、`S14`（130 处 `\U+`） | 直接绘出 `{\fSimSun...;\P...}` 与 `\M+2A5CB数`；`S14` SQLite 残留 `\U+` | **0 处控制码与 `\M+n` 码串外泄**，`S09B` 正确显示`瓦数`/`名称`/`数量`；`S14` SQLite `content` 0 处未解 `\U+` | 复渲染 `S20`/`S09B` 同区域 + SQLite 校验 |
| 纸空间 1 号视口 | `S11 Layout[墙身]` | `37AA6` `shows_model=1`，1:1 巨图压扁 4 张详图 | `37AA6` `shows_model=0`，4 张 1:20 墙身详图清晰铺满画布 | `export-db` SQL 核查 + `S11_Layout1_墙身.png` 复看 |
| `1×2400` 废图治理 | `S16`、`S03`（及 84 图中 8 张废图） | `S16` bbox 爆至 `±1.2e62` 产出 `1×2400`（197B） | `S16` 与 `S03` 默认 `render Model` 产出正常比例可读大图（短边 `>= 400px`） | `SaDwgTool render` JSON `canvas_px` 核查 |
| 天正原生文字与表格（阶段二） | `S05A`、`S09A`、`S13` | `S05A` 丢 640 文字整页空白；`S09A`/`S13` 丢 9 张 `ACAD_TABLE` | `S05A` 原生文字恢复渲染（对比 `S05B` 文本提取覆盖率 `>= 95%`）；`S09A`/`S13` 9 张表格完整可见 | `export-db` 统计 + 同区域截图对比 |

### 4.3 已排雷的伪阳性清单（执行期严禁误修）

以下现象已在终审阶段逐一排除为原图自身特征或非 Bug，修改时不得误当缺陷处理：
1. **`S04A` `%%132`**：超清放大确认已正确绘制 HRB400 符号，仅需保持无回归。
2. **`S04A`(25000) / `S09A`(50000 vs `S09B` 38660) / `S14`(15000) / `S19`(3137) / `S20`(7181) 超大字**：原图作者刻意绘制在图框外的封面/备注大字。
3. **`S09A` `COSø`**：DWG 原文即 `COS%%C`（设计师误输直径符），忠实绘制 `∅`/`ø` 正确；同图 `3*10（100）A` 的 `*` 属 `simplex.shx` 字形设计。
4. **`S01`/`S03`/`S11`/`S18` 部分字体名/样式名乱码**（如 `寰蒋闆呴粦.ttf`、`鐢熸垚鐨刜鏍峰紡_1`）：上游导出软件将 UTF-8 误按 GBK 写入 DWG，非 MiniCAD 译码错。
5. **`S06` 缩略大圆点与 `S08` 顶排倒置 `M`**：分别为视口相对尺寸 `POINT` 与原图块 `360°/180°` 旋转差异。

---

## 五、分批 PR、CI 构建与发版检查单

1. **分批 PR 节奏（基于最新 `sa-embed` `501e7a7`）**：
   - **PR D1（阶段一止血）**：合入 F1、F2、F3、F5、F6、F7、V1、V2 + 全套 TDD 单测 + `.agents/features/cad-exchange.md` 与 `.agents/features/layout-viewport.md` 同步。可与姊妹性能计划阶段一合并打标签（如 `v0.8.4-sa.14`）推送 `origin`，触发 `.github/workflows/build-embed.yml` 一次性产出 Win64 `SaDwgTool.exe`、`MiniCADWeb`、`SaDwgText` 与 `SHA256SUMS`。
   - **PR D2（阶段二深化）**：合入 F4（高版本天正文字 + `ACAD_TABLE` `type 29`）与 L1–L8 / D4 收口 + 对应单测，与后续版本打下一标签（如 `v0.8.4-sa.15`）交付。
2. **发版前门禁检查单**：
   - **MiniCAD 仓库**：
     - `pwsh -NoProfile -ExecutionPolicy Bypass -File .agents/scripts/check-docs.ps1`（0 新增坏引用）
     - `python -X utf8 tools/i18n_extract.py --check --lint`（0 未翻译/格式错误）
     - CI 作业 `embed-wasm`（含 `tests/Web/*.cjs`）、`win64-tool`（含 `SaDwgToolTests`、`MiniCADEmbedHostTests`、`MiniCADCadPreserveTests` 及中文路径包内实测）与核心 `MiniCADTests` 全绿
     - 大兴城建 4.2 节真实样本硬验收表全项达标（特别在含 AutoCAD 系统字体的 Windows 真机与无系统字体的纯净环境双口径验证）
   - **SA-AIAPP 宿主仓（单独 PR / worktree）**：
     - 回写新产物目录并核验全部 `SHA256SUMS`，删除旧版 `93bc7ac-sa.12/`
     - 更新 `desktop-electron/src/shared/minicadEmbedProtocol.ts` 中的 `MINICAD_EMBED_VERSION`
     - 运行 `cd desktop-electron && npm run test:ordinary`，并在图纸页与 Agent 渲染链路实测 `S01`/`S05B`/`S11`/`S12`/`S14`/`S16`/`S20`
