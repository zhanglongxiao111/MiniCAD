#pragma once
#include "Database/UnknownObjects.h"
#include "Codec/CodePage.h"
#include "Dwg/Read/DwgBitReader.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace MiniCAD::Proxy
{
    struct ProxyGraphics
    {
        std::vector<std::unique_ptr<MiniDWG::Entity>> Entities;
        std::size_t Skipped = 0;   // 跳过的记录（不支持的类型、数据不合理的记录）
    };

    // 记录里的图层 / 线型是表内序号，文字只给字体文件名：由调用方按图纸提供映射
    struct ProxyGraphicsContext
    {
        std::vector<MiniDWG::Handle> Layers;      // 图层表的表项顺序
        std::vector<MiniDWG::Handle> LineTypes;   // 线型表的表项顺序
        MiniDWG::Handle ByLayerLineType = MiniDWG::kNullHandle;
        MiniDWG::Handle ByBlockLineType = MiniDWG::kNullHandle;
        std::function<MiniDWG::Handle(std::string_view font, std::string_view bigFont)> StyleForFont;
        MiniDWG::Codec::CodePage CodePage = MiniDWG::Codec::CodePage::Gbk;
    };

    namespace Detail
    {
        struct Reader
        {
            std::span<const std::uint8_t> Bytes;
            std::size_t Position = 0;
            bool Good = true;
            std::uint32_t Long()
            {
                if (Bytes.size() - Position < 4) { Good = false; return 0; }
                std::uint32_t value = 0;
                for (int i = 0; i < 4; ++i) value |= std::uint32_t(Bytes[Position++]) << (8 * i);
                return value;
            }
            double Double()
            {
                if (Bytes.size() - Position < 8) { Good = false; return 0; }
                std::uint64_t bits = 0;
                for (int i = 0; i < 8; ++i) bits |= std::uint64_t(Bytes[Position++]) << (8 * i);
                double value;
                std::memcpy(&value, &bits, sizeof(value));
                if (!std::isfinite(value)) Good = false;
                return value;
            }
            MiniDWG::XYZ Point() { const double x = Double(), y = Double(), z = Double(); return {x, y, z}; }
            void Align() { Position = std::min(Bytes.size(), (Position + 3) & ~std::size_t(3)); }
            std::string PaddedString()
            {
                const std::size_t start = Position;
                while (Position < Bytes.size() && Bytes[Position] != 0) ++Position;
                if (Position >= Bytes.size()) { Good = false; return {}; }
                std::string value(reinterpret_cast<const char*>(Bytes.data() + start), Position - start);
                ++Position;
                Align();
                return value;
            }
            std::string PaddedUnicodeString()
            {
                std::string value;
                for (;;)
                {
                    if (Bytes.size() - Position < 2) { Good = false; return {}; }
                    char32_t unit = Bytes[Position] | (char32_t(Bytes[Position + 1]) << 8);
                    Position += 2;
                    if (unit == 0) break;
                    if (unit >= 0xd800 && unit < 0xdc00 && Bytes.size() - Position >= 2)
                    {
                        const char32_t low = Bytes[Position] | (char32_t(Bytes[Position + 1]) << 8);
                        if (low >= 0xdc00 && low < 0xe000)
                        {
                            Position += 2;
                            unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
                        }
                    }
                    MiniDWG::Codec::AppendUtf8(value, unit);
                }
                Align();
                return value;
            }
            bool Done() const { return Good && Position == Bytes.size(); }
        };

        inline bool AxisZ(const MiniDWG::XYZ& normal)
        {
            return std::abs(normal.X) < 1e-9 && std::abs(normal.Y) < 1e-9 && std::abs(normal.Z - 1) < 1e-9;
        }
        // 坐标量级上限：超出的记录当作坏数据跳过，免得一条坏记录把整张图的范围撑到无穷大
        inline bool Sane(double v) { return std::isfinite(v) && std::abs(v) < 1e12; }
        inline bool Sane(const MiniDWG::XYZ& p) { return Sane(p.X) && Sane(p.Y) && Sane(p.Z); }

        // 行主序 4x4 仿射矩阵（列向量右乘：p' = M * p），对应 AcGi PushModelTransform(29/30) / PopModelTransform(31)
        struct Mat4
        {
            std::array<double, 16> M{
                1, 0, 0, 0,
                0, 1, 0, 0,
                0, 0, 1, 0,
                0, 0, 0, 1
            };
        };

        inline Mat4 Multiply(const Mat4& a, const Mat4& b)
        {
            Mat4 out{};
            for (int r = 0; r < 4; ++r)
                for (int c = 0; c < 4; ++c)
                {
                    double sum = 0.0;
                    for (int k = 0; k < 4; ++k) sum += a.M[r * 4 + k] * b.M[k * 4 + c];
                    out.M[r * 4 + c] = sum;
                }
            return out;
        }

        inline bool IsAffine(const Mat4& a)
        {
            for (double v : a.M)
                if (!Sane(v)) return false;
            return std::abs(a.M[12]) <= 1e-9 && std::abs(a.M[13]) <= 1e-9 &&
                   std::abs(a.M[14]) <= 1e-9 && std::abs(a.M[15] - 1.0) <= 1e-9;
        }

        inline MiniDWG::XYZ TransformPoint(const Mat4& a, const MiniDWG::XYZ& p)
        {
            return {
                a.M[0] * p.X + a.M[1] * p.Y + a.M[2] * p.Z + a.M[3],
                a.M[4] * p.X + a.M[5] * p.Y + a.M[6] * p.Z + a.M[7],
                a.M[8] * p.X + a.M[9] * p.Y + a.M[10] * p.Z + a.M[11]
            };
        }

        inline MiniDWG::XYZ TransformVector(const Mat4& a, const MiniDWG::XYZ& v)
        {
            return {
                a.M[0] * v.X + a.M[1] * v.Y + a.M[2] * v.Z,
                a.M[4] * v.X + a.M[5] * v.Y + a.M[6] * v.Z,
                a.M[8] * v.X + a.M[9] * v.Y + a.M[10] * v.Z
            };
        }

        inline double Dot(const MiniDWG::XYZ& a, const MiniDWG::XYZ& b)
        {
            return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        }

        inline MiniDWG::XYZ Cross(const MiniDWG::XYZ& a, const MiniDWG::XYZ& b)
        {
            return { a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X };
        }

        inline bool Normalize(const MiniDWG::XYZ& v, MiniDWG::XYZ& out)
        {
            const double len = std::sqrt(Dot(v, v));
            if (!std::isfinite(len) || len < 1e-12) return false;
            out = { v.X / len, v.Y / len, v.Z / len };
            return true;
        }

        // AutoCAD Arbitrary Axis Algorithm：由法向构造 OCS → WCS 正交基
        inline bool ArbitraryAxis(const MiniDWG::XYZ& normal, MiniDWG::XYZ& ux, MiniDWG::XYZ& uy, MiniDWG::XYZ& uz)
        {
            if (!Normalize(normal, uz)) return false;
            const MiniDWG::XYZ ref = (std::abs(uz.X) < 1.0 / 64.0 && std::abs(uz.Y) < 1.0 / 64.0)
                ? MiniDWG::XYZ{ 0.0, 1.0, 0.0 }
                : MiniDWG::XYZ{ 0.0, 0.0, 1.0 };
            if (!Normalize(Cross(ref, uz), ux)) return false;
            uy = Cross(uz, ux);
            return true;
        }

        inline bool FromNormal(const MiniDWG::XYZ& normal, Mat4& out)
        {
            MiniDWG::XYZ ux, uy, uz;
            if (!ArbitraryAxis(normal, ux, uy, uz)) return false;
            out.M = {
                ux.X, uy.X, uz.X, 0.0,
                ux.Y, uy.Y, uz.Y, 0.0,
                ux.Z, uy.Z, uz.Z, 0.0,
                0.0,  0.0,  0.0,  1.0
            };
            return true;
        }

        // 检验局部平面（法向 localNormal）经变换 m 后仍平行于世界 XY 平面且未退化，并输出其 2D 基底
        inline bool PlaneBasis(const Mat4& m, const MiniDWG::XYZ& localNormal,
                               MiniDWG::XYZ& lx, MiniDWG::XYZ& ly, MiniDWG::XYZ& lz,
                               MiniDWG::XYZ& wx, MiniDWG::XYZ& wy, double& det2)
        {
            if (!ArbitraryAxis(localNormal, lx, ly, lz)) return false;
            wx = TransformVector(m, lx);
            wy = TransformVector(m, ly);
            if (!Sane(wx) || !Sane(wy)) return false;
            const double sx = std::hypot(wx.X, wx.Y), sy = std::hypot(wy.X, wy.Y);
            if (!(sx > 1e-12) || !(sy > 1e-12)) return false;
            if (std::abs(wx.Z) > 1e-6 * sx || std::abs(wy.Z) > 1e-6 * sy) return false;
            det2 = wx.X * wy.Y - wx.Y * wy.X;
            return std::isfinite(det2) && std::abs(det2) > 1e-12 * sx * sy;
        }

        inline bool IsUniform2D(const MiniDWG::XYZ& wx, const MiniDWG::XYZ& wy, double& scale)
        {
            const double sx = std::hypot(wx.X, wx.Y), sy = std::hypot(wy.X, wy.Y);
            const double dot = wx.X * wy.X + wx.Y * wy.Y;
            if (std::abs(sx - sy) > 1e-5 * std::max(sx, sy) || std::abs(dot) > 1e-5 * sx * sy)
                return false;
            scale = 0.5 * (sx + sy);
            return std::isfinite(scale) && scale > 0.0;
        }

        // 将参数圆/圆弧 p(t) = wCenter + u*cos(t) + v*sin(t)（世界 XY 平面）映射为 Circle / Arc 或仿射 Ellipse
        inline std::unique_ptr<MiniDWG::Entity> MakeTransformedCircleOrArc(
            const MiniDWG::XYZ& wCenter, const MiniDWG::XYZ& u, const MiniDWG::XYZ& v,
            bool isArc, double startAngleLocal, double sweep)
        {
            using namespace MiniDWG;
            if (!Sane(wCenter) || !Sane(u) || !Sane(v)) return nullptr;
            const double det2 = u.X * v.Y - u.Y * v.X;
            if (!std::isfinite(det2) || std::abs(det2) <= 1e-24) return nullptr;

            double radius = 0.0;
            if (IsUniform2D(u, v, radius))
            {
                if (!Sane(radius)) return nullptr;
                if (!isArc)
                {
                    auto circle = std::make_unique<Circle>();
                    circle->Center = wCenter;
                    circle->Radius = radius;
                    return circle;
                }
                const double cs = std::cos(startAngleLocal), ss = std::sin(startAngleLocal);
                const double ce = std::cos(startAngleLocal + sweep), se = std::sin(startAngleLocal + sweep);
                const double wsx = u.X * cs + v.X * ss, wsy = u.Y * cs + v.Y * ss;
                const double wex = u.X * ce + v.X * se, wey = u.Y * ce + v.Y * se;
                auto arc = std::make_unique<Arc>();
                arc->Center = wCenter;
                arc->Radius = radius;
                arc->StartAngle = det2 > 0.0 ? std::atan2(wsy, wsx) : std::atan2(wey, wex);
                arc->EndAngle = arc->StartAngle + sweep;
                return arc;
            }

            // 非均匀缩放或错切：精确求解仿射椭圆长短轴与参数区间
            const double uu = u.X * u.X + u.Y * u.Y;
            const double vv = v.X * v.X + v.Y * v.Y;
            const double uv = u.X * v.X + u.Y * v.Y;
            double t0 = 0.5 * std::atan2(2.0 * uv, uu - vv);
            double c0 = std::cos(t0), s0 = std::sin(t0);
            double ax = u.X * c0 + v.X * s0, ay = u.Y * c0 + v.Y * s0;
            double bx = -u.X * s0 + v.X * c0, by = -u.Y * s0 + v.Y * c0;
            double aLen = std::hypot(ax, ay), bLen = std::hypot(bx, by);
            if (bLen > aLen)
            {
                t0 += kPi / 2.0;
                c0 = std::cos(t0); s0 = std::sin(t0);
                ax = u.X * c0 + v.X * s0; ay = u.Y * c0 + v.Y * s0;
                bx = -u.X * s0 + v.X * c0; by = -u.Y * s0 + v.Y * c0;
                aLen = std::hypot(ax, ay); bLen = std::hypot(bx, by);
            }
            if (!(aLen > 1e-12) || !(bLen > 1e-12) || !Sane(aLen) || !Sane(bLen)) return nullptr;

            auto ellipse = std::make_unique<Ellipse>();
            ellipse->Center = wCenter;
            ellipse->MajorAxisEndPoint = { ax, ay, 0.0 };
            ellipse->RadiusRatio = std::clamp(bLen / aLen, 1e-9, 1.0);
            if (!isArc)
            {
                ellipse->StartParameter = 0.0;
                ellipse->EndParameter = 2.0 * kPi;
            }
            else if (ax * by - ay * bx > 0.0)
            {
                ellipse->StartParameter = startAngleLocal - t0;
                ellipse->EndParameter = startAngleLocal + sweep - t0;
            }
            else
            {
                ellipse->StartParameter = t0 - (startAngleLocal + sweep);
                ellipse->EndParameter = t0 - startAngleLocal;
            }
            return ellipse;
        }

        // 记录 22 的 4 字节：通常是小端 uint32、颜色方法在最高字节（[b, g, r, method]）；
        // 也有写成 [method, r, g, b] 的。先按前者认，最高字节不是颜色方法时再按后者
        inline bool RawColor(std::uint32_t value, MiniDWG::Color& color)
        {
            auto isMethod = [](std::uint32_t m) { return m >= 0xc0 && m <= 0xc3; };
            std::uint32_t method = value >> 24, rgb = value & 0xffffff;
            if (!isMethod(method) && isMethod(value & 0xff))
            {
                method = value & 0xff;
                rgb = ((value >> 8) & 0xff) << 16 | ((value >> 16) & 0xff) << 8 | (value >> 24);
            }
            if (method == 0xc0) color = MiniDWG::Color::ByLayer();
            else if (method == 0xc1) color = MiniDWG::Color::ByBlock();
            else if (method == 0xc2) color = MiniDWG::Color::FromTrueColor(rgb);
            else if (method == 0xc3 && rgb <= 255) color = MiniDWG::Color(static_cast<std::int16_t>(rgb));
            else return false;
            return true;
        }
        inline void CopyAppearance(const MiniDWG::Entity& source, MiniDWG::Entity& destination)
        {
            destination.BookColorHandle = source.BookColorHandle;
            destination.Color = source.Color;
            destination.IsInvisible = source.IsInvisible;
            destination.LayerHandle = source.LayerHandle;
            destination.LineTypeHandle = source.LineTypeHandle;
            destination.LineTypeScale = source.LineTypeScale;
            destination.LineWeight = source.LineWeight;
            destination.MaterialHandle = source.MaterialHandle;
            destination.Transparency = source.Transparency;
        }
        inline bool ArcThrough(const MiniDWG::XYZ& a, const MiniDWG::XYZ& b, const MiniDWG::XYZ& c, MiniDWG::XYZ& center, double& radius)
        {
            const double d = 2 * (a.X * (b.Y - c.Y) + b.X * (c.Y - a.Y) + c.X * (a.Y - b.Y));
            const double scale = std::max({std::hypot(b.X - a.X, b.Y - a.Y), std::hypot(c.X - a.X, c.Y - a.Y), 1e-300});
            if (std::abs(d) < 1e-12 * scale * scale) return false;
            const double a2 = a.X * a.X + a.Y * a.Y, b2 = b.X * b.X + b.Y * b.Y, c2 = c.X * c.X + c.Y * c.Y;
            center = {(a2 * (b.Y - c.Y) + b2 * (c.Y - a.Y) + c2 * (a.Y - b.Y)) / d,
                      (a2 * (c.X - b.X) + b2 * (a.X - c.X) + c2 * (b.X - a.X)) / d, a.Z};
            radius = std::hypot(a.X - center.X, a.Y - center.Y);
            return std::isfinite(radius) && radius > 0;
        }
        // bulges 只用于单环（记录 33 的闭合多段线），与顶点一一对应；边界顶点的 Z 是凸度
        inline std::unique_ptr<MiniDWG::Hatch> SolidHatch(const std::vector<std::vector<MiniDWG::XYZ>>& loops,
                                                          const std::vector<double>* bulges = nullptr)
        {
            auto hatch = std::make_unique<MiniDWG::Hatch>();
            hatch->IsSolid = true;
            hatch->Pattern.Name = "SOLID";
            hatch->PatternType = MiniDWG::HatchPatternType::SolidFill;
            hatch->Elevation = loops.front().front().Z;
            for (const auto& loop : loops)
            {
                MiniDWG::HatchBoundaryPath path;
                path.Flags = MiniDWG::BoundaryPathFlags::Polyline;
                auto edge = std::make_unique<MiniDWG::HatchBoundaryPathPolyline>();
                edge->IsClosed = true;
                for (std::size_t i = 0; i < loop.size(); ++i)
                    edge->Vertices.push_back({loop[i].X, loop[i].Y, bulges && i < bulges->size() ? (*bulges)[i] : 0.0});
                path.Edges.push_back(std::move(edge));
                hatch->Paths.push_back(std::move(path));
            }
            return hatch;
        }
    }

    // 按代理图形记录格式生成可显示的图元。
    // 不支持的记录与数据不合理的记录只跳过那一条（计入 Skipped）；记录头损坏、裁剪记录（27/28）
    // 或非法的模型变换记录（29/30/31，跳过后后续图元位置会错）时整体失败；一个图元都没有时也返回失败
    inline bool Decode(const MiniDWG::UnknownEntity& source, ProxyGraphics& output,
                                    std::string* diagnostic = nullptr, const ProxyGraphicsContext* context = nullptr)
    {
        using namespace MiniDWG;
        output.Entities.clear();
        output.Skipped = 0;
        if (diagnostic) diagnostic->clear();
        auto fail = [&](const std::string& reason)
        {
            if (diagnostic) *diagnostic = reason;
            return false;
        };
        const auto& bytes = source.ProxyGraphics;
        if (bytes.size() < 8) return fail("proxy header is shorter than 8 bytes");
        if (bytes.size() > 32 * 1024 * 1024) return fail("proxy exceeds 32 MiB compatibility limit");
        ProxyGraphics parsed;
        Color color = source.Color;
        Handle layer = source.LayerHandle, lineType = source.LineTypeHandle;
        double lineTypeScale = source.LineTypeScale;
        LineWeightType lineWeight = source.LineWeight;
        bool fill = false;
        std::vector<Detail::Mat4> transforms;
        constexpr std::size_t kMaxTransformDepth = 64;
        if (!std::isfinite(lineTypeScale) || lineTypeScale <= 0) return fail("invalid inherited linetype scale");
        std::size_t offset = 8, records = 0, totalVertices = 0;
        std::string firstSkip;
        auto emit = [&](std::unique_ptr<Entity> primitive)
        {
            Detail::CopyAppearance(source, *primitive);
            primitive->Color = color;
            primitive->LayerHandle = layer;
            primitive->LineTypeHandle = lineType;
            primitive->LineTypeScale = lineTypeScale;
            primitive->LineWeight = lineWeight;
            parsed.Entities.push_back(std::move(primitive));
        };
        auto closedPolyline = [&](const std::vector<XYZ>& loop)
        {
            auto polyline = std::make_unique<LwPolyline>();
            polyline->Vertices.reserve(loop.size());
            for (const auto& p : loop)
            {
                LwPolylineVertex vertex; vertex.Location = {p.X, p.Y};
                polyline->Vertices.push_back(vertex);
            }
            polyline->Elevation = loop.front().Z;
            polyline->Flags = LwPolylineFlags::Closed;
            return polyline;
        };
        while (offset < bytes.size())
        {
            if (++records > 100000) return fail("proxy record limit exceeded");
            if (bytes.size() - offset < 8) return fail("truncated proxy record header at " + std::to_string(offset));
            Detail::Reader header{std::span(bytes).subspan(offset, 8)};
            const auto size = header.Long(), type = header.Long();
            const std::string where = "proxy type " + std::to_string(type) + " at " + std::to_string(offset) + ": ";
            if (size < 8 || size > bytes.size() - offset) return fail(where + "invalid record size");
            if (type == 27 || type == 28) return fail(where + "clip records are unsupported (no partial preview)");
            Detail::Reader r{std::span(bytes).subspan(offset + 8, size - 8)};
            offset += size;
            bool trailing = false;
            auto skip = [&](const std::string& reason)
            {
                ++parsed.Skipped;
                if (firstSkip.empty()) firstSkip = where + reason;
            };
            const bool hasTransform = !transforms.empty();
            switch (type)
            {
            case 1:
                if (r.Bytes.size() != 48) { skip("invalid extents size"); continue; }
                r.Point(); r.Point();
                break;
            case 29:
            case 30:
            {
                if (transforms.size() >= kMaxTransformDepth)
                    return fail(where + "model transform stack depth exceeded");
                Detail::Mat4 mat;
                if (r.Bytes.size() == 128)
                {
                    for (double& entry : mat.M) entry = r.Double();
                    if (!r.Good || !Detail::IsAffine(mat))
                        return fail(where + "invalid model transform matrix");
                }
                else if (type == 30 && r.Bytes.size() == 24)
                {
                    const auto normal = r.Point();
                    if (!r.Good || !Detail::FromNormal(normal, mat))
                        return fail(where + "invalid model transform normal");
                }
                else
                {
                    return fail(where + "invalid model transform payload size");
                }
                const Detail::Mat4 combined = hasTransform ? Detail::Multiply(transforms.back(), mat) : mat;
                if (!Detail::IsAffine(combined))
                    return fail(where + "concatenated model transform is non-finite or out of range");
                transforms.push_back(combined);
                break;
            }
            case 31:
                if (r.Bytes.size() != 0 || transforms.empty())
                    return fail(where + "invalid or unmatched pop model transform");
                transforms.pop_back();
                break;
            case 2:
            case 4:
            {
                if (r.Bytes.size() != (type == 2 ? 56u : 88u) && !(type == 4 && r.Bytes.size() == 92))
                    { skip("invalid circle/arc size"); continue; }
                const auto center = r.Point();
                const double radius = r.Double();
                const auto normal = r.Point();
                if (!hasTransform)
                {
                    if (!r.Good || radius <= 0 || !Detail::AxisZ(normal) || !Detail::Sane(center) || !Detail::Sane(radius))
                        { skip("requires sane positive radius and +Z plane"); continue; }
                    if (type == 2)
                    {
                        auto circle = std::make_unique<Circle>();
                        circle->Center = center; circle->Radius = radius; circle->Normal = normal;
                        emit(std::move(circle));
                    }
                    else
                    {
                        const auto start = r.Point();
                        const double sweep = r.Double();
                        if (!r.Good || std::abs(start.Z) > 1e-9 || std::hypot(start.X, start.Y) < 1e-12 ||
                            sweep <= 0 || sweep >= 2 * kPi)
                            { skip("unsupported or invalid arc direction/sweep"); continue; }
                        if (r.Bytes.size() == 92 && r.Long() != 0) { skip("unsupported arc type"); continue; }
                        auto arc = std::make_unique<Arc>();
                        arc->Center = center; arc->Radius = radius; arc->Normal = normal;
                        arc->StartAngle = std::atan2(start.Y, start.X);
                        arc->EndAngle = arc->StartAngle + sweep;
                        emit(std::move(arc));
                    }
                    break;
                }
                XYZ lx, ly, lz, wx, wy;
                double det2 = 0.0;
                if (!r.Good || !(radius > 0.0) || !Detail::Sane(center) || !Detail::Sane(radius) ||
                    !Detail::PlaneBasis(transforms.back(), normal, lx, ly, lz, wx, wy, det2))
                    { skip("requires sane positive radius and planar XY transform"); continue; }
                const XYZ wCenter = Detail::TransformPoint(transforms.back(), center);
                const XYZ u{ wx.X * radius, wx.Y * radius, 0.0 };
                const XYZ v{ wy.X * radius, wy.Y * radius, 0.0 };
                double startAngleLocal = 0.0, sweep = 0.0;
                if (type == 4)
                {
                    const auto start = r.Point();
                    sweep = r.Double();
                    if (r.Bytes.size() == 92 && r.Long() != 0) { skip("unsupported arc type"); continue; }
                    const double sx = Detail::Dot(start, lx), sy = Detail::Dot(start, ly), sz = Detail::Dot(start, lz);
                    const double slen = std::hypot(sx, sy);
                    if (!r.Good || !(slen >= 1e-12) || std::abs(sz) > 1e-6 * slen || sweep <= 0.0 || sweep >= 2.0 * kPi)
                        { skip("unsupported or invalid arc direction/sweep"); continue; }
                    startAngleLocal = std::atan2(sy, sx);
                }
                auto prim = Detail::MakeTransformedCircleOrArc(wCenter, u, v, type == 4, startAngleLocal, sweep);
                if (!prim) { skip("transformed circle/arc is degenerate"); continue; }
                emit(std::move(prim));
                break;
            }
            case 3:
            case 5:
            {
                if (r.Bytes.size() != 72 && r.Bytes.size() != 76) { skip("invalid 3-point circle/arc size"); continue; }
                const auto p1 = r.Point(), p2 = r.Point(), p3 = r.Point();
                if (r.Bytes.size() == 76 && r.Long() != 0) { skip("unsupported arc type"); continue; }
                if (!hasTransform)
                {
                    XYZ center; double radius = 0;
                    if (!r.Good || std::abs(p1.Z - p2.Z) > 1e-9 || std::abs(p1.Z - p3.Z) > 1e-9 ||
                        !Detail::ArcThrough(p1, p2, p3, center, radius) || !Detail::Sane(center) || !Detail::Sane(radius))
                        { skip("requires three distinct, non-collinear coplanar points"); continue; }
                    if (type == 3)
                    {
                        auto circle = std::make_unique<Circle>();
                        circle->Center = center; circle->Radius = radius;
                        emit(std::move(circle));
                        break;
                    }
                    const double a1 = std::atan2(p1.Y - center.Y, p1.X - center.X);
                    const double a3 = std::atan2(p3.Y - center.Y, p3.X - center.X);
                    const double cross = (p2.X - p1.X) * (p3.Y - p1.Y) - (p2.Y - p1.Y) * (p3.X - p1.X);
                    auto arc = std::make_unique<Arc>();
                    arc->Center = center; arc->Radius = radius;
                    arc->StartAngle = cross > 0 ? a1 : a3;
                    arc->EndAngle = cross > 0 ? a3 : a1;
                    if (arc->EndAngle <= arc->StartAngle) arc->EndAngle += 2 * kPi;
                    emit(std::move(arc));
                    break;
                }
                const XYZ v1{ p2.X - p1.X, p2.Y - p1.Y, p2.Z - p1.Z };
                const XYZ v2{ p3.X - p1.X, p3.Y - p1.Y, p3.Z - p1.Z };
                XYZ lx, ly, lz, wx, wy;
                double det2 = 0.0;
                if (!r.Good || !Detail::PlaneBasis(transforms.back(), Detail::Cross(v1, v2), lx, ly, lz, wx, wy, det2))
                    { skip("requires three non-collinear points in XY-mapped plane"); continue; }
                const XYZ q1{ Detail::Dot(p1, lx), Detail::Dot(p1, ly), 0.0 };
                const XYZ q2{ Detail::Dot(p2, lx), Detail::Dot(p2, ly), 0.0 };
                const XYZ q3{ Detail::Dot(p3, lx), Detail::Dot(p3, ly), 0.0 };
                XYZ lCenter2; double radius = 0.0;
                if (!Detail::ArcThrough(q1, q2, q3, lCenter2, radius))
                    { skip("requires three distinct, non-collinear coplanar points"); continue; }
                const double zPlane = Detail::Dot(p1, lz);
                const XYZ lCenter{
                    lx.X * lCenter2.X + ly.X * lCenter2.Y + lz.X * zPlane,
                    lx.Y * lCenter2.X + ly.Y * lCenter2.Y + lz.Y * zPlane,
                    lx.Z * lCenter2.X + ly.Z * lCenter2.Y + lz.Z * zPlane
                };
                const XYZ wCenter = Detail::TransformPoint(transforms.back(), lCenter);
                const XYZ u{ wx.X * radius, wx.Y * radius, 0.0 };
                const XYZ v{ wy.X * radius, wy.Y * radius, 0.0 };
                double startAngleLocal = 0.0, sweep = 0.0;
                if (type == 5)
                {
                    const double a1 = std::atan2(q1.Y - lCenter2.Y, q1.X - lCenter2.X);
                    const double a3 = std::atan2(q3.Y - lCenter2.Y, q3.X - lCenter2.X);
                    const double cross = (q2.X - q1.X) * (q3.Y - q1.Y) - (q2.Y - q1.Y) * (q3.X - q1.X);
                    startAngleLocal = cross > 0 ? a1 : a3;
                    double endAngleLocal = cross > 0 ? a3 : a1;
                    if (endAngleLocal <= startAngleLocal) endAngleLocal += 2.0 * kPi;
                    sweep = endAngleLocal - startAngleLocal;
                }
                auto prim = Detail::MakeTransformedCircleOrArc(wCenter, u, v, type == 5, startAngleLocal, sweep);
                if (!prim) { skip("transformed 3-point circle/arc is degenerate"); continue; }
                emit(std::move(prim));
                break;
            }
            case 6:
            case 7:
            case 32:
            {
                if (r.Bytes.size() < 4) { skip("missing vertex count"); continue; }
                const auto count = r.Long();
                const std::size_t normalBytes = type == 32 ? 24 : 0;
                if (count < (type == 7 ? 3u : 2u) || count > 1000000 ||
                    count > (r.Bytes.size() - 4) / 24 ||
                    r.Bytes.size() != 4 + std::size_t(count) * 24 + normalBytes ||
                    totalVertices + count > 1000000)
                    { skip("invalid/excessive vertex count or payload size"); continue; }
                totalVertices += count;
                std::vector<XYZ> points;
                points.reserve(count);
                bool ok = true;
                for (std::uint32_t i = 0; i < count && ok; ++i)
                {
                    const XYZ raw = r.Point();
                    points.push_back(hasTransform ? Detail::TransformPoint(transforms.back(), raw) : raw);
                    ok = r.Good && Detail::Sane(points.back()) && std::abs(points.back().Z - points.front().Z) <= 1e-9;
                }
                if (ok && type == 32)
                {
                    const XYZ normal = r.Point();
                    if (!hasTransform)
                    {
                        ok = r.Good && Detail::AxisZ(normal);
                    }
                    else
                    {
                        XYZ lx, ly, lz, wx, wy;
                        double det2 = 0.0;
                        ok = r.Good && Detail::PlaneBasis(transforms.back(), normal, lx, ly, lz, wx, wy, det2);
                    }
                }
                if (!ok) { skip("non-finite, non-planar or non +Z vertices"); continue; }
                if (type == 7 && fill)
                {
                    emit(Detail::SolidHatch({points}));
                    break;
                }
                if (type == 7)
                {
                    emit(closedPolyline(points));
                    break;
                }
                auto polyline = std::make_unique<LwPolyline>();
                polyline->Vertices.reserve(count);
                for (const auto& p : points)
                {
                    LwPolylineVertex vertex; vertex.Location = {p.X, p.Y};
                    polyline->Vertices.push_back(vertex);
                }
                polyline->Elevation = points.front().Z;
                emit(std::move(polyline));
                break;
            }
            case 9:
            {
                const auto count = r.Long();
                if (!r.Good || count < 3 || count > (r.Bytes.size() - 4) / 24 || totalVertices + count > 1000000)
                    { skip("invalid/excessive shell vertex count"); continue; }
                totalVertices += count;
                std::vector<XYZ> vertices(count);
                for (auto& v : vertices)
                {
                    const XYZ raw = r.Point();
                    v = hasTransform ? Detail::TransformPoint(transforms.back(), raw) : raw;
                }
                const auto entries = r.Long();
                bool ok = r.Good && entries <= (r.Bytes.size() - r.Position) / 4;
                for (const auto& v : vertices) ok = ok && Detail::Sane(v);
                std::vector<std::vector<std::vector<XYZ>>> faces;   // 面（外环 + 洞）
                for (std::uint32_t read = 0; ok && read < entries;)
                {
                    const auto edges = static_cast<std::int32_t>(r.Long());
                    const std::uint32_t n = static_cast<std::uint32_t>(edges < 0 ? -std::int64_t(edges) : edges);
                    if (!r.Good || n < 3 || n > entries - read - 1) { ok = false; break; }
                    read += 1 + n;
                    std::vector<XYZ> loop;
                    for (std::uint32_t i = 0; i < n && ok; ++i)
                    {
                        const auto index = r.Long();
                        ok = r.Good && index < count;
                        if (ok) loop.push_back(vertices[index]);
                        ok = ok && std::abs(loop.back().Z - loop.front().Z) <= 1e-9;
                    }
                    if (edges < 0 && !faces.empty()) faces.back().push_back(std::move(loop));
                    else faces.push_back({std::move(loop)});
                }
                if (!ok) { skip("invalid shell vertices or faces"); continue; }
                for (auto& face : faces)
                {
                    if (fill) emit(Detail::SolidHatch(face));
                    else for (const auto& loop : face) emit(closedPolyline(loop));
                }
                trailing = true;   // 之后的边 / 面属性不影响二维显示
                break;
            }
            case 10:
            case 11:
            case 36:
            case 38:
            {
                const bool unicode = type >= 36;
                const auto position = r.Point(), normal = r.Point(), direction = r.Point();
                double height = 0, width = 1;
                std::string value, font, bigFont;
                if (type == 10 || type == 36)
                {
                    height = r.Double(); width = r.Double(); r.Double();
                    value = unicode ? r.PaddedUnicodeString() : r.PaddedString();
                }
                else
                {
                    value = unicode ? r.PaddedUnicodeString() : r.PaddedString();
                    r.Long(); r.Long();
                    height = r.Double(); width = r.Double(); r.Double(); r.Double();
                    for (int i = 0; i < 5; ++i) r.Long();
                    font = unicode ? r.PaddedUnicodeString() : r.PaddedString();
                    bigFont = unicode ? r.PaddedUnicodeString() : r.PaddedString();
                }
                XYZ outPos = position;
                double outHeight = height;
                double outWidth = width > 0 ? width : 1.0;
                double outRotation = 0.0;
                if (!hasTransform)
                {
                    if (!r.Good || !Detail::AxisZ(normal) || !(height > 0) || std::hypot(direction.X, direction.Y) < 1e-12 ||
                        !Detail::Sane(position) || !Detail::Sane(height))
                        { skip("invalid text record"); continue; }
                    outRotation = std::atan2(direction.Y, direction.X);
                }
                else
                {
                    XYZ lz, lx;
                    if (!r.Good || !(height > 0) || !Detail::Sane(position) || !Detail::Sane(height) ||
                        !Detail::Normalize(normal, lz) || !Detail::Normalize(direction, lx) ||
                        std::abs(Detail::Dot(lx, lz)) > 1e-6)
                        { skip("invalid text record"); continue; }
                    const XYZ ly = Detail::Cross(lz, lx);
                    const XYZ wx = Detail::TransformVector(transforms.back(), lx);
                    const XYZ wy = Detail::TransformVector(transforms.back(), ly);
                    const double scaleX = std::hypot(wx.X, wx.Y);
                    const double scaleY = std::hypot(wy.X, wy.Y);
                    outPos = Detail::TransformPoint(transforms.back(), position);
                    outHeight = height * scaleY;
                    if (!(scaleX > 1e-12) || !(scaleY > 1e-12) ||
                        std::abs(wx.Z) > 1e-6 * scaleX || std::abs(wy.Z) > 1e-6 * scaleY ||
                        !Detail::Sane(outPos) || !Detail::Sane(outHeight))
                        { skip("non-planar or degenerate transformed text record"); continue; }
                    outWidth = (width > 0 ? width : 1.0) * (scaleX / scaleY);
                    outRotation = std::atan2(wx.Y, wx.X);
                }
                auto text = std::make_unique<TextEntity>();
                text->InsertPoint = outPos;
                text->Height = outHeight;
                text->WidthFactor = outWidth;
                text->Rotation = outRotation;
                text->Value = Codec::DecodeUnicodeEscapes(unicode ? value
                    : Codec::ToUtf8(value, context ? context->CodePage : Codec::CodePage::Gbk));
                if (context && context->StyleForFont)
                    text->StyleHandle = context->StyleForFont(font, bigFont);
                trailing = true;   // 有的写法在末尾多补对齐字节
                if (!text->Value.empty()) emit(std::move(text));
                break;
            }
            case 14:
            {
                const auto aci = r.Long();
                if (r.Bytes.size() != 4 || aci > 256) { skip("invalid ACI color"); continue; }
                color = Color(static_cast<std::int16_t>(aci));
                break;
            }
            case 16:
            {
                const auto index = r.Long();
                if (r.Bytes.size() != 4) { skip("invalid layer size"); continue; }
                if (index == 0xFFFFFFFFu) layer = source.LayerHandle;
                else if (!context || index >= context->Layers.size()) { skip("layer index out of range"); continue; }
                else layer = context->Layers[index];
                break;
            }
            case 18:
            {
                const auto index = r.Long();
                if (r.Bytes.size() != 4) { skip("invalid linetype size"); continue; }
                if (index == 0xFFFFFFFFu) lineType = source.LineTypeHandle;
                else if (!context) { skip("linetype index without linetype table"); continue; }
                else if (index == 32767) lineType = context->ByLayerLineType;
                else if (index == 32766) lineType = context->ByBlockLineType;
                else if (index < context->LineTypes.size()) lineType = context->LineTypes[index];
                else { skip("linetype index out of range"); continue; }
                break;
            }
            case 22:
            {
                const auto value = r.Long();
                if (r.Bytes.size() != 4 || !Detail::RawColor(value, color)) { skip("unsupported raw color"); continue; }
                break;
            }
            case 19:
                r.Long();
                break;
            case 20:
                if (r.Bytes.size() != 4) { skip("invalid fill size"); continue; }
                fill = r.Long() != 0;
                break;
            case 23:
            {
                if (r.Bytes.size() != 4) { skip("invalid lineweight size"); continue; }
                const auto weight = static_cast<std::int32_t>(r.Long());
                switch (weight)
                {
                case -3: case -2: case -1: case 0: case 5: case 9: case 13: case 15: case 18:
                case 20: case 25: case 30: case 35: case 40: case 50: case 53: case 60:
                case 70: case 80: case 90: case 100: case 106: case 120: case 140: case 158: case 200: case 211:
                    lineWeight = static_cast<LineWeightType>(weight);
                    break;
                default: skip("invalid or unsupported lineweight"); continue;
                }
                break;
            }
            case 24:
            {
                const double scale = r.Double();
                if (r.Bytes.size() != 8 || !r.Good || scale <= 0) { skip("invalid linetype scale"); continue; }
                lineTypeScale = scale;
                break;
            }
            case 25:   // 厚度：二维显示与厚度无关
                r.Double();
                break;
            case 33:
            {
                // 4 字节长度 + DWG 位流的 LWPOLYLINE（与对象数据里的同一格式）
                const auto dataBytes = r.Long();
                if (!r.Good || dataBytes < 1 || dataBytes > r.Bytes.size() - 4) { skip("invalid lwpolyline size"); continue; }
                DwgBitReader b(r.Bytes.subspan(4, dataBytes), CadVersion::AC1024, Codec::CodePage::Windows1252);
                const std::int16_t flags = b.ReadBitShort();
                const double constantWidth = (flags & 0x4) ? b.ReadBitDouble() : 0.0;
                const double elevation = (flags & 0x8) ? b.ReadBitDouble() : 0.0;
                if (flags & 0x2) b.ReadBitDouble();
                const XYZ normal = (flags & 0x1) ? b.Read3BitDouble() : XYZ{0, 0, 1};
                const std::int32_t count = b.ReadBitLong();
                const std::int32_t bulges = (flags & 0x10) ? b.ReadBitLong() : 0;
                const std::int32_t ids = (flags & 0x400) ? b.ReadBitLong() : 0;
                const std::int32_t widths = (flags & 0x20) ? b.ReadBitLong() : 0;
                if (b.Failed() || !b.CheckCount(count, 2) || count < 2 || bulges < 0 || bulges > count || ids < 0 || ids > count ||
                    widths < 0 || widths > count || totalVertices + std::size_t(count) > 1000000)
                    { skip("invalid lwpolyline counts"); continue; }
                totalVertices += std::size_t(count);
                auto polyline = std::make_unique<LwPolyline>();
                polyline->Vertices.resize(std::size_t(count));
                XY p = b.Read2RawDouble();
                polyline->Vertices[0].Location = p;
                for (std::int32_t i = 1; i < count; ++i)
                    polyline->Vertices[i].Location = p = b.Read2BitDoubleWithDefault(p);
                for (std::int32_t i = 0; i < bulges; ++i) polyline->Vertices[i].Bulge = b.ReadBitDouble();
                for (std::int32_t i = 0; i < ids; ++i) b.ReadBitLong();
                for (std::int32_t i = 0; i < widths; ++i)
                {
                    polyline->Vertices[i].StartWidth = b.ReadBitDouble();
                    polyline->Vertices[i].EndWidth = b.ReadBitDouble();
                }
                double outElevation = elevation;
                double outConstantWidth = constantWidth;
                bool ok = !b.Failed() && Detail::Sane(elevation) && Detail::Sane(constantWidth);
                for (const auto& v : polyline->Vertices)
                    ok = ok && Detail::Sane(v.Location.X) && Detail::Sane(v.Location.Y) && std::isfinite(v.Bulge) &&
                         Detail::Sane(v.StartWidth) && Detail::Sane(v.EndWidth);
                if (ok && !hasTransform)
                {
                    ok = Detail::AxisZ(normal);
                }
                else if (ok && hasTransform)
                {
                    XYZ lx, ly, lz, wx, wy;
                    double det2 = 0.0;
                    ok = Detail::PlaneBasis(transforms.back(), normal, lx, ly, lz, wx, wy, det2);
                    bool hasBulge = false;
                    for (const auto& v : polyline->Vertices)
                        if (std::abs(v.Bulge) > 1e-12) hasBulge = true;
                    double uniformScale = 1.0;
                    if (ok && hasBulge && !Detail::IsUniform2D(wx, wy, uniformScale))
                        ok = false;
                    const double widthScale = ok ? std::sqrt(std::abs(det2)) : 1.0;
                    if (ok)
                    {
                        double firstZ = 0.0;
                        for (std::size_t i = 0; i < polyline->Vertices.size() && ok; ++i)
                        {
                            auto& v = polyline->Vertices[i];
                            const XYZ lp{
                                lx.X * v.Location.X + ly.X * v.Location.Y + lz.X * elevation,
                                lx.Y * v.Location.X + ly.Y * v.Location.Y + lz.Y * elevation,
                                lx.Z * v.Location.X + ly.Z * v.Location.Y + lz.Z * elevation
                            };
                            const XYZ wp = Detail::TransformPoint(transforms.back(), lp);
                            if (i == 0) firstZ = wp.Z;
                            ok = Detail::Sane(wp) && std::abs(wp.Z - firstZ) <= 1e-9;
                            v.Location = { wp.X, wp.Y };
                            if (det2 < 0.0) v.Bulge = -v.Bulge;
                            v.StartWidth *= widthScale;
                            v.EndWidth *= widthScale;
                        }
                        outElevation = firstZ;
                        outConstantWidth = constantWidth * widthScale;
                    }
                }
                if (!ok) { skip("invalid lwpolyline data"); continue; }
                const bool closed = (flags & 0x200) != 0;
                if (fill && closed)
                {
                    std::vector<XYZ> loop;
                    std::vector<double> loopBulges;
                    for (const auto& v : polyline->Vertices)
                    {
                        loop.push_back({v.Location.X, v.Location.Y, outElevation});
                        loopBulges.push_back(v.Bulge);
                    }
                    emit(Detail::SolidHatch({loop}, &loopBulges));
                    trailing = true;
                    break;
                }
                polyline->Elevation = outElevation;
                polyline->ConstantWidth = outConstantWidth;
                if (closed) polyline->Flags = LwPolylineFlags::Closed;
                emit(std::move(polyline));
                trailing = true;
                break;
            }
            default:
                skip("unsupported drawing/state command");
                continue;
            }
            if (trailing ? !r.Good : !r.Done()) skip("truncated, non-finite or surplus payload");
        }
        output.Skipped = parsed.Skipped;
        if (parsed.Entities.empty())
            return fail(firstSkip.empty() ? "proxy contains no supported drawable geometry"
                                          : "proxy contains no supported drawable geometry; first skipped " + firstSkip);
        if (diagnostic) *diagnostic = firstSkip;
        output = std::move(parsed);
        return true;
    }
}
