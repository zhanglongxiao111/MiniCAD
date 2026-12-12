// ── OLE 对象（OLE2FRAME）、复杂线型、文字样式导入与延迟虚线相位测试 ─────────────────────
// 测哪些：
//   · Core/Ole/OleObject：OLE2FRAME 头（版本 0x5581 + 四个角点）、图像路径 "ole:<哈希>"、DIB 解码（合成数据，不依赖图纸）
//   · DrawContext::LayPattern 的起点相位：布局页视口裁掉一段延迟虚线的前半段后，后半段从原相位接着铺
//   · OleFrameEntity 经 JSON 往返（数据 base64）
//   · 总平面样图 B（用户图纸，不在版本库里，没有就跳过）：
//       5 个 OLE2FRAME 导入为图纸空间的 OleFrameEntity，能从复合文档取出 WMF / EMF 展示图；
//       文字样式表没有 "_W70" 之类的派生样式、预置的 Simplex 被删、GB2312 / Standard 按图纸的参数；
//       含形的线型 1161 保留 0 长度的形段与 1.6 的间隔（以前整条线消失）；$PSLTSCALE = 0
#include "Core/Ole/OleObject.h"
#ifdef _WIN32
#include "Core/Ole/OleRasterizerWin32.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include "Core/Entity/OleFrameEntity.hpp"
#include "Core/Entity/ViewportEntity.hpp"
#include "Core/Entity/BlockEntity.hpp"
#include "Core/Entity/LineEntity.hpp"
#include "Document/Document.h"
#include "Document/DrawContext.hpp"
#include "Scene/Scene.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

using namespace MiniCAD;

namespace
{
    int g_failures = 0;
    void Check(bool ok, const char* what)
    {
        std::printf("[%s] %s\n", ok ? "通过" : "失败", what);
        if (!ok) ++g_failures;
    }
    bool Near(double a, double b, double eps = 1e-6) { return std::abs(a - b) < eps; }

    void PutDouble(std::vector<uint8_t>& v, double d)
    {
        uint8_t b[8];
        std::memcpy(b, &d, 8);
        v.insert(v.end(), b, b + 8);
    }
    void PutU32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 0; i < 4; ++i) v.push_back(static_cast<uint8_t>(x >> (8 * i))); }
    void PutU16(std::vector<uint8_t>& v, uint16_t x) { v.push_back(static_cast<uint8_t>(x)); v.push_back(static_cast<uint8_t>(x >> 8)); }

    // AutoCAD 的 OLE2FRAME 头：版本（0x5580 模型空间 / 0x5581 图纸空间）+ 四个角点（左上、右上、右下、左下）+ 30 字节（末尾 4 字节是复合文档长度）
    std::vector<uint8_t> MakeFrameHeader(double x0, double y0, double x1, double y1, uint16_t magic = 0x5581, uint32_t cfbSize = 0)
    {
        std::vector<uint8_t> v;
        PutU16(v, magic);
        const double pts[4][2] = { { x0, y1 }, { x1, y1 }, { x1, y0 }, { x0, y0 } };
        for (const auto& p : pts) { PutDouble(v, p[0]); PutDouble(v, p[1]); PutDouble(v, 0.0); }
        v.insert(v.end(), 26, 0);
        PutU32(v, cfbSize);
        return v;
    }

    // 构造一个最小合法 MS-CFB v3 复合文档（512 字节扇区，大流直存普通扇区，>= 4096 字节），内含单个指定名称的流
    std::vector<uint8_t> MakeSingleStreamCfb(const std::u16string& streamName, const std::vector<uint8_t>& streamData)
    {
        // 扇区 0：FAT，扇区 1：目录，扇区 2..2+dataSectors-1：流数据（至少 8 扇区 >= 4096 以避免走小流）
        const size_t dataSectors = std::max<size_t>(8, (streamData.size() + 511) / 512);
        const size_t totalSectors = 2 + dataSectors;
        std::vector<uint8_t> cfb(512 + totalSectors * 512, 0);
        auto setU16 = [&](size_t off, uint16_t val) { cfb[off] = static_cast<uint8_t>(val); cfb[off + 1] = static_cast<uint8_t>(val >> 8); };
        auto setU32 = [&](size_t off, uint32_t val) {
            for (int i = 0; i < 4; ++i) cfb[off + i] = static_cast<uint8_t>(val >> (8 * i));
        };
        const uint8_t sig[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
        std::memcpy(cfb.data(), sig, 8);
        setU16(0x18, 0x003E);
        setU16(0x1A, 0x0003);   // version 3
        setU16(0x1C, 0xFFFE);   // little endian
        setU16(0x1E, 9);        // sector shift = 512
        setU16(0x20, 6);        // mini sector shift = 64
        setU32(0x2C, 1);        // 1 FAT sector
        setU32(0x30, 1);        // dir start = sector 1
        setU32(0x38, 4096);     // mini cutoff
        setU32(0x3C, 0xFFFFFFFEu); // no mini FAT
        setU32(0x44, 0xFFFFFFFEu); // no DIFAT chain
        setU32(0x48, 0);
        setU32(0x4C, 0);        // FAT[0] = sector 0
        for (size_t i = 1; i < 109; ++i) setU32(0x4C + i * 4, 0xFFFFFFFFu);

        // 扇区 0：FAT 表
        const size_t fatOff = 512;
        for (size_t i = 0; i < 128; ++i) setU32(fatOff + i * 4, 0xFFFFFFFFu);
        setU32(fatOff + 0 * 4, 0xFFFFFFFDu); // FAT sector
        setU32(fatOff + 1 * 4, 0xFFFFFFFEu); // Dir sector end
        for (size_t s = 0; s < dataSectors; ++s)
        {
            const uint32_t next = (s + 1 < dataSectors) ? static_cast<uint32_t>(2 + s + 1) : 0xFFFFFFFEu;
            setU32(fatOff + (2 + s) * 4, next);
        }

        // 扇区 1：目录（entry 0 = Root Entry，entry 1 = 流）
        const size_t dirOff = 512 + 512;
        auto writeDirEntry = [&](size_t idx, const std::u16string& name, uint8_t type, uint32_t startSec, uint32_t sz) {
            const size_t e = dirOff + idx * 128;
            for (size_t i = 0; i < name.size() && i < 31; ++i) setU16(e + i * 2, static_cast<uint16_t>(name[i]));
            setU16(e + 0x40, static_cast<uint16_t>((name.size() + 1) * 2));
            cfb[e + 0x42] = type;
            cfb[e + 0x43] = 1; // black
            setU32(e + 0x44, 0xFFFFFFFFu);
            setU32(e + 0x48, 0xFFFFFFFFu);
            setU32(e + 0x4C, idx == 0 ? 1u : 0xFFFFFFFFu);
            setU32(e + 0x74, startSec);
            setU32(e + 0x78, sz);
        };
        writeDirEntry(0, u"Root Entry", 5, 0xFFFFFFFEu, 0);
        writeDirEntry(1, streamName, 2, 2, static_cast<uint32_t>(streamData.size()));

        // 扇区 2..：流数据
        std::memcpy(cfb.data() + 512 + 2 * 512, streamData.data(), streamData.size());
        return cfb;
    }

    // 构造 24 位 BMP（14 字节 BITMAPFILEHEADER + 40 字节 BITMAPINFOHEADER + 像素），带填充使总大小 >= 4096 字节便于走普通流
    std::vector<uint8_t> MakeTestBmp24(int w, int h, uint8_t r, uint8_t g, uint8_t b)
    {
        const size_t stride = ((static_cast<size_t>(w) * 24 + 31) / 32) * 4;
        const size_t pixelBytes = stride * static_cast<size_t>(h);
        const size_t total = 14 + 40 + pixelBytes;
        std::vector<uint8_t> bmp;
        bmp.reserve(total);
        bmp.push_back('B'); bmp.push_back('M');
        PutU32(bmp, static_cast<uint32_t>(total));
        PutU16(bmp, 0); PutU16(bmp, 0);
        PutU32(bmp, 54);
        PutU32(bmp, 40); PutU32(bmp, static_cast<uint32_t>(w)); PutU32(bmp, static_cast<uint32_t>(h));
        PutU16(bmp, 1); PutU16(bmp, 24); PutU32(bmp, 0);
        PutU32(bmp, static_cast<uint32_t>(pixelBytes));
        PutU32(bmp, 0); PutU32(bmp, 0); PutU32(bmp, 0); PutU32(bmp, 0);
        for (int y = 0; y < h; ++y)
        {
            for (int x = 0; x < w; ++x)
            {
                bmp.push_back(b); bmp.push_back(g); bmp.push_back(r);
            }
            for (size_t pad = static_cast<size_t>(w) * 3; pad < stride; ++pad)
                bmp.push_back(0);
        }
        return bmp;
    }

    void TestFrameHeader()
    {
        const std::vector<uint8_t> data = MakeFrameHeader(10, -30, 50, -20);
        Ole::Frame f;
        Check(Ole::ParseFrame(data, f), "OLE2FRAME 头：解析成功");
        Check(Near(f.Corners[0].x, 10) && Near(f.Corners[0].y, -20) && Near(f.Corners[2].x, 50) && Near(f.Corners[2].y, -30),
              "OLE2FRAME 头：四个角点（左上 / 右下）");
        Check(f.CompoundOffset == 128 && f.CompoundSize == 0, "OLE2FRAME 头：复合文档起点 128、长度 0");
        Ole::Presentation pres;
        Check(!Ole::ExtractPresentation(data, pres), "没有复合文档：取不到展示图");

        // 0x5580 模型空间 OLE2FRAME 头：128 字节结构与 0x5581 一致，不得回落成 (0,0)
        const std::vector<uint8_t> bmp = MakeTestBmp24(48, 32, 220, 40, 20);
        const std::vector<uint8_t> cfb = MakeSingleStreamCfb(u"CONTENTS", bmp);
        std::vector<uint8_t> data5580 = MakeFrameHeader(338311.87, -150684.29, 365251.54, -146155.50, 0x5580, static_cast<uint32_t>(cfb.size()));
        data5580.insert(data5580.end(), cfb.begin(), cfb.end());
        Ole::Frame f80;
        Check(Ole::ParseFrame(data5580, f80), "OLE2FRAME 0x5580 头：解析成功");
        Check(Near(f80.Corners[0].x, 338311.87, 1e-2) && Near(f80.Corners[0].y, -146155.50, 1e-2)
              && Near(f80.Corners[2].x, 365251.54, 1e-2) && Near(f80.Corners[2].y, -150684.29, 1e-2),
              "OLE2FRAME 0x5580 头：保留模型空间真实四角（不清零）");
        Check(f80.CompoundOffset == 128 && f80.CompoundSize == cfb.size(), "OLE2FRAME 0x5580 头：复合文档起点与长度一致");

        // Paint.Picture CONTENTS 流的 24 位 BMP：无 OlePres000 时回退剥离 14 字节 BMP 文件头解出 DIB
        Ole::Presentation presBmp;
        Check(Ole::ExtractPresentation(data5580, presBmp) && presBmp.Format == Ole::PictureFormat::Dib,
              "OLE2FRAME CONTENTS BMP：成功提取为 DIB 展示图");
        auto dibImg = Ole::DecodeDib(presBmp.Data, 42);
        Check(dibImg && dibImg->Width == 48 && dibImg->Height == 32
              && dibImg->Rgba[0] == 220 && dibImg->Rgba[1] == 40 && dibImg->Rgba[2] == 20 && dibImg->Rgba[3] == 255,
              "OLE2FRAME CONTENTS BMP：经 DecodeDib 解出正确尺寸与 RGB 像素");

        const uint64_t key = Ole::HashData(data);
        uint64_t parsed = 0;
        Check(key != 0 && Ole::ParseImagePath(Ole::ImagePath(key), parsed) && parsed == key, "图像路径 ole:<哈希> 往返");
        Check(!Ole::ParseImagePath("ole:xyz", parsed) && !Ole::ParseImagePath("a.png", parsed), "非 OLE 路径不解析");

        // 16 位小写十六进制键严格契约（[0-9a-f]{16}）
        const std::string hex = Ole::FormatKeyHex(key);
        uint64_t parsedHex = 0;
        Check(hex.size() == 16 && Ole::ParseKeyHex(hex, parsedHex) && parsedHex == key, "FormatKeyHex/ParseKeyHex 16 位小写往返");
        Check(!Ole::ParseKeyHex("0000000000000000", parsedHex)
              && !Ole::ParseKeyHex("0123456789ABCDEF", parsedHex)
              && !Ole::ParseKeyHex("0123456789abcde", parsedHex)
              && !Ole::ParseKeyHex("../0123456789abc", parsedHex),
              "ParseKeyHex 严格拒绝全零、大写、短串与路径字符");

        // EncodePresentationStream / DecodePresentationBytes 往返与多格式自动识别
        Ole::Presentation bmpDecoded;
        Check(Ole::DecodePresentationBytes(bmp, bmpDecoded) && bmpDecoded.Format == Ole::PictureFormat::Dib,
              "DecodePresentationBytes 直接识别 24 位 BMP 文件");
        Ole::Presentation cfbDecoded;
        Check(Ole::DecodePresentationBytes(data5580, cfbDecoded) && cfbDecoded.Format == Ole::PictureFormat::Dib,
              "DecodePresentationBytes 直接识别 0x5580 OLE2FRAME");
        const std::vector<uint8_t> encodedStream = Ole::EncodePresentationStream(presBmp);
        Ole::Presentation streamDecoded;
        Check(!encodedStream.empty() && Ole::DecodePresentationBytes(encodedStream, streamDecoded)
              && streamDecoded.Format == Ole::PictureFormat::Dib && streamDecoded.Data == presBmp.Data,
              "EncodePresentationStream / DecodePresentationBytes DIB 往返");
    }

#ifdef _WIN32
    void TestWin32MetafileRasterizer()
    {
        // 用 GDI 现绘一张 200x100 (0.01mm: 2000x1000) 的合成 EMF（内含一个红色实心矩形），测解码与光栅化闭环
        RECT frame = { 0, 0, 2000, 1000 };
        HDC ref = GetDC(nullptr);
        HDC emfdc = CreateEnhMetaFileW(ref, nullptr, &frame, nullptr);
        ReleaseDC(nullptr, ref);
        Check(emfdc != nullptr, "Win32 GDI：创建合成 EMF 设备上下文");
        if (!emfdc)
            return;

        HBRUSH redBrush = CreateSolidBrush(RGB(220, 30, 30));
        RECT box = { 10, 10, 90, 40 };
        FillRect(emfdc, &box, redBrush);
        DeleteObject(redBrush);
        HENHMETAFILE hemf = CloseEnhMetaFile(emfdc);
        Check(hemf != nullptr, "Win32 GDI：关闭合成 EMF");
        if (!hemf)
            return;

        const UINT emfBytes = GetEnhMetaFileBits(hemf, 0, nullptr);
        std::vector<uint8_t> emfData(emfBytes);
        GetEnhMetaFileBits(hemf, emfBytes, emfData.data());

        // 也转出一份等价 WMF 字节测 WMF 路径 + EncodePresentationStream 保留物理尺寸
        HDC ref2 = GetDC(nullptr);
        const UINT wmfBytes = GetWinMetaFileBits(hemf, 0, nullptr, MM_ANISOTROPIC, ref2);
        std::vector<uint8_t> wmfData(wmfBytes);
        if (wmfBytes > 0)
            GetWinMetaFileBits(hemf, wmfBytes, wmfData.data(), MM_ANISOTROPIC, ref2);
        ReleaseDC(nullptr, ref2);
        DeleteEnhMetaFile(hemf);

        Ole::Presentation emfPres;
        Check(Ole::DecodePresentationBytes(emfData, emfPres) && emfPres.Format == Ole::PictureFormat::Emf,
              "DecodePresentationBytes 识别原始 EMF");
        auto emfImg = Ole::RasterizeMetafileWin32(emfPres, 200);
        bool emfHasRed = false;
        if (emfImg)
        {
            for (size_t i = 0; i + 3 < emfImg->Rgba.size(); i += 4)
            {
                if (emfImg->Rgba[i] > 180 && emfImg->Rgba[i + 1] < 80 && emfImg->Rgba[i + 2] < 80)
                {
                    emfHasRed = true;
                    break;
                }
            }
        }
        Check(emfImg && emfImg->Width == 200 && emfImg->Height >= 90 && emfImg->Height <= 110 && emfHasRed,
              "RasterizeMetafileWin32：EMF 光栅化比例正确且含红色矩形像素");

        if (!wmfData.empty())
        {
            Ole::Presentation wmfPres;
            wmfPres.Format = Ole::PictureFormat::Wmf;
            wmfPres.Data = wmfData;
            wmfPres.WidthHimetric = 2000;
            wmfPres.HeightHimetric = 1000;
            const std::vector<uint8_t> wrapped = Ole::EncodePresentationStream(wmfPres);
            Ole::Presentation unwrapped;
            Check(Ole::DecodePresentationBytes(wrapped, unwrapped)
                  && unwrapped.Format == Ole::PictureFormat::Wmf
                  && unwrapped.WidthHimetric == 2000 && unwrapped.HeightHimetric == 1000,
                  "EncodePresentationStream / DecodePresentationBytes 保留 WMF 0.01mm 物理尺寸");
            auto wmfImg = Ole::RasterizeMetafileWin32(unwrapped, 200);
            bool wmfHasRed = false;
            if (wmfImg)
            {
                for (size_t i = 0; i + 3 < wmfImg->Rgba.size(); i += 4)
                {
                    if (wmfImg->Rgba[i] > 180 && wmfImg->Rgba[i + 1] < 80 && wmfImg->Rgba[i + 2] < 80)
                    {
                        wmfHasRed = true;
                        break;
                    }
                }
            }
            Check(wmfImg && wmfImg->Width == 200 && wmfImg->Height >= 90 && wmfImg->Height <= 110 && wmfHasRed,
                  "RasterizeMetafileWin32：WMF 经展示流光栅化比例正确且含红色像素");
        }
    }
#endif

    void TestDib()
    {
        // 2×2 的 24 位 DIB（自下而上，行按 4 字节对齐）：下行 红、绿，上行 蓝、白
        std::vector<uint8_t> dib;
        PutU32(dib, 40); PutU32(dib, 2); PutU32(dib, 2); PutU16(dib, 1); PutU16(dib, 24); PutU32(dib, 0);
        PutU32(dib, 0); PutU32(dib, 0); PutU32(dib, 0); PutU32(dib, 0); PutU32(dib, 0);
        const uint8_t bottom[8] = { 0, 0, 255, 0, 255, 0, 0, 0 };     // BGR：红、绿 + 2 字节填充
        const uint8_t top[8]    = { 255, 0, 0, 255, 255, 255, 0, 0 };  // 蓝、白
        dib.insert(dib.end(), bottom, bottom + 8);
        dib.insert(dib.end(), top, top + 8);
        auto img = Ole::DecodeDib(dib, 7);
        Check(img && img->Width == 2 && img->Height == 2 && img->Key == 7, "DIB 解码：尺寸与键");
        if (img)
        {
            const auto& p = img->Rgba;
            Check(p[0] == 0 && p[1] == 0 && p[2] == 255 && p[3] == 255, "DIB 解码：第一行第一个像素是蓝（自下而上翻转）");
            Check(p[8] == 255 && p[9] == 0 && p[10] == 0, "DIB 解码：第二行第一个像素是红");
        }
        std::vector<uint8_t> bad(dib.begin(), dib.begin() + 30);
        Check(Ole::DecodeDib(bad, 1) == nullptr, "DIB 解码：数据不完整返回空");
    }

    // UTF-8 文字 ↔ 路径：窄字符串直接构造 path 会按系统代码页解释（英文系统遇到中文抛异常），
    // 反过来 path::string() 也一样 —— 见 AGENTS.md「路径与编码」
    std::filesystem::path Utf8Path(const char* utf8)
    {
        return std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(utf8)));
    }

    std::string Utf8Name(const std::filesystem::path& p)
    {
        const std::u8string u8 = p.u8string();
        return std::string(u8.begin(), u8.end());
    }

    // 沿 (0,0)→(10,0) 按 dash 2 / gap 2 铺，返回实段的起止 x
    std::vector<std::pair<double, double>> Lay(double startOffset)
    {
        LineTypeRecord rec;
        rec.Name = "T";
        rec.Pattern = { 2.0, -2.0 };
        rec.PatternLength = 4.0;
        std::vector<std::pair<double, double>> segs;
        DrawContext::LayPattern({ 0, 0, 0 }, { 10, 0, 0 }, rec, 1.0, 0.0,
                                [&](const Math::Point3& a, const Math::Point3& b) { segs.emplace_back(a.x, b.x); },
                                [](const Math::Point3&) {}, startOffset);
        return segs;
    }

    void TestLayPatternPhase()
    {
        auto s0 = Lay(0.0);
        Check(s0.size() == 3 && Near(s0[0].first, 0) && Near(s0[0].second, 2) && Near(s0[2].first, 8) && Near(s0[2].second, 10),
              "LayPattern 相位 0：[0,2] [4,6] [8,10]");
        auto s1 = Lay(1.0);
        Check(s1.size() == 3 && Near(s1[0].first, 0) && Near(s1[0].second, 1) && Near(s1[1].first, 3) && Near(s1[1].second, 5) &&
              Near(s1[2].first, 7) && Near(s1[2].second, 9),
              "LayPattern 相位 1：首段只剩 1，之后 [3,5] [7,9]");
        auto s3 = Lay(3.0);
        Check(s3.size() == 3 && Near(s3[0].first, 1) && Near(s3[0].second, 3) && Near(s3[2].first, 9) && Near(s3[2].second, 10),
              "LayPattern 相位 3：起点落在间隔里，首段从 1 开始");
        auto s5 = Lay(5.0);
        Check(s5.size() == s1.size() && Near(s5[0].second, s1[0].second), "LayPattern 相位 5 与相位 1 相同（对周期取模）");
        // 与裁剪的配合：整条 (-3,0)→(10,0) 的相位 0 铺法，裁掉前 3 后等于从 0 起、相位 3 的铺法
        LineTypeRecord rec;
        rec.Pattern = { 2.0, -2.0 };
        rec.PatternLength = 4.0;
        std::vector<double> full;
        DrawContext::LayPattern({ -3, 0, 0 }, { 10, 0, 0 }, rec, 1.0, 0.0,
                                [&](const Math::Point3& a, const Math::Point3& b) { if (b.x > 0) full.push_back(std::max(a.x, 0.0)); },
                                [](const Math::Point3&) {});
        Check(full.size() == s3.size() && Near(full[0], s3[0].first) && Near(full[1], s3[1].first), "裁剪后按相位接着铺与整条铺的结果一致");
    }

    void TestJsonRoundTrip()
    {
        Document doc;
        auto& scene = doc.GetScene();
        auto e = std::make_unique<OleFrameEntity>(scene.NextObjectID(), Math::Point3{ 0, 0, 0 }, Math::Point3{ 4, 0, 0 },
                                                  Math::Point3{ 4, 3, 0 }, Math::Point3{ 0, 3, 0 });
        auto data = std::make_shared<const std::vector<uint8_t>>(MakeFrameHeader(0, 0, 4, 3));
        e->SetData(data);
        e->SetOleType(3);
        const uint64_t key = e->GetDataKey();
        scene.AddEntity(std::move(e));

        const std::string path = Utf8Name(std::filesystem::current_path() / "ole_roundtrip.json");
        Check(doc.SaveAs(path), "OLE 对象写 JSON");
        Document back;
        std::string err;
        Check(back.LoadFromFile(path, &err), "OLE 对象读 JSON");
        const OleFrameEntity* found = nullptr;
        back.GetScene().ForEachObject([&](const Object& o) { if (!found) found = dynamic_cast<const OleFrameEntity*>(&o); });
        Check(found != nullptr, "读回的是 OleFrameEntity");
        if (found)
        {
            Check(found->GetData() && *found->GetData() == *data && found->GetDataKey() == key, "数据与哈希一致");
            Check(found->GetOleType() == 3 && Near(found->GetRectangle().P3.x, 4) && Near(found->GetRectangle().P3.y, 3), "类型与顶点一致");
            Check(Ole::DataStore::Instance().Get(key) != nullptr, "读回后数据已登记（Editor 据此光栅化）");
        }
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    // 视口：DCS 视图中心按目标点换算；冻结图层随 JSON 往返
    void TestViewportFrozenLayers()
    {
        std::printf("-- 视口：目标点与冻结图层\n");
        ViewportEntity vp(1, Math::Point3{ 100, 50, 0 }, 200, 100);
        vp.SetViewCenterDcs(Math::Point3{ -80, -5, 0 }, 0.0, Math::Point3{ 64000, 86000, 0 });
        Check(Near(vp.GetViewCenter().x, 63920) && Near(vp.GetViewCenter().y, 85995), "视图中心 = 目标点 + DCS 偏移");
        vp.SetFrozenLayers({ 7, 3, 7 });
        Check(vp.GetFrozenLayers().size() == 2 && vp.IsLayerFrozen(3) && vp.IsLayerFrozen(7) && !vp.IsLayerFrozen(1), "冻结图层去重，查询正确");
        auto clone = vp.Clone(2);
        Check(static_cast<ViewportEntity*>(clone.get())->IsLayerFrozen(7), "克隆带着冻结图层");

        Document doc;
        auto& scene = doc.GetScene();
        auto e = std::make_unique<ViewportEntity>(scene.NextObjectID(), Math::Point3{ 100, 50, 0 }, 200, 100);
        e->SetViewCenter(Math::Point3{ 500, 600, 0 });
        e->SetViewHeight(1000);
        e->SetFrozenLayers({ 5, 9 });
        scene.AddEntity(std::move(e));
        const std::string path = Utf8Name(std::filesystem::current_path() / "viewport_roundtrip.json");
        Check(doc.SaveAs(path), "视口写 JSON");
        Document back;
        std::string err;
        Check(back.LoadFromFile(path, &err), "视口读 JSON");
        const ViewportEntity* found = nullptr;
        back.GetScene().ForEachObject([&](const Object& o) { if (!found) found = dynamic_cast<const ViewportEntity*>(&o); });
        Check(found && found->GetFrozenLayers() == std::vector<LayerID>{ 5, 9 } && Near(found->GetViewCenter().x, 500), "读回的视口冻结图层与视图中心一致");
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

    void TestSiteDrawing()
    {
        const std::filesystem::path path = Utf8Path(MINIDWG_SAMPLE_DIR).parent_path() / u8"0525最终改总平面图.dwg";
        std::error_code ec;
        if (!std::filesystem::exists(path, ec))
        {
            std::printf("[跳过] 没有 tests/Data/0525最终改总平面图.dwg（用户图纸，不在版本库里）\n");
            return;
        }
        Document doc;
        std::string err;
        Check(doc.LoadFromFile(Utf8Name(path), &err), "打开总平面样图 B");
        auto& scene = doc.GetScene();

        std::vector<const OleFrameEntity*> oles;
        scene.ForEachObject([&](const Object& o) { if (auto* e = dynamic_cast<const OleFrameEntity*>(&o)) oles.push_back(e); });
        Check(oles.size() == 5, "5 个 OLE2FRAME 导入为 OleFrameEntity");
        bool allPaper = !oles.empty(), presentations = !oles.empty(), matched = false;
        for (const auto* e : oles)
        {
            allPaper = allPaper && e->GetAttr().InPaperSpace;
            Ole::Presentation pres;
            presentations = presentations && e->GetData() && Ole::ExtractPresentation(*e->GetData(), pres) &&
                            (pres.Format == Ole::PictureFormat::Wmf || pres.Format == Ole::PictureFormat::Emf) &&
                            !pres.Data.empty() && pres.WidthHimetric > 0 && pres.HeightHimetric > 0;
            const auto& r = e->GetRectangle();
            if (Near(r.P1.x, 5500.39, 0.01) && Near(r.P1.y, -754.59, 0.01) && Near(r.P3.x, 5833.88, 0.01) && Near(r.P3.y, -694.72, 0.01))
                matched = true;
        }
        Check(allPaper, "OLE 对象都在图纸空间");
        Check(presentations, "每个 OLE 对象都能从复合文档取出 WMF / EMF 展示图");
        Check(matched, "其中一个的角点是 (5500.39,-754.59)～(5833.88,-694.72)（左下 / 右上）");

        const TextStyleTable& styles = scene.GetTextStyleTable();
        bool derived = false;
        for (const auto& rec : styles.Records())
            derived = derived || rec.Name.find("_W") != std::string::npos;
        Check(!derived, "文字样式表里没有 _W 派生样式");
        Check(styles.FindByName("Simplex") == TextStyleTable::InvalidID, "图纸里没有的预置样式 Simplex 已删");
        if (const TextStyleID id = styles.FindByName("GB2312"); id != TextStyleTable::InvalidID)
        {
            const TextStyleRecord& r = *styles.Find(id);
            Check(Near(r.WidthFactor, 0.7) && Near(r.Height, 5.0) && r.FontFile == "simkai.ttf", "GB2312 按图纸：宽 0.7、高 5、KaiTi_GB2312 → simkai.ttf");
        }
        else
            Check(false, "图纸的 GB2312 样式存在");
        Check(styles.Resolve(TextStyleTable::StandardID).FontFile == "simsun.ttc", "Standard 的字体按扩展数据的 SimSun → simsun.ttc");
        if (const TextStyleID id = styles.FindByName("宋体"); id != TextStyleTable::InvalidID)
            Check(styles.Find(id)->FontFile == "simhei.ttf" && Near(styles.Find(id)->WidthFactor, 0.7), "宋体样式：simhei.ttf、宽 0.7");

        const LineTypeTable& lts = scene.GetLineTypeTable();
        auto pattern = [&](const char* name) -> std::vector<double>
        {
            for (const auto& r : lts.Records())
                if (r.Name == name) return r.Pattern;
            return {};
        };
        const auto p1161 = pattern("1161");
        Check(p1161.size() == 2 && Near(p1161[0], 0.0) && Near(p1161[1], -1.6), "线型 1161：0 长度形段 + 1.6 间隔（不再只剩间隔）");
        const auto p444 = pattern("444");
        Check(p444.size() == 4 && Near(p444[0], 4.5) && Near(p444[1], 4.5) && Near(p444[2], -0.5) && Near(p444[3], -0.5), "线型 444：形段的长度保留");
        Check(!scene.GetPaperSpaceLineTypeScaling(), "$PSLTSCALE = 0 读入");
        Check(scene.Layouts().size() == 2, "两个布局（模型 + 总图）");
        if (scene.Layouts().size() == 2)
        {
            const DrawingLayout& sheet = scene.Layouts()[1];
            Check(sheet.ViewHeight > 0.0, "布局带着保存的图纸空间视图（主视口的中心与高度）");
            std::printf("    视图中心 (%.1f, %.1f) 高 %.1f；纸张 (%.1f, %.1f)～(%.1f, %.1f)\n", sheet.ViewCenterX, sheet.ViewCenterY, sheet.ViewHeight,
                        sheet.MinX, sheet.MinY, sheet.MaxX, sheet.MaxY);
        }

        // 视口 effb9（id=5）：目标点 (64093.1,86195.3) + DCS 偏移 (-80.7,-5.2)，冻结 3 个图层；id=2 的视口冻结 4 个
        const ViewportEntity* vp5 = nullptr;
        const ViewportEntity* vp2 = nullptr;
        scene.ForEachObject([&](const Object& o)
        {
            if (auto* v = dynamic_cast<const ViewportEntity*>(&o))
            {
                if (v->GetViewportId() == 5) vp5 = v;
                if (v->GetViewportId() == 2) vp2 = v;
            }
        });
        Check(vp5 != nullptr && vp2 != nullptr, "找到视口 id=5（effb9）与 id=2");
        if (vp5)
        {
            Check(std::abs(vp5->GetViewCenter().x - 64012.4) < 0.1 && std::abs(vp5->GetViewCenter().y - 86190.1) < 0.1,
                  "effb9 的视图中心 = 目标点 + DCS 偏移 ≈ (64012.4, 86190.1)");
            bool fire = false;
            for (LayerID lid : vp5->GetFrozenLayers())
                if (const Layer* l = scene.GetLayerManager().GetLayer(lid); l && l->GetName() == "消防环线") fire = true;
            Check(vp5->GetFrozenLayers().size() == 3 && fire, "effb9 冻结 3 个图层（含 消防环线）");
        }
        if (vp2)
            Check(vp2->GetFrozenLayers().size() == 4, "id=2 的视口冻结 4 个图层");

        if (const BlockEntity* coord = scene.GetBlockTable().Get("*U_TCH_1009003"))
        {
            bool any = false, continuous = true;
            for (const auto& e : coord->GetEntities())
                if (e && e->IsKindOf<LineEntity>())
                {
                    any = true;
                    continuous = continuous && e->GetAttr().LineType == LineTypeTable::ContinuousID;
                }
            Check(any && continuous, "坐标标注 F656B（线型 __DASH）的引线按实线组装");
        }
        else
            Check(false, "坐标标注 F656B 已组装成 *U_TCH_1009003");
    }
}

int RunOleFrameTests()
{
    g_failures = 0;
    std::printf("\n=== OLE 对象 / 复杂线型 / 文字样式导入 ===\n");
    TestFrameHeader();
#ifdef _WIN32
    TestWin32MetafileRasterizer();
#endif
    TestDib();
    TestLayPatternPhase();
    TestJsonRoundTrip();
    TestViewportFrozenLayers();
    TestSiteDrawing();
    return g_failures;
}
