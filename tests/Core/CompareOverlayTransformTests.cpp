#include "Viewport/CompareOverlayTransform.h"
#include "Viewport/Camera.h"

#include <cmath>
#include <cstdio>

using namespace MiniCAD;
using namespace MiniCAD::Math;

namespace
{
    int g_failures = 0;

    void Check(bool ok, const char* what)
    {
        std::printf("[%s] %s\n", ok ? "通过" : "失败", what);
        if (!ok)
            ++g_failures;
    }

    bool Near(double a, double b, double eps = 1e-9)
    {
        return std::abs(a - b) <= eps;
    }

    bool NearPt(const Point2& a, const Point2& b, double eps = 1e-9)
    {
        return Near(a.x, b.x, eps) && Near(a.y, b.y, eps);
    }
}

int RunCompareOverlayTransformTests()
{
    g_failures = 0;

    {
        CompareOverlayTransform id{};
        Check(NearPt(ApplyCompareTransform({ 10.0, -4.0 }, id), { 10.0, -4.0 }),
              "单位变换保持坐标不变");
    }

    {
        CompareOverlayTransform t;
        t.scale = 2.0;
        t.dx = 5.0;
        t.dy = -3.0;
        const Point2 p{ 4.0, 1.0 };
        const Point2 got = ApplyCompareTransform(p, t);
        Check(NearPt(got, { 13.0, -1.0 }), "仅缩放平移：2*(4,1)+(5,-3)=(13,-1)");
        Check(NearPt(ApplyCompareTransform(got, InvertCompareTransform(t)), p),
              "仅缩放平移的逆变换可逆");
    }

    {
        CompareOverlayTransform t;
        t.rotationDeg = 90.0;
        const Point2 p{ 3.0, 1.0 };
        Check(NearPt(ApplyCompareTransform(p, t), { -1.0, 3.0 }, 1e-12),
              "逆时针转 90°：(3,1) → (-1,3)");
        Check(NearPt(ApplyCompareTransform({ -1.0, 3.0 }, InvertCompareTransform(t)), p, 1e-12),
              "逆时针转 90° 可逆");
    }

    {
        CompareOverlayTransform t;
        t.flipX = true;
        t.rotationDeg = 90.0;
        t.scale = 0.5;
        t.dx = 100.0;
        t.dy = 20.0;
        const Point2 p{ 8.0, -2.0 };
        const Point2 q = ApplyCompareTransform(p, t);
        Check(NearPt(ApplyCompareTransform(q, InvertCompareTransform(t)), p, 1e-12),
              "缩放+旋转+镜像+平移往返可逆");
        const CompareOverlayTransform twice = InvertCompareTransform(InvertCompareTransform(t));
        Check(Near(twice.scale, t.scale) && Near(twice.dx, t.dx) && Near(twice.dy, t.dy)
                  && Near(twice.rotationDeg, t.rotationDeg) && twice.flipX == t.flipX && twice.flipY == t.flipY,
              "逆变换两次回到自身");
    }

    {
        // 旧公式：compShift 在无旋转时把 (P-co) 映到 (P-D)/scale
        CompareOverlayTransform t;
        t.scale = 2.0;
        t.dx = 10.0;
        t.dy = 4.0;
        const Point3 co{ 100.0, 40.0, 0.0 };
        const Point2 pBase{ 30.0, 12.0 };
        const Point3 v{ pBase.x - co.x, pBase.y - co.y, 0.0 };
        const Point3 mapped = CompareRenderShift(t, co) * v;
        const Point2 expected = ApplyCompareTransform(pBase, InvertCompareTransform(t));
        Check(Near(mapped.x, expected.x, 1e-12) && Near(mapped.y, expected.y, 1e-12),
              "无旋转时渲染平移矩阵与逆变换一致");
    }

    {
        CompareOverlayTransform t;
        t.rotationDeg = 90.0;
        t.flipY = true;
        t.scale = 3.0;
        t.dx = -7.0;
        t.dy = 11.0;
        const Point3 co{ 50.0, -8.0, 2.0 };
        const Point2 pBase{ 1.5, 9.0 };
        const Point3 v{ pBase.x - co.x, pBase.y - co.y, 0.0 };
        const Point3 mapped = CompareRenderShift(t, co) * v;
        const Point2 expected = ApplyCompareTransform(pBase, InvertCompareTransform(t));
        Check(Near(mapped.x, expected.x, 1e-9) && Near(mapped.y, expected.y, 1e-9),
              "有旋转镜像时渲染平移矩阵与逆变换一致");
    }

    {
        Camera cam(800.0, 600.0);
        cam.SetState({ { 100.0, 200.0, 0.0 }, 60.0 });
        const Point3 rightBefore = cam.ScreenToWorld(800, 300); // 右中
        const Point3 upBefore = cam.ScreenToWorld(400, 0);      // 上中（屏幕 y=0）
        cam.SetPlanOrientation(90.0, false, false);            // 内容逆时针转 90°
        // 视口不是正方形：上边缘到中心是半高，右边缘到中心是半宽，不是同一个世界距离，
        // 不能拿旋转后的右边缘去对旋转前的上边缘。应跟踪同一个世界点：
        // 它会出现在屏幕右侧，距中心仍是原来的半高像素。
        const Point2 upAfter = cam.WorldToScreen(upBefore);
        const double cx = cam.GetWidth() * 0.5, cy = cam.GetHeight() * 0.5;
        Check(Near(upAfter.x, cx + cy, 1e-6) && Near(upAfter.y, cy, 1e-6),
              "俯视旋转 90° 后，原先上方的世界点出现在屏幕右侧");
        cam.SetPlanOrientation(0.0, false, false);
        const Point3 rightRestored = cam.ScreenToWorld(800, 300);
        Check(Near(rightRestored.x, rightBefore.x, 1e-6) && Near(rightRestored.y, rightBefore.y, 1e-6),
              "清除俯视旋转后拾取恢复");
    }

    {
        Camera cam(800.0, 600.0);
        cam.SetState({ { 0.0, 0.0, 0.0 }, 40.0 });
        const Point3 right = cam.ScreenToWorld(800, 300);
        cam.SetPlanOrientation(0.0, true, false);
        const Point3 rightFlipped = cam.ScreenToWorld(800, 300);
        Check(Near(rightFlipped.x, -right.x, 1e-6) && Near(rightFlipped.y, right.y, 1e-6),
              "水平镜像后屏幕右侧对上世界 -X");
    }

    return g_failures;
}
