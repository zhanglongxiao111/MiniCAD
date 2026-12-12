#include "Import/TchBlockInsert.h"
#include "Import/CadExchange.h"
#include "Import/CadSemanticSnapshot.h"
#include "Dwg/Write/DwgBitWriter.h"
#include "Dwg/Write/DwgWriter.h"
#include "Dwg/Read/DwgReader.h"
#include "Scene/Scene.h"
#include "Core/Entity/InsertEntity.hpp"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace {
    using namespace MiniDWG;
    std::unique_ptr<UnknownEntity> Fixture(Handle block, int scaleKind = 0, int version = 4, int mode = 0)
    {
        auto e = std::make_unique<UnknownEntity>();
        e->Raw.DxfName = "TCH_BLOCK_INSERT";
        auto& raw = e->Raw.Dwg;
        raw.Version = CadVersion::AC1027;
        DwgBitWriter r(raw.Version, Codec::CodePage::Gbk);
        r.Write3BitDouble({100, 200, 0}); r.Write2Bits(static_cast<std::uint8_t>(scaleKind));
        if (scaleKind == 0) {
            r.WriteRawDouble(-2); r.WriteBitDoubleWithDefault(-2, 3); r.WriteBitDoubleWithDefault(-2, 1);
        } else if (scaleKind == 1) {
            r.WriteBitDoubleWithDefault(1, 3); r.WriteBitDoubleWithDefault(1, 1);
        } else if (scaleKind == 2) r.WriteRawDouble(2);
        r.WriteBitDouble(0.5); r.Write3BitDouble(XYZ::AxisZ()); r.WriteBit(false);
        r.WriteByte(static_cast<std::uint8_t>(version)); r.WriteByte(static_cast<std::uint8_t>(mode));
        raw.MainBits = r.PositionInBits(); raw.Main = r.Take();
        r.WriteHandle(DwgRef::HardPointer, block);
        r.WriteHandle(DwgRef::SoftPointer, kNullHandle);
        raw.HandleBits = r.PositionInBits(); raw.Handles = r.Take();
        raw.References.push_back(block);
        return e;
    }
}

int RunTchBlockInsertTests()
{
    using namespace MiniDWG;
    int failures = 0;
    auto check = [&](bool ok, const char* label) { std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label); failures += !ok; };
    MiniCAD::Tch::TchBlockInsert insert;
    for (int kind = 0; kind < 4; ++kind) {
        auto e = Fixture(0x123, kind);
        check(MiniCAD::Tch::DecodeBlockInsert(*e, insert) && insert.BlockHandle == 0x123 &&
            insert.Point.X == 100 && insert.Point.Y == 200 && insert.Rotation == 0.5 &&
            insert.XScale == (kind == 0 ? -2 : kind == 2 ? 2 : 1) &&
            insert.YScale == (kind < 2 ? 3 : kind == 2 ? 2 : 1), "INSERT prefix handles each scale encoding");
    }
    auto e = Fixture(0x123);
    for (std::size_t bits = 0; bits < e->Raw.Dwg.MainBits; ++bits) {
        const auto originalBits = e->Raw.Dwg.MainBits;
        e->Raw.Dwg.MainBits = bits;
        if (MiniCAD::Tch::DecodeBlockInsert(*e, insert)) ++failures;
        e->Raw.Dwg.MainBits = originalBits;
    }
    check(failures == 0, "every truncated prefix rejected at declared bit boundary");
    e->Raw.Dwg.Handles.clear();
    check(!MiniCAD::Tch::DecodeBlockInsert(*e, insert), "missing block handle rejected");
    e = Fixture(0x123); e->Raw.Dwg.Main.pop_back();
    check(!MiniCAD::Tch::DecodeBlockInsert(*e, insert), "truncated buffer rejected");
    check(!MiniCAD::Tch::DecodeBlockInsert(*Fixture(0x123, 0, 5), insert), "unknown custom version rejected");
    check(!MiniCAD::Tch::DecodeBlockInsert(*Fixture(0x123, 0, 4, 1), insert), "database-dependent mode rejected");

    CadDatabase db; db.SetVersion(CadVersion::AC1027); db.CreateDefaults();
    auto* block = db.CreateBlockRecord("TchTestSymbol");
    auto line = std::make_unique<Line>(); line->StartPoint = {0, 0, 0}; line->EndPoint = {10, 0, 0};
    db.AddEntity(block, std::move(line));
    DxfClass cls; cls.DxfName = "TCH_BLOCK_INSERT"; cls.CppClassName = "TDbBlockInsert";
    cls.ApplicationName = "TCH_KERNAL"; cls.ClassNumber = 500; cls.IsAnEntity = true; cls.ItemClassId = 0x1f2;
    db.Classes.push_back(cls);
    db.AddEntity(db.ModelSpace(), Fixture(block->ObjectHandle));
    DwgWriteOptions options; options.Version = CadVersion::AC1027;
    const auto bytes = WriteDwg(db, options);
    const auto decoded = ReadDwg(bytes);
    bool preserved = false;
    if (decoded) for (const auto& [handle, object] : decoded->Objects()) {
        const auto* unknown = dynamic_cast<const UnknownEntity*>(object.get());
        if (unknown && unknown->Raw.DxfName == "TCH_BLOCK_INSERT") {
            const auto expected = Fixture(block->ObjectHandle);
            preserved = unknown->Raw.Dwg.Main == expected->Raw.Dwg.Main &&
                unknown->Raw.Dwg.MainBits == expected->Raw.Dwg.MainBits;
        }
    }
    check(preserved, "MiniDWG retains custom class identity and proprietary payload");
    MiniCAD::Scene scene;
    check(!bytes.empty() && MiniCAD::ImportCad(bytes, scene) && scene.EntityCount() == 1,
        "TCH_BLOCK_INSERT full reader/import path resolves referenced block");
    int matches = 0;
    scene.ForEachObject([&](const MiniCAD::Object& object) {
        const auto* geometry = dynamic_cast<const MiniCAD::InsertEntity*>(&object);
        if (geometry && geometry->GetBlock() && geometry->GetBlock()->EntityCount() == 1 &&
            geometry->GetScale().x == -2 && geometry->GetScale().y == 3 && geometry->GetRotation() == 0.5)
            ++matches;
    });
    check(matches == 1, "block contents, reflection, nonuniform scale and rotation retained");
    for (auto kind : {MiniCAD::CadFileKind::Dwg, MiniCAD::CadFileKind::Dxf}) {
        MiniCAD::Scene restored;
        const auto saved = MiniCAD::ExportCad(scene, kind);
        check(!saved.empty() && MiniCAD::ImportCad(saved, restored) && restored.EntityCount() == 1,
            "block geometry survives export/reimport");
    }
    return failures;
}

int RunTchProxyGraphicsTests();
int RunTchProxyImportTests()
{
    using namespace MiniDWG;
    int failures = 0;
    auto check = [&](bool ok, const char* label) { std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label); failures += !ok; };
    for (const char* name : {"TCH_COLUMN", "TCH_RECT", "TCH_TEXT"}) {
        for (bool unsupported : {false, true}) {
            CadDatabase db; db.SetVersion(CadVersion::AC1027); db.CreateDefaults();
            DxfClass cls; cls.DxfName = name; cls.CppClassName = "SyntheticTchProxy";
            cls.ApplicationName = "TCH_KERNAL"; cls.ClassNumber = 500;
            cls.IsAnEntity = true; cls.ItemClassId = 0x1f2; db.Classes.push_back(cls);
            auto e = std::make_unique<UnknownEntity>(); e->Raw.DxfName = name;
            e->Raw.Dwg.Version = CadVersion::AC1027;
            e->Raw.Dwg.MainBits = 8; e->Raw.Dwg.Main = {0xff};
            DwgBitWriter proxy(CadVersion::AC1027, Codec::CodePage::Gbk);
            proxy.WriteRawLong(0); proxy.WriteRawLong(0);
            proxy.WriteRawLong(64); proxy.WriteRawLong(2);
            for (double value : {100., 200., 0., 10., 0., 0., 1.}) proxy.WriteRawDouble(value);
            if (unsupported) { proxy.WriteRawLong(8); proxy.WriteRawLong(99); }
            const auto expectedProxy = proxy.Take(); e->ProxyGraphics = expectedProxy;
            db.AddEntity(db.ModelSpace(), std::move(e));
            DwgWriteOptions options; options.Version = CadVersion::AC1027;
            const auto bytes = WriteDwg(db, options);
            const auto decoded = ReadDwg(bytes);
            bool preserved = false;
            if (decoded) for (const auto& [handle, object] : decoded->Objects()) {
                const auto* unknown = dynamic_cast<const UnknownEntity*>(object.get());
                if (unknown && unknown->Raw.DxfName == name)
                    preserved = unknown->Raw.Dwg.Main == std::vector<std::uint8_t>{0xff} &&
                        unknown->ProxyGraphics == expectedProxy;
            }
            check(preserved, "opaque native data and proxy stream survive DWG reader/writer");
            MiniCAD::Scene scene;
            check(!bytes.empty() && MiniCAD::ImportCad(bytes, scene) && scene.EntityCount() == 1,
                unsupported ? "unknown proxy record is skipped, the circle before it still imports" :
                    "TCH class without native decoder imports proxy through full DWG path");
            int matches = 0;
            scene.ForEachObject([&](const MiniCAD::Object& object) {
                const auto* geometry = dynamic_cast<const MiniCAD::InsertEntity*>(&object);
                if (geometry && geometry->GetBlock() && geometry->GetBlock()->EntityCount() == 1) ++matches;
            });
            check(matches == 1, "proxy primitive resolves inside generated scene block");
            for (auto kind : {MiniCAD::CadFileKind::Dwg, MiniCAD::CadFileKind::Dxf}) {
                MiniCAD::Scene restored;
                const auto saved = MiniCAD::ExportCad(scene, kind);
                check(!saved.empty() && MiniCAD::ImportCad(saved, restored) && restored.EntityCount() == 1,
                    "proxy preview geometry survives export/reimport");
            }
        }
    }
    return failures;
}
int RunTableImportTests()
{
    using namespace MiniDWG;
    int failures = 0;
    auto check = [&](bool ok, const char* label) { std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label); failures += !ok; };

    auto makeTableProxy = [](double tx, double ty)
    {
        std::vector<std::uint8_t> data(8, 0);
        auto u32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) data.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
        auto f64 = [&](double v) { std::uint64_t b = 0; std::memcpy(&b, &v, 8); for (int i = 0; i < 8; ++i) data.push_back(static_cast<std::uint8_t>(b >> (8 * i))); };
        auto rec = [&](std::uint32_t type, const std::vector<std::uint8_t>& payload)
        {
            u32(static_cast<std::uint32_t>(payload.size() + 8));
            u32(type);
            data.insert(data.end(), payload.begin(), payload.end());
        };
        // type 29: 平移矩阵 (tx, ty, 0)
        {
            std::vector<std::uint8_t> m;
            auto pf = [&](double v) { std::uint64_t b = 0; std::memcpy(&b, &v, 8); for (int i = 0; i < 8; ++i) m.push_back(static_cast<std::uint8_t>(b >> (8 * i))); };
            const double mat[16] = {1,0,0,tx, 0,1,0,ty, 0,0,1,0, 0,0,0,1};
            for (double v : mat) pf(v);
            rec(29, m);
        }
        // type 32: 2 点多段线 (0,0)-(50,0), normal=(0,0,1)
        {
            std::vector<std::uint8_t> p;
            auto pu = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) p.push_back(static_cast<std::uint8_t>(v >> (8 * i))); };
            auto pf = [&](double v) { std::uint64_t b = 0; std::memcpy(&b, &v, 8); for (int i = 0; i < 8; ++i) p.push_back(static_cast<std::uint8_t>(b >> (8 * i))); };
            pu(2);
            pf(0); pf(0); pf(0);
            pf(50); pf(0); pf(0);
            pf(0); pf(0); pf(1);
            rec(32, p);
        }
        // type 31: 出栈
        rec(31, {});
        return data;
    };

    auto makeTableEntity = [&](Handle blockHandle, const XYZ& pos, const std::vector<std::uint8_t>& proxy)
    {
        auto t = std::make_unique<TableEntity>();
        t->Raw.DxfName = "ACAD_TABLE";
        t->Raw.Dwg.Version = CadVersion::AC1024;
        t->InsertPoint = pos;
        t->BlockHandle = blockHandle;
        t->ProxyGraphics = proxy;

        DwgBitWriter mainW(CadVersion::AC1024, Codec::CodePage::Gbk);
        mainW.Write3BitDouble(pos);
        mainW.Write2Bits(3);   // 单位缩放 (1, 1, 1)
        mainW.WriteBitDouble(0.0);
        mainW.Write3BitDouble(XYZ::AxisZ());
        t->Raw.Dwg.MainBits = mainW.PositionInBits();
        t->Raw.Dwg.Main = mainW.Take();

        DwgBitWriter handleW(CadVersion::AC1024, Codec::CodePage::Gbk);
        handleW.WriteHandle(DwgRef::HardPointer, blockHandle);
        t->Raw.Dwg.HandleBits = handleW.PositionInBits();
        t->Raw.Dwg.Handles = handleW.Take();
        if (blockHandle != kNullHandle) t->Raw.Dwg.References.push_back(blockHandle);
        return t;
    };

    // 1) 带有效 *T 匿名块 + type 29/31 代理图形的 ACAD_TABLE：必须优先走匿名块，不落入代理诊断，不被降级截胡
    {
        CadDatabase db; db.SetVersion(CadVersion::AC1024); db.CreateDefaults();
        auto* tblBlock = db.CreateBlockRecord("*T1");
        auto border = std::make_unique<Line>(); border->StartPoint = {0, 0, 0}; border->EndPoint = {100, 0, 0};
        db.AddEntity(tblBlock, std::move(border));
        auto cellText = std::make_unique<MText>(); cellText->InsertPoint = {10, -10, 0}; cellText->Height = 5; cellText->Value = "Cell";
        db.AddEntity(tblBlock, std::move(cellText));

        DxfClass cls; cls.DxfName = "ACAD_TABLE"; cls.CppClassName = "AcDbTable";
        cls.ApplicationName = "ObjectDBX Classes"; cls.ClassNumber = 500; cls.IsAnEntity = true; cls.ItemClassId = 0x1f2;
        db.Classes.push_back(cls);
        db.AddEntity(db.ModelSpace(), makeTableEntity(tblBlock->ObjectHandle, {500, 600, 0}, makeTableProxy(500, 600)));

        DwgWriteOptions opt; opt.Version = CadVersion::AC1024;
        const auto bytes = WriteDwg(db, opt);
        MiniCAD::Scene scene;
        MiniCAD::CadSemanticSnapshot semantic;
        const bool ok = !bytes.empty() && MiniCAD::ImportCad(bytes, scene, nullptr, nullptr, nullptr, nullptr, {}, &semantic);
        const MiniCAD::InsertEntity* ins = nullptr;
        scene.ForEachObject([&](const MiniCAD::Object& obj) {
            if (auto* p = dynamic_cast<const MiniCAD::InsertEntity*>(&obj)) ins = p;
        });
        check(ok && scene.EntityCount() == 1 && ins != nullptr &&
            ins->GetBlock() != nullptr && ins->GetBlock()->GetName() == "*T1" &&
            ins->GetBlock()->EntityCount() == 2 &&
            std::abs(ins->GetPosition().x - 500.0) < 1e-6 && std::abs(ins->GetPosition().y - 600.0) < 1e-6,
            "ACAD_TABLE with *T block prefers native anonymous block over proxy graphics");
        check(semantic.Diagnostics.empty(),
            "ACAD_TABLE with *T block emits zero proxy/skip diagnostics");
    }

    // 2) 缺失 *T 匿名块但携带 type 29/31 代理图形的 ACAD_TABLE：通过代理图形恢复正确世界坐标
    {
        CadDatabase db; db.SetVersion(CadVersion::AC1024); db.CreateDefaults();
        DxfClass cls; cls.DxfName = "ACAD_TABLE"; cls.CppClassName = "AcDbTable";
        cls.ApplicationName = "ObjectDBX Classes"; cls.ClassNumber = 500; cls.IsAnEntity = true; cls.ItemClassId = 0x1f2;
        db.Classes.push_back(cls);
        db.AddEntity(db.ModelSpace(), makeTableEntity(kNullHandle, {700, 800, 0}, makeTableProxy(700, 800)));

        DwgWriteOptions opt; opt.Version = CadVersion::AC1024;
        const auto bytes = WriteDwg(db, opt);
        MiniCAD::Scene scene;
        MiniCAD::CadSemanticSnapshot semantic;
        const bool ok = !bytes.empty() && MiniCAD::ImportCad(bytes, scene, nullptr, nullptr, nullptr, nullptr, {}, &semantic);
        MiniCAD::AABB box = MiniCAD::AABB::Empty();
        const bool hasBox = scene.GetExtents(box);
        check(ok && scene.EntityCount() == 1 && hasBox &&
            std::abs(box.Min.x - 700.0) < 1e-6 && std::abs(box.Max.x - 750.0) < 1e-6 &&
            std::abs(box.Min.y - 800.0) < 1e-6 && std::abs(box.Max.y - 800.0) < 1e-6,
            "ACAD_TABLE without *T block falls back to transformed type 29/31 proxy graphics");
        check(semantic.Diagnostics.empty(),
            "ACAD_TABLE recovered via proxy graphics emits zero failure/skip diagnostics");
    }

    return failures;
}
int main() { return RunTchBlockInsertTests() + RunTchProxyGraphicsTests() + RunTchProxyImportTests() + RunTableImportTests() ? 1 : 0; }
