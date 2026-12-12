#pragma once
// SaDwgTool rasterize-ole 子命令：无头光栅化 OLE 展示字节（WMF/EMF/DIB/BMP/CFB/PNG/JPEG）为白底 PNG。
#include "CliArgs.h"
#include <cstdint>
#include <string>

namespace MiniCAD::SaTool
{
    struct RasterizeOleResult
    {
        std::string OutputPath;
        std::string Format;         // "wmf" | "emf" | "dib" | "raster"
        int         WidthPx   = 0;
        int         HeightPx  = 0;
        int         MaxPx     = 2048;
        int64_t     ElapsedMs = 0;
    };

    // 执行 rasterize-ole：输入为空或超过 32 MiB 时拒绝并返回运行时错误（退出码 1）；
    // 路径冲突等参数问题将 isUsageError 置为 true（退出码 2）。
    bool RunRasterizeOleCommand(const RasterizeOleOptions& opts,
                                RasterizeOleResult& result,
                                std::string* errorCode = nullptr,
                                std::string* errorMsg = nullptr,
                                bool* isUsageError = nullptr);

    std::string FormatRasterizeOleResultJson(const RasterizeOleResult& result, bool pretty = false);
}
