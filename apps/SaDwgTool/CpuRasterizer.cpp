#include "CpuRasterizer.h"
#include "JsonWriter.h"
#include "PathGuard.h"
#include "Import/CadExchange.h"
#include "Import/CadSemanticSnapshot.h"
#include "Scene/Scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace MiniCAD::SaTool
{
    namespace
    {
        constexpr int     kHardMaxPx        = 8192;
        constexpr int64_t kHardMaxTotalPx   = 40'000'000LL;
        constexpr uint8_t kWhiteThreshold   = 230u;

        struct ColorRgba8
        {
            uint8_t r = 0, g = 0, b = 0, a = 255;
        };

        uint8_t ClampByte(double v)
        {
            if (v <= 0.0) return 0u;
            if (v >= 255.0) return 255u;
            return static_cast<uint8_t>(v + 0.5);
        }

        ColorRgba8 MapVertexColor(const VertexColor& vc, bool darkBg)
        {
            if (!darkBg)
            {
                // 白底模式：纯白/ACI-7 近白线条自动转为深灰 #1A1A1A
                if (vc.r > kWhiteThreshold && vc.g > kWhiteThreshold && vc.b > kWhiteThreshold)
                    return { 0x1Au, 0x1Au, 0x1Au, vc.a };
            }
            else
            {
                // 黑底模式：近黑线条自动转为纯白 #FFFFFF
                if (vc.r < 20u && vc.g < 20u && vc.b < 20u)
                    return { 0xFFu, 0xFFu, 0xFFu, vc.a };
            }
            return { vc.r, vc.g, vc.b, vc.a };
        }

        inline void BlendPixel(RgbaImage& img, int x, int y, ColorRgba8 c, float coverage = 1.0f)
        {
            if (x < 0 || x >= img.Width || y < 0 || y >= img.Height)
                return;
            const float alpha = (static_cast<float>(c.a) / 255.0f) * coverage;
            if (alpha <= 0.002f)
                return;
            uint8_t* dst = img.Pixels.data()
                         + (static_cast<size_t>(y) * static_cast<size_t>(img.Width) + static_cast<size_t>(x)) * 4u;
            if (alpha >= 0.996f)
            {
                dst[0] = c.r;
                dst[1] = c.g;
                dst[2] = c.b;
                dst[3] = 255u;
                return;
            }
            const float inv = 1.0f - alpha;
            dst[0] = ClampByte(c.r * alpha + dst[0] * inv);
            dst[1] = ClampByte(c.g * alpha + dst[1] * inv);
            dst[2] = ClampByte(c.b * alpha + dst[2] * inv);
            dst[3] = 255u;
        }

        inline void PlotMask(std::vector<uint8_t>& mask, int w, int h, int x, int y)
        {
            if (x < 0 || x >= w || y < 0 || y >= h)
                return;
            mask[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = 1u;
        }

        // Liang-Barsky 2D 线段裁剪到 [xmin, xmax] x [ymin, ymax]
        bool ClipLine2D(double& x0, double& y0, double& x1, double& y1,
                        double xmin, double ymin, double xmax, double ymax)
        {
            const double dx = x1 - x0;
            const double dy = y1 - y0;
            double t0 = 0.0;
            double t1 = 1.0;

            auto test = [&](double p, double q) -> bool {
                if (p == 0.0)
                    return q >= 0.0;
                const double r = q / p;
                if (p < 0.0)
                {
                    if (r > t1) return false;
                    if (r > t0) t0 = r;
                }
                else
                {
                    if (r < t0) return false;
                    if (r < t1) t1 = r;
                }
                return true;
            };

            if (!test(-dx, x0 - xmin) || !test(dx, xmax - x0)
                || !test(-dy, y0 - ymin) || !test(dy, ymax - y0))
                return false;

            const double nx0 = x0 + t0 * dx;
            const double ny0 = y0 + t0 * dy;
            const double nx1 = x0 + t1 * dx;
            const double ny1 = y0 + t1 * dy;
            x0 = nx0; y0 = ny0; x1 = nx1; y1 = ny1;
            return true;
        }

        // Xiaolin Wu 抗锯齿 1px 线段（用于彩色 RGBA8 渲染，细线条与中文 SHX 文字更清晰）
        void DrawLineRgbaAA(RgbaImage& img, double x0, double y0, double x1, double y1, ColorRgba8 col)
        {
            if (!ClipLine2D(x0, y0, x1, y1, -1.0, -1.0,
                            static_cast<double>(img.Width), static_cast<double>(img.Height)))
                return;

            const bool steep = std::abs(y1 - y0) > std::abs(x1 - x0);
            if (steep)
            {
                std::swap(x0, y0);
                std::swap(x1, y1);
            }
            if (x0 > x1)
            {
                std::swap(x0, x1);
                std::swap(y0, y1);
            }

            auto plot = [&](int x, int y, double cov) {
                if (steep) BlendPixel(img, y, x, col, static_cast<float>(cov));
                else       BlendPixel(img, x, y, col, static_cast<float>(cov));
            };
            auto fpart  = [](double v) { return v - std::floor(v); };
            auto rfpart = [](double v) { return 1.0 - (v - std::floor(v)); };

            const double dx = x1 - x0;
            const double dy = y1 - y0;
            const double gradient = (dx < 1e-6) ? 1.0 : (dy / dx);

            // 起点
            const double xend0 = std::round(x0);
            const double yend0 = y0 + gradient * (xend0 - x0);
            const double xgap0 = rfpart(x0 + 0.5);
            const int xpxl0 = static_cast<int>(xend0);
            const int ypxl0 = static_cast<int>(std::floor(yend0));
            plot(xpxl0, ypxl0,     rfpart(yend0) * xgap0);
            plot(xpxl0, ypxl0 + 1, fpart(yend0)  * xgap0);
            double intery = yend0 + gradient;

            // 终点
            const double xend1 = std::round(x1);
            const double yend1 = y1 + gradient * (xend1 - x1);
            const double xgap1 = fpart(x1 + 0.5);
            const int xpxl1 = static_cast<int>(xend1);
            const int ypxl1 = static_cast<int>(std::floor(yend1));
            plot(xpxl1, ypxl1,     rfpart(yend1) * xgap1);
            plot(xpxl1, ypxl1 + 1, fpart(yend1)  * xgap1);

            for (int x = xpxl0 + 1; x < xpxl1; ++x)
            {
                const int iy = static_cast<int>(std::floor(intery));
                plot(x, iy,     rfpart(intery));
                plot(x, iy + 1, fpart(intery));
                intery += gradient;
            }
        }

        // Bresenham 精确 1px 整数线段（用于布尔墨水掩膜，零灰边、确定性高）
        void DrawLineMask1Px(std::vector<uint8_t>& mask, int w, int h,
                             double x0, double y0, double x1, double y1)
        {
            if (!ClipLine2D(x0, y0, x1, y1, -1.0, -1.0, static_cast<double>(w), static_cast<double>(h)))
                return;

            int ix0 = static_cast<int>(std::lround(x0));
            int iy0 = static_cast<int>(std::lround(y0));
            const int ix1 = static_cast<int>(std::lround(x1));
            const int iy1 = static_cast<int>(std::lround(y1));

            const int dx = std::abs(ix1 - ix0);
            const int sx = ix0 < ix1 ? 1 : -1;
            const int dy = -std::abs(iy1 - iy0);
            const int sy = iy0 < iy1 ? 1 : -1;
            int err = dx + dy;

            for (;;)
            {
                PlotMask(mask, w, h, ix0, iy0);
                if (ix0 == ix1 && iy0 == iy1)
                    break;
                const int e2 = err * 2;
                if (e2 >= dy) { err += dy; ix0 += sx; }
                if (e2 <= dx) { err += dx; iy0 += sy; }
            }
        }

        // 左上填充规则 2D 三角形光栅化（支持彩色 RGBA8 与布尔掩膜两种回调）
        template <class PixelFn>
        int RasterizeTriangleImpl(double x0, double y0,
                                  double x1, double y1,
                                  double x2, double y2,
                                  int w, int h,
                                  PixelFn&& emitPixel)
        {
            // 快速视口裁剪
            const double minXf = std::min({ x0, x1, x2 });
            const double maxXf = std::max({ x0, x1, x2 });
            const double minYf = std::min({ y0, y1, y2 });
            const double maxYf = std::max({ y0, y1, y2 });
            if (maxXf < 0.0 || minXf >= static_cast<double>(w)
                || maxYf < 0.0 || minYf >= static_cast<double>(h))
                return 0;

            // 1/256 亚像素吸附
            auto snap = [](double v) -> double { return std::round(v * 256.0) / 256.0; };
            x0 = snap(x0); y0 = snap(y0);
            x1 = snap(x1); y1 = snap(y1);
            x2 = snap(x2); y2 = snap(y2);

            double area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            if (std::abs(area) < 1e-9)
                return 0;
            if (area < 0.0)
            {
                std::swap(x1, x2);
                std::swap(y1, y2);
                area = -area;
            }

            const int minX = std::max(0, static_cast<int>(std::floor(minXf)));
            const int maxX = std::min(w - 1, static_cast<int>(std::ceil(maxXf)));
            const int minY = std::max(0, static_cast<int>(std::floor(minYf)));
            const int maxY = std::min(h - 1, static_cast<int>(std::ceil(maxYf)));

            auto isTopLeft = [](double ax, double ay, double bx, double by) -> bool {
                const double dy = by - ay;
                const double dx = bx - ax;
                return (dy > 0.0) || (dy == 0.0 && dx < 0.0);
            };
            const double bias0 = isTopLeft(x1, y1, x2, y2) ? 0.0 : -1e-9;
            const double bias1 = isTopLeft(x2, y2, x0, y0) ? 0.0 : -1e-9;
            const double bias2 = isTopLeft(x0, y0, x1, y1) ? 0.0 : -1e-9;

            int plotted = 0;
            for (int y = minY; y <= maxY; ++y)
            {
                const double py = static_cast<double>(y) + 0.5;
                for (int x = minX; x <= maxX; ++x)
                {
                    const double px = static_cast<double>(x) + 0.5;
                    const double w0 = (x2 - x1) * (py - y1) - (y2 - y1) * (px - x1);
                    const double w1 = (x0 - x2) * (py - y2) - (y0 - y2) * (px - x2);
                    const double w2 = (x1 - x0) * (py - y0) - (y1 - y0) * (px - x0);
                    if (w0 >= bias0 && w1 >= bias1 && w2 >= bias2)
                    {
                        emitPixel(x, y);
                        ++plotted;
                    }
                }
            }
            return plotted;
        }

        // 粗线（widthPx > 1.25）：挤出 2D 四边形（2 个三角形）光栅化
        void DrawThickLineRgba(RgbaImage& img, double x0, double y0, double x1, double y1,
                               float widthPx, ColorRgba8 col)
        {
            const double pad = static_cast<double>(widthPx) + 2.0;
            if (!ClipLine2D(x0, y0, x1, y1, -pad, -pad,
                            static_cast<double>(img.Width) + pad, static_cast<double>(img.Height) + pad))
                return;
            const double dx = x1 - x0;
            const double dy = y1 - y0;
            const double len = std::hypot(dx, dy);
            const double hw = static_cast<double>(widthPx) * 0.5;
            if (len < 1e-6)
            {
                const int cx = static_cast<int>(std::lround(x0));
                const int cy = static_cast<int>(std::lround(y0));
                const int r  = std::max(1, static_cast<int>(std::ceil(hw)));
                for (int oy = -r; oy <= r; ++oy)
                    for (int ox = -r; ox <= r; ++ox)
                        if (ox * ox + oy * oy <= r * r)
                            BlendPixel(img, cx + ox, cy + oy, col, 1.0f);
                return;
            }
            const double nx = -dy / len * hw;
            const double ny =  dx / len * hw;
            auto emit = [&](int x, int y) { BlendPixel(img, x, y, col, 1.0f); };
            RasterizeTriangleImpl(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, img.Width, img.Height, emit);
            RasterizeTriangleImpl(x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, img.Width, img.Height, emit);
        }

        void DrawThickLineMask(std::vector<uint8_t>& mask, int w, int h,
                               double x0, double y0, double x1, double y1, float widthPx)
        {
            const double pad = static_cast<double>(widthPx) + 2.0;
            if (!ClipLine2D(x0, y0, x1, y1, -pad, -pad,
                            static_cast<double>(w) + pad, static_cast<double>(h) + pad))
                return;
            const double dx = x1 - x0;
            const double dy = y1 - y0;
            const double len = std::hypot(dx, dy);
            const double hw = static_cast<double>(widthPx) * 0.5;
            if (len < 1e-6)
            {
                PlotMask(mask, w, h, static_cast<int>(std::lround(x0)), static_cast<int>(std::lround(y0)));
                return;
            }
            const double nx = -dy / len * hw;
            const double ny =  dx / len * hw;
            auto emit = [&](int x, int y) { PlotMask(mask, w, h, x, y); };
            RasterizeTriangleImpl(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, w, h, emit);
            RasterizeTriangleImpl(x0 + nx, y0 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, w, h, emit);
        }

        // 5x7 像素位图数字（0-9 及 '#'），用于在 diff 输出 PNG 上标出区域编号 #1, #2...
        const uint8_t* Glyph5x7(char ch)
        {
            static constexpr uint8_t kDigits[11][7] = {
                { 0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E }, // '0'
                { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E }, // '1'
                { 0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F }, // '2'
                { 0x0E, 0x11, 0x01, 0x06, 0x01, 0x11, 0x0E }, // '3'
                { 0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02 }, // '4'
                { 0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E }, // '5'
                { 0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E }, // '6'
                { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08 }, // '7'
                { 0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E }, // '8'
                { 0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C }, // '9'
                { 0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A }, // '#'
            };
            if (ch >= '0' && ch <= '9') return kDigits[ch - '0'];
            if (ch == '#') return kDigits[10];
            return nullptr;
        }

        // 在源位图上双线性采样单点 (tx, ty)（像素中心坐标系）
        inline void SampleBilinearRgba(const ImageData& src, double tx, double ty,
                                       double& r, double& g, double& b, double& a)
        {
            const int sw = static_cast<int>(src.Width);
            const int sh = static_cast<int>(src.Height);
            const double fx = std::clamp(tx, 0.0, static_cast<double>(sw - 1));
            const double fy = std::clamp(ty, 0.0, static_cast<double>(sh - 1));
            const int x0 = static_cast<int>(std::floor(fx));
            const int y0 = static_cast<int>(std::floor(fy));
            const int x1 = std::min(x0 + 1, sw - 1);
            const int y1 = std::min(y0 + 1, sh - 1);
            const double wx = fx - static_cast<double>(x0);
            const double wy = fy - static_cast<double>(y0);

            const uint8_t* p00 = src.Rgba.data() + (static_cast<size_t>(y0) * src.Width + static_cast<size_t>(x0)) * 4u;
            const uint8_t* p10 = src.Rgba.data() + (static_cast<size_t>(y0) * src.Width + static_cast<size_t>(x1)) * 4u;
            const uint8_t* p01 = src.Rgba.data() + (static_cast<size_t>(y1) * src.Width + static_cast<size_t>(x0)) * 4u;
            const uint8_t* p11 = src.Rgba.data() + (static_cast<size_t>(y1) * src.Width + static_cast<size_t>(x1)) * 4u;

            const double w00 = (1.0 - wx) * (1.0 - wy);
            const double w10 = wx * (1.0 - wy);
            const double w01 = (1.0 - wx) * wy;
            const double w11 = wx * wy;

            r = p00[0] * w00 + p10[0] * w10 + p01[0] * w01 + p11[0] * w11;
            g = p00[1] * w00 + p10[1] * w10 + p01[1] * w01 + p11[1] * w11;
            b = p00[2] * w00 + p10[2] * w10 + p01[2] * w01 + p11[2] * w11;
            a = p00[3] * w00 + p10[3] * w10 + p01[3] * w01 + p11[3] * w11;
        }

        // 纹理三角形光栅化（用于光栅 IMAGE 与 OLE2FRAME 快照）：
        // 缩小时自动在像素足迹内做分层盒式均值采样，保留 Excel 表格细线与小号中文字笔画；放大时做双线性插值。
        template <class PixelFn>
        void RasterizeImageTriangle(const CanvasLayout& canvas,
                                    const ImageData& src,
                                    double x0, double y0, double u0, double v0,
                                    double x1, double y1, double u1, double v1,
                                    double x2, double y2, double u2, double v2,
                                    const PixelFn& emitPixel)
        {
            if (src.Width == 0 || src.Height == 0
                || src.Rgba.size() < static_cast<size_t>(src.Width) * static_cast<size_t>(src.Height) * 4u)
                return;

            const double minXf = std::min({ x0, x1, x2 });
            const double maxXf = std::max({ x0, x1, x2 });
            const double minYf = std::min({ y0, y1, y2 });
            const double maxYf = std::max({ y0, y1, y2 });
            if (maxXf < 0.0 || minXf >= static_cast<double>(canvas.WidthPx)
                || maxYf < 0.0 || minYf >= static_cast<double>(canvas.HeightPx))
                return;

            double area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
            if (std::abs(area) < 1e-9)
                return;
            if (area < 0.0)
            {
                std::swap(x1, x2); std::swap(y1, y2);
                std::swap(u1, u2); std::swap(v1, v2);
                area = -area;
            }
            const double invArea = 1.0 / area;

            // 三角形内 UV 对屏幕坐标的仿射偏导为常数，提前计算采样足迹尺寸
            const double dw0Dx = -(y2 - y1) * invArea;
            const double dw0Dy =  (x2 - x1) * invArea;
            const double dw1Dx = -(y0 - y2) * invArea;
            const double dw1Dy =  (x0 - x2) * invArea;
            const double dw2Dx = -(y1 - y0) * invArea;
            const double dw2Dy =  (x1 - x0) * invArea;

            const double duDx = u0 * dw0Dx + u1 * dw1Dx + u2 * dw2Dx;
            const double duDy = u0 * dw0Dy + u1 * dw1Dy + u2 * dw2Dy;
            const double dvDx = v0 * dw0Dx + v1 * dw1Dx + v2 * dw2Dx;
            const double dvDy = v0 * dw0Dy + v1 * dw1Dy + v2 * dw2Dy;

            const double srcW = static_cast<double>(src.Width);
            const double srcH = static_cast<double>(src.Height);
            const double footU = (std::abs(duDx) + std::abs(duDy)) * srcW;
            const double footV = (std::abs(dvDx) + std::abs(dvDy)) * srcH;
            const int tapsU = (footU > 1.35) ? std::clamp(static_cast<int>(std::ceil(footU)), 2, 8) : 1;
            const int tapsV = (footV > 1.35) ? std::clamp(static_cast<int>(std::ceil(footV)), 2, 8) : 1;

            const int minX = std::max(0, static_cast<int>(std::floor(minXf)));
            const int maxX = std::min(canvas.WidthPx - 1, static_cast<int>(std::ceil(maxXf)));
            const int minY = std::max(0, static_cast<int>(std::floor(minYf)));
            const int maxY = std::min(canvas.HeightPx - 1, static_cast<int>(std::ceil(maxYf)));

            // 屏幕 Y 向下，正面积三角形只含向上的边和向右的水平边。
            auto isTopLeft = [](double ax, double ay, double bx, double by) {
                return by < ay || (by == ay && bx > ax);
            };
            const bool include0 = isTopLeft(x1, y1, x2, y2);
            const bool include1 = isTopLeft(x2, y2, x0, y0);
            const bool include2 = isTopLeft(x0, y0, x1, y1);
            auto inside = [](double edge, bool inclusive) {
                return inclusive ? edge >= 0.0 : edge > 0.0;
            };

            const double halfFootU = 0.5 * footU;
            const double halfFootV = 0.5 * footV;
            const int sw = static_cast<int>(src.Width);
            const int sh = static_cast<int>(src.Height);

            for (int y = minY; y <= maxY; ++y)
            {
                const double py = static_cast<double>(y) + 0.5;
                const double ay = y0 - py, by = y1 - py, cy = y2 - py;
                for (int x = minX; x <= maxX; ++x)
                {
                    const double px = static_cast<double>(x) + 0.5;
                    // 以同一像素中心为原点，共享边反向时两项乘积恰好互换。
                    const double ax = x0 - px, bx = x1 - px, cx = x2 - px;
                    const double e0 = bx * cy - by * cx;
                    const double e1 = cx * ay - cy * ax;
                    const double e2 = ax * by - ay * bx;
                    if (!inside(e0, include0) || !inside(e1, include1) || !inside(e2, include2))
                        continue;

                    const double b0 = e0 * invArea;
                    const double b1 = e1 * invArea;
                    const double b2 = e2 * invArea;
                    const double u  = u0 * b0 + u1 * b1 + u2 * b2;
                    const double v  = v0 * b0 + v1 * b1 + v2 * b2;
                    const double tx = u * srcW - 0.5;
                    const double ty = v * srcH - 0.5;

                    double r = 0.0, g = 0.0, b = 0.0, a = 255.0;
                    if (tapsU == 1 && tapsV == 1)
                    {
                        SampleBilinearRgba(src, tx, ty, r, g, b, a);
                    }
                    else
                    {
                        double sr = 0.0, sg = 0.0, sb = 0.0, sa = 0.0;
                        for (int tv = 0; tv < tapsV; ++tv)
                        {
                            const double oy = (static_cast<double>(tv) + 0.5) / static_cast<double>(tapsV) - 0.5;
                            const int sy = std::clamp(static_cast<int>(std::floor(ty + oy * (2.0 * halfFootV) + 0.5)), 0, sh - 1);
                            const size_t rowBase = static_cast<size_t>(sy) * src.Width;
                            for (int tu = 0; tu < tapsU; ++tu)
                            {
                                const double ox = (static_cast<double>(tu) + 0.5) / static_cast<double>(tapsU) - 0.5;
                                const int sx = std::clamp(static_cast<int>(std::floor(tx + ox * (2.0 * halfFootU) + 0.5)), 0, sw - 1);
                                const uint8_t* sp = src.Rgba.data() + (rowBase + static_cast<size_t>(sx)) * 4u;
                                sr += sp[0];
                                sg += sp[1];
                                sb += sp[2];
                                sa += sp[3];
                            }
                        }
                        const double invN = 1.0 / static_cast<double>(tapsU * tapsV);
                        r = sr * invN;
                        g = sg * invN;
                        b = sb * invN;
                        a = sa * invN;
                    }
                    const ColorRgba8 col{ ClampByte(r), ClampByte(g), ClampByte(b), ClampByte(a) };
                    emitPixel(x, y, col);
                }
            }
        }

        template <class ToPx, class PixelFn>
        void RasterizeImages(const TessellatedScene& tess, const CanvasLayout& canvas,
                             const ToPx& toPx, const PixelFn& emitPixel)
        {
            for (const auto& draw : tess.Images)
            {
                if (!draw.Image)
                    continue;
                for (int i = 0; i < 6; i += 3)
                {
                    const auto& v0 = draw.Verts[i];
                    const auto& v1 = draw.Verts[i + 1];
                    const auto& v2 = draw.Verts[i + 2];
                    double x0, y0, x1, y1, x2, y2;
                    toPx(v0.pos, x0, y0);
                    toPx(v1.pos, x1, y1);
                    toPx(v2.pos, x2, y2);
                    RasterizeImageTriangle(canvas, *draw.Image,
                                           x0, y0, v0.uv.x, v0.uv.y,
                                           x1, y1, v1.uv.x, v1.uv.y,
                                           x2, y2, v2.uv.x, v2.uv.y, emitPixel);
                }
            }
        }
    }

    bool ComputeCanvasLayout(const std::array<double, 4>& bbox,
                             double requestedMmPerPx,
                             int maxPx,
                             int64_t maxTotalPixels,
                             CanvasLayout& out,
                             std::string* error)
    {
        const double spanW = bbox[2] - bbox[0];
        const double spanH = bbox[3] - bbox[1];
        if (!std::isfinite(spanW) || !std::isfinite(spanH) || !(spanW > 0.0) || !(spanH > 0.0))
        {
            if (error) *error = "无效渲染包围盒（宽或高必须大于 0）";
            return false;
        }

        const int effectiveMaxPx = std::clamp(maxPx > 0 ? maxPx : 2400, 16, kHardMaxPx);
        const int64_t effectiveMaxTotal = (maxTotalPixels > 0 && maxTotalPixels <= kHardMaxTotalPx)
                                            ? maxTotalPixels : kHardMaxTotalPx;

        const double maxSpan = std::max(spanW, spanH);
        double mmPerPx = requestedMmPerPx;
        bool clamped = false;

        if (!(mmPerPx > 0.0))
        {
            mmPerPx = maxSpan / static_cast<double>(effectiveMaxPx);
        }
        else
        {
            const double minMmPerPx = maxSpan / static_cast<double>(effectiveMaxPx);
            if (mmPerPx < minMmPerPx)
            {
                mmPerPx = minMmPerPx;
                clamped = true;
            }
        }

        auto calcDims = [&](double res, int& w, int& h) {
            w = std::max(1, static_cast<int>(std::ceil(spanW / res)));
            h = std::max(1, static_cast<int>(std::ceil(spanH / res)));
            w = std::min(w, effectiveMaxPx);
            h = std::min(h, effectiveMaxPx);
        };

        int w = 0, h = 0;
        calcDims(mmPerPx, w, h);

        // 总像素上限保护（硬顶 40,000,000）
        if (static_cast<int64_t>(w) * static_cast<int64_t>(h) > effectiveMaxTotal)
        {
            const double scaleUp = std::sqrt(
                static_cast<double>(static_cast<int64_t>(w) * static_cast<int64_t>(h))
                / static_cast<double>(effectiveMaxTotal));
            mmPerPx *= scaleUp;
            clamped = true;
            calcDims(mmPerPx, w, h);
        }

        out.Bbox     = bbox;
        out.WidthPx  = w;
        out.HeightPx = h;
        out.MmPerPx  = mmPerPx;
        out.Clamped  = clamped;
        return true;
    }

    void RasterizeSceneRgba(const TessellatedScene& tess,
                            const CanvasLayout& canvas,
                            bool darkBg,
                            float lineWidthPx,
                            RgbaImage& outImage)
    {
        outImage.Resize(canvas.WidthPx, canvas.HeightPx);
        if (darkBg)
            outImage.Clear(0u, 0u, 0u, 255u);
        else
            outImage.Clear(255u, 255u, 255u, 255u);

        if (canvas.WidthPx <= 0 || canvas.HeightPx <= 0 || !(canvas.MmPerPx > 0.0))
            return;

        const double invRes = 1.0 / canvas.MmPerPx;
        const double offX   = tess.RenderOrigin.x - canvas.Bbox[0];
        const double offY   = canvas.Bbox[3] - tess.RenderOrigin.y;
        const float  lw     = std::clamp(lineWidthPx, 1.0f, 4.0f);

        auto toPx = [&](const Math::Float3& p, double& sx, double& sy) {
            sx = (offX + static_cast<double>(p.x)) * invRes;
            sy = (offY - static_cast<double>(p.y)) * invRes;
        };

        // 0. 最底层先光栅化光栅图像（IMAGE）与 OLE 快照（OLE2FRAME），保证边框/标注线压在图像之上
        RasterizeImages(tess, canvas, toPx,
            [&](int x, int y, ColorRgba8 col) { BlendPixel(outImage, x, y, col); });

        // 1. 光栅化填充三角形（HATCH 实体填充、宽多段线、TTF 字体轮廓）
        for (size_t i = 0; i + 2 < tess.Fills.size(); i += 3)
        {
            double x0, y0, x1, y1, x2, y2;
            toPx(tess.Fills[i].pos,     x0, y0);
            toPx(tess.Fills[i + 1].pos, x1, y1);
            toPx(tess.Fills[i + 2].pos, x2, y2);
            const ColorRgba8 col = MapVertexColor(tess.Fills[i].color, darkBg);

            const int plotted = RasterizeTriangleImpl(
                x0, y0, x1, y1, x2, y2, canvas.WidthPx, canvas.HeightPx,
                [&](int x, int y) { BlendPixel(outImage, x, y, col, 1.0f); });

            // 亚像素极细三角（如缩小后的宽多段线或细笔画 TTF）：仅对 >= 0.35px 的有效边柔和补线，
            // 防止极微小 TTF 笔画碎片全不透明描边粘连成黑墨团
            if (plotted == 0)
            {
                const double d01 = (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0);
                const double d12 = (x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1);
                const double d20 = (x0 - x2) * (x0 - x2) + (y0 - y2) * (y0 - y2);
                const double maxD = std::max({ d01, d12, d20 });
                if (maxD >= 0.1225)
                {
                    ColorRgba8 softCol = col;
                    softCol.a = static_cast<uint8_t>((static_cast<int>(col.a) * 153 + 127) / 255);
                    if (d01 >= d12 && d01 >= d20)      DrawLineRgbaAA(outImage, x0, y0, x1, y1, softCol);
                    else if (d12 >= d20)               DrawLineRgbaAA(outImage, x1, y1, x2, y2, softCol);
                    else                               DrawLineRgbaAA(outImage, x2, y2, x0, y0, softCol);
                }
            }
        }

        // 2. 光栅化线段对
        for (size_t i = 0; i + 1 < tess.Lines.size(); i += 2)
        {
            double x0, y0, x1, y1;
            toPx(tess.Lines[i].pos,     x0, y0);
            toPx(tess.Lines[i + 1].pos, x1, y1);
            const ColorRgba8 col = MapVertexColor(tess.Lines[i].color, darkBg);

            if (lw <= 1.25f)
                DrawLineRgbaAA(outImage, x0, y0, x1, y1, col);
            else
                DrawThickLineRgba(outImage, x0, y0, x1, y1, lw, col);
        }

        // 3. 光栅化独立点
        for (const auto& pt : tess.Points)
        {
            double sx, sy;
            toPx(pt.pos, sx, sy);
            const ColorRgba8 col = MapVertexColor(pt.color, darkBg);
            BlendPixel(outImage, static_cast<int>(std::lround(sx)), static_cast<int>(std::lround(sy)), col, 1.0f);
        }
    }

    uint64_t RasterizeSceneMask(const TessellatedScene& tess,
                                const CanvasLayout& canvas,
                                float lineWidthPx,
                                std::vector<uint8_t>& outMask)
    {
        const size_t total = static_cast<size_t>(canvas.WidthPx) * static_cast<size_t>(canvas.HeightPx);
        outMask.assign(total, 0u);
        if (canvas.WidthPx <= 0 || canvas.HeightPx <= 0 || !(canvas.MmPerPx > 0.0))
            return 0;

        const double invRes = 1.0 / canvas.MmPerPx;
        const double offX   = tess.RenderOrigin.x - canvas.Bbox[0];
        const double offY   = canvas.Bbox[3] - tess.RenderOrigin.y;
        const float  lw     = std::clamp(lineWidthPx, 1.0f, 4.0f);
        const int    w      = canvas.WidthPx;
        const int    h      = canvas.HeightPx;

        auto toPx = [&](const Math::Float3& p, double& sx, double& sy) {
            sx = (offX + static_cast<double>(p.x)) * invRes;
            sy = (offY - static_cast<double>(p.y)) * invRes;
        };

        if (!tess.Images.empty())
        {
            // 复用掩膜按绘制序在白底上合成墨量，保留彩色笔画，白底可盖住先画的图。
            RasterizeImages(tess, canvas, toPx, [&](int x, int y, ColorRgba8 col) {
                uint8_t& ink = outMask[static_cast<size_t>(y) * w + x];
                const int strength = 255 - std::min({ col.r, col.g, col.b });
                ink = static_cast<uint8_t>((strength * col.a + ink * (255 - col.a) + 127) / 255);
            });
            for (uint8_t& ink : outMask)
                ink = ink >= 255 - kWhiteThreshold ? 1u : 0u;
        }

        for (size_t i = 0; i + 2 < tess.Fills.size(); i += 3)
        {
            double x0, y0, x1, y1, x2, y2;
            toPx(tess.Fills[i].pos,     x0, y0);
            toPx(tess.Fills[i + 1].pos, x1, y1);
            toPx(tess.Fills[i + 2].pos, x2, y2);
            const int plotted = RasterizeTriangleImpl(
                x0, y0, x1, y1, x2, y2, w, h,
                [&](int x, int y) { PlotMask(outMask, w, h, x, y); });
            if (plotted == 0)
            {
                const double d01 = (x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0);
                const double d12 = (x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1);
                const double d20 = (x0 - x2) * (x0 - x2) + (y0 - y2) * (y0 - y2);
                if (d01 >= d12 && d01 >= d20)      DrawLineMask1Px(outMask, w, h, x0, y0, x1, y1);
                else if (d12 >= d20)               DrawLineMask1Px(outMask, w, h, x1, y1, x2, y2);
                else                               DrawLineMask1Px(outMask, w, h, x2, y2, x0, y0);
            }
        }

        for (size_t i = 0; i + 1 < tess.Lines.size(); i += 2)
        {
            double x0, y0, x1, y1;
            toPx(tess.Lines[i].pos,     x0, y0);
            toPx(tess.Lines[i + 1].pos, x1, y1);
            if (lw <= 1.25f)
                DrawLineMask1Px(outMask, w, h, x0, y0, x1, y1);
            else
                DrawThickLineMask(outMask, w, h, x0, y0, x1, y1, lw);
        }

        for (const auto& pt : tess.Points)
        {
            double sx, sy;
            toPx(pt.pos, sx, sy);
            PlotMask(outMask, w, h, static_cast<int>(std::lround(sx)), static_cast<int>(std::lround(sy)));
        }

        uint64_t count = 0;
        for (uint8_t v : outMask)
            count += v;
        return count;
    }

    void CompositeCompareOverlay(const std::vector<uint8_t>& maskA,
                                 const std::vector<uint8_t>& maskB,
                                 int width,
                                 int height,
                                 bool darkBg,
                                 RgbaImage& outImage)
    {
        outImage.Resize(width, height);
        const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
        const uint8_t bg = darkBg ? 0u : 255u;
        uint8_t* dst = outImage.Pixels.data();

        for (size_t i = 0; i < n; ++i)
        {
            const bool a = i < maskA.size() && maskA[i] != 0;
            const bool b = i < maskB.size() && maskB[i] != 0;
            if (a && b)
            {
                dst[0] = 0x8Cu; dst[1] = 0x8Cu; dst[2] = 0x8Cu; dst[3] = 255u;   // 重合深灰 #8C8C8C
            }
            else if (a)
            {
                dst[0] = 0x00u; dst[1] = 0x9Eu; dst[2] = 0xB8u; dst[3] = 255u;   // A 独有青 #009EB8
            }
            else if (b)
            {
                dst[0] = 0xD9u; dst[1] = 0x1Fu; dst[2] = 0x1Fu; dst[3] = 255u;   // B 独有红 #D91F1F
            }
            else
            {
                dst[0] = bg;    dst[1] = bg;    dst[2] = bg;    dst[3] = 255u;
            }
            dst += 4;
        }
    }

    void CompositeDiffOverlay(const std::vector<uint8_t>& maskA,
                              const std::vector<uint8_t>& maskB,
                              const std::vector<uint8_t>& aOnly,
                              const std::vector<uint8_t>& bOnly,
                              int width,
                              int height,
                              RgbaImage& outImage)
    {
        outImage.Resize(width, height);
        const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
        uint8_t* dst = outImage.Pixels.data();

        for (size_t i = 0; i < n; ++i)
        {
            const bool a  = i < maskA.size() && maskA[i] != 0;
            const bool b  = i < maskB.size() && maskB[i] != 0;
            const bool ao = i < aOnly.size() && aOnly[i] != 0;
            const bool bo = i < bOnly.size() && bOnly[i] != 0;

            if (ao && !bo)
            {
                dst[0] = 0x00u; dst[1] = 0x9Eu; dst[2] = 0xB8u; dst[3] = 255u;   // A 独有青 #009EB8
            }
            else if (bo && !ao)
            {
                dst[0] = 0xD9u; dst[1] = 0x1Fu; dst[2] = 0x1Fu; dst[3] = 255u;   // B 独有红 #D91F1F
            }
            else if (ao && bo)
            {
                dst[0] = 0x8Cu; dst[1] = 0x8Cu; dst[2] = 0x8Cu; dst[3] = 255u;
            }
            else if (a && b)
            {
                dst[0] = 0x8Cu; dst[1] = 0x8Cu; dst[2] = 0x8Cu; dst[3] = 255u;   // 精确重合深灰 #8C8C8C
            }
            else if (a || b)
            {
                dst[0] = 0xD1u; dst[1] = 0xD1u; dst[2] = 0xD1u; dst[3] = 255u;   // 容差内重合浅灰 #D1D1D1
            }
            else
            {
                dst[0] = 255u;  dst[1] = 255u;  dst[2] = 255u;  dst[3] = 255u;   // 背景白
            }
            dst += 4;
        }
    }

    void DrawRegionBoxWithLabel(RgbaImage& image,
                                int x0, int y0, int x1, int y1,
                                int labelNumber,
                                uint8_t r, uint8_t g, uint8_t b,
                                int thickness,
                                int outerPadPx)
    {
        if (image.Width <= 0 || image.Height <= 0)
            return;
        if (x0 > x1) std::swap(x0, x1);
        if (y0 > y1) std::swap(y0, y1);

        const int t   = std::max(1, thickness);
        // 外框相对紧致差异框 [x0..x1, y0..y1] 向外扩充（默认外沿 +5px、线宽 3px -> 内侧保留 2px 呼吸留白）
        const int pad = std::max(outerPadPx, t + 2);
        const int ox0 = std::clamp(x0 - pad, 0, image.Width - 1);
        const int oy0 = std::clamp(y0 - pad, 0, image.Height - 1);
        const int ox1 = std::clamp(x1 + pad, 0, image.Width - 1);
        const int oy1 = std::clamp(y1 + pad, 0, image.Height - 1);

        auto isDiffInk = [](const uint8_t* p) -> bool {
            // 保护 A 独有青 (#009EB8) 与 B 独有红 (#D91F1F)，画布边缘夹紧时也绝不吞掉真实差异线
            return (p[0] == 0x00u && p[1] == 0x9Eu && p[2] == 0xB8u)
                || (p[0] == 0xD9u && p[1] == 0x1Fu && p[2] == 0x1Fu);
        };

        auto putBorder = [&](int x, int y, uint8_t cr, uint8_t cg, uint8_t cb) {
            if (x < 0 || x >= image.Width || y < 0 || y >= image.Height)
                return;
            uint8_t* p = image.Pixels.data()
                       + (static_cast<size_t>(y) * static_cast<size_t>(image.Width) + static_cast<size_t>(x)) * 4u;
            if (isDiffInk(p))
                return;
            p[0] = cr; p[1] = cg; p[2] = cb; p[3] = 255u;
        };

        auto putBadge = [&](int x, int y, uint8_t cr, uint8_t cg, uint8_t cb) {
            if (x < 0 || x >= image.Width || y < 0 || y >= image.Height)
                return;
            uint8_t* p = image.Pixels.data()
                       + (static_cast<size_t>(y) * static_cast<size_t>(image.Width) + static_cast<size_t>(x)) * 4u;
            if (isDiffInk(p))
                return;
            p[0] = cr; p[1] = cg; p[2] = cb; p[3] = 255u;
        };

        for (int k = 0; k < t; ++k)
        {
            for (int x = ox0; x <= ox1; ++x)
            {
                putBorder(x, oy0 + k, r, g, b);
                putBorder(x, oy1 - k, r, g, b);
            }
            for (int y = oy0; y <= oy1; ++y)
            {
                putBorder(ox0 + k, y, r, g, b);
                putBorder(ox1 - k, y, r, g, b);
            }
        }

        if (labelNumber <= 0)
            return;

        // 在外框左上角外侧画橙底白字角标（#1, #2...），顶部放不下时放到底部外侧，避免遮挡框内差异
        const std::string text = "#" + std::to_string(labelNumber);
        const int scale = 2;
        const int glyphW = 5 * scale;
        const int glyphH = 7 * scale;
        const int gap    = scale;
        const int bpad   = 3;
        const int badgeW = static_cast<int>(text.size()) * (glyphW + gap) - gap + bpad * 2;
        const int badgeH = glyphH + bpad * 2;
        const int bx0    = std::clamp(ox0, 0, std::max(0, image.Width - badgeW));
        int by0          = oy0 - badgeH;
        if (by0 < 0)
            by0 = (oy1 + 1 + badgeH <= image.Height) ? (oy1 + 1) : 0;

        for (int y = by0; y < by0 + badgeH; ++y)
            for (int x = bx0; x < bx0 + badgeW; ++x)
                putBadge(x, y, r, g, b);

        int cx = bx0 + bpad;
        const int cy = by0 + bpad;
        for (char ch : text)
        {
            const uint8_t* rows = Glyph5x7(ch);
            if (rows)
            {
                for (int row = 0; row < 7; ++row)
                {
                    for (int col = 0; col < 5; ++col)
                    {
                        if ((rows[row] & (1u << (4 - col))) != 0)
                        {
                            for (int sy = 0; sy < scale; ++sy)
                                for (int sx = 0; sx < scale; ++sx)
                                    putBadge(cx + col * scale + sx, cy + row * scale + sy, 255u, 255u, 255u);
                        }
                    }
                }
            }
            cx += glyphW + gap;
        }
    }

    bool RunRenderCommand(const RenderOptions& opts,
                          RenderResult& result,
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

        // 提前校验输入/输出路径身份冲突，杜绝覆盖源 DWG（CAD-22）
        const bool isCompare = !opts.ComparePath.empty();
        {
            std::vector<PathGuardEntry> inputs = { { "主图", opts.InputPath } };
            if (isCompare)
                inputs.push_back({ "对比图", opts.ComparePath });
            std::string conflictCode, conflictMsg;
            if (!ValidateIoPathConflicts(inputs, { { "输出 PNG", opts.OutputPngPath } }, &conflictCode, &conflictMsg))
                return fail(conflictCode.c_str(), conflictMsg, true);
        }

        // 先提前校验正则表达式与显式字体目录（CAD-34）
        std::string err;
        if (!ValidateRegexPattern(opts.IncludeLayersRegex, &err))
            return fail("INVALID_REGEX", err, true);
        if (!ValidateRegexPattern(opts.ExcludeLayersRegex, &err))
            return fail("INVALID_REGEX", err, true);

        FontSystem fontSystem;
        FontDirResolution fontRes;
        if (!InitHeadlessFontSystem(fontSystem, opts.FontsDir, opts.FontsDirExplicit, &fontRes, &err))
            return fail("INVALID_FONTS_DIR", err, true);

        Scene sceneA;
        CadSemanticSnapshot snapA;
        if (!LoadCadFileWithSemantics(opts.InputPath, sceneA, snapA, &err))
            return fail("LOAD_FAILED", err.empty() ? ("无法加载主图：" + opts.InputPath) : err, false);

        const int layoutIdxA = ResolveLayoutIndex(sceneA, opts.LayoutName, &err);
        if (layoutIdxA < 0)
            return fail("LAYOUT_NOT_FOUND", err, true);

        Scene sceneB;
        CadSemanticSnapshot snapB;
        int layoutIdxB = -1;
        std::string layoutNameB;
        if (isCompare)
        {
            if (!LoadCadFileWithSemantics(opts.ComparePath, sceneB, snapB, &err))
                return fail("LOAD_FAILED", err.empty() ? ("无法加载对比图：" + opts.ComparePath) : err, false);

            layoutIdxB = ResolveCompareLayoutIndex(sceneA, layoutIdxA, sceneB, opts.LayoutNameB, &err);
            if (layoutIdxB < 0)
                return fail("LAYOUT_NOT_FOUND", err, true);
            layoutNameB = sceneB.Layouts()[static_cast<size_t>(layoutIdxB)].Model
                            ? "Model"
                            : sceneB.Layouts()[static_cast<size_t>(layoutIdxB)].Name;
        }

        std::array<double, 4> bbox{};
        int outliersSkipped = 0;
        if (opts.HasBbox)
        {
            bbox = opts.Bbox;
        }
        else if (isCompare)
        {
            // CAD-15：双图对比默认窗口采用对齐后 A 与变换到 A 坐标系的 B 的边界并集（允许旧布局为空）
            if (!ComputeCompareUnionBbox(sceneA, layoutIdxA, sceneB, layoutIdxB,
                                         opts.OffsetDx, opts.OffsetDy, bbox, /*expandMargin*/ true, &outliersSkipped))
                return fail("EMPTY_LAYOUT", "对比图 A/B 目标布局中均没有可渲染的可见图元", false);
        }
        else
        {
            if (!ComputeLayoutBbox(sceneA, layoutIdxA, bbox, /*expandMargin*/ true, &outliersSkipped))
                return fail("EMPTY_LAYOUT", "目标布局中没有可渲染的可见图元", false);
        }

        CanvasLayout canvas;
        if (!ComputeCanvasLayout(bbox, opts.MmPerPx, opts.MaxPx, kHardMaxTotalPx, canvas, &err))
            return fail("INVALID_CANVAS", err, true);

        TessellateFilter filter;
        filter.IncludeLayersRegex = opts.IncludeLayersRegex;
        filter.ExcludeLayersRegex = opts.ExcludeLayersRegex;
        filter.ExcludeAnnotations = opts.ExcludeAnnotations;
        filter.ExcludeFrames      = opts.ExcludeFrames;
        filter.SetDrawingPath(opts.InputPath);

        TessellatedScene tessA;
        if (!TessellateSceneLayout(sceneA, layoutIdxA, canvas.Bbox, canvas.MmPerPx,
                                   static_cast<double>(canvas.HeightPx), filter, fontSystem, tessA, &err))
            return fail("TESSELLATE_FAILED", err, false);

        RgbaImage image;
        int totalRendered = tessA.Stats.EntitiesRendered;
        int totalFiltered = tessA.Stats.EntitiesFiltered;
        int totalFrames   = tessA.Stats.FramesExcluded;

        if (!isCompare)
        {
            RasterizeSceneRgba(tessA, canvas, opts.DarkBg, opts.LineWidthPx, image);
        }
        else
        {
            // B 侧窗口按 -(dx, dy) 平移，使 B + (dx, dy) 与 A 像素对齐
            CanvasLayout canvasB = canvas;
            canvasB.Bbox = {
                canvas.Bbox[0] - opts.OffsetDx,
                canvas.Bbox[1] - opts.OffsetDy,
                canvas.Bbox[2] - opts.OffsetDx,
                canvas.Bbox[3] - opts.OffsetDy
            };

            TessellatedScene tessB;
            filter.SetDrawingPath(opts.ComparePath);
            if (!TessellateSceneLayout(sceneB, layoutIdxB, canvasB.Bbox, canvasB.MmPerPx,
                                       static_cast<double>(canvasB.HeightPx), filter, fontSystem, tessB, &err))
                return fail("TESSELLATE_FAILED", err, false);

            totalRendered += tessB.Stats.EntitiesRendered;
            totalFiltered += tessB.Stats.EntitiesFiltered;
            totalFrames   += tessB.Stats.FramesExcluded;

            std::vector<uint8_t> maskA, maskB;
            RasterizeSceneMask(tessA, canvas,  opts.LineWidthPx, maskA);
            RasterizeSceneMask(tessB, canvasB, opts.LineWidthPx, maskB);
            CompositeCompareOverlay(maskA, maskB, canvas.WidthPx, canvas.HeightPx, opts.DarkBg, image);
        }

        if (!WritePngFile(opts.OutputPngPath, image, &err))
            return fail("WRITE_PNG_FAILED", err, false);

        const auto t1 = std::chrono::steady_clock::now();
        result.Mode             = isCompare ? "compare" : "single";
        result.OutputPath       = opts.OutputPngPath;
        result.LayoutName       = sceneA.Layouts()[static_cast<size_t>(layoutIdxA)].Model
                                    ? "Model"
                                    : sceneA.Layouts()[static_cast<size_t>(layoutIdxA)].Name;
        result.LayoutNameB      = layoutNameB;
        result.Bbox             = canvas.Bbox;
        result.OffsetBToA       = { opts.OffsetDx, opts.OffsetDy };
        result.WidthPx          = canvas.WidthPx;
        result.HeightPx         = canvas.HeightPx;
        result.MmPerPx          = canvas.MmPerPx;
        result.Clamped          = canvas.Clamped;
        result.Bg               = opts.DarkBg ? "black" : "white";
        result.FontsDir         = fontRes.ResolvedDir;
        result.FontsFallback    = fontRes.UsedFallback;
        result.EntitiesRendered       = totalRendered;
        result.EntitiesFiltered       = totalFiltered;
        result.FramesExcluded         = totalFrames;
        result.OutlierEntitiesSkipped = outliersSkipped;
        result.ElapsedMs              = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
        return true;
    }

    std::string FormatRenderResultJson(const RenderResult& r, bool pretty)
    {
        JsonWriter j(pretty);
        j.BeginObject();
        j.KeyBool("ok", true);
        j.KeyString("command", "render");
        j.KeyString("mode", r.Mode);
        j.KeyString("output_path", r.OutputPath);
        j.KeyString("layout", r.LayoutName);
        j.KeyOptString("layout_b", r.LayoutNameB);

        j.Key("bbox");
        j.BeginArray();
        for (double v : r.Bbox) j.Double(v, 4);
        j.EndArray();

        j.Key("offset_b_to_a");
        j.BeginArray();
        j.Double(r.OffsetBToA[0], 4);
        j.Double(r.OffsetBToA[1], 4);
        j.EndArray();

        j.Key("canvas_px");
        j.BeginArray();
        j.Int(r.WidthPx);
        j.Int(r.HeightPx);
        j.EndArray();

        j.KeyDouble("mm_per_px", r.MmPerPx, 4);
        j.KeyBool("clamped", r.Clamped);
        j.KeyString("bg", r.Bg);
        j.KeyOptString("fonts_dir", r.FontsDir);
        j.KeyBool("fonts_fallback", r.FontsFallback);
        j.KeyInt("entities_rendered", r.EntitiesRendered);
        j.KeyInt("entities_filtered", r.EntitiesFiltered);
        j.KeyInt("frames_excluded", r.FramesExcluded);
        j.KeyInt("outlier_entities_skipped", r.OutlierEntitiesSkipped);
        j.KeyInt("elapsed_ms", r.ElapsedMs);
        j.EndObject();
        return j.Take();
    }
}
