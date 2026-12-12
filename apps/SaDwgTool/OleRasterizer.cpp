#include "OleRasterizer.h"
#include "JsonWriter.h"
#include "PathGuard.h"
#include "PngWriter.h"
#include "Core/Image/ImageLibrary.h"
#include "Core/Ole/OleObject.h"
#ifdef _WIN32
#include "Core/Ole/OleRasterizerWin32.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <vector>

namespace MiniCAD::SaTool
{
    namespace
    {
        constexpr uint64_t kMaxOleInputBytes = 32ull * 1024ull * 1024ull;

        std::filesystem::path Utf8ToPath(const std::string& utf8)
        {
            if (utf8.empty())
                return {};
            try
            {
                return std::filesystem::path(std::u8string(
                    reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
            }
            catch (const std::exception&)
            {
                return {};
            }
        }

        // 将 RGBA8 图像合成到纯白底，并在任一边超过 maxPx 时按面积盒式均值等比缩小
        void FlattenWhiteAndFitMaxPx(const ImageData& src, int maxPx, RgbaImage& out)
        {
            const uint32_t sw = src.Width;
            const uint32_t sh = src.Height;
            if (sw == 0 || sh == 0)
            {
                out.Resize(0, 0);
                return;
            }

            const uint32_t maxSide = std::max(sw, sh);
            int dw = static_cast<int>(sw);
            int dh = static_cast<int>(sh);
            if (maxSide > static_cast<uint32_t>(maxPx))
            {
                const double scale = static_cast<double>(maxPx) / static_cast<double>(maxSide);
                dw = std::max(1, static_cast<int>(std::lround(static_cast<double>(sw) * scale)));
                dh = std::max(1, static_cast<int>(std::lround(static_cast<double>(sh) * scale)));
            }

            out.Resize(dw, dh);
            if (dw == static_cast<int>(sw) && dh == static_cast<int>(sh))
            {
                const size_t n = static_cast<size_t>(sw) * static_cast<size_t>(sh);
                for (size_t i = 0; i < n; ++i)
                {
                    const uint8_t r = src.Rgba[i * 4 + 0];
                    const uint8_t g = src.Rgba[i * 4 + 1];
                    const uint8_t b = src.Rgba[i * 4 + 2];
                    const uint8_t a = src.Rgba[i * 4 + 3];
                    uint8_t* dst = out.Pixels.data() + i * 4;
                    if (a == 255u)
                    {
                        dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = 255u;
                    }
                    else
                    {
                        const uint32_t inv = 255u - a;
                        dst[0] = static_cast<uint8_t>((r * a + 255u * inv + 127u) / 255u);
                        dst[1] = static_cast<uint8_t>((g * a + 255u * inv + 127u) / 255u);
                        dst[2] = static_cast<uint8_t>((b * a + 255u * inv + 127u) / 255u);
                        dst[3] = 255u;
                    }
                }
                return;
            }

            const double scaleX = static_cast<double>(sw) / static_cast<double>(dw);
            const double scaleY = static_cast<double>(sh) / static_cast<double>(dh);
            for (int y = 0; y < dh; ++y)
            {
                const int sy0 = std::clamp(static_cast<int>(std::floor(y * scaleY)), 0, static_cast<int>(sh) - 1);
                const int sy1 = std::clamp(static_cast<int>(std::ceil((y + 1) * scaleY)), sy0 + 1, static_cast<int>(sh));
                for (int x = 0; x < dw; ++x)
                {
                    const int sx0 = std::clamp(static_cast<int>(std::floor(x * scaleX)), 0, static_cast<int>(sw) - 1);
                    const int sx1 = std::clamp(static_cast<int>(std::ceil((x + 1) * scaleX)), sx0 + 1, static_cast<int>(sw));
                    uint64_t sr = 0, sg = 0, sb = 0, count = 0;
                    for (int sy = sy0; sy < sy1; ++sy)
                    {
                        const size_t rowBase = static_cast<size_t>(sy) * static_cast<size_t>(sw);
                        for (int sx = sx0; sx < sx1; ++sx)
                        {
                            const uint8_t* p = src.Rgba.data() + (rowBase + static_cast<size_t>(sx)) * 4u;
                            const uint32_t a = p[3];
                            const uint32_t inv = 255u - a;
                            sr += (p[0] * a + 255u * inv + 127u) / 255u;
                            sg += (p[1] * a + 255u * inv + 127u) / 255u;
                            sb += (p[2] * a + 255u * inv + 127u) / 255u;
                            ++count;
                        }
                    }
                    uint8_t* dst = out.Pixels.data() + (static_cast<size_t>(y) * static_cast<size_t>(dw) + static_cast<size_t>(x)) * 4u;
                    dst[0] = static_cast<uint8_t>(sr / count);
                    dst[1] = static_cast<uint8_t>(sg / count);
                    dst[2] = static_cast<uint8_t>(sb / count);
                    dst[3] = 255u;
                }
            }
        }
    }

    bool RunRasterizeOleCommand(const RasterizeOleOptions& opts,
                                RasterizeOleResult& result,
                                std::string* errorCode,
                                std::string* errorMsg,
                                bool* isUsageError)
    {
        const auto t0 = std::chrono::steady_clock::now();
        result = {};
        if (isUsageError) *isUsageError = false;

        auto fail = [&](const char* code, const std::string& msg, bool usage) -> bool {
            if (errorCode) *errorCode = code;
            if (errorMsg)  *errorMsg  = msg;
            if (isUsageError) *isUsageError = usage;
            return false;
        };

        if (opts.InputPath.empty() || opts.OutputPngPath.empty())
            return fail("INVALID_ARGS", "rasterize-ole 需要输入文件与输出 PNG 路径", true);

        {
            std::string conflictCode, conflictMsg;
            if (!ValidateIoPathConflicts({ { "输入 OLE 文件", opts.InputPath } },
                                         { { "输出 PNG", opts.OutputPngPath } },
                                         &conflictCode, &conflictMsg))
            {
                return fail(conflictCode.c_str(), conflictMsg, true);
            }
        }

        const int clampedMaxPx = std::clamp(opts.MaxPx > 0 ? opts.MaxPx : 2048, 64, 4096);
        const std::filesystem::path inPath = Utf8ToPath(opts.InputPath);
        if (inPath.empty())
            return fail("READ_FAILED", "输入路径编码无效：" + opts.InputPath, false);

        std::error_code ec;
        if (!std::filesystem::exists(inPath, ec) || ec || !std::filesystem::is_regular_file(inPath, ec) || ec)
            return fail("READ_FAILED", "找不到输入文件或不是普通文件：" + opts.InputPath, false);

        const uint64_t fileSize = std::filesystem::file_size(inPath, ec);
        if (ec)
            return fail("READ_FAILED", "无法读取输入文件大小：" + opts.InputPath, false);
        if (fileSize == 0)
            return fail("EMPTY_INPUT", "输入 OLE 文件为空（0 字节）", false);
        if (fileSize > kMaxOleInputBytes)
            return fail("INPUT_TOO_LARGE", "输入 OLE 文件超过 32 MiB 上限", false);

        std::ifstream fin(inPath, std::ios::binary);
        if (!fin)
            return fail("READ_FAILED", "无法打开输入文件：" + opts.InputPath, false);

        std::vector<uint8_t> raw;
        raw.reserve(static_cast<size_t>(fileSize));
        std::vector<uint8_t> buf(65536);
        while (fin)
        {
            fin.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
            const std::streamsize got = fin.gcount();
            if (got <= 0)
                break;
            if (raw.size() + static_cast<size_t>(got) > kMaxOleInputBytes)
                return fail("INPUT_TOO_LARGE", "输入 OLE 文件超过 32 MiB 上限", false);
            raw.insert(raw.end(), buf.begin(), buf.begin() + got);
        }
        if (raw.empty())
            return fail("EMPTY_INPUT", "输入 OLE 文件为空（0 字节）", false);

        std::shared_ptr<const ImageData> decoded;
        std::string fmtName;
        Ole::Presentation pres;
        if (Ole::DecodePresentationBytes(raw, pres))
        {
            if (pres.Format == Ole::PictureFormat::Dib)
            {
                decoded = Ole::DecodeDib(pres.Data, ImageLibrary::NextKey());
                fmtName = "dib";
            }
            else if (pres.Format == Ole::PictureFormat::Wmf || pres.Format == Ole::PictureFormat::Emf)
            {
                fmtName = (pres.Format == Ole::PictureFormat::Emf) ? "emf" : "wmf";
#ifdef _WIN32
                decoded = Ole::RasterizeMetafileWin32(pres, static_cast<uint32_t>(clampedMaxPx));
#else
                return fail("UNSUPPORTED_PLATFORM", "当前平台不支持 WMF/EMF 图元文件光栅化", false);
#endif
            }
        }
        if (!decoded)
        {
            decoded = ImageLibrary::DecodeMemory(raw.data(), raw.size());
            if (decoded)
                fmtName = "raster";
        }
        if (!decoded || decoded->Width == 0 || decoded->Height == 0)
            return fail("UNSUPPORTED_OLE_FORMAT", "无法识别或光栅化该 OLE 展示数据", false);

        RgbaImage outImg;
        FlattenWhiteAndFitMaxPx(*decoded, clampedMaxPx, outImg);
        if (outImg.Width <= 0 || outImg.Height <= 0)
            return fail("RASTERIZE_FAILED", "光栅化输出尺寸无效", false);

        std::string writeErr;
        if (!WritePngFile(opts.OutputPngPath, outImg, &writeErr))
            return fail("WRITE_PNG_FAILED", writeErr.empty() ? ("写出 PNG 失败：" + opts.OutputPngPath) : writeErr, false);

        const auto t1 = std::chrono::steady_clock::now();
        result.OutputPath = opts.OutputPngPath;
        result.Format     = fmtName;
        result.WidthPx    = outImg.Width;
        result.HeightPx   = outImg.Height;
        result.MaxPx      = clampedMaxPx;
        result.ElapsedMs  = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        return true;
    }

    std::string FormatRasterizeOleResultJson(const RasterizeOleResult& r, bool pretty)
    {
        JsonWriter j(pretty);
        j.BeginObject();
        j.KeyBool("ok", true);
        j.KeyString("command", "rasterize-ole");
        j.KeyString("output_path", r.OutputPath);
        j.KeyString("format", r.Format);
        j.KeyInt("width_px", r.WidthPx);
        j.KeyInt("height_px", r.HeightPx);
        j.KeyInt("max_px", r.MaxPx);
        j.KeyInt("elapsed_ms", r.ElapsedMs);
        j.EndObject();
        return j.Take();
    }
}
