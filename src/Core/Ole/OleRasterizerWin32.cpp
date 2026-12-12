#include "Core/Ole/OleRasterizerWin32.h"
#include "Core/Image/ImageLibrary.h"
#include <algorithm>
#include <cmath>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace MiniCAD::Ole
{
    std::shared_ptr<const ImageData> RasterizeMetafileWin32(const Presentation& pres, uint32_t maxSide)
    {
        if (pres.Data.empty() || maxSide == 0)
            return nullptr;
        const uint32_t clampedSide = std::clamp<uint32_t>(maxSide, 1u, 16384u);

        HENHMETAFILE emf = nullptr;
        if (pres.Format == PictureFormat::Emf)
        {
            emf = SetEnhMetaFileBits(static_cast<UINT>(pres.Data.size()), pres.Data.data());
        }
        else if (pres.Format == PictureFormat::Wmf)
        {
            // WMF 自己没有物理尺寸，优先用展示流里的 0.01 mm 尺寸；GDI 同时会还原 WMF 注释中内嵌的原始 EMF（"WMFC"）
            METAFILEPICT mp = {};
            const METAFILEPICT* mpPtr = nullptr;
            if (pres.WidthHimetric > 0 && pres.HeightHimetric > 0)
            {
                mp.mm   = MM_ANISOTROPIC;
                mp.xExt = static_cast<LONG>(pres.WidthHimetric);
                mp.yExt = static_cast<LONG>(pres.HeightHimetric);
                mpPtr   = &mp;
            }
            HDC ref = GetDC(nullptr);
            emf = SetWinMetaFileBits(static_cast<UINT>(pres.Data.size()), pres.Data.data(), ref, mpPtr);
            ReleaseDC(nullptr, ref);
        }
        if (emf == nullptr)
            return nullptr;

        ENHMETAHEADER header = {};
        GetEnhMetaFileHeader(emf, sizeof(header), &header);
        double wmm = (header.rclFrame.right - header.rclFrame.left) / 100.0;
        double hmm = (header.rclFrame.bottom - header.rclFrame.top) / 100.0;
        if (!(wmm > 0.0 && hmm > 0.0))
        {
            wmm = pres.WidthHimetric / 100.0;
            hmm = pres.HeightHimetric / 100.0;
        }
        if (!(wmm > 0.0 && hmm > 0.0))
        {
            const double bw = static_cast<double>(header.rclBounds.right - header.rclBounds.left);
            const double bh = static_cast<double>(header.rclBounds.bottom - header.rclBounds.top);
            if (bw > 0.0 && bh > 0.0)
            {
                wmm = bw;
                hmm = bh;
            }
        }

        std::shared_ptr<ImageData> image;
        if (wmm > 0.0 && hmm > 0.0)
        {
            const double scale = static_cast<double>(clampedSide) / std::max(wmm, hmm);
            const int w = std::max(1, static_cast<int>(std::lround(wmm * scale)));
            const int h = std::max(1, static_cast<int>(std::lround(hmm * scale)));

            BITMAPINFO bi = {};
            bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth       = w;
            bi.bmiHeader.biHeight      = -h;          // 自上而下
            bi.bmiHeader.biPlanes      = 1;
            bi.bmiHeader.biBitCount    = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            HDC dc = CreateCompatibleDC(nullptr);
            HBITMAP bmp = dc ? CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
            if (bmp != nullptr && bits != nullptr)
            {
                HGDIOBJ old = SelectObject(dc, bmp);
                RECT rect = { 0, 0, w, h };
                FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
                PlayEnhMetaFile(dc, emf, &rect);
                GdiFlush();
                image = std::make_shared<ImageData>();
                image->Key    = ImageLibrary::NextKey();
                image->Width  = static_cast<uint32_t>(w);
                image->Height = static_cast<uint32_t>(h);
                image->Rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
                const uint8_t* src = static_cast<const uint8_t*>(bits);
                const size_t pxCount = static_cast<size_t>(w) * static_cast<size_t>(h);
                for (size_t i = 0; i < pxCount; ++i)
                {
                    image->Rgba[i * 4 + 0] = src[i * 4 + 2];
                    image->Rgba[i * 4 + 1] = src[i * 4 + 1];
                    image->Rgba[i * 4 + 2] = src[i * 4 + 0];
                    image->Rgba[i * 4 + 3] = 255u;
                }
                SelectObject(dc, old);
            }
            if (bmp) DeleteObject(bmp);
            if (dc) DeleteDC(dc);
        }
        DeleteEnhMetaFile(emf);
        return image;
    }
}
