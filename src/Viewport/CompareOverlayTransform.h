#pragma once

#include "Core/Math/Mat4.hpp"
#include "Core/Math/Point2.hpp"

#include <cmath>

namespace MiniCAD
{
    // 叠图仿射：p_base = scale * R(rotationDeg) * F(flipX, flipY) * p_main + (dx, dy)
    // 旋转角为逆时针度数；镜像先于旋转，作用在主图坐标上（水平镜像=屏幕左右翻转）。
    struct CompareOverlayTransform
    {
        double scale       = 1.0;
        double dx          = 0.0;
        double dy          = 0.0;
        double rotationDeg = 0.0;
        bool   flipX       = false;
        bool   flipY       = false;
    };

    inline double NormalizeCompareRotationDeg(double deg)
    {
        if (!std::isfinite(deg))
            return 0.0;
        double m = std::fmod(deg, 360.0);
        if (m < 0.0)
            m += 360.0;
        return m;
    }

    inline CompareOverlayTransform NormalizeCompareTransform(const CompareOverlayTransform& t)
    {
        CompareOverlayTransform n = t;
        n.scale = (std::isfinite(t.scale) && t.scale > 1e-9) ? t.scale : 1.0;
        n.dx = std::isfinite(t.dx) ? t.dx : 0.0;
        n.dy = std::isfinite(t.dy) ? t.dy : 0.0;
        n.rotationDeg = NormalizeCompareRotationDeg(t.rotationDeg);
        n.flipX = t.flipX;
        n.flipY = t.flipY;
        return n;
    }

    inline Math::Point2 ApplyCompareLinear(const Math::Point2& p, const CompareOverlayTransform& t)
    {
        const CompareOverlayTransform n = NormalizeCompareTransform(t);
        const double x0 = n.flipX ? -p.x : p.x;
        const double y0 = n.flipY ? -p.y : p.y;
        const double rad = n.rotationDeg * (3.14159265358979323846 / 180.0);
        const double c = std::cos(rad);
        const double s = std::sin(rad);
        return { (c * x0 - s * y0) * n.scale, (s * x0 + c * y0) * n.scale };
    }

    inline Math::Point2 ApplyCompareTransform(const Math::Point2& p, const CompareOverlayTransform& t)
    {
        const CompareOverlayTransform n = NormalizeCompareTransform(t);
        const Math::Point2 q = ApplyCompareLinear(p, n);
        return { q.x + n.dx, q.y + n.dy };
    }

    inline CompareOverlayTransform InvertCompareTransform(const CompareOverlayTransform& t)
    {
        const CompareOverlayTransform n = NormalizeCompareTransform(t);
        const double detF = (n.flipX ? -1.0 : 1.0) * (n.flipY ? -1.0 : 1.0);
        CompareOverlayTransform inv;
        inv.scale = 1.0 / n.scale;
        inv.rotationDeg = detF < 0.0 ? n.rotationDeg : NormalizeCompareRotationDeg(-n.rotationDeg);
        inv.flipX = n.flipX;
        inv.flipY = n.flipY;
        const Math::Point2 mapped = ApplyCompareLinear({ n.dx, n.dy }, inv);
        inv.dx = -mapped.x;
        inv.dy = -mapped.y;
        if (inv.dx == 0.0) inv.dx = 0.0; // 避免 -0
        if (inv.dy == 0.0) inv.dy = 0.0;
        return NormalizeCompareTransform(inv);
    }

    // 行向量：P' = P * Sinv * R(-θ) * F，等于 Linv 的线性部分（不含平移）。
    inline Math::Mat4 CompareInverseLinearMatrix(const CompareOverlayTransform& t)
    {
        const CompareOverlayTransform n = NormalizeCompareTransform(t);
        const double invS = 1.0 / n.scale;
        const double rad = n.rotationDeg * (3.14159265358979323846 / 180.0);
        const double c = std::cos(rad);
        const double s = std::sin(rad);
        Math::Mat4 sInv = Math::Mat4::Scale({ invS, invS, 1.0 });
        Math::Mat4 rInv = Math::Mat4::Identity();
        rInv.m[0] = c;
        rInv.m[1] = -s;
        rInv.m[4] = s;
        rInv.m[5] = c;
        Math::Mat4 f = Math::Mat4::Scale({ n.flipX ? -1.0 : 1.0, n.flipY ? -1.0 : 1.0, 1.0 });
        return sInv * rInv * f;
    }

    // 顶点是 (P_base - renderOrigin)。乘上本矩阵后得到主图世界坐标 Linv(P_base - D)。
    inline Math::Mat4 CompareRenderShift(const CompareOverlayTransform& t, const Math::Point3& renderOrigin)
    {
        const CompareOverlayTransform n = NormalizeCompareTransform(t);
        const CompareOverlayTransform inv = InvertCompareTransform(n);
        const Math::Point2 delta = ApplyCompareLinear(
            { renderOrigin.x - n.dx, renderOrigin.y - n.dy }, inv);
        return CompareInverseLinearMatrix(n) * Math::Mat4::Translation({ delta.x, delta.y, renderOrigin.z });
    }

    inline void MapCompareBoundsInverse(
        const CompareOverlayTransform& t,
        double minX, double minY, double maxX, double maxY,
        double& outMinX, double& outMinY, double& outMaxX, double& outMaxY)
    {
        const CompareOverlayTransform inv = InvertCompareTransform(t);
        const Math::Point2 corners[4] = {
            ApplyCompareTransform({ minX, minY }, inv),
            ApplyCompareTransform({ maxX, minY }, inv),
            ApplyCompareTransform({ maxX, maxY }, inv),
            ApplyCompareTransform({ minX, maxY }, inv),
        };
        outMinX = outMaxX = corners[0].x;
        outMinY = outMaxY = corners[0].y;
        for (int i = 1; i < 4; ++i)
        {
            outMinX = corners[i].x < outMinX ? corners[i].x : outMinX;
            outMinY = corners[i].y < outMinY ? corners[i].y : outMinY;
            outMaxX = corners[i].x > outMaxX ? corners[i].x : outMaxX;
            outMaxY = corners[i].y > outMaxY ? corners[i].y : outMaxY;
        }
    }
}
