#pragma once
#include "Core/Entity/DimensionEntity.hpp"
#include <cmath>

namespace MiniCAD
{
    // 标注比例（对应 DXF 的 $DIMSCALE / DIMSTYLE 组码 40）。
    //
    // 标注样式里的字高、箭头、界线间隙等都是「出图尺寸」（毫米，GB 常用字高 3.5）。
    // 模型空间按 1:100 出图的图纸，实际字高 = 样式字高 × 100；新建标注不乘它，
    // 在几十米大的图上就成了几乎看不见的小字（#1307）。
    namespace DimScale
    {
        // 估算标注比例时，期望字高占视口高度的比例（约 1/100：整栋楼铺满屏幕时字高 ≈ 屏高的 1%）
        inline constexpr double kTextToViewHeight = 0.01;

        inline bool IsValid(double scale) { return std::isfinite(scale) && scale > 0.0; }

        // 取 1-2-5 序列（1、2、5、10、20、50 …）里按对数最近的一档，不小于 1
        inline double Snap(double raw)
        {
            if (!IsValid(raw) || raw <= 1.0)
                return 1.0;
            const double e = std::pow(10.0, std::floor(std::log10(raw)));
            const double m = raw / e;                    // [1, 10)
            const double step = m < 1.41421356 ? 1.0 : m < 3.16227766 ? 2.0 : m < 7.07106781 ? 5.0 : 10.0;
            return step * e;
        }

        // 读不到标注比例时按视口估算：字高 ≈ 视口高度 / 100，取 1-2-5 档（同一屏附近多次标注得到同一个比例）。
        // 只放大不缩小：小零件图上样式本身的字高就够用。
        inline double Estimate(double viewWorldHeight, double baseTextHeight)
        {
            if (!IsValid(viewWorldHeight) || !IsValid(baseTextHeight))
                return 1.0;
            return Snap(viewWorldHeight * kTextToViewHeight / baseTextHeight);
        }

        // 样式里的长度量统一乘标注比例（精度、终端形式、文字样式不变）
        inline DimStyle Apply(const DimStyle& base, double scale)
        {
            DimStyle s = base;
            if (!IsValid(scale))
                return s;
            s.TextHeight      *= scale;
            s.ArrowSize       *= scale;
            s.ExtLineExtend   *= scale;
            s.ExtLineOffset   *= scale;
            s.TextGap         *= scale;
            s.BaselineSpacing *= scale;
            return s;
        }
    }
}