// ── MiniCAD 主窗口（MiniGUI 版）：初始化、文档、视口输入与渲染（平台相关部分见 AppPlatform）─────────
#include "GUI/MainFrame.h"
#include "Viewport/CompareOverlayTransform.h"
#include "Widgets/Ribbon.h"
#include "GUI/FloatingPanelHost.h"
#include "GUI/Language.h"
#include "MiniI18n/I18n.h"
#include "Editor/Input/InputEvent.h"
#include "Document/Document.h"
#include "Scene/Layer.h"
#include "Scene/LayerManager.h"
#include <unordered_map>
#include "Core/Entity/LineEntity.hpp"
#include "Core/Entity/CircleEntity.hpp"
#include "Core/Entity/MTextEntity.hpp"
#include "Core/Entity/HatchEntity.hpp"
#include "Core/Entity/ArcEntity.hpp"
#include "Core/Entity/TextEntity.hpp"
#include "Core/Entity/DimensionEntity.hpp"
#include "Core/Entity/RectangleEntity.hpp"
#include "Core/Entity/OleFrameEntity.hpp"
#include "Core/Image/ImageLibrary.h"
#include "Core/Ole/OleObject.h"
#include "Core/Entity/RegionEntity.hpp"
#include "Core/Entity/PolylineEntity.hpp"
#include "Core/Entity/TextEntity.hpp"
#include "Document/Command/AddEntityCommand.h"
#include "Document/SaMarkupExport.h"
#include "Document/SaTextExport.h"
#include "Document/SaSelectionExport.h"
#include "Document/CommandStack/CommandStack.h"
#include "Document/Command/LayoutCommands.h"
#include "Serialization/BinarySerializer.h"
#include "Serialization/EntityIO.h"
#include "Import/CadExchange.h"
#include "Core/Log.h"
#include "Core/UIContext.h"
#include "GUI/StatusBarView.h"
#include "Widgets/AutoComplete.h"
#include "Widgets/CommandConsole.h"
#include "Widgets/CommandUI.h"
#include "Widgets/Controls.h"
#include "Widgets/Dialog.h"
#include "Widgets/Label.h"
#include "Widgets/ListView.h"
#include "Widgets/Menu.h"
#include "Widgets/Panel.h"
#include "Widgets/TabView.h"
#include "Widgets/TextBox.h"
#include "Scene/BlockTable.h"
#include "Scene/HatchPatternLibrary.h"
#include "Widgets/TitleBar.h"
#include "Style/Theme.hpp"
#include "Widgets/ViewportHost.h"
#include "Widgets/UiLayout.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <unordered_set>
#include <thread>
#include <utility>

namespace MiniCAD
{
    namespace
    {
        namespace Theme = MiniGUI::Theme;

        // MiniGUI 的按键 → MiniCAD 的 KeyCode（字母、数字、F1～F12 两边顺序相同）
        KeyCode ToKeyCode(MiniGUI::Key key)
        {
            using K = MiniGUI::Key;
            const int k = static_cast<int>(key);
            if (k >= static_cast<int>(K::A) && k <= static_cast<int>(K::F12))
                return static_cast<KeyCode>(static_cast<int>(KeyCode::A) + (k - static_cast<int>(K::A)));

            switch (key)
            {
            case K::Escape:    return KeyCode::Escape;
            case K::Enter:     return KeyCode::Enter;
            case K::Tab:       return KeyCode::Tab;
            case K::Backspace: return KeyCode::Backspace;
            case K::Delete:    return KeyCode::Delete;
            case K::Insert:    return KeyCode::Insert;
            case K::Space:     return KeyCode::Space;
            case K::Home:      return KeyCode::Home;
            case K::End:       return KeyCode::End;
            case K::PageUp:    return KeyCode::PageUp;
            case K::PageDown:  return KeyCode::PageDown;
            case K::Left:      return KeyCode::Left;
            case K::Right:     return KeyCode::Right;
            case K::Up:        return KeyCode::Up;
            case K::Down:      return KeyCode::Down;
            case K::Shift:     return KeyCode::Shift;
            case K::Ctrl:      return KeyCode::Ctrl;
            case K::Alt:       return KeyCode::Alt;
            default:           return KeyCode::Unknown;
            }
        }

        MouseButton ToMouseButton(MiniGUI::MouseButton b)
        {
            switch (b)
            {
            case MiniGUI::MouseButton::Left:   return MouseButton::Left;
            case MiniGUI::MouseButton::Right:  return MouseButton::Right;
            case MiniGUI::MouseButton::Middle: return MouseButton::Middle;
            default:                           return MouseButton::None;
            }
        }

        // MiniGUI 掩码（左 1、右 2、中 4）→ MiniCAD 掩码（左 1、中 2、右 4）
        uint8_t ToButtonState(uint8_t buttons)
        {
            uint8_t b = 0;
            if (buttons & static_cast<uint8_t>(MiniGUI::MouseButtonMask::Left))   b |= static_cast<uint8_t>(MouseButtonState::Left);
            if (buttons & static_cast<uint8_t>(MiniGUI::MouseButtonMask::Middle)) b |= static_cast<uint8_t>(MouseButtonState::Middle);
            if (buttons & static_cast<uint8_t>(MiniGUI::MouseButtonMask::Right))  b |= static_cast<uint8_t>(MouseButtonState::Right);
            return b;
        }

        // 启动时的示例图形：一组同心圆和放射线，外加一行文字，便于观察平移和缩放是否跟手
        void AddDemoEntities(Document& doc)
        {
            Scene& scene = doc.GetScene();
            const Math::Point3 c(0, 0, 0);
            for (int i = 1; i <= 6; ++i)
                scene.AddEntity(std::make_unique<CircleEntity>(scene.NextObjectID(), c, 2.0 * i));
            for (int i = 0; i < 12; ++i)
            {
                const double a = i * 3.14159265358979 / 6.0;
                scene.AddEntity(std::make_unique<LineEntity>(scene.NextObjectID(),
                    Math::Point3(2.0 * std::cos(a), 2.0 * std::sin(a), 0), Math::Point3(14.0 * std::cos(a), 14.0 * std::sin(a), 0)));
            }
            scene.AddEntity(std::make_unique<MTextEntity>(scene.NextObjectID(), 0, "MiniCAD · MiniGUI", Math::Point3(-6, -16, 0), 1.2, 0, 0));
            doc.MarkSaved();        // 示例图形不算修改，直接退出时不询问
        }
    }

    // 一张图纸的后台读取任务。后台线程只写 doc / error / progress，界面线程在 done 回调之后才读取
    struct MainFrame::OpenJob
    {
        enum State : int { Pending, Running, Finished, Abandoned };

        std::string               path;
        std::string               name;                 // 显示用的文件名
        uint64_t                  generation = 0;       // 发起打开时的请求代次（换图/关全部后作废旧回调）
        std::atomic<int>          state{ Pending };
        std::atomic<bool>         cancel{ false };      // 关闭程序时置位：进度回调抛出 OpenCancelled 中止读取
        std::atomic<float>        progress{ 0.0f };
        std::atomic<int>          percent{ 0 };         // 上次请求重绘时的百分比（按 1% 节流）
        std::unique_ptr<Document> doc;
        std::string               error;
    };

    namespace
    {
        struct OpenCancelled : std::exception
        {
            const char* what() const noexcept override { return "cancelled"; }      // 只在关闭程序时抛出，不显示
        };

        // 确定性序列化当前文档中所有 ID >= watermark 的批注实体（按 ObjectID 升序），
        // 作为 EmbedHasMarkupChanges / EmbedMarkMarkupClean 的精确真相快照（支持绘制、删除、编辑、撤销与重做）。
        std::string ComputeMarkupSnapshot(const Document& doc, Object::ObjectID watermark)
        {
            const Scene& scene = doc.GetScene();
            std::vector<const Entity*> markups;
            scene.ForEachObject([watermark, &markups](const Object& obj)
            {
                if (obj.GetID() >= watermark && obj.IsKindOf<Entity>())
                    markups.push_back(static_cast<const Entity*>(&obj));
            });
            if (markups.empty())
                return {};
            std::sort(markups.begin(), markups.end(), [](const Entity* a, const Entity* b)
            {
                return a->GetID() < b->GetID();
            });
            BinarySerializer s;
            size_t n = markups.size();
            if (s.BeginArray("entities", n))
            {
                for (const Entity* e : markups)
                {
                    if (s.BeginElement(0))
                    {
                        if (!EntityIO::Write(s, *e))
                        {
                            uint64_t id = e->GetID();
                            std::string typeName = e->GetTypeInfo() ? e->GetTypeInfo()->Name : "";
                            s.Value("id", id);
                            s.Value("type", typeName);
                        }
                        s.EndElement();
                    }
                }
                s.EndArray();
            }
            return s.Dump();
        }
    }

    MainFrame::MainFrame() = default;

    MainFrame::~MainFrame()
    {
        if (m_alive)
            *m_alive = false;
        if (m_activePickSession)
        {
            m_activePickSession->silentAbandon = true;
            m_activePickSession.reset();
        }
        if (m_embedMode >= 0)
        {
            CommandStack::SetVetoHook(nullptr);
            CommandStack::SetUndoRedoGate(nullptr);
            Editor::SetToolGate(nullptr);
        }
        WaitNodeEvaluation();   // 节点图的后台求值在用内核与文档的节点图
        // 后台还在读图纸：没开始的不再开始；正在读的让它中止并等它退出（它引用了 m_docManager）
        auto abandonJob = [](std::shared_ptr<OpenJob>& job)
        {
            if (!job)
                return;
            int pending = OpenJob::Pending;
            if (!job->state.compare_exchange_strong(pending, OpenJob::Abandoned))
            {
                job->cancel = true;
                while (job->state.load() == OpenJob::Running)
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            job->state = OpenJob::Abandoned;
        };
        abandonJob(m_openJob);
        abandonJob(m_compareOpenJob);
        if (m_compareEditor)
            m_compareEditor->Unbind();
        m_compareEditor.reset();
        m_compareDoc.reset();
        m_compareViewport.reset();

        // 界面先于平台对象释放（纹理属于平台的界面后端）；绑定引用特性面板里的控件，先清掉
        ForEachChrome([](ViewChrome& c)
        {
            c.panels->syncGeometryRows = nullptr;
            c.panels->bindings.Clear();
        });
        if (m_ui)
            m_commands.UnbindShortcuts();
        CloseAllDocWindows();       // 文档窗口各有自己的 UIContext 与纹理，先于主界面销毁
        m_ui.reset();
        m_floatHost.reset();
        m_layout.reset();
        m_fontSystem.Shutdown();
    }

    int64_t MainFrame::NowTicks()
    {
        using namespace std::chrono;
        return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    }

    MiniGUI::TitleBar* MainFrame::GetTitleBar() const
    {
        return m_layout ? m_layout->GetTitleBar() : nullptr;
    }

    // =========================================================
    // 初始化
    // =========================================================
    bool MainFrame::Initialize(AppPlatform& platform, float width, float height, float pixelScale)
    {
        m_platform = &platform;
        m_dpiScale = pixelScale;

        m_fontSystem.Initialize();
        // CAD 字体在资源目录的 fonts/ 下：按它的完整路径找，不依赖启动时的当前目录（从别的目录、快捷方式、PATH 启动都找得到）。
        // FontEngine 的默认值是相对路径 "fonts/"，而相对路径按**进程当前工作目录**解析 ——
        // 从资源管理器双击、拖文件到 exe、命令行在别的目录调用时，fonts/ltypeshp.shx 之类的形文件
        // 根本打不开（SHXFont::LoadFont 静默失败），线型形段（TRACKS/ZIGZAG/BATTING）只画出虚线没有符号。
        if (const std::string resourceDir = platform.GetResourceDir(); !resourceDir.empty())
            m_fontSystem.GetFontEngine().SetFontDir(resourceDir + "/fonts/");
        m_fontSystem.PreloadDefaultFonts();
        for (const std::string& dir : platform.GetSystemFontDirs())      // 图纸引用的系统 TrueType 字体
            m_fontSystem.GetFontEngine().AddSearchDir(dir);

        if (!InitDocument(static_cast<int>(width * pixelScale), static_cast<int>(height * pixelScale)))
            return false;

        m_compact = WantsCompactLayout(width, height);
        InitUI();
        OnResize(width, height, pixelScale);
        return true;
    }

    bool MainFrame::InitDocument(int width, int height)
    {
        IRenderer& renderer = m_platform->GetRenderer();
        m_docManager.SetRenderer(&renderer);
        m_docManager.SetRenderTarget(&m_platform->GetViewportTarget());
        // 后端能把新增实体的顶点接到已上传的场景缓冲末尾：大图纸画一个图形不再整体重新拼接、上传
        Editor::SetSceneAppendOnGpu(renderer.SupportsCachedAppend());
        m_docManager.InitViewport(renderer, static_cast<float>(width), static_cast<float>(height));

        if (!m_fontSystem.IsReady())
        {
            LOG_ERROR_TR("MainFrame: 字体系统初始化失败");
            return false;
        }
        m_docManager.SetFontSystem(&m_fontSystem);     // 文字样式由各文档的文字样式表定义
        m_docManager.SetOleRasterizer([this](const Ole::Presentation& p, uint32_t maxSide) { return m_platform->RasterizeOle(p, maxSide); });

        //AddDemoEntities(m_docManager.Create());
        return true;
    }

    void MainFrame::InitUI()
    {
        m_ui = std::make_unique<MiniGUI::UIContext>(&m_platform->GetUiBackend());
        if (!m_platform->LoadUiFonts(m_ui->GetTextSystem()))
            LOG_ERROR_TR("MainFrame: 没有找到界面字体");
        ApplyLanguageFonts(*m_platform, m_ui->GetTextSystem());

        AppPlatform* platform = m_platform;
        m_ui->SetRedrawCallback([platform] { platform->RequestRedraw(); });
        m_floatHost = std::make_unique<FloatingPanelHost>(*m_platform, *m_ui);
        // 在浮出的面板里按下：主窗口的文档成为当前文档（面板显示的是它）
        m_floatHost->SetOnActivate([this] { if (!m_docWindows.empty() && !m_ui->HasModal()) UseChrome(m_main); });

        // ── 命令 → 快捷键。执行任何命令后、宿主数据变化时（StateChanged）都会通知：
        //    同步文档标签、图层面板、标题，刷新数据绑定（特性面板、图层下拉框），重绘视口（撤销、粘贴等改了图形）
        RegisterCommands();
        m_commands.BindShortcuts(m_ui->GetShortcuts());
        m_commands.AddListener([this]
        {
            SyncDocuments();
            RefreshLayerPanel();
            UpdateTitle();
            SyncEditorRequests();           // 文字输入、块名、插入块、阵列：打开 / 关闭对应界面
            ForEachChrome([](ViewChrome& c)
            {
                if (c.panels->syncGeometryRows)
                    c.panels->syncGeometryRows();
                c.panels->bindings.Refresh();
            });
            RequestRenderAll();
        });

        // 填充：HATCH 先弹图案对话框；图案库在内置图案之外加载 patterns/ 下的 .pat
        m_docManager.GetEditor().SetHatchDialogEnabled(true);
        LoadHatchPatterns();

        // 三维实体内核；关闭内核的构建里命令提示不可用
        m_docManager.GetEditor().SetSolidKernel(m_platform->GetSolidKernel());
        SetCadImportSolidKernel(m_platform->GetSolidKernel());
        m_docManager.GetEditor().SetViewTransitionSeconds(0.3);   // 视图方块、标准视图切换时平缓过渡
        LoadCursorStyle();

        // ── 宿主面板，交给界面描述文件摆放 ─────────────────────────
        m_layout = std::make_unique<MiniGUI::UiLayout>(m_commands, ResourceDir() + "/icons");
        if (m_compact)
            m_layout->SetLayoutName("compact", true);
        m_flushLayout = m_useUserLayout && m_platform->ReadUserSetting(kLayoutSettingKey) == "compact";   // 自测不读
        m_layout->SetVariant(m_flushLayout ? "flush" : "");
        m_layout->RegisterPanel("canvas",    CreateCanvas());
        m_layout->RegisterPanel("documents",  CreateDocumentArea(m_main));    // 内含视图方块、导航条与浮动命令行
        m_layout->RegisterPanel("doctabs",    CreateDocTabs());
        m_layout->RegisterPanel("appbar",     CreateAppBar());
        m_layout->RegisterPanel("properties", CreatePropertiesPanel(m_main), N_("特性"));
        m_layout->RegisterPanel("layers",     CreateLayerPanel(m_main), N_("图层"));
        m_layout->RegisterPanel("layerbar",   CreateLayerBar(*m_main.panels, [this] { return DocOf(m_main); }, &m_layerBarLayer));
        m_layout->RegisterPanel("statusbar",  CreateStatusBar(m_main));
        m_layout->RegisterPanel("nodes",      CreateNodePanel(m_main), N_("节点"));
        m_layout->RegisterPanel("start",      CreateStartPage(), N_("起始页"));
        if (m_compact)
            ApplyCompactChrome(m_main);

        // 「文件 > 最近打开」的内容：菜单项写 { "title": "最近打开", "dynamic": "recent" }，
        // 每次打开菜单（以及重新加载界面描述文件）时按当前列表重新生成
        LoadRecentFiles();
        RefreshStartPage();
        m_layout->SetDynamicMenuItems("recent", [this] { return BuildRecentMenuItems(); });

        m_uiHost = m_ui->GetRoot()->AddChild(CreateUiHost());
        if (m_uiPath.empty())
        {
#ifdef MINICAD_UI_SOURCE
            // 开发时直接读源码目录里的文件（修改后立即生效），找不到时用输出目录里的副本
            std::error_code ec;
            const std::string source = MINICAD_UI_SOURCE;
            if (std::filesystem::exists(std::filesystem::path(std::u8string(source.begin(), source.end())), ec))
                m_uiPath = source;
#endif
            if (m_uiPath.empty())
                m_uiPath = ResourceDir() + "/ui/minicad_ui.json";
        }
        ReloadUi();
        m_viewport->Focus();
    }

    void MainFrame::LoadHatchPatterns()
    {
        std::error_code ec;
        const std::string dir = ResourceDir() + "/patterns";
        const std::filesystem::path path(std::u8string(dir.begin(), dir.end()));
        if (!std::filesystem::is_directory(path, ec))
            return;
        for (const auto& entry : std::filesystem::directory_iterator(path, ec))
        {
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (ext != ".pat")
                continue;
            const std::u8string u8 = entry.path().u8string();
            const std::string   file(u8.begin(), u8.end());
            std::string error;
            const size_t n = HatchPatternLibrary::Instance().LoadFile(file, &error);
            LOG_INFO_TR("填充图案：{0} 载入 {1} 个", file.c_str(), n);
            if (!error.empty())
                LOG_WARN_TR("填充图案：{0} {1}", file.c_str(), error.c_str());
        }
    }

    void MainFrame::OnResize(float width, float height, float pixelScale)
    {
        if (!m_ui)
            return;
        m_dpiScale = pixelScale;
        m_ui->SetDisplaySize({ width, height }, pixelScale);
        if (const bool compact = WantsCompactLayout(width, height); compact != m_compact)
            SetCompactLayout(compact);

        // 立即布局并同步相机尺寸：下一次输入就按新的视口尺寸换算坐标
        m_ui->Update();
        if (m_viewport && m_viewport->IsVisible())
        {
            int pw = 0, ph = 0;
            m_viewport->GetPixelSize(pw, ph);
            Viewport& vp = m_docManager.GetViewport();
            if (pw > 0 && ph > 0 && (vp.GetWidth() != pw || vp.GetHeight() != ph))
                vp.Resize(static_cast<float>(pw), static_cast<float>(ph));
        }
        SyncMainVisibleClip();
        m_commands.NotifyStateChanged();    // 最大化按钮切换"还原"图标
    }

    // ── 嵌入模式：浏览 / 批注两种模式 ──────────────────────────────
    static constexpr const char* kSaMarkupLayer = SaMarkupExport::kMarkupLayerName;

    // 命令白名单（功能区、快捷键、命令搜索都经 CommandRegistry 总闸）
    static bool SaEmbedCommandAllowed(int mode, std::string_view id)
    {
        auto starts = [&](std::string_view p) { return id.substr(0, p.size()) == p; };
        if (id == "view.start" || id == "view.panel.nodes" || id == "view.fullScreen")
            return false;
        if (starts("view.") || starts("aux.") || starts("doc.") || starts("inquiry.") || starts("window."))
            return true;
        if (id == "edit.selectAll" || id == "ui.theme" || id == "ui.cursor" || id == "ui.search")
            return true;
        if (mode != 1)
            return false;
        static const char* const markup[] = {
            "dim.linear", "dim.angular", "dim.radius", "dim.diameter", "dim.arc", "dim.ordinate",
            "dim.leader", "dim.mleader", "draw.text", "draw.mtext", "draw.rect", "draw.pline", "draw.circle",
            "edit.undo", "edit.redo", "edit.delete",
        };
        for (const char* m : markup)
            if (id == m)
                return true;
        return false;
    }

    // 工具白名单（键入命令 / 别名也经 Editor::ActivateToolById）
    static bool SaEmbedToolAllowed(int mode, const std::string& tool)
    {
        static const char* const browse[] = { "Previous", "Zoom", "ZoomAll", "Pan", "Area",
            "ViewTop", "ViewBottom", "ViewFront", "ViewBack", "ViewLeft", "ViewRight", "ViewSWIso", "ViewSEIso", "ViewNEIso", "ViewNWIso" };
        for (const char* t : browse)
            if (tool == t)
                return true;
        if (mode != 1)
            return false;
        static const char* const markup[] = { "Dimension", "DimAngular", "DimRadius", "DimDiameter", "DimArc", "DimOrdinate",
            "Leader", "MLeader", "Text", "MText", "Rectangle", "Polyline", "Circle" };
        for (const char* t : markup)
            if (tool == t)
                return true;
        return false;
    }

    // 改动否决：浏览模式只放行图层开关；批注模式不许动图层定义（锁定 / 解锁 / 改名 / 颜色 …）与布局
    static bool SaEmbedVeto(int mode, const ICommand& cmd)
    {
        const std::string name = cmd.GetName();
        if (name == "打开图层" || name == "关闭图层") // i18n: 数据
            return false;
        if (mode == 0)
            return true;
        // i18n: 数据
        static const char* const denied[] = { "新建图层", "删除图层", "图层改名", "修改图层颜色", "锁定图层", "解锁图层",
            "修改图层线型", "修改图层线宽", "修改图层特性", "修改图层", "新建布局", "删除布局" };
        for (const char* d : denied)
            if (name == d)
                return true;
        return false;
    }

    LayerID MainFrame::EmbedEnsureMarkupLayer(Document& doc)
    {
        return SaMarkupExport::EnsureMarkupLayer(doc.GetScene());
    }

    void MainFrame::EmbedApplyMarkupLocks(Document& doc)
    {
        const uint64_t docId = doc.InstanceID();
        Scene& scene = doc.GetScene();
        // 首次对文档启用批注保护时记下既有实体的 ID 水位线：
        // 即使原图本来就有 SA-问题批注 层，既有实体（ID < 水位线）仍保持只读保护，仅放行本会话新建的批注实体。
        auto wmIt = m_embedDocWatermark.find(docId);
        if (wmIt == m_embedDocWatermark.end())
        {
            scene.SyncNextObjectID();
            wmIt = m_embedDocWatermark.emplace(docId, scene.PeekNextObjectID()).first;
        }

        const LayerID markup = EmbedEnsureMarkupLayer(doc);
        LayerManager& layers = scene.GetLayerManager();
        auto& saved = m_embedSavedLocks[docId];
        const bool first = saved.empty();
        bool changed = false;
        for (LayerID id : layers.GetAllLayerIDs())
        {
            Layer* l = layers.GetLayer(id);
            if (!l)
                continue;
            if (first)
                saved.emplace_back(id, l->IsLocked());
            const bool wantLock = (id != markup);
            if (l->IsLocked() != wantLock)
            {
                l->SetLocked(wantLock);
                changed = true;
            }
        }
        if (Layer* l = layers.GetLayer(markup))
        {
            if (!l->IsVisible())
            {
                l->SetVisible(true);
                changed = true;
            }
            if (l->IsLocked())
            {
                l->SetLocked(false);
                changed = true;
            }
        }
        if (layers.GetActiveLayerID() != markup)
            layers.SetActiveLayerID(markup);
        if (scene.ProtectedEntityWatermark() != wmIt->second)
            scene.SetProtectedEntityWatermark(wmIt->second);
        if (changed)
            scene.MarkDisplayDirty();
    }

    void MainFrame::EmbedRestoreLocks(Document& doc)
    {
        const uint64_t docId = doc.InstanceID();
        Scene& scene = doc.GetScene();
        scene.SetProtectedEntityWatermark(0);
        auto it = m_embedSavedLocks.find(docId);
        if (it == m_embedSavedLocks.end())
            return;
        LayerManager& layers = scene.GetLayerManager();
        for (const auto& [id, locked] : it->second)
            if (Layer* l = layers.GetLayer(id))
                l->SetLocked(locked);
        m_embedSavedLocks.erase(it);
        scene.MarkDisplayDirty();
    }

    void MainFrame::EmbedSyncActiveDocumentProtection()
    {
        if (m_embedMode < 0)
            return;
        Document* doc = m_docManager.GetActive();
        if (!doc)
            return;
        if (m_embedMode == 1)
            EmbedApplyMarkupLocks(*doc);
        else
            EmbedRestoreLocks(*doc);
    }

    void MainFrame::EmbedSetMode(int mode)
    {
        mode = mode == 1 ? 1 : 0;
        const bool first = m_embedMode < 0;
        m_embedMode = mode;
        if (first)
        {
            m_docManager.GetEditor().SetSnapEnabled(true);
            m_commands.SetGate([this](std::string_view id) { return m_embedMode < 0 || SaEmbedCommandAllowed(m_embedMode, id); });
            Editor::SetToolGate([this](const std::string& tool) {
                if (m_embedMode < 0)
                    return true;
                if (!SaEmbedToolAllowed(m_embedMode, tool))
                    return false;
                if (m_embedMode == 1)
                    if (Document* doc = m_docManager.GetActive())
                        EmbedApplyMarkupLocks(*doc);      // 每次起画都把当前层拉回 SA-问题批注（防止用户在图层栏改了当前层）
                return true;
            });
            CommandStack::SetVetoHook([this](const ICommand& cmd) { return m_embedMode >= 0 && SaEmbedVeto(m_embedMode, cmd); });
            CommandStack::SetUndoRedoGate([this](const ICommand& cmd, bool /*isRedo*/) {
                if (m_embedMode < 0)
                    return true;
                if (m_embedMode == 0)
                    return false; // 浏览态禁止一切撤销/重做（含 Ctrl+Shift+Z/Y 等直接入口）
                return !SaEmbedVeto(m_embedMode, cmd);
            });
            m_compact = false;
            if (m_layout)
            {
                m_layout->SetLayoutName("saembed", true);
                ForEachChrome([this](ViewChrome& c) { ApplyCompactChrome(c); });
                ReloadUi();
                UpdateChromeVisibility();
            }
        }
        if (Document* doc = m_docManager.GetActive())
        {
            // 结束进行中的命令（等同按 Esc）
            Editor& editor = m_docManager.GetEditor();
            InputEvent esc = {};
            esc.Type = InputEventType::KeyDown;
            esc.Key  = KeyCode::Escape;
            editor.OnInput(esc);
            esc.Type = InputEventType::KeyUp;
            editor.OnInput(esc);
            editor.SetSelection({});
            if (mode == 1)
                EmbedApplyMarkupLocks(*doc);
            else
                EmbedRestoreLocks(*doc);
        }
        EmbedSyncRibbonTab();
        m_commands.NotifyStateChanged();
        RequestRenderAll();
    }

    void MainFrame::EmbedSyncRibbonTab()
    {
        if (m_embedMode < 0 || !m_layout)
            return;
        MiniGUI::Ribbon* ribbon = m_layout->GetRibbon();
        if (!ribbon)
            return;
        enum class EmbedRibbonTab : int { Browse = 0, Markup = 1 };
        auto resolveTab = [&](const char* stableId, const char* rawKey, EmbedRibbonTab fallback) -> int
        {
            int idx = ribbon->FindTabById(stableId);
            if (idx < 0)
                idx = ribbon->FindTabById(rawKey);
            if (idx < 0 && ribbon->GetTabCount() >= 2)
                idx = static_cast<int>(fallback);
            return idx;
        };
        const int browseTab = resolveTab("browse", "浏览", EmbedRibbonTab::Browse); // i18n: 数据
        const int markupTab = resolveTab("markup", "批注", EmbedRibbonTab::Markup); // i18n: 数据
        const int want      = m_embedMode == 1 ? markupTab : browseTab;
        if (want >= 0 && ribbon->GetSelectedTab() != want)
            ribbon->SelectTab(want);
        // 仅在功能区实例首次出现或重建时绑定一次回调，避免在回调执行期间重绑自身
        if (m_boundEmbedRibbon != ribbon)
        {
            m_boundEmbedRibbon = ribbon;
            ribbon->SetOnTabSelected([this, browseTab, markupTab](int tab)
            {
                const int next = tab == markupTab ? 1 : tab == browseTab ? 0 : -1;
                if (next < 0 || next == m_embedMode)
                    return;
                EmbedSetMode(next);
                if (m_embedModeListener)
                    m_embedModeListener(next);
            });
        }
    }

    std::string MainFrame::EmbedExportTextTsv() const
    {
        const Document* doc = m_docManager.GetActive();
        return doc ? SaTextExport::ExportTsv(doc->GetScene()) : std::string();
    }

    std::uint32_t MainFrame::EmbedSelectionVersion() const
    {
        const Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return 0u;
        const Editor& editor = m_docManager.GetMainEditor();
        return SaSelectionExport::ComputeEmbedSelectionVersion(doc, &editor);
    }

    std::string MainFrame::EmbedGetSelectionJson(int maxItems) const
    {
        const Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return SaSelectionExport::EmptySelectionJson();
        const Editor& editor = m_docManager.GetMainEditor();
        return SaSelectionExport::ExportSelectionJson(
            doc->GetScene(), editor.GetSelection(), doc->GetCadSource(), maxItems, doc);
    }

    bool MainFrame::EmbedWindowToWorld(float x, float y, double& worldX, double& worldY)
    {
        if (!m_viewport || !m_docManager.GetActive())
            return false;
        const MiniGUI::Rect r = m_viewport->GetScreenBounds();
        if (x < r.min.x || y < r.min.y || x > r.max.x || y > r.max.y)
            return false;
        const double px = (x - r.min.x) * m_dpiScale;
        const double py = (y - r.min.y) * m_dpiScale;
        const auto wp = m_docManager.GetViewport().GetCamera().ScreenToWorld(px, py);
        worldX = wp.x;
        worldY = wp.y;
        return true;
    }

    void MainFrame::EmbedZoomAll()
    {
        if (m_docManager.GetActive())
            m_docManager.ZoomAll(false);
        RequestRenderAll();
    }


    bool MainFrame::EmbedZoomToWorld(double minX, double minY, double maxX, double maxY)
    {
        if (!m_docManager.GetActive() || !(maxX > minX) || !(maxY > minY))
            return false;
        m_docManager.GetViewport().GetCamera().ZoomToBounds(minX, minY, maxX, maxY, 1.0);
        RequestRenderAll();
        return true;
    }

    bool MainFrame::EmbedGetViewWorld(double out[4])
    {
        if (!m_docManager.GetActive())
            return false;
        const Camera& cam = m_docManager.GetViewport().GetCamera();
        const auto a = cam.ScreenToWorld(0.0, cam.GetHeight());
        const auto b = cam.ScreenToWorld(cam.GetWidth(), 0.0);
        out[0] = std::min(a.x, b.x); out[1] = std::min(a.y, b.y);
        out[2] = std::max(a.x, b.x); out[3] = std::max(a.y, b.y);
        return true;
    }

    bool MainFrame::EmbedWorldToWindow(double worldX, double worldY, float& x, float& y)
    {
        if (!m_viewport || !m_docManager.GetActive())
            return false;
        const MiniGUI::Rect r = m_viewport->GetScreenBounds();
        const auto sp = m_docManager.GetViewport().GetCamera().WorldToScreen({ worldX, worldY, 0.0 });
        x = static_cast<float>(sp.x / m_dpiScale + r.min.x);
        y = static_cast<float>(sp.y / m_dpiScale + r.min.y);
        return true;
    }

    void MainFrame::EraseEmbedMarkupStateForDoc(uint64_t docId)
    {
        m_embedSavedLocks.erase(docId);
        m_embedDocWatermark.erase(docId);
        m_embedMarkupCleanSnapshot.erase(docId);
        std::erase_if(m_pendingEmbedMarkupSnapshots,
            [docId](const PendingEmbedMarkupSnapshot& entry) { return entry.docId == docId; });
        if (m_embedMarkupDirtyCache.docId == docId)
            m_embedMarkupDirtyCache.valid = false;
    }

    std::vector<std::uint8_t> MainFrame::EmbedExportMarkupDwg(const std::vector<std::array<double, 4>>& rects, const std::vector<std::string>& labels, std::string& error, std::uint32_t* outToken)
    {
        if (outToken)
            *outToken = 0;
        Document* doc = m_docManager.GetMainDocument();
        if (!doc)
        {
            error = Tr("没有打开的图纸");
            return {};
        }
        // 导出前确保该文档的批注水位线已初始化（避免导出时首次落临时云线推移水位线）
        const uint64_t docId = doc->InstanceID();
        auto wmIt = m_embedDocWatermark.find(docId);
        if (wmIt == m_embedDocWatermark.end())
        {
            doc->GetScene().SyncNextObjectID();
            wmIt = m_embedDocWatermark.emplace(docId, doc->GetScene().PeekNextObjectID()).first;
        }
        const Object::ObjectID watermark = wmIt->second;

        // 导出时把锁定状态还原成原图配置，无论成功或异常均由作用域守卫恢复批注锁定与重绘
        const bool relock = m_embedSavedLocks.count(docId) > 0;
        EmbedRestoreLocks(*doc);
        struct RelockGuard
        {
            MainFrame& self;
            Document&  doc;
            bool       relock;
            ~RelockGuard()
            {
                if (relock)
                    self.EmbedApplyMarkupLocks(doc);
                self.RequestRenderAll();
            }
        } relockGuard{ *this, *doc, relock };

        std::vector<std::uint8_t> bytes = SaMarkupExport::ExportMarkupDwg(*doc, rects, labels, error);
        if (bytes.empty())
            return {};

        // 临时云线已由 SaMarkupExport::ExportMarkupDwg 内部 RAII 清理，立即冻结当次入盘批注快照并签发正整数令牌
        std::uint32_t token = m_nextEmbedMarkupToken;
        if (token == 0)
            token = 1;
        m_nextEmbedMarkupToken = (token == std::numeric_limits<std::uint32_t>::max()) ? 1u : (token + 1u);
        while (m_pendingEmbedMarkupSnapshots.size() >= kMaxPendingMarkupTokens)
            m_pendingEmbedMarkupSnapshots.pop_front();
        m_pendingEmbedMarkupSnapshots.push_back(PendingEmbedMarkupSnapshot{
            token, docId, ComputeMarkupSnapshot(*doc, watermark)
        });
        if (outToken)
            *outToken = token;
        return bytes;
    }

    bool MainFrame::EmbedHasMarkupChanges() const
    {
        const Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return false;
        const uint64_t docId = doc->InstanceID();
        const auto wmIt = m_embedDocWatermark.find(docId);
        if (wmIt == m_embedDocWatermark.end())
            return false;
        const Scene& scene = doc->GetScene();
        const uint64_t geomVer = scene.GeometryVersion();
        const uint64_t dispVer = scene.DisplayVersion();
        const Object::ObjectID watermark = wmIt->second;
        if (m_embedMarkupDirtyCache.valid
            && m_embedMarkupDirtyCache.docId == docId
            && m_embedMarkupDirtyCache.geomVersion == geomVer
            && m_embedMarkupDirtyCache.displayVersion == dispVer
            && m_embedMarkupDirtyCache.watermark == watermark
            && m_embedMarkupDirtyCache.baselineRev == m_embedMarkupBaselineRev)
        {
            return m_embedMarkupDirtyCache.dirty;
        }
        const std::string current = ComputeMarkupSnapshot(*doc, watermark);
        const auto cleanIt = m_embedMarkupCleanSnapshot.find(docId);
        const bool dirty = (cleanIt == m_embedMarkupCleanSnapshot.end())
            ? !current.empty()
            : (current != cleanIt->second);
        m_embedMarkupDirtyCache = EmbedMarkupDirtyCache{
            docId, geomVer, dispVer, watermark, m_embedMarkupBaselineRev, dirty, true
        };
        return dirty;
    }

    bool MainFrame::EmbedMarkMarkupClean(std::uint32_t token)
    {
        if (token == 0)
            return false;
        Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return false;
        const uint64_t docId = doc->InstanceID();
        const auto it = std::find_if(
            m_pendingEmbedMarkupSnapshots.begin(),
            m_pendingEmbedMarkupSnapshots.end(),
            [token](const PendingEmbedMarkupSnapshot& entry) { return entry.token == token; });
        if (it == m_pendingEmbedMarkupSnapshots.end() || it->docId != docId)
            return false;

        m_embedMarkupCleanSnapshot[docId] = std::move(it->snapshot);
        m_pendingEmbedMarkupSnapshots.erase(it);
        ++m_embedMarkupBaselineRev;
        m_embedMarkupDirtyCache.valid = false;
        return true;
    }

    std::vector<std::pair<std::string, std::string>> MainFrame::EmbedListXrefs() const
    {
        std::vector<std::pair<std::string, std::string>> out;
        const Document* doc = m_docManager.GetActive();
        if (!doc)
            return out;
        for (const auto& x : FindUnresolvedXrefs(doc->GetScene()))
            out.emplace_back(x.Name, x.Path);
        return out;
    }

    int MainFrame::EmbedReloadXrefs(const std::string& searchRoot)
    {
        Document* doc = m_docManager.GetActive();
        if (!doc)
            return 0;
        const int n = ReloadUnresolvedXrefs(doc->GetScene(), {}, { searchRoot });
        RequestRenderAll();
        return n;
    }

    int MainFrame::EmbedExportPendingOle(const std::string& outDir, const std::string& manifestPath) const
    {
        if (outDir.empty() || manifestPath.empty())
            return 0;

        auto toFsPath = [](const std::string& utf8) -> std::filesystem::path
        {
            try
            {
                return std::filesystem::path(std::u8string(
                    reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
            }
            catch (const std::exception&)
            {
                return {};
            }
        };

        const std::filesystem::path outDirPath = toFsPath(outDir);
        const std::filesystem::path manifestFsPath = toFsPath(manifestPath);
        if (outDirPath.empty() || manifestFsPath.empty())
            return 0;

        std::map<uint64_t, std::vector<uint8_t>> pendingBins;
        auto collectScene = [&](const Scene& scene, const Editor& editor)
        {
            auto visitEntity = [&](const Entity& e)
            {
                if (!e.GetAttr().Visible)
                    return;
                const auto* ole = dynamic_cast<const OleFrameEntity*>(&e);
                if (!ole)
                    return;
                const uint64_t key = ole->GetDataKey();
                const auto& raw = ole->GetData();
                if (key == 0 || !raw || raw->empty())
                    return;
                if (editor.HasOleImage(key))
                    return;
                if (pendingBins.find(key) != pendingBins.end())
                    return;

                Ole::Presentation pres;
                if (!Ole::ExtractPresentation(*raw, pres))
                    return;
                // DIB（含 Paint.Picture BMP）在 WASM 内已直接解码，仅导出需要宿主 GDI 光栅化的 WMF/EMF
                if (pres.Format != Ole::PictureFormat::Wmf && pres.Format != Ole::PictureFormat::Emf)
                    return;

                std::vector<uint8_t> encoded = Ole::EncodePresentationStream(pres);
                if (!encoded.empty())
                    pendingBins.emplace(key, std::move(encoded));
            };

            scene.ForEachObject([&](const Object& obj)
            {
                if (obj.IsKindOf<Entity>())
                    visitEntity(static_cast<const Entity&>(obj));
            });
            scene.GetBlockTable().ForEach([&](BlockID, const BlockEntity& blk)
            {
                for (const auto& child : blk.GetEntities())
                    if (child)
                        visitEntity(*child);
            });
        };

        if (const Document* mainDoc = m_docManager.GetMainDocument())
            collectScene(mainDoc->GetScene(), m_docManager.GetMainEditor());
        if (m_compareDoc && m_compareEditor)
            collectScene(m_compareDoc->GetScene(), *m_compareEditor);

        std::error_code ec;
        if (!pendingBins.empty())
            std::filesystem::create_directories(outDirPath, ec);
        if (manifestFsPath.has_parent_path())
            std::filesystem::create_directories(manifestFsPath.parent_path(), ec);

        std::string manifestJson = "{\"items\":[";
        int exportedCount = 0;
        for (const auto& [key, binBytes] : pendingBins)
        {
            const std::string hex = Ole::FormatKeyHex(key);
            const std::string fileName = hex + ".bin";
            const std::filesystem::path binPath = outDirPath / fileName;
            std::ofstream fout(binPath, std::ios::binary | std::ios::trunc);
            if (!fout)
                continue;
            fout.write(reinterpret_cast<const char*>(binBytes.data()),
                       static_cast<std::streamsize>(binBytes.size()));
            fout.flush();
            if (!fout.good())
                continue;

            if (exportedCount > 0)
                manifestJson.push_back(',');
            manifestJson += "{\"key\":\"" + hex + "\",\"file\":\"" + fileName
                          + "\",\"bytes\":" + std::to_string(binBytes.size()) + "}";
            ++exportedCount;
        }
        manifestJson += "]}";

        std::ofstream mf(manifestFsPath, std::ios::binary | std::ios::trunc);
        if (!mf)
            return 0;
        mf.write(manifestJson.data(), static_cast<std::streamsize>(manifestJson.size()));
        mf.flush();
        if (!mf.good())
            return 0;
        return exportedCount;
    }

    bool MainFrame::EmbedInjectOleImage(const std::string& keyHex, const std::string& pngPath)
    {
        uint64_t key = 0;
        if (!Ole::ParseKeyHex(keyHex, key) || pngPath.empty())
            return false;

        std::shared_ptr<ImageData> decoded = ImageLibrary::DecodeFile(pngPath);
        if (!decoded || decoded->Width == 0 || decoded->Height == 0)
            return false;

        bool injected = false;
        if (m_docManager.GetMainDocument())
        {
            if (m_docManager.GetMainEditor().InjectOleImage(key, decoded))
                injected = true;
        }
        if (m_compareDoc && m_compareEditor)
        {
            // 若主图与对比图共用同一 OLE 键，为对比图分配独立 ImageData::Key，避免按槽位释放对比纹理时误清主图纹理
            std::shared_ptr<const ImageData> compImg = decoded;
            if (injected)
            {
                auto copy = std::make_shared<ImageData>(*decoded);
                copy->Key = ImageLibrary::NextKey();
                compImg = std::move(copy);
            }
            if (m_compareEditor->InjectOleImage(key, std::move(compImg)))
                injected = true;
        }
        if (injected)
            RequestRenderAll();
        return injected;
    }

    void MainFrame::SyncCompareCamera()
    {
        if (!m_compareViewport)
            return;
        Viewport& mainVp = m_docManager.GetMainViewport();
        if (m_compareViewport->GetWidth() != mainVp.GetWidth() || m_compareViewport->GetHeight() != mainVp.GetHeight())
            m_compareViewport->Resize(static_cast<float>(mainVp.GetWidth()), static_cast<float>(mainVp.GetHeight()));
        Camera& mainCam = mainVp.GetCamera();
        const double* fi = mainCam.GetFitInsets();
        Camera& compCam = m_compareViewport->GetCamera();
        compCam.SetFitInsets(fi[0], fi[1], fi[2], fi[3]);

        CameraState cs = mainCam.GetState();
        CompareOverlayTransform ct;
        ct.scale = m_compareScale;
        ct.dx = m_compareDx;
        ct.dy = m_compareDy;
        ct.rotationDeg = m_compareRotationDeg;
        ct.flipX = m_compareFlipX;
        ct.flipY = m_compareFlipY;
        ct = NormalizeCompareTransform(ct);
        const Math::Point2 mapped = ApplyCompareTransform({ cs.Target.x, cs.Target.y }, ct);
        cs.Target.x = mapped.x;
        cs.Target.y = mapped.y;
        cs.Zoom     = cs.Zoom * ct.scale;
        compCam.SetState(cs);
        compCam.SetPlanOrientation(ct.rotationDeg, ct.flipX, ct.flipY);
    }

    MainFrame::EmbedLayoutInfo MainFrame::EmbedGetMainLayout() const
    {
        EmbedLayoutInfo info{};
        const Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return info;
        const auto& layouts = doc->GetScene().Layouts();
        const int idx = doc->ActiveLayout();
        if (idx >= 0 && idx < static_cast<int>(layouts.size()))
        {
            const DrawingLayout& l = layouts[static_cast<size_t>(idx)];
            info.index   = idx;
            info.name    = l.Name;
            info.isPaper = !l.Model;
        }
        return info;
    }

    std::vector<MainFrame::EmbedLayoutInfo> MainFrame::EmbedListCompareLayouts() const
    {
        std::vector<EmbedLayoutInfo> out;
        if (!m_compareDoc)
            return out;
        const auto& layouts = m_compareDoc->GetScene().Layouts();
        out.reserve(layouts.size());
        for (int i = 0; i < static_cast<int>(layouts.size()); ++i)
        {
            const DrawingLayout& l = layouts[static_cast<size_t>(i)];
            out.push_back(EmbedLayoutInfo{ i, l.Name, !l.Model });
        }
        return out;
    }

    bool MainFrame::EmbedSetMainLayout(int index)
    {
        Document* doc = m_docManager.GetMainDocument();
        if (!doc || m_docManager.GetActive() != doc)
            return false;
        const auto& layouts = doc->GetScene().Layouts();
        if (index < 0 || index >= static_cast<int>(layouts.size()))
            return false;
        if (doc->ActiveLayout() != index)
            ActivateLayout(index);
        return doc->ActiveLayout() == index;
    }

    std::vector<std::pair<std::string, bool>> MainFrame::EmbedGetLayerStates() const
    {
        std::vector<std::pair<std::string, bool>> out;
        const Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return out;
        const LayerManager& lm = doc->GetLayerManager();
        for (LayerID id : lm.GetAllLayerIDs())
            if (const Layer* l = lm.GetLayer(id))
                out.emplace_back(l->GetName(), l->IsVisible());
        std::sort(out.begin(), out.end());
        return out;
    }

    int MainFrame::EmbedSetLayersVisible(const std::vector<std::pair<std::string, bool>>& states)
    {
        Document* doc = m_docManager.GetMainDocument();
        if (!doc)
            return 0;
        LayerManager& lm = doc->GetLayerManager();
        std::unordered_map<std::string, Layer*> byName;
        for (LayerID id : lm.GetAllLayerIDs())
            if (Layer* l = lm.GetLayer(id))
                byName.emplace(l->GetName(), l);
        int  found   = 0;
        bool changed = false;
        for (const auto& [name, visible] : states)
        {
            const auto it = byName.find(name);
            if (it == byName.end())
                continue;
            ++found;
            if (it->second->IsVisible() != visible)
            {
                it->second->SetVisible(visible);
                changed = true;
            }
        }
        if (changed)
        {
            // 同图层面板开关后的刷新（LayerChanged），但不 MarkDirty：恢复看图状态不算修改文档
            doc->GetScene().MarkDisplayDirty();
            RequestRenderAll();
            StateChanged();     // 监听里会 RefreshLayerPanel
        }
        return found;
    }

    void MainFrame::NotifyEmbedLayoutChanged()
    {
        const Document* doc = m_docManager.GetMainDocument();
        const EmbedLayoutInfo info = EmbedGetMainLayout();
        if (doc == m_lastNotifiedLayoutDoc
            && info.index == m_lastNotifiedLayoutIndex
            && info.isPaper == m_lastNotifiedLayoutPaper
            && info.name == m_lastNotifiedLayoutName)
        {
            return;
        }
        m_lastNotifiedLayoutDoc   = doc;
        m_lastNotifiedLayoutIndex = info.index;
        m_lastNotifiedLayoutPaper = info.isPaper;
        m_lastNotifiedLayoutName  = info.name;
        if (doc && m_embedLayoutListener)
            m_embedLayoutListener(info);
    }

    void MainFrame::SyncCompareLayout()
    {
        if (!m_compareDoc)
            return;
        const auto& compLayouts = m_compareDoc->GetScene().Layouts();
        if (compLayouts.empty())
            return;

        int targetIdx = m_compareDoc->GetScene().ModelLayoutIndex();
        if (m_compareLayoutIndex >= 0 && m_compareLayoutIndex < static_cast<int>(compLayouts.size()))
        {
            targetIdx = m_compareLayoutIndex;
        }
        else
        {
            const Document* mainDoc = m_docManager.GetMainDocument();
            if (mainDoc && mainDoc->ActiveLayoutIsPaper())
            {
                const auto& mainLayouts = mainDoc->GetScene().Layouts();
                const int mainIdx = mainDoc->ActiveLayout();
                if (mainIdx >= 0 && mainIdx < static_cast<int>(mainLayouts.size()))
                {
                    auto lowerAscii = [](std::string s)
                    {
                        for (char& ch : s)
                            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
                        return s;
                    };
                    const std::string wantName = lowerAscii(mainLayouts[static_cast<size_t>(mainIdx)].Name);
                    int matched = -1;
                    for (int i = 0; i < static_cast<int>(compLayouts.size()); ++i)
                    {
                        if (!compLayouts[static_cast<size_t>(i)].Model && lowerAscii(compLayouts[static_cast<size_t>(i)].Name) == wantName)
                        {
                            matched = i;
                            break;
                        }
                    }
                    if (matched < 0)
                    {
                        int ordinal = 0;
                        for (int i = 0; i < mainIdx; ++i)
                            if (!mainLayouts[static_cast<size_t>(i)].Model) ++ordinal;
                        int lastPaper = -1;
                        int cur = 0;
                        for (int i = 0; i < static_cast<int>(compLayouts.size()); ++i)
                        {
                            if (compLayouts[static_cast<size_t>(i)].Model) continue;
                            lastPaper = i;
                            if (cur == ordinal) { matched = i; break; }
                            ++cur;
                        }
                        if (matched < 0 && lastPaper >= 0)
                            matched = lastPaper;
                    }
                    if (matched >= 0)
                        targetIdx = matched;
                }
            }
        }

        if (targetIdx == m_compareDoc->ActiveLayout())
            return;

        CameraState dummy = m_compareViewport ? m_compareViewport->GetCamera().GetState() : CameraState{};
        if (!m_compareDoc->SetActiveLayout(targetIdx, dummy))
            return;
        if (m_compareEditor)
            m_compareEditor->BeginProgressiveBuild(0.0);
        SyncCompareCamera();
        RequestRenderAll();
    }

    void MainFrame::SyncMainVisibleClip()
    {
        if (!m_docManager.GetMainDocument())
            return;
        const bool useCompare = m_compareDoc && m_compareEditor && m_compareDisplayMode != CompareDisplayMode::Off;
        if (!useCompare)
        {
            m_docManager.GetMainEditor().SetPickClipX(false);
            return;
        }
        int pw = static_cast<int>(m_docManager.GetMainViewport().GetWidth());
        if (m_viewport)
        {
            int vpw = 0, vph = 0;
            m_viewport->GetPixelSize(vpw, vph);
            if (vpw > 0)
                pw = vpw;
        }
        const int splitX = static_cast<int>(std::lround(std::clamp(m_compareSplitRatio, 0.0f, 1.0f) * static_cast<float>(pw)));
        const Viewport::MainVisibleClip clip = Viewport::ComputeMainVisibleClip(
            m_compareDisplayMode, m_compareSolo, m_compareShowMain, m_compareOverlapOpacity, splitX, pw);
        m_docManager.GetMainEditor().SetPickClipX(clip.Constrained, static_cast<double>(clip.MinX), static_cast<double>(clip.MaxX));
    }

    void MainFrame::ReleaseCompareSurfaceResources()
    {
        if (m_platform)
            m_platform->GetRenderer().ReleaseCompareResources();
        m_docManager.GetMainViewport().ReleaseCompareLayers();
    }

    void MainFrame::CancelPendingMainOpens()
    {
        ++m_openGeneration;
        ++m_mainDocIntentVersion;
        m_mainOpenError.clear();
        m_openFailures.clear();
        if (m_openJob)
        {
            m_openJob->cancel = true;
            m_openJob->state  = OpenJob::Abandoned;
            m_openJob.reset();
        }
        m_openDone.reset();
        m_openAddPosted = false;
        m_openQueue.clear();
        m_sampleOpens.clear();
        m_openedAny = false;
        m_buildDoc  = nullptr;
        m_buildName.clear();
        m_hideOpenProgress = false;
        if (m_openBar)
            m_openBar->SetVisible(false);
    }

    void MainFrame::EmbedOpenMainDrawing(const std::string& fsPath)
    {
        if (fsPath.empty())
            return;
        AbandonPickPointSilently();
        CancelPendingMainOpens();
        OpenDrawings({ fsPath });
    }

    bool MainFrame::EmbedCloseOtherDocuments(const std::string& keepPath)
    {
        Document* keep = m_docManager.FindOpen(keepPath);
        if (!keep)
            return false;
        EmbedCloseDocumentsExcept(keep);
        return true;
    }

    void MainFrame::EmbedCloseAllDocuments()
    {
        AbandonPickPointSilently(0);
        CancelPendingMainOpens();
        EmbedCloseDocumentsExcept(nullptr);
        if (!m_docManager.GetMainDocument() && m_docManager.GetMainViewport().HasCompareLayers())
            ReleaseCompareSurfaceResources();
        RequestRenderAll();
        StateChanged();
    }

    void MainFrame::EmbedCloseDocumentsExcept(Document* keep)
    {
        if (m_activePickSession && m_activePickSession->target == 0
            && (!keep || keep->InstanceID() != m_activePickSession->docId))
        {
            AbandonPickPointSilently(0);
        }
        std::vector<Document*> others;
        for (const auto& d : m_docManager.GetAll())
            if (d.get() != keep)
                others.push_back(d.get());
        if (others.empty())
        {
            if (keep)
            {
                m_docManager.SetActive(keep);
                EmbedSyncActiveDocumentProtection();
            }
            return;
        }
        if (keep)
            m_docManager.SetActive(keep);
        for (Document* doc : others)
        {
            const uint64_t docId = doc->InstanceID();
            if (m_buildDoc == doc)
                m_buildDoc = nullptr;
            EraseEmbedMarkupStateForDoc(docId);
            m_knownDocIds.erase(docId);
            m_nodeHistory.erase(doc);
            m_xrefMissingDocs.erase(std::remove(m_xrefMissingDocs.begin(), m_xrefMissingDocs.end(), docId), m_xrefMissingDocs.end());
            m_docManager.Close(doc);
        }
        if (!m_docManager.GetMainDocument())
            ReleaseCompareSurfaceResources();
        m_docManager.GetEditor().ClearImageCache();
        if (m_platform)
        {
            if (m_compareDoc)
                m_platform->GetRenderer().ReleaseSlotRange(0, Viewport::kCompareSlotOffset - 1);
            else
                m_platform->GetRenderer().ReleaseCachedResources();
            m_docManager.GetEditor().RequestSceneRestitch();
            m_platform->ReleaseFreeMemory();
        }
        EmbedSyncActiveDocumentProtection();
        SyncMainVisibleClip();
        RequestRenderAll();
        StateChanged();
    }

    void MainFrame::EmbedCloseCompareDrawing()
    {
        ++m_compareOpenGeneration;
        m_compareOpenError.clear();
        AbandonPickPointSilently(1);
        if (m_compareOpenJob)
        {
            m_compareOpenJob->cancel = true;
            m_compareOpenJob->state  = OpenJob::Abandoned;
            m_compareOpenJob.reset();
        }
        if (m_compareEditor)
        {
            m_compareEditor->ClearImageCache();
            m_compareEditor->Unbind();
            m_compareEditor.reset();
        }
        m_compareDoc.reset();
        m_compareViewport.reset();
        m_compareDisplayMode = CompareDisplayMode::Off;
        m_compareLayoutIndex = -1;
        m_compareInput       = {};
        if (m_platform)
        {
            // 先释放合成绑定与对比槽位缓冲，再显式释放双离屏对比底片渲染目标并归还内存
            ReleaseCompareSurfaceResources();
            m_platform->GetRenderer().ReleaseSlotRange(Viewport::kCompareSlotOffset, Viewport::kCompareSlotOffset * 2 - 1);
            m_platform->ReleaseFreeMemory();
        }
        else
        {
            ReleaseCompareSurfaceResources();
        }
        SyncMainVisibleClip();
        RequestRenderAll();
    }

    void MainFrame::EmbedOpenCompareDrawing(const std::string& fsPath)
    {
        if (fsPath.empty() || !m_platform)
            return;
        const CompareDisplayMode keepMode = m_compareDisplayMode;
        const double keepScale    = m_compareScale;
        const double keepDx       = m_compareDx;
        const double keepDy       = m_compareDy;
        const double keepRot      = m_compareRotationDeg;
        const bool   keepFlipX    = m_compareFlipX;
        const bool   keepFlipY    = m_compareFlipY;
        const float  keepOverlap  = m_compareOverlapOpacity;
        const float  keepSplit    = m_compareSplitRatio;
        const bool   keepSolo     = m_compareSolo;
        const bool   keepShowMain = m_compareShowMain;
        const bool   keepShowComp = m_compareShowCompare;
        const int    keepLayout   = m_compareLayoutIndex;
        EmbedCloseCompareDrawing();
        m_compareDisplayMode    = keepMode;
        m_compareScale          = keepScale;
        m_compareDx             = keepDx;
        m_compareDy             = keepDy;
        m_compareRotationDeg    = keepRot;
        m_compareFlipX          = keepFlipX;
        m_compareFlipY          = keepFlipY;
        m_compareOverlapOpacity = keepOverlap;
        m_compareSplitRatio     = keepSplit;
        m_compareSolo           = keepSolo;
        m_compareShowMain       = keepShowMain;
        m_compareShowCompare    = keepShowComp;
        m_compareLayoutIndex    = keepLayout;

        auto job        = std::make_shared<OpenJob>();
        job->path       = fsPath;
        job->generation = ++m_compareOpenGeneration;
        m_compareOpenJob = job;

        const DocumentManager* dm = &m_docManager;
        AppPlatform* platform = m_platform;
        platform->RunInBackground(
            [job, dm, platform]
            {
                int pending = OpenJob::Pending;
                if (!job->state.compare_exchange_strong(pending, OpenJob::Running))
                    return;
                job->doc = dm->Load(job->path, &job->error, [job, platform](float f)
                {
                    if (job->cancel) throw OpenCancelled();
                    job->progress = f;
                    platform->RequestRedraw();
                });
                job->state = OpenJob::Finished;
            },
            [alive = m_alive, this, job]
            {
                if (!*alive || job->state.load() == OpenJob::Abandoned
                    || m_compareOpenJob != job || job->generation != m_compareOpenGeneration)
                    return;
                m_compareOpenJob.reset();
                if (!job->doc)
                {
                    m_compareOpenError = job->error.empty() ? Tr("MiniCAD 没能打开这张对比图纸") : job->error;
                    RequestRenderAll();
                    return;
                }
                m_compareDoc      = std::move(job->doc);
                m_compareViewport = std::make_unique<Viewport>(static_cast<float>(m_docManager.GetMainViewport().GetWidth()), static_cast<float>(m_docManager.GetMainViewport().GetHeight()));
                SyncCompareLayout();
                SyncCompareCamera();
                m_compareEditor   = std::make_unique<Editor>();
                m_compareEditor->CopySettingsFrom(m_docManager.GetMainEditor());
                m_compareEditor->Bind(*m_compareDoc, *m_compareViewport);
                if (!m_compareDoc->ActiveLayoutIsPaper())
                    m_compareEditor->BeginProgressiveBuild();
                SyncMainVisibleClip();
                RequestRenderAll();
            });
    }

    bool MainFrame::EmbedIsOpeningCompare() const
    {
        return m_compareOpenJob != nullptr || (m_compareEditor && m_compareEditor->IsBuildingDisplay());
    }

    std::vector<std::pair<std::string, std::string>> MainFrame::EmbedListCompareXrefs() const
    {
        std::vector<std::pair<std::string, std::string>> out;
        if (!m_compareDoc)
            return out;
        for (const auto& x : FindUnresolvedXrefs(m_compareDoc->GetScene()))
            out.emplace_back(x.Name, x.Path);
        return out;
    }

    int MainFrame::EmbedReloadCompareXrefs(const std::string& searchRoot)
    {
        if (!m_compareDoc)
            return 0;
        const int n = ReloadUnresolvedXrefs(m_compareDoc->GetScene(), {}, { searchRoot });
        if (n > 0)
        {
            m_compareDoc->GetScene().MarkDirty();
            if (m_compareEditor)
                m_compareEditor->BeginProgressiveBuild();
        }
        RequestRenderAll();
        return n;
    }

    void MainFrame::EmbedSetCompareState(int mode, double scale, double dx, double dy, float overlapOpacity, float splitRatio, bool soloCompare, bool showMain, bool showCompare, int compareLayoutIndex, double rotationDeg, bool flipX, bool flipY)
    {
        const int clamped = std::clamp(mode, 0, static_cast<int>(CompareDisplayMode::AlignPickMain));
        m_compareDisplayMode    = static_cast<CompareDisplayMode>(clamped);
        m_compareScale          = (std::isfinite(scale) && scale > 1e-9) ? scale : 1.0;
        m_compareDx             = std::isfinite(dx) ? dx : 0.0;
        m_compareDy             = std::isfinite(dy) ? dy : 0.0;
        m_compareRotationDeg    = std::isfinite(rotationDeg) ? rotationDeg : 0.0;
        m_compareFlipX          = flipX;
        m_compareFlipY          = flipY;
        m_compareOverlapOpacity = std::clamp(overlapOpacity, 0.0f, 1.0f);
        m_compareSplitRatio     = std::clamp(splitRatio, 0.0f, 1.0f);
        m_compareSolo           = soloCompare;
        m_compareShowMain       = showMain;
        m_compareShowCompare    = showCompare;
        m_compareLayoutIndex    = compareLayoutIndex >= 0 ? compareLayoutIndex : -1;
        if (m_compareDisplayMode == CompareDisplayMode::Off)
            ReleaseCompareSurfaceResources();
        SyncCompareLayout();
        SyncCompareCamera();
        SyncMainVisibleClip();
        RequestRenderAll();
    }

    void MainFrame::EmbedZoomCompareAll()
    {
        if (!m_compareDoc)
            return;
        const Scene& scene = m_compareDoc->GetScene();
        AABB box = AABB::Empty();
        bool any = false;
        for (const auto id : scene.GetAllIDs())
        {
            const Object* obj = scene.GetEntity(id);
            if (!obj || !obj->IsKindOf<Entity>())
                continue;
            const Entity& e = static_cast<const Entity&>(*obj);
            if (e.IsBoundless() || !e.GetAttr().Visible || !m_compareDoc->IsVisibleInActiveLayout(e.GetAttr()))
                continue;
            const Layer* layer = scene.GetLayerManager().GetLayer(e.GetAttr().LayerId);
            if (layer && !layer->IsVisible())
                continue;
            const AABB b = e.GetBoundingBox();
            if (!(b.Min.x <= b.Max.x) || !std::isfinite(b.Min.x) || !std::isfinite(b.Max.x)
                || !std::isfinite(b.Min.y) || !std::isfinite(b.Max.y))
                continue;
            box.Expand(b);
            any = true;
        }
        if (!any && m_compareDoc->ActiveLayoutIsPaper())
        {
            const auto& layouts = scene.Layouts();
            const int idx = m_compareDoc->ActiveLayout();
            if (idx >= 0 && idx < static_cast<int>(layouts.size()))
            {
                const DrawingLayout& sheet = layouts[static_cast<size_t>(idx)];
                if (sheet.ViewHeight > 0.0)
                {
                    const double half = sheet.ViewHeight * 0.5;
                    box.Min = { sheet.ViewCenterX - half, sheet.ViewCenterY - half, 0.0 };
                    box.Max = { sheet.ViewCenterX + half, sheet.ViewCenterY + half, 0.0 };
                    any = true;
                }
                else if (sheet.MaxX > sheet.MinX && sheet.MaxY > sheet.MinY)
                {
                    box.Min = { sheet.MinX, sheet.MinY, 0.0 };
                    box.Max = { sheet.MaxX, sheet.MaxY, 0.0 };
                    any = true;
                }
            }
        }
        if (!any)
            return;
        CompareOverlayTransform ct;
        ct.scale = m_compareScale;
        ct.dx = m_compareDx;
        ct.dy = m_compareDy;
        ct.rotationDeg = m_compareRotationDeg;
        ct.flipX = m_compareFlipX;
        ct.flipY = m_compareFlipY;
        double minX = 0, minY = 0, maxX = 0, maxY = 0;
        MapCompareBoundsInverse(ct, box.Min.x, box.Min.y, box.Max.x, box.Max.y, minX, minY, maxX, maxY);
        m_docManager.GetMainViewport().GetCamera().ZoomToBounds(minX, minY, maxX, maxY);
        SyncCompareCamera();
        RequestRenderAll();
    }

    bool MainFrame::IsPickTargetAlive(int target, uint64_t docId) const
    {
        if (docId == 0)
            return false;
        if (target == 1)
            return m_compareDoc && m_compareDoc->InstanceID() == docId;
        const Document* active = m_docManager.GetActive();
        return active && active->InstanceID() == docId;
    }

    void MainFrame::DispatchPickCallback(std::function<void()> fn)
    {
        if (!fn)
            return;
        if (m_platform)
        {
            m_platform->Post([alive = m_alive, cb = std::move(fn)]()
            {
                if (*alive)
                    cb();
            });
            return;
        }
        fn();
    }

    int MainFrame::ActivePickTarget() const
    {
        return (m_activePickSession && !m_activePickSession->settled && !m_activePickSession->silentAbandon)
            ? m_activePickSession->target
            : -1;
    }

    Editor* MainFrame::PickEditorForTarget(int target)
    {
        if (target == 1)
            return (m_compareDoc && m_compareEditor) ? m_compareEditor.get() : nullptr;
        return m_docManager.GetActive() ? &m_docManager.GetEditor() : nullptr;
    }

    void MainFrame::SendEscapeToEditor(Editor& editor)
    {
        if (!editor.IsActiveTool())
            return;
        InputEvent esc = {};
        esc.Type = InputEventType::KeyDown;
        esc.Key  = KeyCode::Escape;
        editor.OnInput(esc);
        esc.Type = InputEventType::KeyUp;
        editor.OnInput(esc);
    }

    bool MainFrame::IsPickSessionCurrent(const PickPointSession& session) const
    {
        if (session.silentAbandon)
            return false;
        if (session.target != 0 && session.target != 1)
            return false;
        if (session.allGen != m_pickAllGen
            || session.targetGen != m_pickTargetGen[static_cast<size_t>(session.target)])
            return false;
        return IsPickTargetAlive(session.target, session.docId);
    }

    void MainFrame::SettlePickSession(const std::shared_ptr<PickPointSession>& session, bool picked, double wx, double wy)
    {
        if (!session || session->settled)
            return;
        session->settled = true;
        if (m_activePickSession == session)
            m_activePickSession.reset();

        if (session->restoreSnapOff && IsPickTargetAlive(session->target, session->docId))
        {
            if (Editor* ed = PickEditorForTarget(session->target))
                ed->SetSnapEnabled(false);
        }
        RequestRenderAll();

        auto onPicked    = std::move(session->onPicked);
        auto onCancelled = std::move(session->onCancelled);
        session->onPicked    = nullptr;
        session->onCancelled = nullptr;

        if (!IsPickSessionCurrent(*session))
            return;

        if (picked)
        {
            if (onPicked)
            {
                DispatchPickCallback([this, session, wx, wy, cb = std::move(onPicked)]()
                {
                    if (!IsPickSessionCurrent(*session))
                        return;
                    cb(session->seq, wx, wy);
                });
            }
        }
        else if (onCancelled)
        {
            DispatchPickCallback([this, session, cb = std::move(onCancelled)]()
            {
                if (!IsPickSessionCurrent(*session))
                    return;
                cb(session->seq);
            });
        }
    }

    void MainFrame::AbandonPickPointSilently(int onlyTarget)
    {
        if (onlyTarget < 0)
        {
            ++m_pickAllGen;
            ++m_pickTargetGen[0];
            ++m_pickTargetGen[1];
        }
        else if (onlyTarget == 0 || onlyTarget == 1)
        {
            ++m_pickTargetGen[static_cast<size_t>(onlyTarget)];
        }

        auto session = m_activePickSession;
        if (!session)
            return;
        if (onlyTarget >= 0 && session->target != onlyTarget)
            return;
        session->silentAbandon = true;
        m_activePickSession.reset();
        if (Editor* ed = PickEditorForTarget(session->target); ed && ed->IsActiveTool())
            SendEscapeToEditor(*ed);
        if (!session->settled)
            SettlePickSession(session, false, 0.0, 0.0);
    }

    bool MainFrame::EmbedStartPickPoint(int seq, int target, std::function<void(int, double, double)> onPicked, std::function<void(int)> onCancelled)
    {
        AbandonPickPointSilently();
        target = (target == 1) ? 1 : 0;

        uint64_t docId  = 0;
        Editor*  editor = nullptr;
        if (target == 1)
        {
            if (!m_compareDoc || !m_compareEditor)
                return false;
            docId  = m_compareDoc->InstanceID();
            editor = m_compareEditor.get();
        }
        else
        {
            Document* doc = m_docManager.GetActive();
            if (!doc)
                return false;
            docId  = doc->InstanceID();
            editor = &m_docManager.GetEditor();
        }

        auto session            = std::make_shared<PickPointSession>();
        session->seq            = seq;
        session->target         = target;
        session->docId          = docId;
        session->allGen         = m_pickAllGen;
        session->targetGen      = m_pickTargetGen[static_cast<size_t>(target)];
        session->restoreSnapOff = !editor->IsSnapEnabled();
        session->onPicked       = std::move(onPicked);
        session->onCancelled    = std::move(onCancelled);

        if (session->restoreSnapOff)
            editor->SetSnapEnabled(true);
        m_activePickSession = session;

        const char* prompt = (target == 1) ? N_("指定底图对齐基点:") : N_("指定对齐基点:");
        editor->StartPickPointTool(
            prompt,
            [alive = m_alive, this, session](const Math::Point3& p)
            {
                if (*alive)
                    SettlePickSession(session, true, p.x, p.y);
            },
            [alive = m_alive, this, session]()
            {
                if (*alive)
                    SettlePickSession(session, false, 0.0, 0.0);
            });
        RequestRenderAll();
        return true;
    }

    void MainFrame::EmbedCancelPickPoint()
    {
        auto session = m_activePickSession;
        if (!session)
        {
            if (m_docManager.GetActive())
            {
                Editor& editor = m_docManager.GetEditor();
                if (editor.IsActiveTool())
                {
                    SendEscapeToEditor(editor);
                    RequestRenderAll();
                }
            }
            return;
        }
        // 显式取消保持 silentAbandon = false，通过退出工具正常触发 onCancelled 异步派发一次 onSaEmbedPickCancelled(seq)
        if (Editor* ed = PickEditorForTarget(session->target); ed && ed->IsActiveTool())
            SendEscapeToEditor(*ed);
        if (!session->settled)
            SettlePickSession(session, false, 0.0, 0.0);
        RequestRenderAll();
    }

    bool MainFrame::WantsCompactLayout(float width, float height) const
    {
        if (m_embedMode >= 0)
            return false;
        if (!m_platform || !m_platform->SupportsCompactLayout())
            return false;
        // 进出的阈值不同：在临界尺寸上旋转、调整时不来回切换
        if (m_compact)
            return width < 680.0f || height < 540.0f;
        return width < 600.0f || height < 480.0f;
    }

    void MainFrame::SetCompactLayout(bool compact)
    {
        m_compact = compact;
        if (compact && m_docManager.GetActive())
        {
            // 只浏览：结束进行中的命令（等同按 Esc），清空选择（不显示夹点）
            Editor& editor = m_docManager.GetEditor();
            InputEvent esc = {};
            esc.Type = InputEventType::KeyDown;
            esc.Key  = KeyCode::Escape;
            editor.OnInput(esc);
            esc.Type = InputEventType::KeyUp;
            editor.OnInput(esc);
            editor.SetSelection({});
        }
        m_layout->SetLayoutName(compact ? "compact" : "", true);
        ForEachChrome([this](ViewChrome& c) { ApplyCompactChrome(c); });
        BuildStartPage();
        ReloadUi();
        if (!compact)
            LoadUserLayout();       // 回到完整布局：恢复用户的停靠布局（ReloadUi 只在第一次加载时恢复）
        UpdateChromeVisibility();
    }

    bool MainFrame::ToViewerPointer(MiniGUI::ViewportPointerEvent& e) const
    {
        using MiniGUI::MouseButton;
        using MiniGUI::MouseButtonMask;
        if (e.button == MouseButton::Right)
            return false;
        if (e.button == MouseButton::Left)
            e.button = MouseButton::Middle;
        const uint8_t left = static_cast<uint8_t>(MouseButtonMask::Left);
        if (e.buttons & left)
            e.buttons = static_cast<uint8_t>((e.buttons & ~left) | static_cast<uint8_t>(MouseButtonMask::Middle));
        e.buttons &= static_cast<uint8_t>(~static_cast<uint8_t>(MouseButtonMask::Right));
        return true;
    }

    void MainFrame::ApplyCompactChrome(ViewChrome& c)
    {
        const float cube = m_compact ? kCompactCubeSize : kCubeSize;
        if (c.cube)
        {
            c.cube->EditLayoutStyle().width  = cube;
            c.cube->EditLayoutStyle().height = cube;
        }
        if (c.navBar)
        {
            // 紧凑布局：在视图方块以下的高度里垂直居中（拇指够得着）；完整布局紧挨在方块下面
            MiniGUI::LayoutStyle& s = c.navBar->EditLayoutStyle();
            s.top     = 6.0f + cube + 6.0f;
            s.bottom  = m_compact ? 6.0f : MiniGUI::kAuto;
            s.justify = m_compact ? MiniGUI::Justify::Center : MiniGUI::Justify::Start;
            s.width   = cube;
            c.navHeight = 0.0f;
            BuildViewNavBar(c);
        }
        if (c.statusBar)
            c.statusBar->SetViewOnly(m_compact);
        if (c.layoutTabs)
            c.layoutTabs->SetShowNewTabButton(!m_compact);
        if (c.main && m_docTabs)
        {
            m_docTabs->SetShowNewTabButton(!m_compact);
            m_docTabs->SetMinTabWidth(m_compact ? 96.0f : 120.0f);      // 竖屏标题栏里能并排两个文档
            m_docTabs->SetAlwaysShowListButton(m_compact);
        }
        // 状态栏放不下"正在打开 文件名"：只留进度条
        if (c.main && m_openLabel)
        {
            m_openLabel->SetVisible(!m_compact);
            m_openProgress->EditLayoutStyle().width = m_compact ? 100.0f : 140.0f;
        }
    }

    // =========================================================
    // 文档
    // =========================================================
    void MainFrame::StateChanged()
    {
        // 订阅者：工具栏、菜单勾选、标题栏按钮，以及 InitUI 里的监听（文档标签、图层面板、标题、数据绑定）
        m_commands.NotifyStateChanged();
    }

    void MainFrame::OpenDrawings(const std::vector<std::string>& paths)
    {
        const bool anyNonEmpty = std::any_of(paths.begin(), paths.end(), [](const std::string& p) { return !p.empty(); });
        if (anyNonEmpty)
            ++m_mainDocIntentVersion;
        // 读完加进发起打开的窗口（后台读取期间用户可能点了别的窗口）
        m_openPane = m_docManager.GetNewDocumentPane();
        for (const auto& path : paths)
        {
            if (path.empty()) continue;
            // 已打开：直接激活；已在读取或排队：不重复读取
            if (Document* d = m_docManager.FindOpen(path))
            {
                m_docManager.SetActive(d);
                EmbedSyncActiveDocumentProtection();
                m_openedAny = true;
                // 起始页上点的是当前文档：当前文档没变，SyncDocuments 不会收起起始页
                if (m_startShown && d == m_docManager.GetMainDocument())
                    ShowStartPage(false);
                continue;
            }
            const bool queued = std::find(m_openQueue.begin(), m_openQueue.end(), path) != m_openQueue.end()
                             || (m_openJob && m_openJob->path == path) || (m_openDone && m_openDone->path == path);
            if (!queued)
                m_openQueue.push_back(path);
        }
        if (!m_openJob && !m_openDone)
            StartNextOpen();
    }

    void MainFrame::StartNextOpen()
    {
        if (m_openQueue.empty())
        {
            EndOpenBatch();
            return;
        }
        if (!m_platform)
        {
            m_openQueue.clear();
            return;
        }
        auto job        = std::make_shared<OpenJob>();
        job->path       = m_openQueue.front();
        job->generation = m_openGeneration;
        m_openQueue.erase(m_openQueue.begin());
        const std::filesystem::path p(std::u8string(job->path.begin(), job->path.end()));
        const std::u8string name = p.filename().u8string();
        job->name = std::string(name.begin(), name.end());
        m_openJob = job;

        if (m_openBar)
        {
            m_openLabel->SetText(TrF("正在打开 {0}", job->name));
            m_openProgress->SetValue(0.0f);
            m_openBar->SetVisible(true);
        }
        m_openPercent      = 0;
        m_hideOpenProgress = false;
        // 立即离开起始页进入绘图区：读取进度在状态栏里，起始页显示时状态栏是隐藏的，大图纸读完前会以为没打开
        m_startShown = false;
        SyncDocuments();
        if (m_viewport && m_viewport->IsVisible()) m_viewport->Focus();

        // 后台线程只用到 DocumentManager::Load（不碰文档列表、视口和编辑器）和平台的 RequestRedraw
        const DocumentManager* dm = &m_docManager;
        AppPlatform* platform = m_platform;
        m_platform->RunInBackground(
            [job, dm, platform]
            {
                int pending = OpenJob::Pending;
                if (!job->state.compare_exchange_strong(pending, OpenJob::Running))
                    return;     // 程序已关闭
                job->doc = dm->Load(job->path, &job->error, [job, platform](float f)
                {
                    if (job->cancel) throw OpenCancelled();
                    job->progress = f;
                    const int percent = static_cast<int>(f * 100.0f);
                    if (job->percent.exchange(percent) != percent)
                        platform->RequestRedraw();
                });
                job->state = OpenJob::Finished;
            },
            [alive = m_alive, this, job]
            {
                if (!*alive || job->state.load() == OpenJob::Abandoned
                    || m_openJob != job || job->generation != m_openGeneration)
                    return;
                FinishOpen();
            });
    }

    void MainFrame::FinishOpen()
    {
        if (!m_openJob || m_openJob->generation != m_openGeneration)
        {
            m_openJob.reset();
            return;
        }
        m_openDone = std::move(m_openJob);
        if (m_openDone->doc && m_openBar)
        {
            // 加入后分帧生成显示（细分、裁剪，Editor::BeginProgressiveBuild），进度在 SyncOpenProgress 里跟着走
            m_openLabel->SetText(TrF("正在生成显示 {0}", m_openDone->name));
            m_openProgress->SetValue(0.0f);
        }
        m_platform->RequestRedraw();
    }

    void MainFrame::AddOpened()
    {
        auto job = std::move(m_openDone);
        m_openAddPosted = false;
        if (!job || job->generation != m_openGeneration)
            return;
        const auto sampleIt = std::find(m_sampleOpens.begin(), m_sampleOpens.end(), job->path);
        const bool sample = sampleIt != m_sampleOpens.end();
        if (sample)
            m_sampleOpens.erase(sampleIt);
        if (job->doc)
        {
            Document* opened = nullptr;
            if (Document* d = m_docManager.FindOpen(job->path))     // 读取期间已经从别处打开
            {
                m_docManager.SetActive(d);
                opened = d;
            }
            else
            {
                if (m_docManager.HasPane(m_openPane))
                    m_docManager.SetNewDocumentPane(m_openPane);
                opened = m_docManager.Add(std::move(job->doc));
                if (opened)
                    m_knownDocIds.insert(opened->InstanceID());
                // 示例随程序安装，不能被保存覆盖：加入（按扩展名全部显示）后当作没保存过的新图纸，保存时另存
                if (opened && sample)
                {
                    const std::string name = opened->GetName();
                    opened->SetPath("");
                    opened->SetName(name);
                }
                // 显示数据每帧细分一批，先细分好的先画出来；大图纸不再在一帧里细分完整张图（窗口"未响应"）
                if (opened)
                {
                    m_docManager.GetEditor(*opened).BeginProgressiveBuild();
                    m_buildDoc  = opened;
                    m_buildName = job->name;
                }
            }
            EmbedSyncActiveDocumentProtection();
            SyncMainVisibleClip();
            m_openedAny = true;
            if (opened && m_embedMode < 0 && !FindUnresolvedXrefs(opened->GetScene()).empty())
            {
                const uint64_t openedId = opened->InstanceID();
                if (std::find(m_xrefMissingDocs.begin(), m_xrefMissingDocs.end(), openedId) == m_xrefMissingDocs.end())
                    m_xrefMissingDocs.push_back(openedId);
            }
            // 读成功才记入「最近打开」：优先用文档自己的路径（打开时可能已被规范化）
            if (!sample)
                RememberRecentFile(opened && !opened->GetPath().empty() ? opened->GetPath() : job->path);
            StateChanged();     // 标签马上出现
            if (opened && HostOf(opened).IsVisible())
                HostOf(opened).Focus();         // 它所在窗口的绘图区（可能是次窗口）
        }
        else
        {
            // 打不开的多半已被删掉 / 移走：从「最近打开」里去掉，避免下次还点它
            if (!sample)
                ForgetRecentFile(job->path);
            if (!m_openFailures.empty()) m_openFailures += "\n\n";
            m_openFailures += job->path + "\n" + (job->error.empty() ? Tr("无法打开图纸") : job->error);
        }
        StartNextOpen();
    }

    void MainFrame::EndOpenBatch()
    {
        m_hideOpenProgress = true;      // 最后一张的首帧画完后隐藏
        SyncDocuments();                // 全部打开失败、又没有其他文档时回到起始页
        if (m_platform) m_platform->RequestRedraw();
        if (m_openedAny)
        {
            StateChanged();
            if (m_viewport) m_viewport->Focus();
        }
        m_openedAny = false;
        if (!m_openFailures.empty())
        {
            if (m_embedMode >= 0)
                m_mainOpenError = m_openFailures;
            else if (m_ui)
                MiniGUI::ShowMessageBox(*m_ui, Tr("打开图纸失败"), m_openFailures, { Tr("确定") }, [](int) {});
        }
        m_openFailures.clear();
        PromptMissingXrefs();
    }

    namespace
    {
        // 外部参照保存的路径里的文件名（D:\项目\轴网.dwg → 轴网.dwg）
        std::string XrefFileName(const std::string& path)
        {
            const size_t slash = path.find_last_of("/\\");
            return slash == std::string::npos ? path : path.substr(slash + 1);
        }

        Document* FindOpenDocumentById(DocumentManager& dm, uint64_t instanceId)
        {
            if (instanceId == 0)
                return nullptr;
            for (const auto& p : dm.GetAll())
                if (p && p->InstanceID() == instanceId)
                    return p.get();
            return nullptr;
        }

        // 提示框里列出的未找到的参照：「（图纸名：）参照名 — 保存的路径」，最多 limit 行
        std::string ListMissingXrefs(const std::vector<Document*>& docs, size_t limit)
        {
            std::string text;
            size_t lines = 0, total = 0;
            for (Document* doc : docs)
                for (const UnresolvedXref& x : FindUnresolvedXrefs(doc->GetScene()))
                {
                    if (++total > limit)
                        continue;
                    text += "\n" + (docs.size() > 1 ? TrF("{0}：", doc->GetName()) : std::string()) + x.Name + " — " + (x.Path.empty() ? Tr("（没有路径）") : x.Path);
                    ++lines;
                }
            if (total > lines)
                text += "\n" + TrF("……另有 {0} 个", total - lines);
            return text;
        }
    }

    void MainFrame::PromptMissingXrefs()
    {
        std::vector<uint64_t> docIds;
        docIds.swap(m_xrefMissingDocs);
        // 嵌入态由宿主经 EmbedListXrefs / EmbedReloadXrefs 接管外参，不弹桌面缺失外参对话框
        if (m_embedMode >= 0 || !m_ui)
            return;
        // 读完一批之前可能已经关掉了（按 InstanceID 查表避免指针复用 ABA）
        std::erase_if(docIds, [this](uint64_t id) {
            Document* d = FindOpenDocumentById(m_docManager, id);
            return !d || FindUnresolvedXrefs(d->GetScene()).empty();
        });
        if (docIds.empty())
            return;
        AutoLocateXrefs(std::move(docIds));
    }

    void MainFrame::AutoLocateXrefs(std::vector<uint64_t> docIds)
    {
        // 先让平台自己找（例如网页版从网址打开的图纸，到图纸所在的网站找），全部回调后还缺的再提示用户选文件夹。
        // 平台可能同步回调：计数多加 1，请求全部发出后再减掉，避免第一张就提前收尾
        struct Batch
        {
            std::vector<uint64_t> docIds;
            size_t pending = 0;
            int    loaded  = 0;
        };
        auto batch = std::make_shared<Batch>();
        batch->docIds  = std::move(docIds);
        batch->pending = batch->docIds.size() + 1;
        auto finishOne = [alive = m_alive, this, batch]
        {
            if (!*alive)
                return;
            if (--batch->pending > 0)
                return;
            std::vector<Document*> liveDocs;
            std::vector<uint64_t>  remainingIds;
            for (uint64_t id : batch->docIds)
            {
                if (Document* d = FindOpenDocumentById(m_docManager, id))
                {
                    liveDocs.push_back(d);
                    if (!FindUnresolvedXrefs(d->GetScene()).empty())
                        remainingIds.push_back(id);
                }
            }
            if (batch->loaded > 0 && !liveDocs.empty())
                OnXrefsLoaded(liveDocs, batch->loaded);
            ShowMissingXrefs(std::move(remainingIds));
        };

        const std::vector<uint64_t> list = batch->docIds;
        for (uint64_t docId : list)
        {
            Document* doc = FindOpenDocumentById(m_docManager, docId);
            if (!doc)
            {
                finishOne();
                continue;
            }
            std::vector<std::string> names;
            for (const UnresolvedXref& x : FindUnresolvedXrefs(doc->GetScene()))
                if (std::string name = XrefFileName(x.Path); !name.empty())
                    names.push_back(std::move(name));
            const bool started = !names.empty() && m_platform
                && m_platform->FindXrefsForDrawing(doc->GetPath(), names, [alive = m_alive, this, batch, docId, finishOne](const std::string& dir)
                   {
                       if (!*alive)
                           return;
                       if (!dir.empty())
                       {
                           if (Document* live = FindOpenDocumentById(m_docManager, docId))
                           {
                               const int n = ReloadUnresolvedXrefs(live->GetScene(), live->GetPath(), { dir });
                               batch->loaded += n;
                               if (n > 0)
                                   LOG_INFO_TR("外部参照：{0} 从 {1} 读入 {2} 个", live->GetName().c_str(), dir.c_str(), n);
                           }
                       }
                       finishOne();
                   });
            if (!started)
                finishOne();
        }
        finishOne();
    }

    void MainFrame::OnXrefsLoaded(const std::vector<Document*>& docs, int loaded)
    {
        // 宿主里常常只有参照：读入前范围只是几个插入点，读入后按全图重新缩放
        if (std::find(docs.begin(), docs.end(), m_docManager.GetActive()) != docs.end())
            m_docManager.ZoomAll(false);
        if (m_docManager.GetActive())
            m_docManager.GetEditor().GetCmdLine().Echo(TrF("外部参照：读入 {0} 个", loaded));
        if (m_viewport) m_viewport->RequestRender();
        StateChanged();
        if (m_platform) m_platform->RequestRedraw();
    }

    void MainFrame::ShowMissingXrefs(std::vector<uint64_t> docIds)
    {
        if (m_embedMode >= 0 || docIds.empty() || !m_ui)
            return;
        std::vector<Document*> docs;
        std::vector<uint64_t>  liveIds;
        size_t count = 0;
        for (uint64_t id : docIds)
        {
            Document* d = FindOpenDocumentById(m_docManager, id);
            if (!d)
                continue;
            const size_t n = FindUnresolvedXrefs(d->GetScene()).size();
            if (n == 0)
                continue;
            docs.push_back(d);
            liveIds.push_back(id);
            count += n;
        }
        if (docs.empty())
            return;
        const std::string message = TrF("有 {0} 个外部参照没有找到，图中在插入点显示其路径：", count) + "\n"
                                  + ListMissingXrefs(docs, 8) + "\n\n" + Tr("可以选择参照文件所在的文件夹（或它的上级文件夹），在里面查找。");
        MiniGUI::ShowMessageBox(*m_ui, Tr("外部参照未找到"), message, { Tr("选择文件夹…"), Tr("忽略") }, [alive = m_alive, this, liveIds](int button)
        {
            if (*alive && button == 0)
                LocateXrefs(liveIds);
        });
    }

    void MainFrame::LocateXrefs(std::vector<uint64_t> docIds)
    {
        std::vector<uint64_t>    liveIds;
        std::vector<std::string> names;
        for (uint64_t id : docIds)
        {
            Document* doc = FindOpenDocumentById(m_docManager, id);
            if (!doc)
                continue;
            bool hasName = false;
            for (const UnresolvedXref& x : FindUnresolvedXrefs(doc->GetScene()))
            {
                if (std::string name = XrefFileName(x.Path); !name.empty())
                {
                    names.push_back(std::move(name));
                    hasName = true;
                }
            }
            if (hasName)
                liveIds.push_back(id);
        }
        if (names.empty() || liveIds.empty() || !m_platform)
            return;
        const bool supported = m_platform->PickFolder(names, [alive = m_alive, this, liveIds](const std::string& dir)
        {
            if (!*alive)
                return;
            int loaded = 0;
            std::vector<Document*> touchedDocs;
            std::vector<Document*> remainingDocs;
            std::vector<uint64_t>  remainingIds;
            for (uint64_t id : liveIds)
            {
                Document* doc = FindOpenDocumentById(m_docManager, id);
                if (!doc)
                    continue;   // 选文件夹期间关掉了或换图重建了
                const int n = ReloadUnresolvedXrefs(doc->GetScene(), doc->GetPath(), { dir });
                loaded += n;
                if (n > 0)
                {
                    touchedDocs.push_back(doc);
                    LOG_INFO_TR("外部参照：{0} 从 {1} 读入 {2} 个", doc->GetName().c_str(), dir.c_str(), n);
                }
                if (!FindUnresolvedXrefs(doc->GetScene()).empty())
                {
                    remainingDocs.push_back(doc);
                    remainingIds.push_back(id);
                }
            }
            if (loaded > 0)
                OnXrefsLoaded(touchedDocs, loaded);
            if (!remainingIds.empty() && m_ui && m_embedMode < 0)
                MiniGUI::ShowMessageBox(*m_ui, Tr("外部参照未找到"),
                                        (loaded > 0 ? TrF("已读入 {0} 个，仍有以下外部参照没有找到：", loaded)
                                                    : Tr("在所选文件夹里没有找到，仍有以下外部参照没有找到：")) +
                                        "\n" + ListMissingXrefs(remainingDocs, 8),
                                        { Tr("选择其他文件夹…"), Tr("关闭") }, [alive = m_alive, this, remainingIds](int button)
                                        {
                                            if (*alive && button == 0)
                                                LocateXrefs(remainingIds);
                                        });
            if (m_platform)
                m_platform->RequestRedraw();
        });
        if (!supported && m_ui)
            MiniGUI::ShowMessageBox(*m_ui, Tr("外部参照"), Tr("当前平台不支持选择文件夹。"), { Tr("确定") }, [](int) {});
    }

    void MainFrame::SyncOpenProgress()
    {
        if (!m_openBar)
            return;
        if (m_openJob)
        {
            const int percent = static_cast<int>(m_openJob->progress.load() * 100.0f);
            if (percent != m_openPercent)
            {
                m_openPercent = percent;
                m_openProgress->SetValue(static_cast<float>(percent) / 100.0f);
            }
        }
        else if (m_buildDoc && !m_openDone)
        {
            // 刚加入的图纸在分帧生成显示。它不在主窗口里显示时细分暂停，进度条不显示，切回来接着走
            const bool live = m_docManager.Contains(m_buildDoc) && m_docManager.GetEditor(*m_buildDoc).IsBuildingDisplay();
            if (!live)
                m_buildDoc = nullptr;
            else if (m_docManager.GetMainDocument() == m_buildDoc)
            {
                const int percent = static_cast<int>(m_docManager.GetEditor(*m_buildDoc).DisplayBuildProgress() * 100.0f);
                if (!m_openBar->IsVisible() || percent != m_openPercent)
                {
                    m_openPercent = percent;
                    m_openLabel->SetText(TrF("正在生成显示 {0}", m_buildName));
                    m_openProgress->SetValue(static_cast<float>(percent) / 100.0f);
                    m_openBar->SetVisible(true);
                }
            }
            else
                m_openBar->SetVisible(false);
        }
        if (m_hideOpenProgress && !m_openJob && !m_openDone && !m_buildDoc)
        {
            m_hideOpenProgress = false;
            m_openBar->SetVisible(false);
        }
    }

    std::unique_ptr<MiniGUI::Node> MainFrame::CreateOpenProgress()
    {
        using namespace MiniGUI;
        auto bar = std::make_unique<Node>();
        LayoutStyle s;
        s.direction  = FlexDirection::Row;
        s.alignItems = Align::Center;
        s.gap        = 6.0f;
        s.padding    = Edges::Symmetric(12.0f, 0.0f);
        s.shrink     = 0.0f;
        bar->SetLayoutStyle(s);
        m_openLabel = bar->AddChild<Label>("", 13.0f, Theme::TextDim);
        m_openLabel->SetEllipsis(true);
        m_openLabel->EditLayoutStyle().maxWidth = 260.0f;
        m_openProgress = bar->AddChild<ProgressBar>();
        m_openProgress->EditLayoutStyle().width = 140.0f;
        bar->SetVisible(m_openJob || m_openDone);
        m_openBar = bar.get();
        return bar;
    }

    std::unique_ptr<MiniGUI::Node> MainFrame::CreateSaveProgress()
    {
        using namespace MiniGUI;
        auto bar = std::make_unique<Node>();
        LayoutStyle s;
        s.direction  = FlexDirection::Row;
        s.alignItems = Align::Center;
        s.gap        = 6.0f;
        s.padding    = Edges::Symmetric(12.0f, 0.0f);
        s.shrink     = 0.0f;
        bar->SetLayoutStyle(s);
        m_saveLabel = bar->AddChild<Label>("", 13.0f, Theme::TextDim);
        m_saveLabel->SetEllipsis(true);
        m_saveLabel->EditLayoutStyle().maxWidth = 260.0f;
        m_saveProgress = bar->AddChild<ProgressBar>();
        m_saveProgress->EditLayoutStyle().width = 140.0f;
        bar->SetVisible(false);
        m_saveBar = bar.get();
        return bar;
    }

    void MainFrame::ShowSaveStatus(SaveState state, const std::string& text)
    {
        if (!m_saveBar || !m_ui)
            return;
        if (m_saveHideTimer)
        {
            m_ui->StopTimer(m_saveHideTimer);
            m_saveHideTimer = 0;
        }
        m_saveBar->SetVisible(state != SaveState::Hidden);
        if (state == SaveState::Hidden)
            return;
        m_saveLabel->SetText(text);
        m_saveLabel->SetColor(state == SaveState::Failed ? MiniGUI::Theme::Danger : MiniGUI::Theme::TextDim);
        // 保存在界面线程上同步完成，没有中间进度：保存时进度条来回滚动，完成后满格
        m_saveProgress->SetIndeterminate(state == SaveState::Saving);
        m_saveProgress->SetValue(state == SaveState::Saving ? 0.0f : 1.0f);
        m_saveProgress->SetVisible(state != SaveState::Failed);
        if (state != SaveState::Saving)
            m_saveHideTimer = m_ui->StartTimer(state == SaveState::Failed ? 5000u : 2000u, [this]
            {
                m_saveHideTimer = 0;
                if (m_saveBar)
                    m_saveBar->SetVisible(false);
                m_platform->RequestRedraw();
            });
        m_platform->RequestRedraw();
    }

    void MainFrame::SaveWithProgress(bool all)
    {
        // 要先问路径（新文档、网页版的另存为对话框）时直接走原来的流程：结果在保存完成后显示
        Document* active = m_docManager.GetActive();
        if (!active)
            return;
        bool needsDialog = !all && !active->HasPath();
        if (all)
            for (const auto& d : m_docManager.GetAll())
                needsDialog |= d->IsDirty() && !d->HasPath();
        if (needsDialog)
        {
            SaveDocuments(all, false);
            return;
        }

        ShowSaveStatus(SaveState::Saving, all ? Tr("正在保存全部文档") : TrF("正在保存 {0}", active->GetName()));
        m_saveStatusShown = true;
        // 先把"正在保存"画出来再保存（大图纸写 DWG 要一会儿）：
        // 桌面版投递的消息先于 WM_PAINT 处理，所以在消息里自己画一帧；网页版 RunInBackground 先画一帧再执行
        if (m_platform->HasBackgroundThread())
            m_platform->Post([this, all] { RenderFrame(); SaveDocuments(all, false); });
        else
            m_platform->RunInBackground([] {}, [this, all] { SaveDocuments(all, false); });
    }

    void MainFrame::SyncDocuments()
    {
        {
            auto& allDocs = m_docManager.GetAll();
            bool hasNewDoc = false;
            std::unordered_set<uint64_t> currentIds;
            currentIds.reserve(allDocs.size());
            for (const auto& d : allDocs)
            {
                const uint64_t id = d->InstanceID();
                currentIds.insert(id);
                if (m_knownDocIds.find(id) == m_knownDocIds.end())
                    hasNewDoc = true;
            }
            m_knownDocIds = std::move(currentIds);
            if (hasNewDoc)
                ++m_mainDocIntentVersion;
        }
        if (!m_docTabs)
            return;
        auto& docs = m_docManager.GetAll();
        PruneDocWindows();      // 窗格没了（文档都移走 / 关掉）的文档窗口先关掉
        m_syncing = true;

        // 每个窗口的标签条与它窗格里的文档一一对应（按标签上的顺序，用户可拖动标签排序）：
        // 先删掉已关闭的和移到别的窗口的，再追加新来的；选中的是窗格显示的文档（当前文档在别的窗口里时它不变）
        auto syncStrip = [&](MiniGUI::TabView& tabs, PaneId pane)
        {
            for (int i = tabs.GetTabCount() - 1; i >= 0; --i)
                if (m_docManager.PaneOf(reinterpret_cast<const Document*>(tabs.GetTabData(i))) != pane)
                    tabs.RemoveTab(i);
            for (const auto& d : docs)
            {
                const auto key = reinterpret_cast<uintptr_t>(d.get());
                if (m_docManager.PaneOf(d.get()) == pane && tabs.FindTabData(key) < 0)
                    tabs.SetTabData(tabs.AddTab(d->GetName(), nullptr, true), key);
            }
            for (int i = 0; i < tabs.GetTabCount(); ++i)
            {
                const auto* doc = reinterpret_cast<const Document*>(tabs.GetTabData(i));
                if (tabs.GetTabTitle(i) != doc->GetName())
                    tabs.SetTabTitle(i, doc->GetName());
                tabs.SetTabModified(i, doc->IsDirty());
            }
            const int selected = tabs.FindTabData(reinterpret_cast<uintptr_t>(m_docManager.GetShownDocument(pane)));
            if (selected >= 0)
                tabs.SetSelected(selected);
            return selected;
        };
        const int sel = syncStrip(*m_docTabs, DocumentManager::kMainPane);
        for (auto& w : m_docWindows)
        {
            syncStrip(*w->tabs, w->pane);
            // 系统标题（任务栏）是窗口显示的文档；标题栏里放的是标签条，不画标题（只用来比较）
            if (const Document* shown = m_docManager.GetShownDocument(w->pane))
            {
                const std::string title = shown->GetName() + (shown->IsDirty() ? " *" : "");
                if (w->titleBar->GetTitle() != title)
                {
                    w->titleBar->SetTitle(title);
                    w->window->SetTitle(title);
                }
            }
        }
        m_syncing = false;

        // 主窗口里没有文档（一个都没有，或都在别的窗口里）时用起始页代替视口（正在打开图纸时除外，显示空的绘图区和状态栏里的读取进度）；
        // 有文档时可经首页键显示，切换 / 新建 / 打开文档后回到视口。面板跟着窗口：起始页盖住的是主窗口自己的面板。
        // 标签条在别的窗口有文档时仍显示（空的）：标签可以拖回来
        Document* active = m_docManager.GetActive();
        const bool opening = m_openJob || m_openDone;
        if (m_startShown && active != m_startOver)
            m_startShown = false;
        const bool start = (!m_docManager.GetMainDocument() && !opening) || m_startShown;
        m_docTabs->SetVisible(!docs.empty());
        if (start)
            m_docTabs->ClearSelection();            // 起始页显示时没有“当前”标签（与 SolidCraft 相同），点任何标签都回到图纸
        else if (sel >= 0 && m_docTabs->GetSelected() != sel)
        {
            m_syncing = true;
            m_docTabs->SetSelected(sel);
            m_syncing = false;
        }
        m_viewport->SetVisible(!start);
        ApplyStartPage(start);
        RefreshStartNav();

        EmbedSyncActiveDocumentProtection();
        SyncLayoutTabs();
    }

    // 各窗口的布局标签条同步它的文档的布局表。没有文档时整行隐藏。
    void MainFrame::SyncLayoutTabs()
    {
        ForEachChrome([this](ViewChrome& c) { SyncLayoutTabs(c); });
        UpdateChromeVisibility();        // 切布局 / 切文档后：布局页不显示视图方块，没有文档的窗口不显示命令行等
        SyncCompareLayout();
        NotifyEmbedLayoutChanged();
    }

    void MainFrame::SyncLayoutTabs(ViewChrome& c)
    {
        if (!c.layoutTabs)
            return;

        // 隐藏/显示整行：布局页签条是独立面板（文档区下方、命令行上方），
        // 只隐藏里面的 TabView 会留下一行空白。
        auto setRowVisible = [&c](bool visible)
        {
            if (c.layoutTabsBar) c.layoutTabsBar->SetVisible(visible);
            else                 c.layoutTabs->SetVisible(visible);
        };

        Document* doc = DocOf(c);
        if (doc != nullptr)
        {
            // 当前布局被删掉了（删除布局、撤销新建布局）：回到模型页并恢复模型页的视图
            if (Viewport* vp = m_docManager.ViewportOf(doc))
            {
                Camera& cam = vp->GetCamera();
                CameraState state = cam.GetState();
                if (doc->ValidateActiveLayout(state))
                {
                    cam.SetState(state);
                    m_docManager.GetEditor(*doc).SetSelection({});
                    HostOf(doc).RequestRender();
                }
            }
        }
        if (doc == nullptr)
        {
            c.syncingLayouts = true;
            for (int i = c.layoutTabs->GetTabCount() - 1; i >= 0; --i)
                c.layoutTabs->RemoveTab(i);
            c.syncingLayouts = false;
            setRowVisible(false);
            return;
        }

        const auto& layouts = doc->GetScene().Layouts();
        // 模型页的名称是写进图纸的数据（"模型"，DWG 里是 Model），标签上按当前语言显示；图纸布局显示自己的名称
        auto title = [](const DrawingLayout& l) { return l.Model ? Tr("模型") : l.Name; };
        c.syncingLayouts = true;
        // 数量或名称变化才重建（避免每帧抖掉用户的选中）；切换语言后模型页的标题变了，也重建
        bool rebuild = c.layoutTabs->GetTabCount() != static_cast<int>(layouts.size());
        if (!rebuild)
            for (size_t i = 0; i < layouts.size(); ++i)
                if (c.layoutTabs->GetTabTitle(static_cast<int>(i)) != title(layouts[i]))
                { rebuild = true; break; }

        if (rebuild)
        {
            for (int i = c.layoutTabs->GetTabCount() - 1; i >= 0; --i)
                c.layoutTabs->RemoveTab(i);
            for (const auto& l : layouts)
                c.layoutTabs->AddTab(title(l), nullptr, false);
        }
        c.layoutTabs->SetSelected(doc->ActiveLayout());
        c.syncingLayouts = false;

        // 有文档就显示（与 AutoCAD 一致，只有模型页时也显示「模型」）
        setRowVisible(true);
    }

    // 切换布局：换相机、清选择、整场景重建（可见实体集合变了）
    // 布局保存了图纸空间视图（AutoCAD 的主视口：中心与高度）就框住它，与 AutoCAD 打开布局看到的一致；
    // 没有时框住纸张范围。只按高度框（宽度随绘图区的宽高比）
    void MainFrame::ZoomToLayout(const DrawingLayout& sheet)
    {
        Camera& cam = m_docManager.GetViewport().GetCamera();
        if (sheet.ViewHeight > 0.0)
        {
            const double half = sheet.ViewHeight * 0.5;
            cam.ZoomToBounds(sheet.ViewCenterX - half * 1e-3, sheet.ViewCenterY - half, sheet.ViewCenterX + half * 1e-3, sheet.ViewCenterY + half, 1.0);
        }
        else if (sheet.MaxX > sheet.MinX && sheet.MaxY > sheet.MinY)
            cam.ZoomToBounds(sheet.MinX, sheet.MinY, sheet.MaxX, sheet.MaxY);
    }

    void MainFrame::ActivateLayout(int index)
    {
        Document* doc = m_docManager.GetActive();
        if (doc == nullptr)
            return;

        Camera& cam = m_docManager.GetViewport().GetCamera();
        CameraState state = cam.GetState();

        if (!doc->SetActiveLayout(index, state))
            return;

        cam.SetState(state);
        // 图纸页第一次进入时框住保存的视图 / 纸张范围（Document 只给目标点，缩放要相机自己算）
        if (doc->ActiveLayoutIsPaper())
        {
            const auto& layouts = doc->GetScene().Layouts();
            if (index >= 0 && index < static_cast<int>(layouts.size()))
                ZoomToLayout(layouts[static_cast<size_t>(index)]);
        }

        // 切布局 = 换一批可见实体，清掉选择集避免操作到看不见的对象
        m_docManager.GetEditor().GetGripEditor().CancelDrag();
        m_docManager.GetEditor().SetSelection({});

        SyncLayoutTabs();
        HostOf(doc).RequestRender();
        StateChanged();
    }

    // 新建布局（经撤销栈）：名称取「布局N」中没用过的最小 N，纸张同当前布局（模型页时 A3 横向），放在最后
    void MainFrame::NewLayout()
    {
        Document* doc = m_docManager.GetActive();
        if (doc == nullptr)
            return;
        const auto& layouts = doc->GetScene().Layouts();
        DrawingLayout sheet;
        if (doc->ActiveLayoutIsPaper())
            sheet = layouts[static_cast<size_t>(doc->ActiveLayout())];
        sheet.Model    = false;
        sheet.OwnerKey = 0;               // 由命令分配新键
        for (int n = 1; ; ++n)
        {
            sheet.Name = TrF("布局{0}", n);      // 按当前语言起名（同 DocumentManager::New），建好后是数据
            if (std::none_of(layouts.begin(), layouts.end(), [&](const DrawingLayout& l) { return l.Name == sheet.Name; }))
                break;
        }
        sheet.Order = static_cast<int>(layouts.size());
        doc->GetCommandStack().Execute(std::make_unique<AddLayoutCommand>(sheet, static_cast<int>(layouts.size())), doc->GetScene());
        m_docManager.GetEditor().GetCmdLine().Echo(TrF("新建布局：{0}", sheet.Name));
        StateChanged();
    }

    // 删除布局（经撤销栈）：连同它的视口等图纸空间实体。模型页和最后一张图纸布局不能删；
    // 删的是当前布局时，SyncLayoutTabs 会回到模型页
    void MainFrame::DeleteLayout(int index)
    {
        Document* doc = m_docManager.GetActive();
        if (doc == nullptr)
            return;
        const auto& layouts = doc->GetScene().Layouts();
        if (index < 0 || index >= static_cast<int>(layouts.size()) || layouts[static_cast<size_t>(index)].Model)
            return;
        auto& cmd = m_docManager.GetEditor().GetCmdLine();
        if (RemoveLayoutCommand::PaperCount(doc->GetScene()) <= 1)
        {
            cmd.Echo(Tr("至少要保留一张布局"));
            return;
        }
        const std::string name = layouts[static_cast<size_t>(index)].Name;
        m_docManager.GetEditor().GetGripEditor().CancelDrag();
        m_docManager.GetEditor().SetSelection({});
        if (doc->GetCommandStack().Execute(std::make_unique<RemoveLayoutCommand>(layouts[static_cast<size_t>(index)].OwnerKey),
                                           doc->GetScene()))
            cmd.Echo(TrF("删除布局：{0}", name));
        HostOf(doc).RequestRender();
        StateChanged();
    }

    void MainFrame::UpdateTitle()
    {
        std::string title = "MiniCAD";
        if (Document* doc = m_docManager.GetActive())
            title = doc->GetName() + (doc->IsDirty() ? " *" : "") + " - MiniCAD";
        if (title == m_title)
            return;
        m_title = title;
        if (MiniGUI::TitleBar* bar = GetTitleBar())
            bar->SetTitle(m_title);
        m_platform->SetTitle(m_title);      // 任务栏、Alt+Tab（网页：标签页）显示的名称
    }

    void MainFrame::ActivateDocument(Document* doc)
    {
        // 已是当前文档、窗口里也正显示着它：不用动
        if (!doc || (doc == m_docManager.GetActive() && m_docManager.GetShownDocument(m_docManager.PaneOf(doc)) == doc))
            return;
        if (m_activePickSession && m_activePickSession->target == 0 && m_activePickSession->docId != doc->InstanceID())
            AbandonPickPointSilently(0);
        m_docManager.SetActive(doc);           // 它成为所在窗口显示的文档（别的窗口不动）
        EmbedSyncActiveDocumentProtection();
        if (DocWindow* w = FindDocWindow(doc))
            w->window->Activate();
        RequestRenderAll();
        StateChanged();
    }

    void MainFrame::CloseDocument(Document* doc, std::function<void()> afterClose)
    {
        auto& docs = m_docManager.GetAll();
        auto alive = [&docs, doc] { return std::any_of(docs.begin(), docs.end(), [doc](const auto& d) { return d.get() == doc; }); };
        if (!doc || !alive())
        {
            if (afterClose)         // 已经关掉了：接着关下一个
                afterClose();
            return;
        }

        auto close = [this, doc, alive, afterClose]
        {
            if (!alive())
                return;
            const uint64_t closedId = doc->InstanceID();
            if (m_activePickSession && m_activePickSession->target == 0 && m_activePickSession->docId == closedId)
                AbandonPickPointSilently(0);
            ++m_mainDocIntentVersion;
            // 关闭当前文档：先切到同一窗口标签条上相邻的文档（同时恢复它的相机），再关闭；
            // 窗口里没有别的文档时由 DocumentManager::Close 挑（主视口里的文档）
            if (doc == m_docManager.GetActive())
                if (MiniGUI::TabView* tabs = TabsOfPane(m_docManager.PaneOf(doc)))
                {
                    const int i = tabs->FindTabData(reinterpret_cast<uintptr_t>(doc));
                    const int n = tabs->GetTabCount();
                    if (i >= 0 && n > 1)
                        m_docManager.SetActive(reinterpret_cast<Document*>(tabs->GetTabData(i + 1 < n ? i + 1 : i - 1)));
                }
            EraseEmbedMarkupStateForDoc(closedId);
            m_knownDocIds.erase(closedId);
            m_xrefMissingDocs.erase(std::remove(m_xrefMissingDocs.begin(), m_xrefMissingDocs.end(), closedId), m_xrefMissingDocs.end());
            m_docManager.Close(doc);            // 文档窗口的窗格空了就删掉，窗口在 SyncDocuments 里关掉（推迟到下一帧销毁）
            EmbedSyncActiveDocumentProtection();
            if (!m_docManager.GetMainDocument())
                ReleaseCompareSurfaceResources();
            // 归还关闭的文档占用的显示资源：图像缓存、渲染器的顶点缓冲与纹理（剩下的文档下一帧按需重建），
            // 再请平台把空闲的堆内存还给系统
            m_docManager.GetEditor().ClearImageCache();
            m_platform->GetRenderer().ReleaseCachedResources();
            m_docManager.GetEditor().RequestSceneRestitch();
            m_platform->ReleaseFreeMemory();
            RequestRenderAll();
            StateChanged();
            MiniGUI::ViewportHost& host = HostOf(m_docManager.GetActive());
            if (host.IsVisible())
                host.Focus();
            if (afterClose)
                afterClose();
        };

        if (!doc->IsDirty())
        {
            close();
            return;
        }
        MiniGUI::ShowMessageBox(*m_ui, "MiniCAD", TrF("“{0}”尚未保存，是否保存修改？", doc->GetName()),
            { Tr("保存"), Tr("不保存"), Tr("取消") },
            [this, doc, close, alive](int r)
            {
                if (r == 0 && alive())
                {
                    ActivateDocument(doc);
                    // 没有路径时弹出另存为（网页版的对话框是异步的）；保存成功才关闭，取消则留下
                    SaveDocuments(false, false, close);
                    StateChanged();
                }
                else if (r == 1)
                {
                    close();
                }
            });
    }

    void MainFrame::CloseDocuments(std::vector<Document*> docs)
    {
        if (docs.empty())
            return;
        Document* first = docs.front();
        docs.erase(docs.begin());
        CloseDocument(first, [this, rest = std::move(docs)] { CloseDocuments(rest); });
    }

    void MainFrame::SaveDocuments(bool all, bool saveAs, std::function<void()> onSaved)
    {
        // 平台没有系统另存为对话框（网页版）：先用自己的对话框问文件名和格式
        Document* active = m_docManager.GetActive();
        if (!all && active && !m_platform->HasSaveDialog() && (saveAs || !active->HasPath()))
        {
            OpenSaveAsDialog(active, std::move(onSaved));
            return;
        }

        // 保存前记下哪些文档有未保存的修改：保存成功（不再脏、有路径）后通知平台，网页版据此把文件下载到本机
        std::vector<std::pair<Document*, bool>> targets;
        if (all)
        {
            for (const auto& d : m_docManager.GetAll())
                targets.emplace_back(d.get(), d->IsDirty());
        }
        else if (Document* d = m_docManager.GetActive())
        {
            targets.emplace_back(d, true);      // 单个文档：未修改时按保存也通知（网页版重新下载）
        }

        if (all)
            m_docManager.SaveAll();
        else if (saveAs)
            m_docManager.SaveAs();
        else
            m_docManager.Save();

        size_t saved = 0, failed = 0;
        for (const auto& [doc, wasDirty] : targets)
        {
            if (wasDirty && !doc->IsDirty() && doc->HasPath())
            {
                RememberRecentFile(doc->GetPath());     // 另存为的新路径也进「最近打开」
                m_platform->OnDocumentSaved(doc->GetPath());
            }
            if (!wasDirty)
                continue;
            if (!doc->IsDirty() && doc->HasPath())
                ++saved;
            else
                ++failed;
        }

        // 状态栏：保存结果。没有显示过"正在保存"（经过另存为对话框）时，没保存上的多半是取消了对话框，不提示失败
        const bool shown = std::exchange(m_saveStatusShown, false);
        if (failed > 0 && shown)
            ShowSaveStatus(SaveState::Failed, Tr("保存失败"));
        else if (saved > 0)
            ShowSaveStatus(SaveState::Saved, saved == 1 && targets.size() == 1 ? TrF("已保存 {0}", targets.front().first->GetName())
                                                                               : TrF("已保存 {0} 个文档", saved));
        else
            ShowSaveStatus(SaveState::Hidden);
        if (onSaved && active && !active->IsDirty())
            onSaved();
    }

    bool MainFrame::HasUnsavedDocuments() const
    {
        auto& docs = const_cast<DocumentManager&>(m_docManager).GetAll();
        return std::any_of(docs.begin(), docs.end(), [](const auto& d) { return d->IsDirty(); });
    }

    void MainFrame::RequestExit()
    {
        size_t dirty = 0;
        for (const auto& d : m_docManager.GetAll())
            dirty += d->IsDirty() ? 1 : 0;
        if (dirty == 0 || !m_ui)
        {
            m_platform->Quit();
            return;
        }
        if (m_ui->HasModal())
            return;             // 已经在询问了（例如连续点了两次关闭）
        MiniGUI::ShowMessageBox(*m_ui, Tr("退出 MiniCAD"), TrF("有 {0} 个文档未保存。", dirty),
            { Tr("全部保存"), Tr("不保存"), Tr("取消") },
            [this](int r)
            {
                if (r == 0)
                {
                    SaveDocuments(true, false);
                    const bool allSaved = std::none_of(m_docManager.GetAll().begin(), m_docManager.GetAll().end(),
                                                       [](const auto& d) { return d->IsDirty(); });
                    if (allSaved)
                        m_platform->Quit();
                    else
                        StateChanged();         // 取消了某个另存为：留在程序里
                }
                else if (r == 1)
                {
                    m_platform->Quit();
                }
            });
    }

    // =========================================================
    // 视口输入 → Editor
    // =========================================================
    void MainFrame::NoteInput(MiniGUI::ViewportHost& host)
    {
        if (m_pendingInputTicks == 0)
            m_pendingInputTicks = NowTicks();
        host.RequestRender();
    }

    void MainFrame::NoteInput()
    {
        NoteInput(HostOf(m_docManager.GetActive()));
    }

    void MainFrame::OnViewportPointer(const MiniGUI::ViewportPointerEvent& e)
    {
        using T = MiniGUI::PointerEventType;
        if (e.type == T::Enter || e.type == T::Leave)
        {
            m_main.hovered = e.type == T::Enter;
            m_viewport->Invalidate();       // 更新状态栏坐标
            return;
        }
        Document* mainDoc = m_docManager.GetMainDocument();
        if (!mainDoc)
            return;
        if (ActivePickTarget() == 1 && m_compareDoc && m_compareEditor)
        {
            const bool isMiddle =
                ((e.type == T::Down || e.type == T::Up) && e.button == MiniGUI::MouseButton::Middle)
                || (e.type == T::Move && ((e.buttons & static_cast<uint8_t>(MiniGUI::MouseButtonMask::Middle)) != 0
                                       || (m_mainInput.buttons & static_cast<uint8_t>(MouseButtonState::Middle)) != 0));
            if (e.type == T::Wheel || isMiddle || e.type == T::Cancel)
            {
                RouteViewportPointer(e, mainDoc, m_mainInput, *m_viewport);
                SyncCompareCamera();
                if (e.type == T::Wheel)
                {
                    // 用无按键悬停捕捉刷新接口替代伪造 INT_MIN 坐标，消除有符号整数溢出与中键拖拽污染
                    const int x = static_cast<int>(std::floor(e.pixel.x));
                    const int y = static_cast<int>(std::floor(e.pixel.y));
                    m_compareInput.mouseX = x;
                    m_compareInput.mouseY = y;
                    m_compareEditor->RefreshHoverSnap(x, y, e.modifiers);
                    NoteInput(*m_viewport);
                }
                return;
            }
            RouteComparePointer(e);
            return;
        }
        SyncMainVisibleClip();
        RouteViewportPointer(e, mainDoc, m_mainInput, *m_viewport);
    }

    void MainFrame::RouteComparePointer(const MiniGUI::ViewportPointerEvent& original)
    {
        using T = MiniGUI::PointerEventType;
        if (!m_compareEditor || !m_viewport)
            return;
        MiniGUI::ViewportPointerEvent e = original;
        const int x = static_cast<int>(std::floor(e.pixel.x));
        const int y = static_cast<int>(std::floor(e.pixel.y));

        InputEvent ie   = {};
        ie.Modifiers    = e.modifiers;
        ie.MouseButtons = ToButtonState(e.buttons);
        ie.ClickCount   = e.clickCount;
        ie.MouseX       = x;
        ie.MouseY       = y;
        ie.LastMouseX   = m_compareInput.mouseX;
        ie.LastMouseY   = m_compareInput.mouseY;

        switch (e.type)
        {
        case T::Down:
            m_compareInput.pressX = x;
            m_compareInput.pressY = y;
            ie.Type   = InputEventType::MouseButtonDown;
            ie.Button = ToMouseButton(e.button);
            break;
        case T::Up:
            ie.Type   = InputEventType::MouseButtonUp;
            ie.Button = ToMouseButton(e.button);
            break;
        case T::Move:
            if (x == m_compareInput.mouseX && y == m_compareInput.mouseY)
                return;
            ie.Type = InputEventType::MouseMove;
            break;
        case T::Cancel:
        {
            const std::pair<MouseButton, MouseButtonState> held[] =
            {
                { MouseButton::Left,   MouseButtonState::Left   },
                { MouseButton::Middle, MouseButtonState::Middle },
                { MouseButton::Right,  MouseButtonState::Right  },
            };
            for (const auto& [button, state] : held)
            {
                if (!(m_compareInput.buttons & static_cast<uint8_t>(state)))
                    continue;
                InputEvent up   = ie;
                up.Type         = InputEventType::MouseButtonUp;
                up.Button       = button;
                up.MouseButtons = 0;
                m_compareEditor->OnInput(up);
            }
            m_compareInput.buttons = 0;
            NoteInput(*m_viewport);
            return;
        }
        default:
            return;
        }

        ie.PressMouseX = m_compareInput.pressX;
        ie.PressMouseY = m_compareInput.pressY;
        m_compareInput.mouseX  = x;
        m_compareInput.mouseY  = y;
        m_compareInput.buttons = ie.MouseButtons;
        m_compareEditor->OnInput(ie);
        NoteInput(*m_viewport);
    }

    // 一个视口（主窗口的，或某个文档窗口的）里的指针事件交给那个文档的编辑器；按下 / 滚轮即成为当前文档
    void MainFrame::RouteViewportPointer(const MiniGUI::ViewportPointerEvent& original, Document* doc, ViewInput& in, MiniGUI::ViewportHost& host)
    {
        using T = MiniGUI::PointerEventType;
        if (!doc)
            return;
        MiniGUI::ViewportPointerEvent e = original;
        if (m_compact && !ToViewerPointer(e))
            return;
        Editor& editor = m_docManager.GetEditor(*doc);

        const int x = static_cast<int>(std::floor(e.pixel.x));
        const int y = static_cast<int>(std::floor(e.pixel.y));

        InputEvent ie   = {};
        ie.Modifiers    = e.modifiers;          // 两边的修饰键掩码相同
        ie.MouseButtons = ToButtonState(e.buttons);
        ie.ClickCount   = e.clickCount;         // 连击计数（双击中键 = 缩放全图）
        ie.MouseX       = x;
        ie.MouseY       = y;
        ie.LastMouseX   = in.mouseX;
        ie.LastMouseY   = in.mouseY;

        switch (e.type)
        {
        case T::Down:
            in.pressX  = x;
            in.pressY  = y;
            ie.Type    = InputEventType::MouseButtonDown;
            ie.Button  = ToMouseButton(e.button);
            break;
        case T::Up:
            ie.Type    = InputEventType::MouseButtonUp;
            ie.Button  = ToMouseButton(e.button);
            break;
        case T::Move:
            if (x == in.mouseX && y == in.mouseY)
                return;
            ie.Type    = InputEventType::MouseMove;
            break;
        case T::Wheel:
            ie.Type       = InputEventType::MouseWheel;
            ie.WheelDelta = e.wheelDelta.y;
            break;
        case T::Cancel:
            // 捕获被系统打断：补一个抬起，避免 Editor 停在拖拽状态
            {
                const std::pair<MouseButton, MouseButtonState> held[] =
                {
                    { MouseButton::Left,   MouseButtonState::Left   },
                    { MouseButton::Middle, MouseButtonState::Middle },
                    { MouseButton::Right,  MouseButtonState::Right  },
                };
                for (const auto& [button, state] : held)
                {
                    if (!(in.buttons & static_cast<uint8_t>(state)))
                        continue;
                    InputEvent up   = ie;
                    up.Type         = InputEventType::MouseButtonUp;
                    up.Button       = button;
                    up.MouseButtons = 0;
                    editor.OnInput(up);
                }
            }
            in.buttons = 0;
            NoteInput(host);
            return;
        default:
            return;
        }

        // 在哪个窗口里按下 / 滚动，哪个文档就是当前文档（命令行、状态栏、面板随之切换）
        if ((e.type == T::Down || e.type == T::Wheel) && m_docManager.GetActive() != doc)
            m_docManager.SetActive(doc);

        ie.PressMouseX = in.pressX;
        ie.PressMouseY = in.pressY;
        in.mouseX  = x;
        in.mouseY  = y;
        in.buttons = ie.MouseButtons;

        editor.OnInput(ie);
        NoteInput(host);
        // 按下 / 抬起 / 滚轮可能改变选择集、结束当前工具、修改文档：刷新界面（移动太频繁，不刷新）
        if (e.type != T::Move)
            StateChanged();
    }

    bool MainFrame::OnViewportKey(const MiniGUI::KeyEvent& e)
    {
        const KeyCode code = ToKeyCode(e.key);
        if (ActivePickTarget() == 1 && m_compareEditor && code == KeyCode::Escape)
        {
            InputEvent ie = {};
            ie.Type         = e.type == MiniGUI::KeyEventType::Down ? InputEventType::KeyDown : InputEventType::KeyUp;
            ie.Key          = code;
            ie.Modifiers    = e.modifiers;
            ie.MouseButtons = m_compareInput.buttons;
            ie.MouseX       = m_compareInput.mouseX;
            ie.MouseY       = m_compareInput.mouseY;
            ie.LastMouseX   = m_compareInput.mouseX;
            ie.LastMouseY   = m_compareInput.mouseY;
            ie.PressMouseX  = m_compareInput.pressX;
            ie.PressMouseY  = m_compareInput.pressY;
            const bool handled = m_compareEditor->OnInput(ie);
            NoteInput();
            return handled || ie.Type == InputEventType::KeyDown;
        }
        if (code == KeyCode::Unknown || !m_docManager.GetActive() || m_compact)
            return false;       // 只浏览：键盘不进命令行、不执行快捷键
        // Tab 只交给进行中的工具（如圆角边切换重叠的边），工具不处理时仍留给界面切换焦点
        const bool tab = code == KeyCode::Tab;
        if (tab && !m_docManager.GetEditor().IsActiveTool())
            return false;
        // Alt+字母留给菜单栏助记符（UIContext 在没有节点处理时才打开菜单），不能被命令行或下面的"按下一律吃掉"截走
        if (e.modifiers == static_cast<uint8_t>(MiniGUI::ModifierKey::Alt) && e.key >= MiniGUI::Key::A && e.key <= MiniGUI::Key::Z)
            return false;
        if (RouteKeyToDynamicInput(e) || RouteKeyToCommandLine(e))
            return true;

        const ViewInput& in = InputOf(m_docManager.GetActive());    // 当前文档所在视口里的鼠标位置
        InputEvent ie   = {};
        ie.Type         = e.type == MiniGUI::KeyEventType::Down ? InputEventType::KeyDown : InputEventType::KeyUp;
        ie.Key          = code;
        ie.Modifiers    = e.modifiers;
        ie.MouseButtons = in.buttons;
        ie.MouseX       = in.mouseX;
        ie.MouseY       = in.mouseY;
        ie.LastMouseX   = in.mouseX;
        ie.LastMouseY   = in.mouseY;
        ie.PressMouseX  = in.pressX;
        ie.PressMouseY  = in.pressY;

        const bool handled = m_docManager.GetEditor().OnInput(ie);
        NoteInput();
        StateChanged();
        return handled || (ie.Type == InputEventType::KeyDown && !tab);
    }

    // =========================================================
    // 渲染
    // =========================================================
    void MainFrame::RenderViewport(int pixelWidth, int pixelHeight)
    {
        IRenderTarget& target = m_platform->GetViewportTarget();
        if (target.GetWidth() != pixelWidth || target.GetHeight() != pixelHeight)
            target.Resize(pixelWidth, pixelHeight);

        Viewport& vp = m_docManager.GetMainViewport();
        if (vp.GetWidth() != pixelWidth || vp.GetHeight() != pixelHeight)
            vp.Resize(static_cast<float>(pixelWidth), static_cast<float>(pixelHeight));
        UpdateFitInsets(m_main, vp.GetCamera(), m_dpiScale);

        if (m_docManager.GetMainDocument())
        {
            Editor&    editor   = m_docManager.GetMainEditor();
            IRenderer& renderer = m_platform->GetRenderer();
            const bool useCompare = m_compareDoc && m_compareEditor && m_compareDisplayMode != CompareDisplayMode::Off;
            const int splitX = static_cast<int>(std::lround(std::clamp(m_compareSplitRatio, 0.0f, 1.0f) * static_cast<float>(pixelWidth)));
            const Viewport::MainVisibleClip mainClip = useCompare
                ? Viewport::ComputeMainVisibleClip(m_compareDisplayMode, m_compareSolo, m_compareShowMain, m_compareOverlapOpacity, splitX, pixelWidth)
                : Viewport::MainVisibleClip{};
            const bool mainDrawn = !mainClip.IsHidden();
            const bool compDrawn = useCompare && m_compareDisplayMode != CompareDisplayMode::CurrentOnly
                && !(m_compareDisplayMode == CompareDisplayMode::Split && splitX >= pixelWidth);
            const bool pickingCompare = (ActivePickTarget() == 1);

            editor.EnsureSceneCached(renderer, 0);
            editor.SetCursorHidden(m_compact || (useCompare && pickingCompare));
            editor.Render();
            const ViewState vs = editor.BuildViewState();

            if (useCompare)
            {
                SyncCompareCamera();
                m_compareEditor->SetThinLines(editor.IsThinLines());
                m_compareEditor->SetCursorHidden(m_compact || !pickingCompare);
                m_compareEditor->EnsureSceneCached(renderer, Viewport::kCompareSlotOffset);
                m_compareEditor->Render();
                const ViewState compVs = m_compareEditor->BuildViewState();

                CompareRenderPass cp;
                cp.Mode           = m_compareDisplayMode;
                cp.Scale          = m_compareScale;
                cp.Dx             = m_compareDx;
                cp.Dy             = m_compareDy;
                cp.RotationDeg    = m_compareRotationDeg;
                cp.FlipX          = m_compareFlipX;
                cp.FlipY          = m_compareFlipY;
                cp.OverlapOpacity = m_compareOverlapOpacity;
                cp.SplitX         = splitX;
                cp.SoloCompare    = m_compareSolo;
                cp.PickCompare    = pickingCompare;
                cp.ShowMain       = m_compareShowMain;
                cp.ShowCompare    = m_compareShowCompare;
                cp.State          = &compVs;
                vp.Render(renderer, target, vs, &cp);

                if (Viewport::SceneUploaded(renderer, compVs, Viewport::kCompareSlotOffset))
                    m_compareEditor->ReleaseUploadedSceneStreams();
                else if (compVs.SceneAppendActive && compDrawn)
                {
                    m_compareEditor->RequestSceneRestitch();
                    m_viewport->RequestRender();
                }
            }
            else
            {
                // 即使当前对比模式为 Off，也继续推进副编辑器分帧细分，确保“打开对比图 → 等完成 → 开叠图”必定收敛
                if (m_compareDoc && m_compareEditor && m_compareEditor->IsBuildingDisplay())
                {
                    SyncCompareCamera();
                    m_compareEditor->SetThinLines(editor.IsThinLines());
                    m_compareEditor->SetCursorHidden(true);
                    m_compareEditor->Render();
                }
                vp.Render(renderer, target, vs);
            }

            if (Viewport::SceneUploaded(renderer, vs, 0))
                editor.ReleaseUploadedSceneStreams();
            else if (vs.SceneAppendActive && mainDrawn)
            {
                editor.RequestSceneRestitch();
                m_viewport->RequestRender();
            }
        }
        else
        {
            if (m_compareDoc && m_compareEditor && m_compareEditor->IsBuildingDisplay())
            {
                SyncCompareCamera();
                m_compareEditor->SetCursorHidden(true);
                m_compareEditor->Render();
            }
            // 没有文档（正在打开第一张图纸，或文档都拖出去了）：清空，不留上一张图纸的画面
            IRenderer& renderer = m_platform->GetRenderer();
            renderer.BeginFrame(target, ViewportDesc{ .width = static_cast<float>(pixelWidth), .height = static_cast<float>(pixelHeight) });
            renderer.EndFrame();
        }

        // 渲染目标重建后着色器资源会变，重新登记
        void* srv = target.GetNativeShaderResource();
        if (srv != m_viewSRV)
        {
            if (m_viewTex != MiniGUI::InvalidTextureId)
                m_platform->GetUiBackend().DestroyTexture(m_viewTex);
            m_viewTex = m_platform->RegisterViewportTexture(srv);
            m_viewSRV = srv;
            m_viewport->SetTexture(m_viewTex);
            ++m_viewTexRebuilds;
        }
        ++m_viewportFrames;
    }

    void MainFrame::SyncViewCube()
    {
        SyncViewCube(m_main);
    }

    void MainFrame::SyncViewCube(ViewChrome& c)
    {
        // 导航条在视图方块下面的固定位置：窗口太矮（文档窗口上面还有功能区）放不下时藏起来，免得压住底部的命令行
        if (c.navBar && c.area)
        {
            const MiniGUI::Node* bar = c.navBar->GetChildren().empty() ? nullptr : c.navBar->GetChildren().front().get();
            if (c.navBar->IsVisible() && bar && bar->GetSize().y > 0.0f)
                c.navHeight = bar->GetSize().y;
            const float areaH  = c.area->GetSize().y;
            const float bottom = c.cmdCard && c.cmdCard->IsVisible() ? c.cmdCard->GetSize().y + 12.0f : 6.0f;
            const bool  fits   = areaH <= 0.0f || c.navHeight <= 0.0f || c.navBar->GetLayoutStyle().top + c.navHeight + bottom <= areaH;
            if (fits != c.navFits)
            {
                c.navFits = fits;
                UpdateChromeVisibility(c);
            }
        }
        // 视图方块跟着这个窗口里文档的视线方向（环绕、标准视图、切换文档）
        Viewport* vp = m_docManager.ViewportOf(DocOf(c));
        if (!c.cube || !vp)
            return;
        const CameraState cam = vp->GetCamera().GetState();
        if (cam.Azimuth != c.cubeAzimuth || cam.Elevation != c.cubeElevation)
        {
            c.cubeAzimuth   = cam.Azimuth;
            c.cubeElevation = cam.Elevation;
            c.cube->Invalidate();
        }
    }

    // =========================================================
    // 每个窗口一套的绘图区界面（视图方块、导航条、命令行、状态栏）
    // =========================================================
    Document* MainFrame::DocOf(const ViewChrome& c) const
    {
        return c.pane == DocumentManager::kNoPane ? nullptr : m_docManager.GetShownDocument(c.pane);
    }

    MainFrame::ViewChrome& MainFrame::ChromeOf(const Document* doc)
    {
        if (DocWindow* w = FindDocWindow(doc))
            return w->chrome;
        return m_main;
    }

    void MainFrame::UseChrome(const ViewChrome& c)
    {
        // 窗口里有文档：它成为当前文档；之后新建 / 打开的文档都进这个窗口。
        // 当前文档没变时激活什么也不做，目标窗口要另外设（主窗口空着时点过它，再点回原来的窗口）
        if (Document* doc = DocOf(c))
            ActivateDocumentOf(doc);
        if (m_docManager.HasPane(c.pane))
            m_docManager.SetNewDocumentPane(c.pane);
    }

    void MainFrame::ActivateDocumentOf(Document* doc)
    {
        if (!doc || (m_docManager.GetActive() == doc && m_docManager.GetShownDocument(m_docManager.PaneOf(doc)) == doc))
            return;
        if (m_activePickSession && m_activePickSession->target == 0 && m_activePickSession->docId != doc->InstanceID())
            AbandonPickPointSilently(0);
        m_docManager.SetActive(doc);
        EmbedSyncActiveDocumentProtection();
        StateChanged();         // 面板、菜单勾选随当前文档切换
    }

    void MainFrame::UpdateStatus()
    {
        m_main.statusBar->Refresh();
        // 视口平时隐藏系统光标、自己画十字光标；平移工具改用手形光标
        if (m_viewport)
            m_viewport->SetCursor(m_docManager.GetMainDocument() && m_docManager.GetMainEditor().HidesCrosshair()
                                  ? MiniGUI::CursorShape::Grab : MiniGUI::CursorShape::Hidden);
        for (auto& w : m_docWindows)
        {
            Document* shown = m_docManager.GetShownDocument(w->pane);
            w->host->SetCursor(shown && m_docManager.GetEditor(*shown).HidesCrosshair() ? MiniGUI::CursorShape::Grab : MiniGUI::CursorShape::Hidden);
        }
        UpdateAppBarVisibility();
    }

    void MainFrame::UpdateAppBarVisibility()
    {
        MiniGUI::TitleBar* bar = m_layout ? m_layout->GetTitleBar() : nullptr;
        if (!m_appBar || !m_docTabs || !bar || !m_appBar->GetContext() || !m_docTabs->GetContext())
            return;
        const MiniGUI::Rect title = bar->GetScreenBounds();
        if (m_appBar->IsVisible())
        {
            const MiniGUI::Rect r = m_appBar->GetScreenBounds();
            if (r.Width() <= 0.0f)
                return;             // 还没有布局
            m_appBarWidth    = r.Width();
            m_appBarRightGap = title.max.x - r.max.x;
        }
        // 文档标签从左边固定的位置开始，全部标签需要的宽度 + 右侧按钮放得下时才显示按钮；留一点回差，免得在临界宽度来回切换
        const bool  hasTabs = m_docTabs->IsVisible() && m_docTabs->GetTabCount() > 0;
        const float need    = m_docTabs->GetScreenBounds().min.x + (hasTabs ? m_docTabs->IdealStripWidth() : 0.0f) + m_appBarWidth + 8.0f;
        const float limit   = title.max.x - m_appBarRightGap;
        if (m_appBar->IsVisible() && need > limit)
            m_appBar->SetVisible(false);
        else if (!m_appBar->IsVisible() && need + 24.0f <= limit)
            m_appBar->SetVisible(true);
    }

    void MainFrame::RenderFrame()
    {
        if (!m_ui)
            return;
        if (m_floatHost)
            m_floatHost->Purge();       // 上一帧关闭的浮动窗口此时才销毁
        for (auto& w : m_docWindows)
            w->floatHost->Purge();
        PurgeDocWindows();
        RaiseMainForModal();
        auto ms =[](int64_t from) { return static_cast<double>(NowTicks() - from) * 1000.0 / static_cast<double>(kTicksPerSecond); };
        int64_t t = NowTicks();

        // 0. 节点图：参数或引用的图纸变了就求值，刷新绘图区预览（在视口渲染之前）
        SyncNodeGraph();

        // 1. 同步状态栏文字与读取进度（会触发布局，所以放在 Update 之前）
        UpdateStatus();
        SyncOpenProgress();
        // 视口背景跟随界面主题：浅色主题下白色实体、十字光标画成黑色
        m_docManager.GetMainViewport().SetLightBackground(!m_ui->GetTheme().IsDark());
        SyncViewCube();
        m_timing.status = ms(t);

        // 2. 布局 → 3. 按最新尺寸和相机渲染视口
        const int64_t tLayout = NowTicks();
        m_ui->Update();
        m_timing.layout1 = ms(tLayout);
        m_timing.layout  = ms(t);
        t = NowTicks();
        m_timing.viewportRendered = m_viewport->IsVisible() && m_viewport->RenderContent();
        // 视口未渲染（如起始页可见且无主图）时仍推进副编辑器渐进细分，防止 EmbedIsOpeningCompare 永不收敛
        if (!m_timing.viewportRendered && m_compareDoc && m_compareEditor && m_compareEditor->IsBuildingDisplay())
        {
            SyncCompareCamera();
            m_compareEditor->SetCursorHidden(true);
            m_compareEditor->Render();
        }
        if (m_syncGpu)
            m_platform->WaitForGpu();
        m_timing.viewport = ms(t);

        // 3.5 Editor 在渲染时更新命令提示：同步到命令行，有变化时补一次布局（没有变化时 Update 立即返回）
        t = NowTicks();
        SyncCommandLine();
        SyncDynamicInput();
        m_ui->Update();
        m_timing.layout2 = ms(t);
        m_timing.layout += m_timing.layout2;

        // 4. 界面（含视口纹理）画到窗口
        t = NowTicks();
        m_platform->BeginUiPass();
        if (m_syncGpu)
        {
            m_platform->WaitForGpu();       // 后备缓冲区要等显示器交还（垂直同步），这段等待不算界面绘制
            t = NowTicks();
        }
        m_ui->Render();
        if (m_syncGpu)
            m_platform->WaitForGpu();
        m_timing.ui = ms(t);
        t = NowTicks();
        m_platform->EndUiPass();        // 呈现；同步输入法候选窗位置
        m_timing.present = ms(t);
        ++m_frames;

        if (m_pendingInputTicks != 0)
        {
            m_latencyLast = static_cast<double>(NowTicks() - m_pendingInputTicks) * 1000.0 / static_cast<double>(kTicksPerSecond);
            m_latencyMax  = (std::max)(m_latencyMax, m_latencyLast);
            m_pendingInputTicks = 0;
        }

        // 4.5 视图切换的过渡动画、分帧生成显示：帧结束后再请求下一帧。不能在渲染中途请求——本帧结束时（UIContext::Render、
        //     WM_PAINT 的 ValidateRect）会把请求清掉，动画要等鼠标动了才继续。生成完显示后再画一帧，收起状态栏的进度
        const bool compareBusy = m_compareEditor && (m_compareEditor->IsViewTransitioning() || m_compareEditor->IsBuildingDisplay());
        Document* mainDoc = m_docManager.GetMainDocument();
        const bool mainBusy = mainDoc && (mainDoc == m_buildDoc || m_docManager.GetMainEditor().IsViewTransitioning() || m_docManager.GetMainEditor().IsBuildingDisplay());
        if (mainBusy || compareBusy)
            m_platform->Post([alive = m_alive, this]
            {
                if (!*alive)
                    return;
                if (m_viewport)
                    m_viewport->RequestRender();
                if (m_platform)
                    m_platform->RequestRedraw();
            });

        // 5. 读完的图纸在"正在生成显示"画出来之后才加入（加入后分帧生成显示）。
        //    不能在这里直接加入：绘制结束（WM_PAINT 的 ValidateRect）会清掉加入时提出的重绘请求，图纸要等鼠标动了才显示
        if (m_openDone && !m_openAddPosted)
        {
            m_openAddPosted = true;
            const uint64_t gen = m_openDone->generation;
            m_platform->Post([alive = m_alive, this, job = m_openDone, gen]
            {
                if (*alive && m_openDone == job && gen == m_openGeneration)
                    AddOpened();
            });
        }
    }
}
