# MiniCAD 性能提升与多线程加速计划（`sa-embed`）

- **制定日期**：2026-12-12
- **姊妹计划分工**：本计划与 `docs/plans/2026-12-12-display-font-fix-plan.md` 共同拆分自原合集修复方案，二者分工互补、零重叠：
  - **本计划（性能提升与多线程加速）**：聚焦全链路性能瓶颈根治（`P1`–`P5` 及性能侧 `B11`）、Web/WASM 运行期 `Aborted()` 崩溃与 120s 假死熔断、`SaDwgTool.exe` 多核并行加速（阶段二）与 Web/WASM 后台线程读图/多核演进（阶段三）。
  - **姊妹计划（`docs/plans/2026-12-12-display-font-fix-plan.md`）**：聚焦显示、字体、字号、排版、纸空间 1 号视口、`1×2400` 离群空块废图、高版本天正原生文字与 `ACAD_TABLE` 代理恢复。
  - **协同依赖**：阶段一 `FontEngine` 缓存去重（P5）与姊妹计划字体解析重构均触及 `src/Text/Font/FontEngine.cpp`，`SaDwgTool` 包围盒与视口改造均触及 `apps/SaDwgTool/SceneTessellator.cpp`，实施时按先显示止血或同仓分 PR 顺序合入，保持单一真相源。
- **适用基线**：
  - 上游 `upstream/main`（`CHMOSE023/MiniCAD`）：`9740e7f`（`v0.8.4` + EXB 导入，2026-11-11）
  - 远端 `origin/sa-embed`（`zhanglongxiao111/MiniCAD`）：`501e7a7`（合入 PR #1 `sa.11` 视图恢复、PR #3 `sa.12` 叠图旋转镜像、PR #4 单测修正、PR #2 `sa.13` 交互新建标注比例）
  - SA-AIAPP 现网打包：`vendor/minicad/93bc7ac-sa.12`（`SaDwgTool.exe` v0.8.4 + `MiniCADWeb` + `SaDwgText`）
- **实测依据**：大兴城建真实项目（`D0474_大兴城建`）84 张实测（24 张分层深度样本 + 60 张高危扫速）、10 张分层样本分阶段消融（含 NAS UNC vs 本地 SSD 对照，已证读取差 `< 15ms`，95%+ 瓶颈在 CPU 与内存）、Top 5 病理慢图（`P01`–`P05`）深度解剖与热图层隔离、真实 Chromium WebGPU（NVIDIA Ada Lovelace）`embed.html` + `index.wasm` 逐帧压测，以及交叉验证终审复现。
- **阶段声明**：本文件为纯方案与验收计划，暂不改动任何源码；坚持**先消除单核算法冗余与崩溃（阶段一），再上可控的多核并行加速（阶段二/三）**，严禁靠多线程掩盖 $O(N^2)$ 与无缓存缺陷。

---

## 一、上游与远端对账及开工前同步步骤

### 1.1 上游与远端最新提交核查（2026-12-12 实测 `git fetch`）

- **`upstream/main`（`CHMOSE023/MiniCAD`）**：在 `9740e7f` 之后 **0 笔新增提交**，`upstream/dev` 停在 `68df6aa`（0 笔新增），开放 PR 为 **0**。
- **`origin/sa-embed`（`zhanglongxiao111/MiniCAD`）**：较本地 `f96523d`（`sa.10`）超前 **17 笔提交**至 `501e7a7`，其中 PR #2（`sa.13`）仅影响交互新建标注/引线/文字的 `$DIMSCALE` 缩放，**未涉及任何性能优化或崩溃修复**。
- **结论**：本计划涵盖的全部性能、崩溃与卡顿项，上游与远端 **修掉 0 项（全部仍未修复）**，均需在 `sa-embed` 上统筹自修。

### 1.2 性能与崩溃项上游对账表

| 编号 | 级别 | 问题摘要与实测基线 | 上游 `upstream/main` 状态 | 远端 `origin/sa-embed` 状态 | 同步与合入潜在冲突点 |
| --- | :---: | --- | --- | --- | --- |
| **P1** | P0 | `Spline::GetBounds` + `BlockEntity::GetBoundingBox` 零缓存 × `InsertEntity::EnsureResolved` 先深拷贝 × `SaDwgTool` 绕过 `BlockTessCache`（4.13MB `P01`/`S19` 导入仅 106ms 却渲染 **14.6s**、空窗剔除 **3.5s**；`P04` 4.4万 SPLINE 耗 **5.14s**） | 未修复 | 未修复 | 中（`apps/SaDwgTool/` 为 `sa-embed` 独有；`Spline.hpp`/`BlockEntity.hpp`/`InsertEntity.hpp` 改动应最小接口化） |
| **P2** | P0 | `SaDwgTool` 多视口 $O(V \times E)$ 无缓存重复遍历 + `HatchEntity` 50 万段上限无亚像素降级（41.3MB `P02`/`S20` `公区照明控制` 16 视口展开 1,615 万图元耗 **94.2s**，其中 `'0'` 层 4.1% 图元在零光栅化下独占 **63.6s**；`S09A` 24 视口耗 **5.46s**） | 未修复 | 未修复 | 低（`apps/SaDwgTool/SceneTessellator.cpp` 为 `sa-embed` 独有；`HatchEntity.hpp` 已有 `sa-embed` 净面积改动） |
| **P3** | P0 | Web/WASM 渐进构建 4–6s 触发 `RuntimeError: Aborted()` 崩溃（`P01`/`P02`/`P04` 同源栈），叠加宿主 `embed.html` 在 `uiReady=true` 后吞错致 **120s 假死超时且标签页永久锁死** | 未修复 | 未修复 | 低（`embed.html` 属 SA-AIAPP；WASM 构建在 `apps/Web/CMakeLists.txt`） |
| **P4** | P0 | `WebGPURenderer` / `GLES3Renderer` 缺 `IRenderer::SupportsCachedAppend` 致渐进构建 $O(F^2)$ 每帧全量重缝合（`S09A` 帧耗阶梯 `69→598ms`）+ 主线程同步导入与只读 `RecordSource` JSON 序列化（`P04` 转换放大 **5.2×**、`P03` 单帧冻死 **7.91s**、`S03` 冻死 **3.42s**）+ 切纸空间同步冻帧（`S09A 布局2` **2.83s**）+ 关图冗余清 GPU 缓存 | 未修复 | 未修复 | **高**（`501e7a7` 已改动 `src/Editor/Editor.cpp`、`src/Import/CadExchange.cpp`、`apps/Web/src/Host/WebApp.cpp`、`apps/Common/src/GUI/MainFrame.cpp`，必须先快进同步再开工） |
| **P5** | P1 | `FontEngine` 缺字回退按原始缺失名/大小写重复建实例（`S04A` 10+ 别名重复加载 `GB2312.ttf`/`TSSDCHN.SHX` 并破坏 `FontId` 合批）；`TTFFont::GetGlyph` 命中前仍调 `stbtt_FindGlyphIndex` 且 `TrapezoidFill` $O(E^2)$；`MTextEntity::Draw` 非左上附着跑两次 `LayoutRichBlock`；`SqliteExporter` 解除 `ComputeHatchNetArea` 点数上限及 `block_entities` 导出占 `S07` 53% 耗时、库膨胀 **58×**（4.2→242.6MB） | 未修复 | 未修复 | 低（`src/Text/Font/FontEngine.cpp` 与姊妹计划协调合入） |
| **B11（性能侧）** | P2 | 死 UNC 外参路径同步 SMB 阻塞 20–45s（`src/Import/CadExchange.cpp`）；`CpuRasterizer` 单线程双精度 AABB 暴力扫描；`WipeClip` 遇离群遮罩退化为 $O(V \times W)$；`TchPathArray` 单阵列上限 20 万实例；`SnapEngine` 鼠标悬停 $O(N)$ 全扫；`S03` `1×2400` 极扁图仍因 `CurveRefinement` 增加 447ms 细分开销 | 未修复 | 未修复 | 中（涉及 `src/Import/CadExchange.cpp`、`src/Document/WipeClip.hpp`） |

### 1.3 开工前分支同步操作顺序（遵守 `README-EMBED.md`）

正式写代码前，先完成本地基线快进，确保全部改动建立在 `501e7a7`（`sa.12` + `sa.13`）之上：

```bash
git fetch upstream --prune --tags
git fetch origin --prune --tags
# 1. 核对 main 与 upstream/main 完全一致（9740e7f），绝不直接向 main 提交
git checkout main && git merge --ff-only upstream/main
test "$(git rev-parse HEAD)" = "$(git rev-parse upstream/main)"
# 2. 将本地 sa-embed 从 f96523d 无冲突快进到 origin/sa-embed (501e7a7)
git checkout sa-embed && git merge --ff-only origin/sa-embed
# 3. 从最新 sa-embed 按阶段切特性分支（推荐阶段一、阶段二、阶段三分别建 PR 验收合入）
```

---

## 二、跨仓库职责边界

为保证单一真相源与最小跨仓耦合，三个仓库职责严格切分如下：

| 仓库 | 负责范围 | 精确目标文件 | 说明 |
| --- | --- | --- | --- |
| **主仓：`MiniCAD`（`sa-embed` 分支）** | 阶段一单核算法止血、WASM 崩溃根治与增量上传；阶段二 `SaDwgTool.exe` 多核并行线程池/细分/光栅化；阶段三 Web Worker 后台读图（及 `pthreads` 评估脚本）；对应单测与 `.agents/features/display-performance.md` 同步 | 详见第三节各阶段目标文件；CI 流水线 `.github/workflows/build-embed.yml` | 唯一 C++ 与 WASM 源码真相源；由 CI 产出 Win64 `SaDwgTool.exe` + `MiniCADWeb` + Worker WASM（阶段三）+ `SaDwgText` + `SHA256SUMS` |
| **宿主仓：`SA-AIAPP`（`dev` 分支，按其规则单开 worktree）** | 1. 阶段一配套：`embed.html` 运行期崩溃熔断与防冗余清缓存；<br>2. 同步新产物、升级版本常量并删除旧版 `93bc7ac-sa.12/`（退役即删除）；<br>3. 核验缩略图 20s 超时表现；<br>4. 阶段 3A 仅需 `localAssetGateway.ts` 允许静态伺服新增 Worker 脚本；阶段 3B（条件触发）才涉及 `COOP/COEP` 隔离头评估 | - `desktop-electron/vendor/minicad/<新版本>/web/embed.html`（移除 `uiReady` 后对 `window.error`/`unhandledrejection` 吞错，接入 `Module.onAbort` 即时上报并释放 `opening` 锁；首开无既有文档时跳过 `MiniCADEmbed_CloseOtherDocuments`）<br>- `desktop-electron/src/shared/minicadEmbedProtocol.ts`（升级 `MINICAD_EMBED_VERSION`、`MINICAD_EMBED_HTML_REV`）<br>- `desktop-electron/electron/localAssetGateway.ts`（阶段 3A 核对 `MINICAD_CONTENT_TYPES` 放行 Worker `.js`/`.wasm`；不强加破坏性顶层 `COOP/COEP`）<br>- `desktop-electron/electron/drawingThumbnailRender.ts`（复核优化后慢图缩略图耗时远低于 20s 上限） | 宿主仓不写任何 DWG 解析或几何缓存代码，只负责崩溃可观测、锁释放、静态资源伺服与产物升级 |
| **技能仓：`SA-skill仓库`** | 1 处 CLI 参数契约纠偏与大块图用法指引 | - `操作CAD/skill/操作CAD/references/minicad-sqlite.md`（第 77 行：移除 `export-db` 不支持的 `--fonts-dir <dir>`，补充超大杂乱块图使用 `--no-block-entities` 避开 58× SQLite 膨胀的说明） | 防止 Agent 传无效参数退出，并在无需块内明细时削减 50%+ `export-db` 耗时 |

---

## 三、三阶段递进性能提升与多线程加速方案

### 架构与工程总约束

1. **先算法、后并行**：先在阶段一消除所有 $O(N^2)$、零缓存重复计算与不必要序列化，避免拿 8 个 CPU 核心去并行跑本就不该存在的 24× 重复 NURBS 细分。
2. **平台无关边界**：遵守 `AGENTS.md`，`apps/Common` 内严禁 `#ifdef _WIN32` / `#ifdef __EMSCRIPTEN__`；所有异步读图、平台线程能力一律经 `apps/Common/src/GUI/AppPlatform.h` 虚函数抽象。
3. **绝对线程安全与确定性输出**：`3rd/SMLib` 静态库（`src/Solid/SMLib/SMLibKernel.cpp`）全局加锁且不可并发；`SaDwgTool` 多线程输出必须与 `--threads 1` **逐像素 100% 一致**（相同绘制序、相同 WIPEOUT 遮罩序、相同抗锯齿结果）。
4. **只修根因、退役即删、不降级门禁**：所有提速必须保持几何精度与既有全部视觉/功能测试全绿；改动涉及 `.agents/features/display-performance.md` 覆盖路径时同批更新文档并通过 `.agents/scripts/check-docs.ps1`。

---

### 阶段一：单核算法止血、内存压降与 WASM 崩溃熔断（P0 优先落地）

本阶段彻底消除全部非线性与无缓存热点，单独即可带来 **5×–15×** 的单核提速，并解除 `P01`/`P02`/`P04` 在网页端的 120s 崩溃假死。

#### 1.1 `Spline` NURBS 零缓存包围盒与逐点堆分配消除（对应 **P1 · P0**）
- **目标文件**：`src/Core/GeomKernel/Spline.hpp`、`src/Core/Entity/SplineEntity.hpp`
- **根因**：`Spline::GetBounds` 每次调用无缓存执行全量 `Tessellate(32)`，且 `Spline::EvaluateNURBS` / `Spline::BasisFuns` 在每个采样点堆分配 3 个 `std::vector<double>`；`Spline::FindSpan` 遇非单调损坏节点向量可陷入死循环。
- **改动方案**：
  1. `Spline::EvaluateNURBS` 与 `Spline::BasisFuns`：对常见阶数（`degree <= 16`）使用栈上定长数组 `double N[17], left[17], right[17]`，仅超高阶时回退动态容器，**消除每个采样点 3 次堆分配**。
  2. `Spline::FindSpan`：增加节点单调性预检与二分循环次数上限（`<= ceil(log2(n)) + 2`），杜绝损坏 DWG 死循环。
  3. `SplineEntity::GetBoundingBox` 与 `Spline::GetBounds`：在 `SplineEntity` 维护带失效标记的缓存 `AABB`（仅控制点/节点/拟合点修改时置脏）；对非负权 NURBS 先利用强凸包性质在 $O(K)$ 内提供紧外包盒做粗筛，需要精确盒时仅缓存一次 `Tessellate(32)` 结果。
  4. **线程安全前置**：支持显式预热只读包围盒，为阶段二并行细分提供无写入的 `GetBoundingBox` 语义。

#### 1.2 `BlockEntity` 包围盒缓存与 `InsertEntity` 延后解析（对应 **P1 · P0**）
- **目标文件**：`src/Core/Entity/BlockEntity.hpp`、`src/Core/Entity/InsertEntity.hpp`、`src/Scene/Scene.cpp`
- **根因**：`BlockEntity::GetBoundingBox` 零缓存，每次 `InsertEntity::GetBoundingBox` 递归重算全块；`InsertEntity::Draw` 与 `InsertEntity::HasVisibleContentOnAnyLayer` 在查 `BlockTessCache` 前就调用 `EnsureResolved` 对整块逐图元 `Clone()` 深拷贝（既烧 CPU/堆内存，又因修改 `mutable` 成员阻断多线程只读并发）。
- **改动方案**：
  1. `BlockEntity` 缓存局部 `AABB`（随块内几何版本/脏标记失效，嵌套块变更时级联置脏）。
  2. `InsertEntity::GetBoundingBox`：对 `MINSERT` 阵列只变换 4 个角点单元 `(0,0)`、`(0,cols-1)`、`(rows-1,0)`、`(rows-1,cols-1)` 的包围盒角点（仿射线性凸性保证结果与全量循环完全等价），复杂度由 $O(R \cdot C)$ 降至 $O(1)$。
  3. `InsertEntity::Draw`：将 `EnsureResolved` 后移到 `IDrawSink::BeginBlockInstance` 未命中分支内部（并评估对 `clipped` 块经 `BlockClipChain` 复用缓存），使命中 `BlockTessCache` 的块参照零 `Clone()` 拷贝。
  4. `InsertEntity::HasVisibleContentOnAnyLayer`：直接只读递归遍历 `m_block->GetEntities()` 与属性列表判定图层可见性（`0` 层承接宿主图层），**严禁在可见性探测中调用 `EnsureResolved`**。

#### 1.3 `SaDwgTool` 接入 `BlockTessCache`、跨视口复用与密集 `HatchEntity` 降级（对应 **P2 · P0**）
- **目标文件**：`apps/SaDwgTool/SceneTessellator.cpp`、`src/Document/BlockTessCache.hpp`、`src/Core/Entity/HatchEntity.hpp`、`src/Document/DrawContext.hpp`
- **根因**：`SaDwgTool` 完全绕过 `BlockTessCache` 与 `GlyphMeshLibrary`；纸空间 `ComposeModelIntoViewportHeadless` 对每个视口无缓存重跑全模型（`P02` 8 个全图视口把 `'0'` 层 4.1% 图元重复细分 8 遍吃掉 63.6s）；`ComputeLayoutBbox` 在图层过滤前扫描整图导致无关图层也被拖累；`HatchEntity` 图案线硬上限高达 50 万段且无屏幕亚像素退化。
- **改动方案**：
  1. **块与字形缓存接入**：在 `apps/SaDwgTool/SceneTessellator.cpp` 中启用 `BlockTessCache`（若开启正则图层过滤，将生效图层掩码/过滤签名纳入块缓存键），使 `TS-W305D`×8、`3F`×4、`2F`×2、`Loxone`×65 等重复块仅细分一次、其余实例仿射复用；同时复核 `GlyphMeshLibrary` 在高频中文重复标注图（如 `S09A`/`S15`）中的复用收益。
  2. **多视口跨视口复用与图层前置过滤**：纸空间渲染前，对模型空间建立共享的块缓存与轻量空间网格/AABB 索引，每个 `ViewportEntity` 先按 `ModelVisibleBox` 做块级与图元级预裁剪，多个共享全模型视野的视口直接复用已细分块几何；`ComputeLayoutBbox` 尊重 `--include-layers`/`--exclude-layers`，避免排除巨型块图层后仍支付双轮无缓存包围盒代价。
  3. **密集 HATCH 亚像素降级与 `FillGradient` 扫描线化**：在 `src/Core/Entity/HatchEntity.hpp` 结合当前 `worldPerPixel` 判断图案线间距——当线间距在输出画布上 `< 1.5px` 或预估线段数超屏幕可分辨阈值时，按确定性规则退化为抽稀图案或半透明实心填充（消除 `P02` `'0'` 层 `3F`/`2F` 巨量细密填充的 63.6s 开销，同时对极扁画布如 `S03` 限制无效的 `CurveRefinement` 过度细分）；将 `HatchEntity::FillGradient` 改为扫描线活性边表消除 $O(E^2)$。

#### 1.4 Web/WASM `Aborted()` 根治、$O(F^2)$ 消除、只读跳过 `RecordSource` 与 `embed.html` 熔断（对应 **P3 · P0、P4 · P0**）
- **目标文件**：`apps/Web/CMakeLists.txt`、`apps/Web/src/Host/WebApp.cpp`、`src/Import/CadExchange.cpp`、`src/Document/Document.cpp`、`apps/Render/WebGPU/WebGPURenderer.cpp`、`apps/Render/GLES3/GLES3Renderer.cpp`、`src/Editor/Editor.cpp`、`apps/Common/src/GUI/MainFrame.cpp`（及宿主仓 `embed.html`）
- **改动方案**：
  1. **符号化定位并根治 `P01`/`P02`/`P04` 共同 `Aborted()` 崩溃**：
     - 开工首要动作：本地以 `-sASSERTIONS=1`（加函数名段）构建诊断用 `MiniCADWeb`，重跑 `P01`/`P02`/`P04` 解析 `wasm-function[1868]→[2577]→[4731]→[2576]` 精确触发点（核实属 32 位 WASM 堆 `std::bad_alloc`、WebGPU 单缓冲 `maxBufferSize` 256MB 超限，或某条 C++ 断言/异常）；
     - 结合 1.1/1.2 压减 10× 细分顶点与克隆峰值 + 下方第 2/3 点省去只读 JSON 与双倍重缝合内存峰值；若单槽位顶点数逼近 WebGPU 单缓冲上限，按固定块上限（如 64MB/片）分片上传，绝不触发 `abort()`。
  2. **只读嵌入模式跳过 `RecordSource` 全量 JSON 序列化**：
     - 在 `Document::LoadFromFile` 与 `MainFrame` 嵌入打开路径（`MiniCADEmbed_OpenDrawing`）增加显式“只读无原图回写”模式（向 `ImportCad` 传入 `CadSource* = nullptr`，跳过 `src/Import/CadExchange.cpp` 中逐图元 `JsonSerializer` + `s.Dump()` 及整份 DWG 原始字节常驻副本；SA-AIAPP 批注导出仅写新增批注云线实体，不依赖原图 `CadSource`）。预计立刻削减 WASM `转换` 耗时 **50%–80%**（`P04` 737ms → ~150ms）并释放数百 MB WASM 堆内存。
  3. **为 `WebGPURenderer` 与 `GLES3Renderer` 实现 `IRenderer::SupportsCachedAppend`**：
     - 参照 `D3D11Renderer` / `D3D12Renderer` 语义实现 `SupportsCachedAppend()`、`AppendCached()` 与 `WriteCached()`（WebGPU 经 `wgpuQueueWriteBuffer` 尾部追加，容量不足时创建 1.25× 新缓冲经 `copyBufferToBuffer` 迁移并将旧缓冲入退休日历；GLES3 经 `glBufferSubData` + `glCopyBufferSubData`），彻底消除 `src/Editor/Editor.cpp` 渐进构建每帧 `m_sceneRestitch = true` 的 $O(F^2)$ 阶梯冻结与 `GlyphMeshView` 反复全量重传。
  4. **消除开图收尾误清 GPU 缓存、纸空间同步冻帧与缩放误标动态流**：
     - `apps/Common/src/GUI/MainFrame.cpp`：`EmbedCloseOtherDocuments` 当实际关闭的旧文档数为 `0` 时，不触发 `ReleaseCachedResources` 与 `RequestSceneRestitch`；
     - `Editor::ComposeModelIntoViewport`：引入视口间共享块缓存与分帧预算切分，消除切 `S09A 布局2` 单帧 2.83s 冻结；
     - 核查 `S06` 模型滚轮每格 76–91ms 卡顿：排查触发 `DrawContext::MarkViewDependent` 的实体集合，减少无谓落入每帧动态重建流的实体。
  5. **宿主 `embed.html` 运行期熔断（SA-AIAPP 配套）**：
     - 移除 `embed.html` 中 `window.addEventListener("error" / "unhandledrejection")` 的 `if (uiReady || startupFailed) return;` 短路拦截，并注册 `Module.onAbort` 钩子；运行期捕获任何 WASM 致命错误立即回传 `{ type: "error", stage: "runtime", fatal: true, ... }`、清理 MEMFS 并**立即释放 `opening` 锁**，将 120s 永久假死彻底收敛为 **`< 1s` 可恢复报错**。

#### 1.5 字体实例去重、TTF 扫描线三角化、`SqliteExporter` 与死 UNC 外参收口（对应 **P5 · P1、B11 · P2**）
- **目标文件**：`src/Text/Font/FontEngine.cpp`、`src/Text/Font/TTFFont.cpp`、`src/Core/Entity/MTextEntity.hpp`、`apps/SaDwgTool/SqliteExporter.cpp`、`src/Import/CadExchange.cpp`、`src/Document/WipeClip.hpp`
- **改动方案**：
  1. `FontEngine::Resolve`：引入两级缓存——第一级按规范化样式键索引，第二级按**解析后物理字体路径（小写规范化）+ face index** 复用唯一底层 `IFont` 实例与 `FontId`（消除 `S04A`/`S06`/`S08` 多别名同退 `GB2312.ttf`/`TSSDCHN.SHX` 的重复字节流读盘与字形合批分裂）。
  2. `TTFFont::GetGlyph`：先查 `m_glyphCache` 命中即返回，避免每次查字形先调 `stbtt_FindGlyphIndex`；用扫描线事件排序替换 `TTFFont::TrapezoidFill` 中的 $O(E^2)$ 全对交点枚举；`MTextEntity::Draw` 合并高度度量与发射步骤，非左上附着不再执行两次完整 `LayoutRichBlock`。
  3. `apps/SaDwgTool/SqliteExporter.cpp`：恢复 `ComputeHatchNetArea` 的合理点数上限（不再传 `0` 解除保护）；受益于 1.1/1.2 缓存消除 4 轮无缓存包围盒重算。
  4. **死 UNC 外参短超时负缓存（B11）**：`src/Import/CadExchange.cpp`（`ResolveXrefPath` / `LoadXref`）对 UNC 路径按主机名（`\\host\share`）实施一次快速可达性检查与会话级负缓存，且读取文件改用 `ifstream::read` 整块读取替代 `std::istreambuf_iterator` 逐字节拷贝，杜绝单个失效外单位 UNC 路径阻塞 20–45s；同步给 `src/Document/WipeClip.hpp` 离群大遮罩增加单格安全阈值防 $O(V \times W)$ 退化。

---

### 阶段二：原生无界面工具 `SaDwgTool.exe` 多核并行加速（Win64 实打实提速）

> **前置条件**：必须建立在阶段一完成之后（确保 `Spline`/`Block`/`Insert` 无渲染期写突变，且已消除重复细分）。

#### 2.1 轻量固定线程池与 CLI 控制
- **目标文件**：`apps/SaDwgTool/CliArgs.h`、`apps/SaDwgTool/CliArgs.cpp`、`apps/SaDwgTool/main.cpp`、新增内部轻量线程池头文件（位于 `apps/SaDwgTool/` 目录并登记至对应 CMake）
- **设计方案**：
  - 仅用 C++20 标准库（`std::thread`、`std::mutex`、`std::condition_variable`、`std::atomic`）实现固定工作线程池（无任何第三方依赖），支持 `ParallelFor` 批量区间分发与动态任务窃取/原子游标分块（grain size 自适应，防止单块巨图长尾）。
  - **默认线程数**：`std::clamp(hardware_concurrency, 1u, 8u)`（超过 8 核后收益受内存带宽与合并串行段限制，封顶 8 核同时避免抢占 Electron 桌面宿主或并发 Agent 进程 CPU）。
  - **显式开关**：为 `render` / `diff` / `export-db` 统一新增 `--threads <N>` 参数（`0` = 自动，`1` = 强制单线程且不创建任何工作线程，直接就地运行），同时支持环境变量 `MINICAD_TOOL_THREADS` 兜底，方便 CI 做 `--threads 1` vs `--threads 8` 逐像素一致性比对与性能回归。

#### 2.2 线程安全边界与确定性绘制序保障（核心不变量）

为彻底规避数据竞争与绘制闪烁/像素漂移，严格落实 4 条线程安全红线：

1. **`3rd/SMLib` 绝对串行隔离**：
   - `AGENTS.md` 与 `src/Solid/SMLib/SMLibKernel.cpp` 明确规定 `SMLib` 不可并发。在并行前对可见实体列表做一次轻量线性扫描，凡涉及 `ISolidKernel` 的 3D 实体单独归入主线程串行槽位，不进入 worker 线程池。
2. **只读 `Scene` 冻结快照（预热包围盒与属性）**：
   - 并行细分开始前，主线程一次性完成顶层及可见块 `BlockEntity::GetBoundingBox` 与 `SplineEntity::GetBoundingBox` 预热；之后并行阶段对 `Scene`、`LayerManager`、`LineTypeTable`、`TextStyleTable`、`BlockTable` **严格 `const` 只读访问**，禁止调用任何写状态方法（尤其是 `InsertEntity::EnsureResolved`）。
3. **字体与字形缓存线程安全（源码已核实的风险点）**：
   - 经代码实查，`src/Text/Font/TTFFont.cpp`（`TTFFont::GetGlyph`）、`src/Text/Font/SHXFont.cpp`（`SHXFont::GetGlyph`）与 `src/Text/Font/SHXCompositeFont.cpp`（`SHXCompositeFont::GetGlyph`）当前直接读写 `m_glyphCache` 且**未在 `GetGlyph` 内加锁**！
   - **安全方案（预热 + 读写分离，零热路径锁争用）**：
     - 在 `TTFFont`、`SHXFont`、`SHXCompositeFont` 的 `GetGlyph` 内部按需补齐 `std::shared_mutex` 保护（写路径仅缺失字形首次构建时独占加锁，且 `std::unordered_map` 节点指针稳定性保证并发读已存在元素前先加共享锁无 UB）；
     - 进一步优化：每个 worker 持有一个局部 `styleId -> const IFont*` 缓存表避免高频争抢 `FontEngine::m_mutex`；在文字密集图上可选于并行前快速收集 `(styleId, codepoint)` 集合并行/串行预热 `m_glyphCache`，使后续细分阶段 100% 命中只读缓存。
4. **Map-Reduce 分桶确定性归并（保证逐像素一致）**：
   - 严禁多线程并发写入同一个 `TessellatedScene` 输出向量！
   - 将输入实体（或视口）按原索引切分为连续片段 `chunk[0..M-1]`，每个 worker 仅写入其私有 `DrawContext` 与局部 `TessChunk`（含 `lines`/`fills`/`points`/`wipes` 及对应绘制序标记）；全部任务结束后，主线程严格按 `0, 1, ..., M-1` 原顺序 `reserve` 并 `insert` 拼接为最终流，随后按原序执行全局 `WipeClip`（或局部遮罩合成）。
   - 结果：**无论线程调度顺序如何，最终顶点流、遮罩裁剪次序与 `--threads 1` 完全一致**。

#### 2.3 三大核心并行切入点与 `export-db` 评估

| 切入点 | 目标文件 | 并行策略 | 负载均衡与冲突控制 | 预期收益 |
| --- | --- | --- | --- | --- |
| **1. 独立块定义并行细分** | `apps/SaDwgTool/SceneTessellator.cpp`、`src/Document/BlockTessCache.hpp` | 在展开顶层实体前，按嵌套依赖拓扑层（叶子块 → 父块）收集本布局用到的高频独立块定义，按块内图元数降序（LPT 调度）并行细分填充只读 `BlockTessCache` | 同层块定义彼此完全独立；每块写私有局部缓冲，汇总时单线程移入只读 `BlockTessCache` 表，零写锁竞争 | 对含多个大型独立块的图（如 `S01` 1.77万块、`S07` 5,348块、`P02` `3F`/`2F`/`一层底图`/`二层底图`/`三层底图`）块细分加速 **3×–5×** |
| **2. 顶层/展开实体与多视口并行细分** | `apps/SaDwgTool/SceneTessellator.cpp` | **单布局 Model**：将通过视口粗筛的可见实体按小粒度（如每 128–256 个实体）分片，多线程读取冻结后的 `BlockTessCache` 与 `Scene` 并行生成局部 `TessChunk`，主线程按原序合并。<br>**多视口纸空间**：各 `ViewportEntity` 独立生成各自裁剪后的 `TessChunk`（超大视口内部再按实体分片），完成后按视口绘制序合入纸空间流 | 原子游标动态领片防止某片含巨型 `HATCH`/`SPLINE` 拖尾；局部缓冲零共享写，确定性按序归并 | `P02` 16 视口、`S09A` 24 视口、`S08`/`P04` 大量顶层曲线细分加速 **3×–5×** |
| **3. Y 轴水平条带（Band）并行光栅化 + 单线程步进算法升级** | `apps/SaDwgTool/CpuRasterizer.cpp` | **先升单核**：将 `RasterizeTriangleImpl` 从双精度每像素 3 次叉积的暴力 AABB 扫描改为半空间边缘方程增量步进（仅遍历有效水平跨度，对角宽线与大面积实心填充先单核提速 3×–5×）。<br>**再并多核**：将 `H` 行输出缓冲按 `bandHeight = 64` 划分为 `B` 条互不相交的水平条带；单轮线性扫描把线段/三角形索引按屏幕 `[minY, maxY]` 分桶（binning）至所跨条带（保持桶内原图元顺序）；线程池并发光栅化各条带，每线程独占对应行段像素写入 | 条带行范围严格不相交 → **零锁、零原子操作、零伪共享（行字节远大于 64B 缓存行）**；双图对比模式 `RasterizeSceneMask` 与 `CompositeCompareOverlay` 同理按行带并行 | 2400px–4096px 大图及双图对比光栅化加速 **4×–6×**；且与 `--threads 1` **逐像素 100% 相同** |
| **4. `export-db` 评估（按需）** | `apps/SaDwgTool/SqliteExporter.cpp` | SQLite 写盘受单写者约束，继续保持单事务 + prepared statement；仅在实测阶段一后仍有 > 1.5s 纯 CPU 几何特征提取开销时，将实体/块的包围盒、长度、`ComputeHatchNetArea`、文本转义并行预计算到内存结构体数组，主线程按原序单事务批量 `INSERT` | 严禁多线程并发写同一 `sqlite3*` 连接；并行段仅做纯只读几何计算 | 阶段一完成后 `P01`/`S07` `export-db` 预计已降至 1–2.5s，若叠加并行特征提取可再降 30%–45% |

---

### 阶段三：网页端 Web/WASM 后台线程读图与多核演进

#### 3.1 阶段 3A（推荐必做）：标准 Web Worker 后台读图（彻底消除主线程 1.5s–7.9s 冻死，零 COOP/COEP 侵入）

- **现状根因**：`apps/Web/src/Host/WebApp.cpp` 中 `WebApp::RunInBackground` 实为主线程 `emscripten_async_call(..., 50)`，导致打开大 DWG/DXF 时 `DwgReader`/`DxfReader` + `ImportCad` 同步锁死浏览器渲染线程长达 **1.5–7.9 秒**（`P03` 7.91s、`S03` 3.42s、`S06` 3.27s、`P02` 2.95s），期间界面无响应、进度条卡死且无法取消换图。
- **架构设计（严格遵守 `AppPlatform` 平台无关边界，不向 `apps/Common` 引入 `#ifdef`）**：
  1. **平台接口扩展**：在 `apps/Common/src/GUI/AppPlatform.h` 的 `AppPlatform` 新增可选异步图纸预导入虚函数（语义：给定图纸路径与只读标志，尝试在平台后台将 DWG/DXF/EXB 转为内存二进制 `.mcad` 字节流并通过进度/完成回调回传界面线程；默认返回 `false`，使 Win32/Linux/Android 零改动继续走原生多线程 `AppPlatform::RunInBackground` + `DocumentManager::Load`）。
  2. **独立轻量后台 Worker WASM**：在 `apps/Web/CMakeLists.txt` 新增独立构建目标（仅链接 `MiniCAD` 核心、`MiniDWG`、`MiniI18n` 与 `BinarySerializer`，**不链接** `MiniGUI`、`WebGPURenderer`、`GLES3Renderer` 与 `3rd/SMLib`，产物体积小、启动快）；由 `WebApp` 维护一个常驻复用的标准浏览器 `Worker` 实例。
  3. **零拷贝传输与瞬时取消流水线**：
     - 主线程收到宿主 `open` 消息后，直接通过 `postMessage(..., [arrayBuffer])` 将原始 DWG/DXF（及随附外参）`Transferable` 零拷贝移交后台 Worker（同时减少主线程 MEMFS 冗余双份写入，避免 `embed.html` 当前给每份外参写两遍的问题）；
     - Worker 在后台独立线程执行 `ImportCad`（只读态跳过 `RecordSource`），定时向主线程回传阶段进度（读取中 / 转换中 / 已解析实体数）；
     - 若用户在读图期间快速切换到另一张图，主线程递增请求代号并直接 `worker.terminate()` 重建轻量 Worker（**`< 50ms` 瞬时取消**，彻底解决 `embed.html` 当前“旧图没读完必须干等、无法取消”的痛点）；
     - 导入完成后，Worker 将 `Scene` 经 `BinarySerializer` 序列化为紧凑 `.mcad` 二进制流，零拷贝 `Transferable` 回传主线程；主线程 `DocumentManager` 在几十毫秒内完成 `.mcad` 反序列化并进入阶段一已优化为 $O(F)$ 的渐进 GPU 上传。
  4. **零安全头侵入**：标准 Web Worker **完全不依赖 `SharedArrayBuffer`**，无需改动 SA-AIAPP Electron 顶层窗口协议或注入 `COOP/COEP`，仅需 `desktop-electron/electron/localAssetGateway.ts` 的 `serveMinicadAsset` 按现有静态路由放行 Worker `.js`/`.wasm` 即可上线。

#### 3.2 阶段 3B（审慎评估 / 条件触发）：WASM `pthreads`（SharedArrayBuffer 多核细分）

- **技术机制**：Emscripten 开启 `-pthread` + `-sPTHREAD_POOL_SIZE` 后，可在网页端直接复用阶段二的 C++ 线程池并发执行几何细分与包围盒计算。
- **SA-AIAPP 宿主环境硬约束与代价评估**：
  1. **强依赖 `crossOriginIsolated`**：浏览器启用 `SharedArrayBuffer` 要求 **顶层文档** 与 **嵌入 `embed.html` 的 iframe** 同时具备跨源隔离响应头（`Cross-Origin-Opener-Policy: same-origin` + `Cross-Origin-Embedder-Policy: require-corp`），且所有被嵌入/拉取的资源（含 `localAssetGateway.ts` 输出）必须携带 `Cross-Origin-Resource-Policy: cross-origin`。
  2. **Electron 打包态协议冲突**：SA-AIAPP 打包态渲染端当前以 `file://` 运行（见 `embed.html` 对 `hostOrigin === "null"` 的兼容处理），且应用内同时承载画布素材、外部服务及插件面板；强行给 Electron 主渲染窗切自定义安全协议 + 顶层 `COOP/COEP` 改造面大、易误伤非 CORP 资产与第三方嵌入。
  3. **WASM 内存与 WebGPU 线程边界**：开启 `-pthread` 后 Emscripten 堆内存受固定最大容量声明约束且多线程共享地址空间更易触及 32 位 2GB/4GB 碎片上限；此外浏览器 WebGPU 命令提交仍集中在主线程，无法完全脱离主线程帧预算。
- **YAGNI 决策触发门槛（明确何时启动 / 何时暂缓）**：
  - **默认暂缓**：阶段一（消除重复细分与 $O(F^2)$）+ 阶段 3A（无 COOP/COEP Web Worker 后台读图）已经解决 90%+ 的主线程冻结、全部 `Aborted()` 崩溃与渐进卡顿，按 YAGNI 原则不强推全仓 `COOP/COEP` 改造。
  - **触发条件**：仅当阶段一 + 阶段 3A 上线复测后，超大工程图（如 `> 100 万` 图元的复杂机电/总图）在普通办公机网页端**纯主线程渐进细分阶段**总耗时仍稳定 `> 4s`、且 SA-AIAPP 宿主已统一完成安全协议迁移可无损启用 `COOP/COEP` 时，才单独开启阶段 3B 并复用阶段二线程池代码。

---

## 四、TDD 单元测试矩阵与大兴城建性能硬指标验收表

所有改动严格遵守 TDD（先落失败测试再改实现，严禁注水降级门禁），通过 `.agents/skills/test/run.ps1` 与 `ctest` 执行，并在大兴城建真实样本上按与现网完全一致的调用口径（非 exe 目录、不传 `--fonts-dir`、`--max-px 2400`；Web 端 Chromium 1440×900 `embed.html?chrome=viewer`）做三轮均值对比验收。

### 4.1 单元测试与一致性门禁矩阵

| 阶段 | 新增/扩展测试文件 | 对应测试目标 | 必测硬断言 |
| :---: | --- | --- | --- |
| 阶段一 | `tests/Core/BlockTessCacheTests.cpp`、`tests/Core/HatchPatternTests.cpp` | `MiniCADTests` | 1. `Spline::GetBounds` 连续调用命中缓存且构造非单调节点向量不死循环；<br>2. `BlockEntity` 改子图元后包围盒脏标记自动失效重算、未改则零重算；`100×100` MINSERT `GetBoundingBox` 耗时 `< 1ms`；<br>3. `InsertEntity::Draw` 命中 `BlockTessCache` 时 `EnsureResolved` 调用次数为 `0`；`HasVisibleContentOnAnyLayer` 不触发 `EnsureResolved`；<br>4. 密集 HATCH 亚像素间距下触发确定性降级，生成顶点数受硬上限约束 |
| 阶段一 | `tests/Core/ProgressiveBuildTests.cpp`、`tests/Core/SceneAppendTests.cpp`、`tests/Core/CadXrefTests.cpp`、`tests/Core/WipeoutTests.cpp`、`tests/Core/SaDwgToolTests.cpp` | `MiniCADTests`、`SaDwgToolTests`、`MiniCADEmbedHostTests` | 1. WebGPU/GLES3 `AppendCached` / `WriteCached` 数据与扩容迁移正确性；<br>2. 只读导入模式 `CadSource` 保持空且不执行 `RecordSource`；<br>3. `FontEngine` 多缺失别名回退至同一物理字体时复用相同 `IFont` 实例与 `FontId`；`TTFFont::TrapezoidFill` 复杂中文轮廓与原实现像素一致且无 $O(E^2)$ 退化；<br>4. 不可达 UNC 外参二次探测命中会话负缓存耗时 `< 5ms`；<br>5. 宿主 `tests/Web/`（及 SA-AIAPP 单测）验证 `embed.html` 运行期 `Aborted()` 在 `< 1s` 内回传 `error` 并释放 `opening` 锁，紧接着打开下一张图可正常成功 |
| 阶段二 | `tests/Core/SaDwgToolTests.cpp`（新增多线程与像素一致性用例） | `SaDwgToolTests` | 1. **单/多线程逐像素一致性硬门禁**：对含块嵌套、HATCH、WIPEOUT、TTF/SHX 混排、多视口纸空间与 `--compare` 双图叠加的基准图纸，分别以 `--threads 1` 与 `--threads 4`/`--threads 8` 渲染，断言输出 RGBA 图像**逐像素误差 = 0（MD5/字节级完全一致）**；<br>2. 并发压力测试：8 线程高并发查询 `FontEngine` / `TTFFont::GetGlyph` / `SHXFont::GetGlyph` 与含 `ISolidKernel` 混合场景，零崩溃、零数据竞争；<br>3. `--threads 1` 验证无多余工作线程创建 |
| 阶段三 | `tests/Web/` 新增 Worker 导入与取消回归用例 | `embed-wasm`（Node/Chromium 实测） | 1. 后台 Worker 导入大 DWG/DXF 期间主线程 `rAF` 连续帧间隔 `< 50ms`（零主线程长冻结）；<br>2. 连续快速发送 `open(A)` → 100ms 后 `open(B)`，验证 `A` 在 `< 100ms` 内被取消且 `B` 正常完成显示；<br>3. Worker 导入经 `.mcad` 还原后的图层数、布局数、图元数与直读路径 100% 一致 |

### 4.2 大兴城建真实样本性能硬指标表（区分阶段一单核 vs 阶段二/三多线程）

| 测试对象与场景 | 改前基线（`93bc7ac-sa.12`） | 阶段一目标（单核算法修复） | 阶段二 / 三目标（多核并行 / Worker） | 备注与一致性要求 |
| --- | --- | --- | --- | --- |
| **`P01`（`S19`, 4.13MB）** `SaDwgTool render Model` | **14,614 ms**（空窗剔除 3,489ms；`export-db` 8,009ms） | `render` **`< 1,500 ms`**；空窗剔除 **`< 250 ms`**；`export-db` **`< 1,500 ms`** | `render` **`< 800 ms`**（`--threads 8` 较 `--threads 1` 再提速，且逐像素一致） | `TS-W305D` 18,999 SPLINE × 8 |
| **`P02`（`S20`, 41.3MB）** `SaDwgTool render Model` | **12,977 ms**（194 万图元；`'0'` 层占 6,899ms） | **`< 4,000 ms`**（导入 ~2.5s + 后处理 `< 1.5s`） | **`< 3,200 ms`**（后处理并行压至 `< 0.7s`） | 含 194 万展开图元 |
| **`P02`（`S20`, 41.3MB）** `SaDwgTool render 公区照明控制`（16 视口） | **94,238 ms**（1,615 万图元；`'0'` 层占 63,585ms） | **`< 10,000 ms`**（降幅 `>= 89%`） | **`< 5,000 ms`**（较基线加速 **`>= 18×`**） | 16 视口（含 8 全图视口） |
| **`P04`（11.7MB）** `SaDwgTool render Model` | **5,138 ms**（无关层 `'细螺纹'` 仍耗 2,293ms） | `render` **`< 1,200 ms`**；无关层 **`< 450 ms`** | `render` **`< 800 ms`** | 顶层 44,412 SPLINE |
| **`S09A`（5.6MB）** `SaDwgTool render 布局2`（24 视口） | **5,456 ms**（95.3% 为后处理） | **`< 1,500 ms`** | **`< 800 ms`** | 24 视口高密插入与文字 |
| **`S07`（56.8MB）** `SaDwgTool export-db` | **6,237 ms**（242.6 MB；`--no-block-entities` 2,950ms / 4.2MB） | 全量 **`< 4,000 ms`**；`--no-block-entities` **`< 2,600 ms`** | 全量 **`< 3,200 ms`**（如启用并行几何特征预计算） | 127.7 万块图元 |
| **Web/WASM `P01` / `P02` / `P04` 开图** | 4.2–5.7s **`Aborted()` 崩溃后假死 120s 锁死** | **0 崩溃、正常出图**（`P01`/`P04` `< 3s`、`P02` `< 6s`）；注入异常 **`< 1s` 熔断释放锁** | 主线程单帧最大冻结 **`< 120 ms`**（彻底消除 `P02` 2.95s / `P01` 3.55s 主线程死锁），且换图取消 `< 100ms` | Playwright Chromium WebGPU + WebGL2 双后端验收 |
| **Web/WASM `P03`（249MB DXF）/ `S03` / `S06`** | 主线程单帧冻死 **7,910ms / 3,417ms / 3,271ms**；`S03` 渐进帧阶梯 `97→479ms`；`S06` 缩放每格 76–91ms | 渐进帧不再 $O(F^2)$ 攀升（单帧 `< 120ms`）；`P04`/`P01` `conv` 降幅 `>= 50%`；`S06` 缩放 `< 33ms` | 后台 Worker 读图阶段主线程 `rAF` 保持流畅（**0 次 `> 150ms` 读图冻帧**） | 含 `S03` / `S06` 连续切图无冗余清缓存复测 |
| **Web/WASM `S09A` 切 `布局2`（24 视口）** | 切页单帧同步冻死 **2,832 ms**；Model 渐进帧 `69→598ms` | 切页总耗 **`< 1,000 ms`** 且分帧不冻死（单帧 `< 120ms`） | 保持无长冻结（单帧 `< 80ms`） | 视口共享块缓存 + 分帧预算 |
| **单/多线程像素一致性门禁（全样本抽检）** | N/A | N/A | `P01`/`P02`/`P04`/`S07`/`S09A` `--threads 8` vs `--threads 1` **RGBA 逐像素差异 = 0** | 必过 CI 与发版阻断门禁 |

---

## 五、分阶段 PR 交付与构建发布检查单

1. **分批 PR 节奏（基于快进至 `501e7a7` 的 `sa-embed`）**：
   - **PR 1（阶段一核心）**：单核算法止血（`Spline`/`Block`/`Insert`/`SaDwgTool` 缓存与 HATCH 降级 + WASM `Aborted()` 根治 + `SupportsCachedAppend` + 只读跳过 `RecordSource` + 字体去重与 `SqliteExporter` 收口），同步 `.agents/features/display-performance.md`。建议与姊妹计划第一批合入后优先打标签发版（如 `v0.8.4-sa.14`）立即止血线上崩溃与分钟级卡顿。
   - **PR 2（阶段二 `SaDwgTool` 多核加速）**：线程池、`--threads` 参数、字体锁/预热、三大并行切入点与单/多线程逐像素一致性门禁。
   - **PR 3（阶段三 3A Web Worker 后台读图）**：`AppPlatform` 异步导入虚函数、轻量 Worker WASM 目标、零拷贝传输与瞬时取消回归测试，随下一版（如 `v0.8.4-sa.15`）打包发布；阶段 3B 按 3.2 节门槛独立评审。
2. **发版前门禁检查单**：
   - **MiniCAD 仓库**：
     - `pwsh -NoProfile -ExecutionPolicy Bypass -File .agents/scripts/check-docs.ps1`（0 新增坏引用）
     - `python -X utf8 tools/i18n_extract.py --check --lint`（0 未翻译/格式错误）
     - CI `.github/workflows/build-embed.yml` 全绿：`win64-tool`（含 `SaDwgToolTests` 单/多线程逐像素一致断言、`MiniCADEmbedHostTests`）、`embed-wasm`（含 `tests/Web/` 熔断与 Worker 测试）、核心 `MiniCADTests`
     - 大兴城建 4.2 节真实样本验收表全项达标（`P01`/`P02`/`P04`/`S07`/`S09A`/`S03`/`S06`/`P03`）
   - **SA-AIAPP 宿主仓（单独 worktree / PR）**：
     - 回写新编译产物并校验全部 `SHA256SUMS`，删除旧版 `desktop-electron/vendor/minicad/93bc7ac-sa.12/`
     - 更新 `desktop-electron/src/shared/minicadEmbedProtocol.ts`（`MINICAD_EMBED_VERSION`、`MINICAD_EMBED_HTML_REV`）、`embed.html` 崩溃熔断与 `localAssetGateway.ts`（阶段 3A Worker 资源放行）
     - 运行 `cd desktop-electron && npm run test:ordinary` 并在图纸管理页实机验证 `P01`/`P02`/`S09A` 开图、切布局与缩略图生成
   - **SA-skill 仓库**：
     - 修正 `操作CAD/skill/操作CAD/references/minicad-sqlite.md` 第 77 行，移除 `--fonts-dir` 并补充 `--no-block-entities` 说明
