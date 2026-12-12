#pragma once
// Windows 平台 OLE 图元文件（WMF / EMF）GDI 离屏光栅化。
// 仅在 WIN32 下编入 MiniCAD 核心库，供桌面宿主 Win32Window 与无头工具 SaDwgTool 共用，避免双份实现。
#include "Core/Ole/OleObject.h"
#include <cstdint>
#include <memory>

namespace MiniCAD::Ole
{
    // 将 WMF / EMF 展示图经 Win32 GDI 回放到白底 32 位 RGBA 位图（长边按 maxSide 像素缩放）；
    // 不支持的格式或回放失败返回 nullptr。
    std::shared_ptr<const ImageData> RasterizeMetafileWin32(const Presentation& pres, uint32_t maxSide);
}
