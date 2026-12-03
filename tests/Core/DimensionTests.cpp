// ── 标注测试：弧长、折弯半径的测量 / 文字 / 几何，镜像，包围盒，序列化往返 ─────────
#include "Core/DimScale.h"
#include "Core/Draw/IDrawSink.hpp"
#include "Core/Entity/DimensionEntity.hpp"
#include "Core/Entity/LeaderEntity.hpp"
#include "Core/Entity/MLeaderEntity.hpp"
#include "Document/Document.h"
#include "Editor/EditorContext.h"
#include "Editor/Tools/DimensionTool.h"
#include "Editor/Tools/LeaderTool.h"
#include "Editor/Tools/MLeaderTool.h"
#include "Import/CadExchange.h"
#include "Viewport/Viewport.h"
#include "Document/Command/EntityMirror.h"
#include "Serialization/EntityIO.h"
#include "Serialization/JsonSerializer.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace MiniCAD;

namespace
{
    int g_failures = 0;

    void Check(bool ok, const char* what)
    {
        std::printf("[%s] %s\n", ok ? "通过" : "失败", what);
        if (!ok)
            ++g_failures;
    }

    bool Near(double a, double b, double eps = 1e-6) { return std::abs(a - b) <= eps; }
    bool Near(const Math::Point3& a, const Math::Point3& b, double eps = 1e-6) { return Near(a.x, b.x, eps) && Near(a.y, b.y, eps); }

    struct Seg { Math::Point3 a, b; };

    class RecordingSink : public IDrawSink
    {
    public:
        std::vector<Seg> lines;
        std::string      text;
        void DrawLine(const Math::Point3& a, const Math::Point3& b, const Math::Color4&, bool) override { lines.push_back({ a, b }); }
        void EmitMText(const Math::Point3&, const std::string& t, uint32_t, double, double, double, const Math::Color4&) override { text = t; }
    };

    RecordingSink Draw(const DimensionEntity& d)
    {
        RecordingSink s;
        d.Draw(s, false, false);
        return s;
    }

    bool HasSeg(const RecordingSink& s, const Math::Point3& a, const Math::Point3& b)
    {
        for (const auto& l : s.lines)
            if ((Near(l.a, a) && Near(l.b, b)) || (Near(l.a, b) && Near(l.b, a)))
                return true;
        return false;
    }

    std::unique_ptr<DimensionEntity> RoundTrip(const DimensionEntity& d)
    {
        JsonSerializer w;
        EntityIO::Write(w, d);
        JsonSerializer r;
        auto e = r.Parse(w.Dump()) ? EntityIO::Read(r) : nullptr;
        if (!e || !e->IsKindOf<DimensionEntity>()) return nullptr;
        return std::unique_ptr<DimensionEntity>(static_cast<DimensionEntity*>(e.release()));
    }
}

int RunDimensionTests()
{
    g_failures = 0;
    std::printf("── 标注 ──\n");
    const double s45 = std::sqrt(0.5);

    // ── 1. 弧长 ─────────────────────────────────────────────────
    {
        // 圆心原点、半径 10，从 0° 到 90° 的弧
        auto out = DimensionEntity::MakeArcLength(1, { 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 }, { 15 * s45, 15 * s45, 0 });
        Check(Near(out->Measurement(), 10.0 * Math::HalfPI), "弧长：90° 弧、半径 10，测量值 5π");

        const RecordingSink s = Draw(*out);
        Check(s.text == "\xE2\x8C\x92" "16", "弧长文字带 ⌒ 前缀，按精度取整为 16");

        // 标注弧在外侧（r=15）：尺寸界线沿径向从 10+偏移 引到 15+超出
        const DimStyle st;
        Check(HasSeg(s, { 10 + st.ExtLineOffset, 0, 0 }, { 15 + st.ExtLineExtend, 0, 0 }), "外侧标注：尺寸界线沿径向向外引出");

        auto in = DimensionEntity::MakeArcLength(2, { 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 }, { 5 * s45, 5 * s45, 0 });
        const RecordingSink si = Draw(*in);
        Check(Near(in->Measurement(), out->Measurement()) && HasSeg(si, { 10 - st.ExtLineOffset, 0, 0 }, { 5 - st.ExtLineExtend, 0, 0 }),
              "内侧标注：测量值不变，尺寸界线向内引出");

        auto reflex = DimensionEntity::MakeArcLength(3, { 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 }, { -15 * s45, -15 * s45, 0 });
        Check(Near(reflex->Measurement(), 10.0 * 1.5 * Math::PI), "标注弧点在另一侧：标注 270° 那段弧");

        // 镜像：p1→p2 的方向反转，但被测弧由标注弧点确定，测量值不变
        MirrorAxis axis{ { 0, 0, 0 }, { 0, 1, 0 } };
        MirrorEntityInPlace(*out, axis);
        Check(Near(out->Measurement(), 10.0 * Math::HalfPI), "镜像后弧长测量值不变");

        auto back = RoundTrip(*reflex);
        Check(back && back->GetType() == DimType::ArcLength && Near(back->Measurement(), reflex->Measurement()), "弧长 JSON 往返");
    }

    // ── 2. 折弯半径 ─────────────────────────────────────────────
    {
        // 真实圆心远在左侧 (-1000,0)，弧上箭头点 (100,0)，替代圆心 (60,20)，折弯在 x=90
        auto d = DimensionEntity::MakeJoggedRadius(10, { -1000, 0, 0 }, { 100, 0, 0 }, { 60, 20, 0 }, { 90, 5, 0 });
        Check(Near(d->Measurement(), 1100.0), "折弯半径：测量值为真实半径 1100");

        const RecordingSink s = Draw(*d);
        Check(s.text == "R1100", "折弯半径文字带 R 前缀");
        Check(HasSeg(s, { 60, 20, 0 }, { 70, 20, 0 }) && HasSeg(s, { 70, 20, 0 }, { 90, 0, 0 }) && HasSeg(s, { 90, 0, 0 }, { 100, 0, 0 }),
              "替代圆心 → 平行段 → 45° 折弯段 → 径向段到箭头");

        const AABB box = d->GetBoundingBox();
        Check(box.Min.x > -100.0, "包围盒不包含远处的真实圆心");

        // 折弯点被夹在替代圆心与弧之间
        auto clamp = DimensionEntity::MakeJoggedRadius(11, { -1000, 0, 0 }, { 100, 0, 0 }, { 60, 20, 0 }, { 500, 0, 0 });
        Check(Near(clamp->DimLineP1(), { 100, 0, 0 }), "折弯位置超出弧时夹到弧上");

        auto back = RoundTrip(*d);
        Check(back && back->GetType() == DimType::JoggedRadius && Near(back->Measurement(), 1100.0)
                   && Near(back->GetP2(), { 60, 20, 0 }), "折弯半径 JSON 往返");
    }

    // ── 3. 已有类型不受影响 ─────────────────────────────────────
    {
        auto ang = DimensionEntity::MakeAngular(20, { 0, 0, 0 }, { 10, 0, 0 }, { 0, 10, 0 }, { 5, 5, 0 });
        Check(Near(ang->Measurement(), Math::HalfPI) && Draw(*ang).text == "90\xC2\xB0", "角度标注：90°");
        auto rad = DimensionEntity::MakeRadius(21, { 0, 0, 0 }, { 3, 4, 0 });
        Check(Near(rad->Measurement(), 5.0) && Draw(*rad).text == "R5", "半径标注：R5");
    }

    // ── 4. 标注比例（#1307：新建标注按图纸的 $DIMSCALE 放大，读不到时按视口估算）─────────
    {
        // 4a. 纯函数
        Check(Near(DimScale::Snap(0.3), 1) && Near(DimScale::Snap(1.2), 1) && Near(DimScale::Snap(1.5), 2) && Near(DimScale::Snap(3), 2) &&
              Near(DimScale::Snap(4), 5) && Near(DimScale::Snap(8), 10) && Near(DimScale::Snap(120), 100) && Near(DimScale::Snap(160), 200) &&
              Near(DimScale::Snap(400), 500), "标注比例：取 1-2-5 序列里最近的一档，不小于 1");
        Check(Near(DimScale::Estimate(35000.0, 3.5), 100) && Near(DimScale::Estimate(200.0, 3.5), 1) &&
              Near(DimScale::Estimate(0.0, 3.5), 1) && Near(DimScale::Estimate(std::nan(""), 3.5), 1),
              "标注比例：按视口估算（35 米的视图 → 1:100；小零件图不缩小；无效输入按 1）");
        DimStyle base;
        const DimStyle scaled = DimScale::Apply(base, 100.0);
        Check(Near(scaled.TextHeight, 350.0) && Near(scaled.ArrowSize, 350.0) && Near(scaled.ExtLineExtend, 250.0) &&
              Near(scaled.ExtLineOffset, 150.0) && Near(scaled.TextGap, 100.0) && Near(scaled.BaselineSpacing, 700.0) &&
              scaled.Precision == base.Precision && scaled.Terminator == base.Terminator, "标注比例：样式里的长度量乘比例，精度与终端形式不变");
        Check(Near(DimScale::Apply(base, 0.0).TextHeight, 3.5), "标注比例：无效比例不改样式");

        // 4b. Scene：已知比例、估算、图纸空间
        {
            Document doc;
            Scene& scene = doc.GetScene();
            scene.SetDimScale(100.0);
            Check(Near(scene.NewDimStyle(10.0).TextHeight, 350.0), "Scene：已知比例 100 → 新建标注字高 350（与视口无关）");
            scene.SetDimScale(0.0);
            Check(Near(scene.NewDimStyle(35000.0).TextHeight, 350.0) && Near(scene.NewDimStyle(200.0).TextHeight, 3.5),
                  "Scene：读不到比例 → 按视口估算（大视图放大、小视图不动）");
            scene.SetDimScale(100.0);
            std::vector<DrawingLayout> layouts(1);
            DrawingLayout l; l.Name = "布局1"; l.Model = false; l.Order = 1;
            layouts.push_back(l);
            scene.SetLayouts(std::move(layouts));
            CameraState cs;
            doc.SetActiveLayout(1, cs);
            Check(Near(scene.NewDimStyle(35000.0).TextHeight, 3.5), "Scene：图纸空间里新建标注是出图尺寸，不乘比例");
        }

        // 4c. 工具：线性标注、引线、多重引线提交后字高 / 箭头已乘比例
        auto drive = [](ITool& tool, EditorContext& ctx, InputEventType type, MouseButton button, const Math::Point3& at)
        {
            ctx.event = InputEvent{};
            ctx.event.Type = type;
            ctx.event.Button = button;
            ctx.event.HasSnap = true;
            ctx.event.SnapWorld = at;
            tool.OnInput(ctx);
        };
        auto click = [&](ITool& tool, EditorContext& ctx, const Math::Point3& at) { drive(tool, ctx, InputEventType::MouseButtonDown, MouseButton::Left, at); };
        auto rightClick = [&](ITool& tool, EditorContext& ctx) { drive(tool, ctx, InputEventType::MouseButtonDown, MouseButton::Right, {}); };
        auto collect = [](Scene& scene, auto&& pick)
        {
            scene.ForEachObject([&](const Object& o) { pick(o); });
        };

        for (const bool known : { true, false })
        {
            Document doc;
            Scene& scene = doc.GetScene();
            if (known)
                scene.SetDimScale(100.0);
            Viewport viewport(800.f, 600.f);
            viewport.GetCamera().ZoomToBounds(0.0, 0.0, 50000.0, 30000.0);   // 看到约 40 米：估算出 1:100 量级
            InputEvent ev = {};
            SnapEngine snap; ConstraintEngine constraint; Picking picking; Overlay overlay;
            EditorContext ctx{ ev, scene, viewport, snap, constraint, picking, doc.GetCommandStack(), overlay };
            const std::string tag = known ? "已知比例 100：" : "读不到比例、按视口估算：";

            DimensionTool dimTool;
            click(dimTool, ctx, { 0, 0, 0 });
            click(dimTool, ctx, { 6000, 0, 0 });
            click(dimTool, ctx, { 3000, -1500, 0 });
            const DimensionEntity* dim = nullptr;
            collect(scene, [&](const Object& o) { if (auto* d = dynamic_cast<const DimensionEntity*>(&o)) dim = d; });
            const double k = dim ? dim->GetStyle().TextHeight / 3.5 : 0.0;
            Check(dim != nullptr && k >= 50.0 && Near(k, DimScale::Snap(k)) && (!known || Near(k, 100.0)) &&
                  Near(dim->GetStyle().ArrowSize, 3.5 * k), (tag + "线性标注的字高和箭头乘了比例").c_str());

            LeaderTool leaderTool;
            click(leaderTool, ctx, { 0, 0, 0 });
            click(leaderTool, ctx, { 2000, 1000, 0 });
            rightClick(leaderTool, ctx);
            const LeaderEntity* leader = nullptr;
            collect(scene, [&](const Object& o) { if (auto* d = dynamic_cast<const LeaderEntity*>(&o)) leader = d; });
            Check(leader != nullptr && Near(leader->GetTextHeight(), 3.5 * k) && Near(leader->GetStyle().ArrowSize, 3.5 * k),
                  (tag + "引线的字高和箭头乘了比例").c_str());

            MLeaderTool mleaderTool;
            click(mleaderTool, ctx, { 0, 0, 0 });
            rightClick(mleaderTool, ctx);
            click(mleaderTool, ctx, { 4000, 2000, 0 });
            const MLeaderEntity* ml = nullptr;
            collect(scene, [&](const Object& o) { if (auto* d = dynamic_cast<const MLeaderEntity*>(&o)) ml = d; });
            Check(ml != nullptr && Near(ml->GetStyle().TextHeight, 3.5 * k) && Near(ml->GetStyle().ArrowSize, 3.5 * k) &&
                  Near(ml->GetStyle().DoglegLength, 6.0 * k), (tag + "多重引线的字高、箭头和基线长度乘了比例").c_str());
        }

        // 4d. 读图：头变量 $DIMSCALE 与当前标注样式的出图尺寸；比例写回再读
        {
            Scene src;
            src.SetDimScale(100.0);
            DimStyle st; st.TextHeight = 3.0; st.ArrowSize = 2.0;
            src.SetDimBaseStyle(st);
            std::string err;
            const auto bytes = ExportCad(src, CadFileKind::Dwg, CadSaveVersion::R2018, &err);
            Scene dst;
            Check(!bytes.empty() && ImportCad(bytes, dst, &err), "标注比例：DWG 导出再导入成功");
            const auto dxf100 = ExportCad(src, CadFileKind::Dxf, CadSaveVersion::R2018, &err);
            Scene dstDxf;
            Check(!dxf100.empty() && ImportCad(dxf100, dstDxf, &err) && Near(dstDxf.GetDimScale(), 100.0) &&
                  Near(dstDxf.GetDimBaseStyle().TextHeight, 3.0),
                  "标注比例：DXF 导出再导入也写回 $DIMSCALE 与基础样式");
            Check(Near(dst.GetDimScale(), 100.0), "标注比例：$DIMSCALE 写回并读出");
            Check(Near(dst.GetDimBaseStyle().TextHeight, 3.0) && Near(dst.GetDimBaseStyle().ArrowSize, 2.0), "标注比例：基础标注样式随导出写入 DIMSTYLE 并读回");

            // 样式里箭头 / 间隙为 0 是有效值，不能在导入时被默认 3.5 / 1.0 替换
            Scene zeroArrow;
            DimStyle z; z.TextHeight = 3.0; z.ArrowSize = 0.0; z.TextGap = 0.0; z.ExtLineOffset = 0.0;
            zeroArrow.SetDimBaseStyle(z);
            zeroArrow.SetDimScale(50.0);
            const auto bytesZero = ExportCad(zeroArrow, CadFileKind::Dwg, CadSaveVersion::R2018, &err);
            Scene zeroBack;
            Check(!bytesZero.empty() && ImportCad(bytesZero, zeroBack, &err) &&
                  Near(zeroBack.GetDimBaseStyle().TextHeight, 3.0) &&
                  Near(zeroBack.GetDimBaseStyle().ArrowSize, 0.0) &&
                  Near(zeroBack.GetDimBaseStyle().TextGap, 0.0) &&
                  Near(zeroBack.GetDimBaseStyle().ExtLineOffset, 0.0),
                  "标注比例：基础样式里为 0 的箭头、间隙、界线偏移导入后仍是 0");

            // 以原图为底另存：用户改了比例，存盘后重开仍是改后的（Codex P2）
            Scene opened;
            std::shared_ptr<const CadSource> source;
            CadSaveVersion version = CadSaveVersion::R2018;
            Check(ImportCad(bytes, opened, &err, &version, &source) && source && Near(opened.GetDimScale(), 100.0), "标注比例：带原图导入");
            opened.SetDimScale(50.0);
            const auto bytes3 = ExportCad(opened, CadFileKind::Dwg, version, &err, source.get());
            Scene reopened;
            Check(!bytes3.empty() && ImportCad(bytes3, reopened, &err) && Near(reopened.GetDimScale(), 50.0),
                  "标注比例：以原图为底另存也写回改后的 $DIMSCALE");

            // 放大过的引线存盘重开，箭头 / 字高不缩回标准样式（Codex P2）
            Scene withLeader;
            DimStyle big = DimScale::Apply(DimStyle{}, 100.0);
            auto ldr = std::make_unique<LeaderEntity>(withLeader.NextObjectID(), std::vector<Math::Point3>{ { 0, 0, 0 }, { 2000, 1000, 0 } }, big);
            ldr->SetTextHeight(big.TextHeight);
            withLeader.AddEntity(std::move(ldr));
            const auto bytes4 = ExportCad(withLeader, CadFileKind::Dwg, CadSaveVersion::R2018, &err);
            Scene leaderBack;
            const LeaderEntity* lb = nullptr;
            if (!bytes4.empty() && ImportCad(bytes4, leaderBack, &err))
                leaderBack.ForEachObject([&](const Object& o) { if (auto* l = dynamic_cast<const LeaderEntity*>(&o)) lb = l; });
            Check(lb != nullptr && Near(lb->GetStyle().ArrowSize, 350.0) && Near(lb->GetStyle().TextHeight, 350.0),
                  "标注比例：放大过的引线导出再导入，样式里的箭头与字高不变");

            Scene none;
            const auto bytes2 = ExportCad(none, CadFileKind::Dwg, CadSaveVersion::R2018, &err);
            Scene dst2;
            Check(!bytes2.empty() && ImportCad(bytes2, dst2, &err) && dst2.GetDimScale() <= 0.0,
                  "标注比例：图纸没设（默认 1）→ 读不到，新建时按视口估算");

            // 明确选 1:1：存盘重开仍是 1，不会被当成「没设过」（Codex P2）
            Scene oneToOne;
            oneToOne.SetDimScale(1.0);
            const auto bytes11 = ExportCad(oneToOne, CadFileKind::Dwg, CadSaveVersion::R2018, &err);
            Scene oneBack;
            Check(!bytes11.empty() && ImportCad(bytes11, oneBack, &err) && Near(oneBack.GetDimScale(), 1.0),
                  "标注比例：明确选择 1:1，导出再导入仍是 1:1");

            // 以原图为底：100 改成 1:1，另存后仍是 1:1
            Scene from100;
            std::shared_ptr<const CadSource> source11;
            CadSaveVersion ver11 = CadSaveVersion::R2018;
            Check(ImportCad(bytes, from100, &err, &ver11, &source11) && source11 && Near(from100.GetDimScale(), 100.0),
                  "标注比例：1:1 用例的原图比例是 100");
            from100.SetDimScale(1.0);
            const auto bytes11b = ExportCad(from100, CadFileKind::Dwg, ver11, &err, source11.get());
            Scene oneBack2;
            Check(!bytes11b.empty() && ImportCad(bytes11b, oneBack2, &err) && Near(oneBack2.GetDimScale(), 1.0),
                  "标注比例：以原图为底把 100 改成 1:1，另存后仍是 1:1");

            // 以原图为底改成「自动」，另存后仍是自动，不会回到 100（Codex P2）
            Scene toAuto;
            std::shared_ptr<const CadSource> sourceAuto;
            CadSaveVersion verAuto = CadSaveVersion::R2018;
            Check(ImportCad(bytes, toAuto, &err, &verAuto, &sourceAuto) && sourceAuto, "标注比例：「自动」用例带原图导入");
            toAuto.SetDimScale(0.0);
            const auto bytesAuto = ExportCad(toAuto, CadFileKind::Dwg, verAuto, &err, sourceAuto.get());
            Scene autoBack;
            Check(!bytesAuto.empty() && ImportCad(bytesAuto, autoBack, &err) && autoBack.GetDimScale() <= 0.0,
                  "标注比例：以原图为底改成「自动」，另存后仍是自动");

            // 没有 MiniCAD 记录的旧文件：头变量恰好是 1 → 仍当没设过；非 1 仍读出（保持旧行为）
            const std::string dxfLegacy1 =
                "0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n9\n$DIMSCALE\n40\n1.0\n0\nENDSEC\n"
                "0\nSECTION\n2\nENTITIES\n0\nENDSEC\n0\nEOF\n";
            Scene legacy1;
            Check(ImportCad(std::vector<std::uint8_t>(dxfLegacy1.begin(), dxfLegacy1.end()), legacy1, &err)
                  && legacy1.GetDimScale() <= 0.0,
                  "标注比例：没有记录的旧图纸 $DIMSCALE=1，仍按「自动」");

            const std::string dxfLegacy100 =
                "0\nSECTION\n2\nHEADER\n9\n$ACADVER\n1\nAC1015\n9\n$DIMSCALE\n40\n100.0\n0\nENDSEC\n"
                "0\nSECTION\n2\nENTITIES\n0\nENDSEC\n0\nEOF\n";
            Scene legacy100;
            Check(ImportCad(std::vector<std::uint8_t>(dxfLegacy100.begin(), dxfLegacy100.end()), legacy100, &err)
                  && Near(legacy100.GetDimScale(), 100.0),
                  "标注比例：没有记录的旧图纸 $DIMSCALE=100，仍读成 100");

            // MiniCAD 以「自动」存盘后，别的软件改了 $DIMSCALE、但留下自动记录：以头变量为准
            Scene autoSrc;
            const auto dxfAuto = ExportCad(autoSrc, CadFileKind::Dxf, CadSaveVersion::R2018, &err);
            std::string dxfText(dxfAuto.begin(), dxfAuto.end());
            const auto tag = dxfText.find("$DIMSCALE");
            const auto code = tag == std::string::npos ? std::string::npos : dxfText.find("40", tag);
            // 组码 40 本身也含数字，值在它后面那一行
            const auto num = code == std::string::npos ? std::string::npos : dxfText.find_first_of("0123456789.", code + 2);
            const auto numEnd = num == std::string::npos ? std::string::npos : dxfText.find_first_not_of("0123456789.eE+-", num);
            if (num != std::string::npos)
                dxfText.replace(num, (numEnd == std::string::npos ? dxfText.size() : numEnd) - num, "100.0");
            Scene autoEdited;
            Check(!dxfAuto.empty() && tag != std::string::npos && num != std::string::npos &&
                  ImportCad(std::vector<std::uint8_t>(dxfText.begin(), dxfText.end()), autoEdited, &err) &&
                  Near(autoEdited.GetDimScale(), 100.0),
                  "标注比例：自动记录仍在、头变量已被改成 100 时，以头变量为准");
        }
    }

    // ── 5. 标注比例随原生文档存取（JSON 往返；旧文件没有这几项时读成「自动」+ 默认样式）─────
    {
        Scene a;
        a.SetDimScale(200.0);
        DimStyle st; st.TextHeight = 3.0; st.ArrowSize = 2.0; st.TextGap = 0.8;
        a.SetDimBaseStyle(st);
        JsonSerializer w;
        a.Serialize(w);
        JsonSerializer r;
        Scene b;
        Check(r.Parse(w.Dump()), "标注比例：原生文档序列化成功");
        b.Deserialize(r);
        Check(Near(b.GetDimScale(), 200.0) && Near(b.GetDimBaseStyle().TextHeight, 3.0) && Near(b.GetDimBaseStyle().ArrowSize, 2.0) &&
              Near(b.GetDimBaseStyle().TextGap, 0.8), "标注比例：存成原生文档再读回，比例与基础样式不变");

        Scene unset;
        JsonSerializer w2;
        unset.Serialize(w2);
        JsonSerializer r2;
        Scene c;
        r2.Parse(w2.Dump());
        c.Deserialize(r2);
        Check(c.GetDimScale() <= 0.0 && Near(c.GetDimBaseStyle().TextHeight, 3.5), "标注比例：没设比例的文档读回仍是「自动」");

        Scene one;
        one.SetDimScale(1.0);
        JsonSerializer w3;
        one.Serialize(w3);
        JsonSerializer r3;
        Scene oneNative;
        Check(r3.Parse(w3.Dump()), "标注比例：1:1 原生文档序列化成功");
        oneNative.Deserialize(r3);
        Check(Near(oneNative.GetDimScale(), 1.0), "标注比例：原生文档明确选择 1:1，读回仍是 1:1");
    }

    return g_failures;
}
