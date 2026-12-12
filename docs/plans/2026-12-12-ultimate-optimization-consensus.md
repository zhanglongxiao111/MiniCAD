# MiniCAD 终极全面优化共识蓝图（三波 18 路探查 + Carbon High 终审）

- **制定日期**：2026-12-12
- **姊妹文档**：
  - `docs/plans/2026-12-12-display-font-fix-plan.md`（显示、字体与字号修复计划；阶段一 8 项、`ACAD_TABLE` 表格恢复及 `OLE2FRAME` 内嵌图片双端支持已在本分支实现并通过验收）
  - `docs/plans/2026-12-12-performance-multithreading-plan.md`（性能提升与多线程加速实施计划）
- **已拍板架构边界**：
  1. 三维实体库（`3rd/SMLib`）保留为编译选项，面向 SA-AIAPP 打包默认关闭（`-DMINICAD_WITH_SOLID=OFF`）。
  2. Agent 侧 `SaDwgTool` 保留 `3rd/sqlite3` SQL 检索能力，仅裁剪未用扩展（如 `FTS5`）并优化建库吞吐。
  3. 保持 MiniCAD 独立完整版不受破坏，专供 SA-AIAPP 的嵌入版采用双形态编译，逐步演进为纯二维无头画布引擎 + 宿主 React 统一界面。

---

## 一、确定不行 · 直接剔除的 6 项局部错误做法（保留其母方案）

| 编号 | 剔除的局部做法 | 源码 / 数学 / 规范实证 | 共识替代方案 |
| --- | --- | --- | --- |
| **X1** | 将桌面端全局看图引擎强压为「≤ 1 个活实例」 | 违背 SA-AIAPP 多窗口/分离窗口硬禁令，破坏问题多图 4 格并排实时联动缩放 | 隐藏/不可见态 0 长期驻留（动态水位速释，补齐素材库与临时预览释放）+ 前台切图超 512 MB 自动轮换 iframe |
| **X2** | Agent 命令行由 `SaDwgTool.exe` 自行在后台派生 60 秒常驻进程 | 落在 OpenCode 命令进程树内的后台进程会被任务组强杀，或因继承 stdio 句柄将调用挂死 60 秒 | 仅由 Electron 主进程统一按需托管 `--daemon`（绑定任务组退出零残留）；CLI 只做无副作用管道客户端，无管道时回退本进程单次执行 |
| **X3** | 常规 `render` 写死「固定 64/128 色工程色板」或对含贴图/渐变图强压 256 色 | 景观彩平图、`FillGradient`、`IMAGE` 底图及跨色抗锯齿超 256 色时必偏色或起色带 | `diff` 差异图固定 8 位 `PLTE` PNG；`render` 自适应门控：唯一色 ≤ 256 零损 `PLTE`、纯线图/缩略图动态八叉树 256 色 `PLTE`、含贴图或渐变且 > 256 色自动写 24 位 `RGB8` |
| **X4** | 对 `SHX` 开放单线字体套用闭合轮廓 MSDF 图集 | `SHXParser` 产出零面积一维开放折线，无内外闭合绕数，闭合 MSDF 拓扑不成立 | MSDF 图集仅接管闭合轮廓 `TTF/OTF`；`SHX` 保留紧凑二维矢量折线合批 |
| **X5** | 在 `SaDwgTool.exe` 用 `_strtod_l` 替换浮点 `std::from_chars`，或物理删 `CodePageTables.g.cpp` | 栈拷贝 + `_strtod_l` 会令 249 MB 大 DXF 浮点解析倒退 2–4 倍（仅为省 4.4% 体积得不偿失）；Linux/WASM 无 Win32 字符集 API | `SaDwgTool.exe` 保留高速 `std::from_chars`（仅清 `<regex>`、3 参 `std::hypot`、`clock_cast`）；`CodePageTables.g.cpp` 按 `#ifdef _WIN32` 条件剔除、不删文件 |
| **X6** | `.sadwg` 用 `uint16` 量化圆弧/椭圆起止角 | 在半径 50–200 m 市政/总图圆弧上端点误差达 2.4–9.6 mm（超 0.05 mm 承诺 190 倍） | 改为 `int32` 微弧度 / `float32`，或直接存储精确起止点 + `int32` 凸度 |

---

## 二、保留激进性 · 留待最小实验判定的 6 项高上限突破

| 编号 | 突破项 | 实验前必补前置条件 | 最小实验通过硬标准 |
| --- | --- | --- | --- |
| **E1** | `.sadwg` 共享盘预烘焙二维瓦片金字塔（阶段 4） | 补齐原图 `handle` 列、全样式属性与视口冻结层、精确弧角、宿主外参变换/`XCLIP`/`Xref\|Layer` 覆写、独立手绘批注层、网关 `.sadwg` 白名单与 8 MiB Range 续拉 | 全保真体积 ≤ 原 DWG 15%，首屏 < 50 ms；大圆弧与直线捕捉误差 ≤ 0.05 mm；选区 100% 还原 `handle`；换外参免重烘宿主 |
| **E2** | 无头 `D3D11` + `WARP` 离屏渲染与 GPU `diff` CS（阶段 2） | 修复 `apps/Render/D3D11/Device.cpp` Release 空适配器传 `UNKNOWN` 必崩 Bug 与 `DEVICE_REMOVED` 回退；入 GPU 前在 CPU 做 `double` 中心平移防大地坐标抖动 | 增重 < 200 KB、零 `d3dcompiler_47.dll` 依赖；常规容差差异框 IoU >= 0.99 零误报；Session 0/无显卡 100% 自动落入 `WARP`（`--tolerance-mm 0` 若有跨卡 1px 差则仅零膨胀回退多核 CPU） |
| **E3** | 无头二维 WASM `WebHeadless` 冲 260–450 KB（阶段 3） | 为剥离写路径后的 `MiniDWG::CadObject` 补 `CadClassId` 打通 `-fno-rtti`；16 处核心文件 IO 改内存注册表开 `-sFILESYSTEM=0`；补 `TTFFont` 递归深度护栏压测 512 KB 栈；TTF 用 GPU/Worker 动态生成 `TEXTURE_2D_ARRAY` MSDF | 4,000 生僻建筑字 TTF 生成 MSDF < 50 ms；24 张大图栈检测 0 溢出；最小只读 2D WASM + JS 经 Brotli-11 总大小 < 450 KB（批注写回 DWG 交本机 `SaDwgTool.exe`） |
| **E4** | DWG 50 ms 语义分层渐进推流（阶段 2 扩展） | 显式流式加载进度条，未知非标图层名归入高优批而非垫底 | 10+ 非标图层图纸首屏不漏核心墙柱，补齐后与 `SORTENTSTABLE` 遮挡顺序逐像素 100% 一致 |
| **E5** | 交互态 `0.25 px` 曲线自适应减段缩放分档（阶段 1/2） | `IDrawSink` 屏幕误差默认返回 `0.0`（防止 `SnapEngine` 块内捕捉把小圆当五边形）；仅屏幕渲染启用并按缩放分档/停顿补细 | 整图缩小后放大 20× 看大样无明显折线、捕捉零退化、滚轮帧耗 < 16 ms |
| **E6** | 全仓切换 `Clang-CL + ThinLTO + PGO`（阶段 2） | 搭建本机/CI `clang-cl` 并与已实测通过的 MSVC PGO 做严格 A/B 对照 | 较 MSVC PGO 提速 >= 10% 或再缩体积 >= 10%，且全部单测与黄金样本零回归 |

---

## 三、确定可行 · 核心主力优化与必守源码护栏

1. **DWG 29 KB 分页懒解压 + 两阶段可达性懒解码 + 图层早退（跳过 85%–96% 僵尸块与无效对象）**：
   - 必补 4 条防断链规则：① BFS 同步追踪 `DIMENSION`(`*D`)、`ACAD_TABLE`(`*T`)、`DIMSTYLE` 箭头与天正自定义块引用，同时 `BLOCK_HEADER` 反向插入表、`Reactors`、`SORTENTSTABLE` 改为只读句柄不反向入队；② 字典走白名单（必保 `ACAD_LAYOUT`、`ACAD_IMAGE_DICT`、`ACAD_COLOR`、`ACAD_MLINESTYLE`、`ACAD_MLEADERSTYLE`、`ACAD_SCALELIST`、`WIPEOUT_VARS`、`TCH_DBCONFIG`、`MINICAD_DIMSCALE`、`XCLIP` 与 `ACAD_SORTENTS`）；③ R2000 早退必保 `NextEntity` 链表节点不断链；④ 不跳 `STYLE`/`DIMENSION`/`VIEWPORT` 扩展数据，区分 `OFF`（不跳块）与 `FROZEN`（跳块），`export-db` 保持全布局全层完整。
2. **五大红队防错硬约束（全部核实）**：
   - `CadSource` 轻量化：常驻仅保留 1–2 MB 句柄映射表，砍掉原字节与 JSON 快照，仅在 `MiniCADEmbed_ExportMarkupDwg` 导出云线时按锁定不可变留底路径懒重读原文件；
   - 大地坐标精度：空间分块局部 `float64` 原点（每块 ≤ 65 m）+ CPU 双精度相机平移（RTE）；`Affine2D` 快路径须严格校验 `Normal == (0,0,1)` 防 `(0,0,-1)` 镜像块画反；
   - 常驻进程文件锁防护：使用 Win32 `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE` 一次性读完立即关句柄，严禁以 `mtime == 0` 误判缓存命中；
   - 无头剥离 `MiniGUI` 时，需为批注文字输入、动态输入气泡、键盘直输命令与右键捕捉菜单预留宿主 React 替换联调工期；
   - `DiffEngine` 先提取轻量语义摘要（及局部裁剪 1-bit 位平面）后再释放 `Scene A`，配合轨 3 空间网格与 8 位调色板 PNG。
3. **其余确定可行主力项（分阶段落地）**：
   - **算法与交互止血**：`Spline`/`Block`/`Insert` 缓存、`SaDwgTool` `BlockTessCache` + 跨视口复用 + `0.25 px` 曲线减段 + 渐变填充活动边表 + SHX 缓存复用 + `MText` 线性断行；修 `Document::SetActiveLayout` 误调 `MarkDirty()`、修 `TransformDrawSink` 块级视角污染、修每帧清块缓存、修叠图拖卷帘全图重绘；DXF 符号表哈希化、导入去 3 遍全扫、`SqliteExporter` 后置建 19 索引并删缓存命中 18 次全表计数。
   - **编译与内存压榨**：`-DMINICAD_WITH_SOLID=OFF`、剥离节点图/CAXA/重复日韩繁字体、`-fno-exceptions`、清 `<regex>`/`std::hypot`/`clock_cast`、MSVC PGO、`mimalloc` + 绑定同分配器的 `BumpArena`、Win32 字体内存映射与物理路径去重。
   - **SA-AIAPP 宿主协同**：桌面有不可变留底路径且本地网关就绪时唯一走同源 `localAssetGateway` 直读 NAS 直写 `HEAPU8`（无留底路径或非桌面兼容态事前分流走后端接口，已走网关的 `403/404` 显式报错绝不静默回退）；修外参发现重下主图漏洞、隔离 `DrawingViewer` 视口状态、废 60fps `watchView()`、网关 `.wasm.br` 直出、桌面退役 `node/SaDwgText.wasm`（改调 `SaDwgTool export-text`）、补齐 `embed.html` 1 秒崩溃熔断。
