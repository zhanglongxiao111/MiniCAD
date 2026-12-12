#include "ImageLibrary.h"
#include "Core/Log.h"
#include <atomic>
#include <filesystem>
#include <fstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <iterator>

// 用 STB_IMAGE_STATIC 编译一个本文件私有副本，避免与宿主里的 stb_image 符号冲突。
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#include "stb/stb_image.h"

namespace MiniCAD
{
    namespace
    {
        namespace fs = std::filesystem;

        // 字符串 → 路径。**这个函数绝不能抛出**。
        //
        // 调用链是 渲染 → ImageEntity::Draw → EmitImage → ImageLibrary::Get → 这里。
        // 字符串可能来自图纸文件（IMAGE 的相对路径），也可能是上一级传下来的非 UTF-8 字节
        // （例如用 path.string() 拿到的 GBK 路径）。只要字节不是合法 UTF-8，
        // fs::path(std::u8string(...)) 就会抛 filesystem_error；渲染路径上没有 catch，
        // Windows 上直接 __fastfail —— 实测打开含 IMAGE 的图纸必崩（0xC0000409）。
        // 所以：① 纯 ASCII 直接构造；② 试 UTF-8；③ 退回本地代码页(ANSI/GBK)；
        // ④ 都不行给空路径，由调用方按「文件不存在」处理（画占位框），绝不让渲染崩掉。
        fs::path FromUtf8(const std::string& s)
        {
            if (s.empty()) return {};

            bool ascii = true;
            for (unsigned char ch : s) { if (ch >= 0x80) { ascii = false; break; } }
            if (ascii) return fs::path(s);

            try
            {
                return fs::path(std::u8string(s.begin(), s.end()));
            }
            catch (const std::exception&)
            {
#ifdef _WIN32
                try
                {
                    const int need = ::MultiByteToWideChar(CP_ACP, 0, s.c_str(),
                                                           static_cast<int>(s.size()), nullptr, 0);
                    if (need > 0)
                    {
                        std::wstring w(static_cast<std::size_t>(need), static_cast<wchar_t>(0));
                        ::MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()),
                                              w.data(), need);
                        return fs::path(w);
                    }
                }
                catch (const std::exception&)
                {
                }
#endif
                return {};
            }
        }

        std::string ToUtf8(const fs::path& p)
        {
            const auto u8 = p.u8string();
            return std::string(u8.begin(), u8.end());
        }

        std::atomic<uint64_t> g_nextKey{ 1 };
    }

    std::string ImageLibrary::Resolve(const std::string& path) const
    {
        if (path.empty()) return {};
        std::error_code ec;

        const fs::path p = FromUtf8(path);
        // 从 A 图所在目录启动比对时，不能让当前目录的同名图片覆盖 B 图自己的相对引用。
        if (p.is_relative() && !m_baseDir.empty())
        {
            const fs::path cand = FromUtf8(m_baseDir) / p;
            if (fs::is_regular_file(cand, ec)) return ToUtf8(cand);
        }
        if (fs::is_regular_file(p, ec)) return path;

        if (!m_baseDir.empty())
        {
            const fs::path cand = FromUtf8(m_baseDir) / p.filename();  // 文档挪了位置：到文档目录里找同名文件
            if (fs::is_regular_file(cand, ec)) return ToUtf8(cand);
        }
        return {};
    }

    uint64_t ImageLibrary::NextKey() { return g_nextKey++; }

    std::shared_ptr<ImageData> ImageLibrary::DecodeMemory(const uint8_t* bytes, size_t size, uint64_t key)
    {
        if (!bytes || size == 0 || size > static_cast<size_t>(INT_MAX))
            return nullptr;
        int w = 0, h = 0, comp = 0;
        unsigned char* px = stbi_load_from_memory(bytes, static_cast<int>(size), &w, &h, &comp, 4);
        if (!px)
            return nullptr;
        if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
        {
            stbi_image_free(px);
            return nullptr;
        }
        auto img = std::make_shared<ImageData>();
        img->Key    = key != 0 ? key : NextKey();
        img->Width  = static_cast<uint32_t>(w);
        img->Height = static_cast<uint32_t>(h);
        img->Rgba.assign(px, px + static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        stbi_image_free(px);
        return img;
    }

    std::shared_ptr<ImageData> ImageLibrary::DecodeFile(const std::string& utf8Path, uint64_t key)
    {
        if (utf8Path.empty())
            return nullptr;
        const fs::path p = FromUtf8(utf8Path);
        if (p.empty())
            return nullptr;
        std::ifstream f(p, std::ios::binary);
        if (!f)
            return nullptr;
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        return DecodeMemory(bytes.data(), bytes.size(), key);
    }

    std::shared_ptr<const ImageData> ImageLibrary::Get(const std::string& path)
    {
        if (auto it = m_cache.find(path); it != m_cache.end())
            return it->second;

        std::shared_ptr<const ImageData> result;
        std::string real;
        try
        {
            real = Resolve(path);
        }
        catch (const std::exception& e)
        {
            // 兜底：路径异常不得逃出渲染路径（理由见 FromUtf8 的注释）
            LOG_WARN_TR("[Image] 路径无效，跳过: {0} ({1})", path.c_str(), e.what());
            m_cache[path] = nullptr;
            return nullptr;
        }
        if (real.empty())
        {
            LOG_WARN_TR("[Image] 找不到图像文件: {0}", path.c_str());
        }
        else
        {
            result = DecodeFile(real);
            if (!result)
                LOG_WARN_TR("[Image] 无法解码图像: {0}", real.c_str());
        }

        m_cache[path] = result;
        return result;
    }
}
