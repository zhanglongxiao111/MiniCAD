---
covers: src/Import/CadExchange.*, src/Import/ProxyGraphics.h, src/Import/AcisReader.*, src/Serialization/Dwg/*, src/Serialization/Dxf/*, src/Serialization/Database/*, src/Core/Ole/*, src/Core/Image/ImageLibrary.*, apps/SaDwgTool/CpuRasterizer.*, apps/SaDwgTool/SceneTessellator.*, apps/SaDwgTool/DiffEngine.cpp, src/Document/Document.*, src/Core/MTextFormat.h, src/Core/DimScale.h
---

# DWG/DXF 交换

## 概述

`src/Import/CadExchange.*` 经 MiniDWG 的 `CadDatabase` 与 `Scene` 互转：`ImportCad`（读）、`ExportCad`（写）。`Document::LoadFromFile` / `SaveToFile` 按扩展名 `.dwg` / `.dxf` 分派，DXF 写 ASCII。核心库的公开头文件不暴露 MiniDWG 类型，映射代码只在 `CadExchange.cpp` 里。

`.exb` 走另一条只读通道（见 [exb](exb.md)）：`Document::LoadFromFile` 在 `CadKindFromPath` 之外单独判 `Exb::IsExbPath`，调 `Exb::ImportExb`；`Document::SaveToFile` 对 `.exb` 直接返回 false，防止 JSON 文本覆盖原图。`CadFileKind` 仍只有 None、Dwg、Dxf，不要把只读格式放进去。

## 写出版本

- `CadSaveVersion`：2018（AC1032）、2013（AC1027，AutoCAD 2013～2017 共用，界面上标为"2013/2014"）、2010、2007、2004、2000；新建文档默认 2004（`kDefaultCadSaveVersion`）
- 2007 只能写 DXF：MiniDWG 没有实现 AC1021 的写出，DWG 2007 改写为 2010
- 2007 以前的版本按 `ANSI_936` 代码页写中文
- 打开时记住版本（`Document::GetCadSaveVersion`），另存为时由用户选择；格式列表 `kSaveFormats`（`AppPlatform.h`）桌面版与网页版共用

## 已映射的内容

读入（`Importer::Convert` 一带，按 MiniDWG 的类型分派）：

- 表：图层、线型、文字样式、多线样式、块（含外部参照块）、布局（标注样式只在组装标注时查参数，不导入成表）。图层的冻结（标志位 1）当作关闭；锁定（标志位 4）读成 `Layer::SetLocked`，导出时写回同一位——锁定图层上的对象淡显、选不中（见 [display-performance](display-performance.md) 的"锁定图层"）
- 实体：Line / Circle / Arc / Ellipse / Point / Polyline / LwPolyline / Spline / Text / MText / Insert（含属性 ATTRIB 与属性定义 ATTDEF）/ Solid / 3DFace / Hatch（直线、圆弧、椭圆弧、样条、多段线边界）/ MultiLeader / MLine / Wipeout / Viewport / Ray / XLine / Leader / Tolerance / RasterImage（`ImageEntity`，读写）；PolyfaceMesh 与 Mesh 读成 `MeshEntity`；ACAD_TABLE（`TableEntity` 派生自 `UnknownEntity`）在 `Importer::Convert` 入口先于 `UnknownEntity` 分派，由 `Importer::ConvertTable` 优先按其匿名块（`*T…`）还原为 Insert（匿名块缺失或为空时再回退到代理图形）；SHAPE 读成 `ShapeEntity`，形号未建模，只画占位框，导出时 DWG / DXF 写出器都不写
- 填充边界（`Importer::ConvertHatchPath`）：相邻边之间的小缺口用直线接上（AutoCAD 的间隙容差 HPGAPTOL）；缺口超过该路径范围对角线的 10% 时整条路径丢弃——这是编辑后残留的"未闭合"路径（标志 32），各段散落在图纸各处，AutoCAD 不画，硬接会画出横跨图纸的大块实心。用 `MINICAD_HATCHPATHS` 看各段是否相接
- 渐变填充（GRADIENT，组码 450～470）：`Importer::ConvertHatch` 映射成 `HatchGradient`（类型、角度、位移、单色色调、颜色停靠点），导出写回同一组码。绘制走 `IDrawSink::FillTriangleColored` 逐顶点着色，柱面 / 球面 / 半球按网格细分
- 法向 -Z 的 ARC / CIRCLE / LWPOLYLINE：圆心、顶点是 OCS，导入时换到 WCS（ARC 角度取 (π−end, π−start)，凸度取反）并**不保留法向**，导出按 +Z 写，往返不再镜像；ELLIPSE 的中心与长轴本来是 WCS，只把参数区间镜像成 (−end, −start)。其他非默认法向原样保留 OCS 坐标与法向
- 标注用其匿名块还原为 Insert；绘制次序按 SortEntitiesTable
- 3DSOLID / REGION / BODY / 各类曲面（`Dwg::IsAcisEntity`）：`Importer::ConvertAcis` 经 `Dwg::DecodeAcisData` 取出 ACIS（R2013 起查 `Dwg::ReadAcisDataStore`），`Import::ReadAcis` 读成 B-rep，用 `SetCadImportSolidKernel` 设的内核 `FromBrep` 建成 `Solid3DEntity`；没有内核或建不出时只显示边线框，结束时按类型 `LOG_WARN`。格式与限制见 `docs/Solid/PLAN.md` 第 16 节。导出：`Solid3DEntity` 写成多面网格（只有边线、没有网格的跳过并提示）；原图未改动的实体在同格式同版本另存时原样写回
- 不支持的类型跳过并按类型统计，导入结束时 `LOG_WARN`（读入 `m_skipped`；导出时不能写的实体经 `Skip` 同样统计）。改映射前先用 skill `drawing-debug` 看原图里有哪些类型
- OLE2FRAME（嵌入的 Word / Excel / 画图等）只导入显示：MiniDWG 原样保留，`Dwg::DecodeOle2Frame` 解出数据，`src/Core/Ole/OleObject` 解析 AutoCAD 128 字节头（同时兼容模型空间 `0x5580` 与图纸空间 `0x5581`）及 OLE 复合文档里的展示图（`\2OlePres000..002` 与 `Paint.Picture` 的 `CONTENTS` 24 位 BMP），显示为 `OleFrameEntity`；DIB/BMP 跨平台直接经 `Ole::DecodeDib` 解码，WMF/EMF 图元文件在 Windows 端经共用模块 `src/Core/Ole/OleRasterizerWin32`（`Win32Window::RasterizeOle` 与 `SaDwgTool` `render`/`rasterize-ole` 共用）通过 GDI 离屏回放，网页嵌入态则经 `MainFrame::EmbedExportPendingOle` / `EmbedInjectOleImage` 配合宿主调用 `SaDwgTool rasterize-ole` 异步回灌；`SaDwgTool` SQLite 导出中 `ImageEntity`（`IMAGE`）与 `OleFrameEntity`（`OLEFRAME`）先于基类 `RectangleEntity` 判定
- 其他软件的自定义实体（`SWR_*`）没有专门适配：带代理图形的经 `Proxy::Decode`（`src/Import/ProxyGraphics.h`，厂商无关，天正一侧经 `Tch::DecodeProxyGraphics` 转发）按代理图形显示（图层 / 线型序号与文字字体经 `Importer::ProxyContext` 映射；支持模型变换矩阵栈记录 29 / 30 级联压栈与 31 出栈，圆 / 圆弧经非均匀缩放转成 `Ellipse`），结束时按类型 `LOG_WARN` "显示为普通几何"；`SWR_BLOCK_INSERT` 的代理为空，按块参照前缀解（`Tch::DecodeBlockInsert`）。代理图形里不支持或数据不合理的图元记录只跳过那一条（`Proxy::ProxyGraphics::Skipped`），记录头损坏、裁剪记录（27 / 28）、非法或栈下溢的模型变换记录（29 / 30 / 31）或一个图元都没有时整个对象不显示，看 `m_tchFailures` 打出的原因；`MINICAD_PROXYEXT=SWR_*` 列出各对象用到的记录类型
- `SaDwgTool` 的 `render --compare` 与 `diff` 分别按两张图纸的目录查找外部 `IMAGE`（`ImageLibrary::Resolve` 优先查图纸相对路径，再查工作目录）。`apps/SaDwgTool/CpuRasterizer.cpp` 中 `IMAGE` 与 OLE 快照共用彩色渲染的纹理采样，共享边只混合一次。比对时先在白底上按透明度合成墨量，排除近白背景，再叠加矢量图元；即使不画图框也会比较图片内容。掩膜只区分有无墨迹，不区分同一位置的墨迹颜色
- 天正对象见 [tch](tch.md)，外部参照见 [xref](xref.md)，图纸空间视口见 [layout-viewport](layout-viewport.md)

## 以原图为底另存（`CadSource`）

打开时 `Document` 留下原图 `CadSource`：原始字节、场景实体 ↔ 原图句柄、导入时的签名。另存为**同格式同版本**时 `ExportCad` 重新读出原图，只改写变化的实体与表项；未修改的实体（包括天正 `TCH_*` 等自定义对象）、跳过的实体、图纸空间原样写回。格式或版本不同时重新生成整张图纸，自定义对象只剩恢复出的普通几何。

## 文字样式与线型

- TrueType 样式的文件名为空，或无扩展名且带 ACAD TrueType 族名扩展数据 / 命中已知 TrueType 族名（`FontEngine::IsKnownTrueTypeFamily`）时，按字体族名换算成 TrueType 文件名（SimSun → simsun.ttc、Microsoft YaHei Light → msyhl.ttc、Arial Narrow → ARIALN.TTF、Noto Sans SC → NotoSansSC-UI.ttf 等），避免误追加 `.shx`；`FontEngine::FindExisting` 自动清洗旧盘符路径与 `@`/`@@`/`#` 前缀并兼容 `.ttf` / `.ttc` / `.otf` 互查，Windows 端额外读取字体注册表与 `%LOCALAPPDATA%\Microsoft\Windows\Fonts`
- 与预置样式（Standard、GB2312）同名的按图纸参数更新字高、宽度因子、倾斜；图纸没有的预置样式删掉（不再写进 DWG）
- 天正文字的显示宽度因子写在 `MTextEntity::SetWidthFactor`（导出写成开头的 `\W0.7;`），不派生文字样式
- 属性 ATTDEF / ATTRIB 的文字样式按自己的组码 7（`AttribBase::GetStyleId`），导入、序列化、导出都带上
- 文字内容里的 `\U+XXXX` 与 `\M+nXXXX`（`n=1..5` 对应 CP932/950/949/1361/936）读入时保留原文、另存原样写回，显示与导出时经 `MiniDWG::Codec::DecodeUnicodeEscapes` / `src/Core/TextCodes.h` 统一还原（多行文字与 `MLeaderEntity::Draw` 走 `ParseMTextFormat` + `IDrawSink::EmitRichMText`，单行文字与属性走 `TextLayoutEngine::DecodeLine`，`SqliteExporter` 单行 `TEXT` 同步还原 `content` 并保留 `raw_content`）
- 镜像的块参照（负比例、法向朝 -Z，插入变换在 XY 平面的行列式为负）里的文字与 AutoCAD 一样画成镜像：`TransformDrawSink` 按变换求文字基线的真实方向（`TextRotation`，沿 X 轴镜像时 30° 画成 -30°），转发文字前后各调一次 `IDrawSink::ToggleTextMirror`，`DrawContext` 据此把字形、下划线沿基线上下翻转；两层镜像相互抵消。新写的转发型 sink 要转发它（`ClipDrawSink` 已转发），否则镜像块里的字画成正的。块定义级缓存的键已含镜像，镜像与不镜像的插入不共用
- 多行文字的内联格式码：`ParseMTextFormat`（`src/Core/MTextFormat.h`）把内容切成段（`MTextRun`：字体 `\f` `\F`、字高 `\H`、宽度 `\W`、倾斜 `\Q`、字间距 `\T`、颜色 `\C` `\c`、装饰线、段落 `\p`、竖向对齐 `\A`、堆叠 `\S`），`MTextEntity::Draw` 打包成 `MTextBlock` 经 `IDrawSink::EmitRichMText` 交出，下 / 中附着与不限宽的居中先经 `IDrawSink::MeasureRichMText` 量出宽高；`DrawContext` 按段解析字体（内联字体经 `DrawContext::SetInlineFontResolver`，`MakeInlineFontResolver` 与文字样式同一套查找与缓存）后交 `TextLayoutEngine::LayoutRich` 折行、缩进、对齐、堆叠。新写的转发型 sink 要转发这两个（`TransformDrawSink`、`ClipDrawSink` 已转发），默认实现退回 `EmitMText` 画纯文本。以前只认开头的 `\W`，其余格式码整段丢掉（`{\fSimSun;…}` 画成样式的 SHX 字体、`m\S2^;` 只剩 m）
- 多行文字的排版规则（AutoCAD 2020 炸开多行文字、读 TEXT 插入点实测，`out/acad` 下的探测图纸不入库）：
  - 行距：组码 44（比例）/ 73（至少 / 精确）读进 `MTextEntity::SetLineSpacing`、另存写回；公式在 `MTextLinePitch`。"至少"不是 5/3 × 最高的字：相邻基线 = 上一行下沉 + 本行上升 + 字高 / 3，比例不为 1 时再加 (比例-1)·(4/3·上一行字高 + 字高 / 3)；下沉是该行最大字高的 1/3，有堆叠的行改为堆叠下半基线在行基线下的深度（底对齐时为 0）；上升 SHX 按名义字高，TrueType 按字形实际顶边（宋体汉字约 1.16 倍字高）。"精确"是 5/3 × 字高 × 比例。首行基线 = 文字框顶 - 首行上升；下附着时末行基线落在插入点。TrueType 的字高是大写 H 的高度，以前行距固定一个字高时汉字行行压叠（issue #40）
  - 堆叠 `\S上/下;`、`\S上^下;`：两半都用当前字高 h（编辑器里的 70% 是另写的 `\H0.7x;`），默认底对齐：下半坐在基线上，上半基线 = (下半非空 ? h : 0) + h/3，分数横线在上半基线下 h/6；`\S上#下;` 上半基线 h、下半右移上半的宽度，中间一条斜线（`DecorationLine::m_rise`）
  - `\A1;` 居中：堆叠的横线处、较小的字的中线对准该行最大字高的一半；`\A2;` 顶对齐
  - `\pxi…,l…;` 的缩进是字高的倍数（编辑器写的都带 x），不带 x 的 `\pi` 是绝对长度
- 下划线 / 上划线 / 删除线：多行文字的 `\L` `\O` `\K`（按 `{}` 分组恢复）由 `StripInlineCodes(text, true)` 换成排版流里的开关字符，单行文字的 `%%u` `%%o` 由 `DecodeLine` 解析成同样的开关；`TextLayoutEngine::Layout` / `TextLayoutEngine::LayoutRich` 输出 `DecorationLine`，`DrawContext` 画成直线。位置按 AutoCAD 2020 用 TXTEXP 分解量得：基线下 0.2、上 1.2、上 0.5 倍字高（TrueType 与 SHX、单行与多行相同），横向从开处的步进位置到关处。`GetPlainText` 与度量不含开关
- 含形 / 文字的复杂线型：每个元素的长度进 `LineTypeRecord::Pattern`，文字 / 形段另记在 `LineTypeRecord::Symbols`（组码 9 / 75 / 340 / 46 / 50 / 44 / 45，导出写回）。绘制时 `DrawContext::LayPattern` 在该段**末尾**落符号，文字走排版，形段按 `LineTypeSymbol::ShapeFont`（组码 340 所指 STYLE 的字体文件，如 `ltypeshp.shx`）经 `ShapeFontResolver` 取 SHX 字形，只描边不填充；符号是世界坐标的字形实例，不随缩放重铺；一段超过 `DrawContext::kMaxDashes` 个周期时与普通虚线一样画成实线、不画符号。界面里的线型预览只画占位标记（`apps/Common/src/GUI/LinetypePreview.h`）
- `$PSLTSCALE` 读写（`Scene::GetPaperSpaceLineTypeScaling`），用法见 [layout-viewport](layout-viewport.md)
- 字体查找：先 `fonts/`，再 `AppPlatform::GetSystemFontDirs()`（桌面版 `%WINDIR%\Fonts` 与当前用户安装的字体），都没有才用自带字体代替
- 字体族名换算（`TrueTypeFontFile`）含简体、繁体（PMingLiU、DFKai-SB、Microsoft JhengHei 等，中文名同）、日文（MS Gothic / ＭＳ ゴシック、Meiryo、Yu Gothic 等，日文名的 ＭＳ 是全角）、韩文（Gulim / 굴림、Batang、Malgun Gothic 等）
- 找不到的 TrueType 字体按名字判断文字体系（`FontEngine::ScriptOfFont`：简体 / 繁体 / 日文 / 韩文），用同体系里第一个存在的字体代替（`mingliu.ttc` 没有时用 `msjh.ttc` 或 Noto Sans CJK TC），都没有才用 `GB2312.ttf`
- 缺字回退链（`TTFFallbackChain`，相当于 Windows 的字体链接）：TrueType 字体里缺的字（`arial.ttf` 写的汉字、`GB2312.ttf` 里没有的繁体字与韩文）按该字体所属体系的字体表依次找，再找其他体系的，最后 `DroidSansFallbackFull.ttf`；每个体系一条链、各字体共用，链里的字体用到时才加载，按码点缓存走哪个字体。字体表在 `src/Text/Font/FontEngine.cpp` 的 `ScriptFonts`（系统字体、Noto Sans CJK 的 `.ttc` 按面序号取、自带的界面字体子集）。网页版下载了新字体后 `FontEngine::RescanFallbacks` 重新找，以前缺的字补上
- SHX 大字体按自己的代码页查字：`SHXFont::DetectBigFontCodePage` 先按文件名（chineset / big5 → 950，extfont / bigfont → 932，whgtxt 等 → 949），再按大字体里的编码范围判断，默认 936；码点经 `MiniDWG::Codec::FromUtf8` 转成该代码页的编码。代码页里没有的字不查大字体（不能拿 Unicode 码点当形号，否则韩文会查到同编码的汉字）。`%%d` 等控制码在 TrueType 里按 Unicode 码点查
- SHX 解析与替代：`SHXParser::ExtractFontMeta` 按 `above` 归一化（BigFont `above == 0` 如 `gbcbig.shx` 按 AutoCAD 规范取 `8.0`）；`SHXVM` 按 `(dx, dy, bulge)+` 与 2 字节 `(0, 0)` 终止执行 `0x0D`；`SHXFont::ResolveShxKey` 将结构钢筋私用区 `U+E530..U+E535` 映射到形号 `130..135`；缺失窄步进中文大字体（如 `hztxt.shx`）回退 `TSSDCHN.SHX` 时在 `SHXCompositeFont` 收敛水平步进（`0.728`），宿主机已装正版时不叠乘
- SHX 缺字只回退到单线字体，不混用 TrueType 填充字：主字体、大字体都没有的字（含 `%%130`～`%%133` 钢筋符号等形号）经 `SHXFallbackChain` 依次在随程序带的 `assets/fonts/minicad_sc.shx`、`minicad_tc.shx`、`minicad_jp.shx`、`minicad_kr.shx` 里找，按大字体的代码页（没有大字体时按主字体名）定先找哪个（`FontEngine::ShxFallbackChain`），都没有时画主字体的 "?"（同 AutoCAD）。线型的形文件（`FontStyle::shapesOnly`）缺形不回退。这四个字体是 Unicode 编码的 unifont，由 `tools/make_shx_cjk.py` 从 Make Me a Hanzi / KanjiVG 的笔画中线生成，韩文音节由字母部件子形（私用区 U+F000 起）拼成；简繁共用的字只在 `minicad_sc.shx` 里。`MINICAD_GLYPHS` 只报 TrueType 的缺字（`SHXCompositeFont::HasGlyph` 总是 true）

## 标注比例（`$DIMSCALE`，#1307）

- 样式里的字高 / 箭头是出图尺寸，新建标注 = 当前标注样式 × 标注比例；不乘的话，按 1:100 出图的图纸里新标注几乎看不见
- 读：`Importer::ImportDimScale` 取头变量 `$DIMSCALE`（头里是默认 1 时取当前标注样式记录的值）和当前标注样式（`$DIMSTYLE`）的出图尺寸，存进 `Scene::SetDimScale` / `SetDimBaseStyle`。根字典有 `MINICAD_DIMSCALE` 记录时按记录：明确选择（含 1:1）保留该值；选「自动」且头变量仍是写出时的 1 则为读不到，若头变量后来被改成非 1 则以头变量为准；没有记录的旧文件仍按原来的规则（落在 [1e-3, 1e6] 之外或恰好是默认的 1 都当「读不到」，`GetDimScale() <= 0`）
- 用：标注、引线、多重引线工具与新建文字的默认字高都经 `EditorContext::NewDimStyle` / `AnnotationScale`（`Scene::NewDimStyle`）。读不到比例时按视口估算（`DimScale::Estimate`：字高 ≈ 视口高度的 1/100，取 1-2-5 档，只放大不缩小）；图纸空间（布局页）里不乘；文字样式有固定字高、或用户在特性面板设过默认字高时按设的值
- 特性面板「当前（新建对象）」里的「标注比例」下拉可手动指定（自动 / 1:1 … 1:500）；不进撤销栈，但随原生文档（JSON / .mcad）存取
- 写：新建 DWG 与以原图为底另存都写回头变量 `$DIMSCALE`（明确选择含 1:1 写实际值，「自动」写回 1），并在根字典写入 `MINICAD_DIMSCALE` 记录（组码 70：1 = 明确选择，0 = 自动），以免 1:1 与「自动」在重开后丢失；原生文档存 `dimScale` 与基础样式的六个长度量（`Scene::Serialize`）
- 代码：`src/Core/DimScale.h`；测试：`MiniCADTests`（`DimensionTests.cpp` 第 4 节）

## 测试与排查

- `MiniCADTests`（`CadExchangeTests.cpp` 等）、`MiniCADCadPreserveTests`、`MiniDWGTests`；ACIS 读取在 `AcisImportTests`（`MINICAD_ACIS_DIR` 可批量读一个目录的图纸看建体统计）
- 打开后显示不对：用 skill `drawing-debug`（`MiniCADDwgInspect` 检查原图内容，`--bench` 离屏截图）
