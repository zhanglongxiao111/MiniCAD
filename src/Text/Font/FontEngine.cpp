#include "FontEngine.h"
#include "SHXCompositeFont.h"
#include "Core/Log.h"
#include "Core/PathUtils.h"
#include "Utf8Iterator.h"
#include <algorithm>
#include <cctype>
#include <filesystem>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace MiniCAD
{
    // ──────────────────────────────────────────────────────────────────────
    // 路径解析：若 fontFile 不含路径分隔符，则拼接 m_fontDir
    // ──────────────────────────────────────────────────────────────────────

    std::string FontEngine::ResolvePath(const std::string& fontFile) const
    {
        bool hasSlash = fontFile.find('/') != std::string::npos
                     || fontFile.find('\\') != std::string::npos;
        if (hasSlash) return fontFile; // 已是绝对/相对完整路径

        return m_fontDir + fontFile;
    }

    namespace
    {
        struct FallbackFont { const char* file; int face; };

        // 各文字缺字时依次找的字体：优先常见系统清晰黑/宋体与全量 NotoSansCJK；无系统字体时再退自带 7541 字 GB2312.ttf，最后才用界面子集 NotoSansSC-UI.ttf
        const std::vector<FallbackFont>& ScriptFonts(CjkScript script)
        {
            static const std::vector<FallbackFont> kFonts[4] = {
                { { "msyh.ttc", 0 }, { "simsun.ttc", 0 }, { "NotoSansCJK-Regular.ttc", 2 },
                  { "NotoSansCJKsc-Regular.otf", 0 }, { "wqy-microhei.ttc", 0 },
                  { "GB2312.ttf", 0 }, { "NotoSansSC-UI.ttf", 0 } },
                { { "msjh.ttc", 0 }, { "mingliu.ttc", 0 }, { "NotoSansCJK-Regular.ttc", 3 },
                  { "NotoSansCJKtc-Regular.otf", 0 }, { "NotoSansTC-UI.otf", 0 } },
                { { "msgothic.ttc", 0 }, { "YuGothM.ttc", 0 }, { "meiryo.ttc", 0 }, { "NotoSansCJK-Regular.ttc", 0 },
                  { "NotoSansCJKjp-Regular.otf", 0 }, { "NotoSansJP-UI.otf", 0 } },
                { { "malgun.ttf", 0 }, { "gulim.ttc", 0 }, { "NotoSansCJK-Regular.ttc", 1 },
                  { "NotoSansCJKkr-Regular.otf", 0 }, { "NotoSansKR-UI.otf", 0 } },
            };
            return kFonts[static_cast<int>(script)];
        }

        CjkScript ScriptOfCodePage(uint16_t codePage)
        {
            switch (codePage)
            {
            case 950: return CjkScript::Traditional;
            case 932: return CjkScript::Japanese;
            case 949: return CjkScript::Korean;
            default:  return CjkScript::Simplified;
            }
        }

        std::string LowerAscii(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }

        std::string TrimAscii(std::string s)
        {
            size_t b = 0, e = s.size();
            while (b < e && static_cast<unsigned char>(s[b]) <= ' ') ++b;
            while (e > b && static_cast<unsigned char>(s[e - 1]) <= ' ') --e;
            return s.substr(b, e - b);
        }

        // 剥离旧版盘符路径（如 C:\ACAD12\FONTS\ROMANT.shx）与竖排/修饰前缀（@ / @@ / #）
        std::string CleanFontFileName(const std::string& raw)
        {
            std::string s = TrimAscii(raw);
            if (const size_t slash = s.find_last_of("/\\"); slash != std::string::npos)
                s = s.substr(slash + 1);
            while (!s.empty() && (s.front() == '@' || s.front() == '#'))
                s.erase(s.begin());
            return TrimAscii(std::move(s));
        }

        std::string StemLower(const std::string& fileName)
        {
            std::string s = CleanFontFileName(fileName);
            if (const size_t dot = s.rfind('.'); dot != std::string::npos)
                s = s.substr(0, dot);
            return LowerAscii(std::move(s));
        }

        std::string ExtLower(const std::string& fileName)
        {
            const size_t dot = fileName.rfind('.');
            if (dot == std::string::npos) return {};
            return LowerAscii(fileName.substr(dot));
        }

        bool IsNarrowBigFontStem(const std::string& stemLower)
        {
            static const char* const kNarrow[] = {
                "hztxt", "hztxt1", "hztxt2", "hztxt_", "hzdx", "hzfs",
                "fhztxt", "1hztxt", "gbhzfs", "hzsx", "hz"
            };
            for (const char* k : kNarrow)
                if (stemLower == k) return true;
            return false;
        }

        bool IsEngineeringMainStem(const std::string& stemLower)
        {
            return stemLower.rfind("yjkeng", 0) == 0 || stemLower.rfind("tssd", 0) == 0;
        }

        const std::unordered_map<std::string, std::string>& BuiltinTrueTypeMap()
        {
            static const std::unordered_map<std::string, std::string> kMap = {
                // i18n: 数据（图纸里的字体名）
                { "simsun", "simsun.ttc" }, { "宋体", "simsun.ttc" }, { "nsimsun", "simsun.ttc" }, { "新宋体", "simsun.ttc" },
                { "simhei", "simhei.ttf" }, { "黑体", "simhei.ttf" },
                { "kaiti", "simkai.ttf" }, { "kaiti_gb2312", "simkai.ttf" }, { "楷体", "simkai.ttf" }, { "楷体_gb2312", "simkai.ttf" },
                { "fangsong", "simfang.ttf" }, { "fangsong_gb2312", "simfang.ttf" }, { "仿宋", "simfang.ttf" }, { "仿宋_gb2312", "simfang.ttf" },
                { "microsoft yahei", "msyh.ttc" }, { "microsoft yahei ui", "msyh.ttc" }, { "微软雅黑", "msyh.ttc" },
                { "microsoft yahei light", "msyhl.ttc" }, { "microsoft yahei ui light", "msyhl.ttc" }, { "微软雅黑 light", "msyhl.ttc" },
                { "microsoft yahei bold", "msyhbd.ttc" }, { "dengxian", "Deng.ttf" }, { "等线", "Deng.ttf" },
                { "dengxian light", "Dengl.ttf" }, { "等线 light", "Dengl.ttf" },
                { "noto sans sc", "NotoSansSC-UI.ttf" }, { "noto sans cjk sc", "NotoSansSC-UI.ttf" }, { "思源黑体", "NotoSansSC-UI.ttf" },
                { "youyuan", "SIMYOU.TTF" }, { "幼圆", "SIMYOU.TTF" },
                { "lisu", "SIMLI.TTF" }, { "隶书", "SIMLI.TTF" },
                { "arial", "arial.ttf" }, { "arial narrow", "ARIALN.TTF" }, { "arial black", "ariblk.ttf" }, { "arial unicode ms", "ARIALUNI.TTF" },
                { "times new roman", "times.ttf" }, { "courier new", "cour.ttf" },
                { "calibri", "calibri.ttf" }, { "tahoma", "tahoma.ttf" }, { "verdana", "verdana.ttf" }, { "symbol", "symbol.ttf" },
                { "sthupo", "STHUPO.TTF" }, { "华文琥珀", "STHUPO.TTF" },
                { "stkaiti", "STKAITI.TTF" }, { "华文楷体", "STKAITI.TTF" },
                { "stsong", "STSONG.TTF" }, { "华文宋体", "STSONG.TTF" },
                { "stfangsong", "STFANGSO.TTF" }, { "华文仿宋", "STFANGSO.TTF" },
                { "stxihei", "STXIHEI.TTF" }, { "华文细黑", "STXIHEI.TTF" },
                { "stzhongsong", "STZHONGS.TTF" }, { "华文中宋", "STZHONGS.TTF" },
                { "stxingkai", "STXINGKA.TTF" }, { "华文行楷", "STXINGKA.TTF" },
                { "stliti", "STLITI.TTF" }, { "华文隶书", "STLITI.TTF" },
                { "fzshuti", "FZSTK.TTF" }, { "方正舒体", "FZSTK.TTF" },
                { "fzyaoti", "FZYTK.TTF" }, { "方正姚体", "FZYTK.TTF" },
                { "pmingliu", "mingliu.ttc" }, { "mingliu", "mingliu.ttc" }, { "新細明體", "mingliu.ttc" }, { "細明體", "mingliu.ttc" },
                { "dfkai-sb", "kaiu.ttf" }, { "標楷體", "kaiu.ttf" },
                { "microsoft jhenghei", "msjh.ttc" }, { "microsoft jhenghei ui", "msjh.ttc" }, { "微軟正黑體", "msjh.ttc" },
                { "ms gothic", "msgothic.ttc" }, { "ms pgothic", "msgothic.ttc" }, { "ms ui gothic", "msgothic.ttc" },
                { "ＭＳ ゴシック", "msgothic.ttc" }, { "ＭＳ Ｐゴシック", "msgothic.ttc" },
                { "ms mincho", "msmincho.ttc" }, { "ms pmincho", "msmincho.ttc" }, { "ＭＳ 明朝", "msmincho.ttc" }, { "ＭＳ Ｐ明朝", "msmincho.ttc" },
                { "meiryo", "meiryo.ttc" }, { "メイリオ", "meiryo.ttc" }, { "meiryo ui", "meiryo.ttc" },
                { "yu gothic", "YuGothM.ttc" }, { "游ゴシック", "YuGothM.ttc" }, { "yu mincho", "yumin.ttf" }, { "游明朝", "yumin.ttf" },
                { "gulim", "gulim.ttc" }, { "굴림", "gulim.ttc" }, { "gulimche", "gulim.ttc" }, { "굴림체", "gulim.ttc" },
                { "dotum", "gulim.ttc" }, { "돋움", "gulim.ttc" }, { "dotumche", "gulim.ttc" }, { "돋움체", "gulim.ttc" },
                { "batang", "batang.ttc" }, { "바탕", "batang.ttc" }, { "batangche", "batang.ttc" }, { "바탕체", "batang.ttc" },
                { "gungsuh", "batang.ttc" }, { "궁서", "batang.ttc" },
                { "malgun gothic", "malgun.ttf" }, { "맑은 고딕", "malgun.ttf" },
            };
            return kMap;
        }

#ifdef _WIN32
        std::string WideToUtf8(const wchar_t* ws, size_t len)
        {
            if (!ws || len == 0) return {};
            const int n = WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), nullptr, 0, nullptr, nullptr);
            if (n <= 0) return {};
            std::string out(static_cast<size_t>(n), '\0');
            WideCharToMultiByte(CP_UTF8, 0, ws, static_cast<int>(len), out.data(), n, nullptr, nullptr);
            return out;
        }

        // 只读扫描一次 Windows 系统与当前用户字体注册表，缓存「族名(小写) → 字体文件」映射
        const std::unordered_map<std::string, std::string>& WindowsRegistryFonts()
        {
            static const std::unordered_map<std::string, std::string> kReg = [] {
                std::unordered_map<std::string, std::string> map;
                auto scan = [&](HKEY root) {
                    HKEY key = nullptr;
                    if (RegOpenKeyExW(root, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Fonts", 0, KEY_READ, &key) != ERROR_SUCCESS)
                        return;
                    wchar_t nameBuf[512];
                    BYTE    dataBuf[1024];
                    for (DWORD idx = 0; ; ++idx)
                    {
                        DWORD nameLen = 512, dataLen = sizeof(dataBuf), type = 0;
                        const LONG rc = RegEnumValueW(key, idx, nameBuf, &nameLen, nullptr, &type, dataBuf, &dataLen);
                        if (rc == ERROR_NO_MORE_ITEMS) break;
                        if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) || dataLen < sizeof(wchar_t))
                            continue;
                        const auto* valW = reinterpret_cast<const wchar_t*>(dataBuf);
                        size_t valChars = dataLen / sizeof(wchar_t);
                        while (valChars > 0 && valW[valChars - 1] == L'\0') --valChars;
                        std::string file = TrimAscii(WideToUtf8(valW, valChars));
                        if (file.empty()) continue;
                        // Windows 注册表可能同时登记 AutoCAD 的 .shx 路径，只收 TrueType / OpenType 字体
                        const std::string ext = ExtLower(file);
                        if (ext != ".ttf" && ext != ".ttc" && ext != ".otf")
                            continue;

                        std::string label = TrimAscii(WideToUtf8(nameBuf, nameLen));
                        // 去掉尾部 "(TrueType)" / "(OpenType)" 等类型标注
                        if (const size_t lp = label.rfind('('); lp != std::string::npos && label.back() == ')')
                            label = TrimAscii(label.substr(0, lp));
                        // TTC 集合名形如 "SimSun & NSimSun"：拆分逐个登记
                        size_t pos = 0;
                        while (pos < label.size())
                        {
                            const size_t amp = label.find('&', pos);
                            const std::string part = LowerAscii(TrimAscii(label.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos)));
                            if (!part.empty() && map.find(part) == map.end())
                                map.emplace(part, file);
                            if (amp == std::string::npos) break;
                            pos = amp + 1;
                        }
                    }
                    RegCloseKey(key);
                };
                scan(HKEY_LOCAL_MACHINE);
                scan(HKEY_CURRENT_USER);
                return map;
            }();
            return kReg;
        }
#endif

        bool LookupTrueTypeMapping(const std::string& family, std::string& outFile)
        {
            std::string key = TrimAscii(family);
            while (!key.empty() && key.front() == '@') key.erase(key.begin());
            if (key.empty()) return false;
            key = LowerAscii(std::move(key));

            const auto& builtin = BuiltinTrueTypeMap();
            if (auto it = builtin.find(key); it != builtin.end())
            {
                outFile = it->second;
                return true;
            }
#ifdef _WIN32
            const auto& reg = WindowsRegistryFonts();
            if (auto it = reg.find(key); it != reg.end())
            {
                outFile = it->second;
                return true;
            }
#endif
            return false;
        }
    }

    CjkScript FontEngine::ScriptOfFont(const std::string& fontFile)
    {
        std::string name = fontFile;
        if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos)
            name = name.substr(slash + 1);
        name = LowerAscii(name);
        auto has = [&name](std::initializer_list<const char*> parts)
        {
            return std::any_of(parts.begin(), parts.end(), [&name](const char* p) { return name.find(p) != std::string::npos; });
        };
        Utf8Iterator it(name);
        while (it.HasNext())
        {
            const uint32_t cp = it.Next();
            if ((cp >= 0x1100 && cp <= 0x11FF) || (cp >= 0x3130 && cp <= 0x318F) || (cp >= 0xAC00 && cp <= 0xD7A3))
                return CjkScript::Korean;
            if ((cp >= 0x3040 && cp <= 0x30FF) || (cp >= 0xFF66 && cp <= 0xFF9F))
                return CjkScript::Japanese;
        }
        // i18n: 数据（字体名）
        if (has({ "mingliu", "kaiu", "dfkai", "msjh", "jhenghei", "細明", "標楷", "正黑", "華康", "cjktc", "sanstc", "hant" }))
            return CjkScript::Traditional;
        if (has({ "msgothic", "msmincho", "ms gothic", "ms mincho", "ms pgothic", "ms pmincho", "ms ui gothic", "meiryo",
                  "yugoth", "yumin", "yu gothic", "yu mincho", "cjkjp", "sansjp" }) || name.rfind("hg", 0) == 0)
            return CjkScript::Japanese;
        if (has({ "malgun", "gulim", "batang", "dotum", "gungsuh", "cjkkr", "sanskr" }))
            return CjkScript::Korean;
        return CjkScript::Simplified;
    }

    std::string FontEngine::TrueTypeFileOf(const std::string& family)
    {
        if (family.empty()) return {};
        std::string mapped;
        if (LookupTrueTypeMapping(family, mapped))
            return mapped;
        std::string clean = TrimAscii(family);
        while (!clean.empty() && clean.front() == '@') clean.erase(clean.begin());
        return clean.empty() ? std::string() : clean + ".ttf";
    }

    bool FontEngine::IsKnownTrueTypeFamily(const std::string& family)
    {
        // 只查内置白名单（SimSun/SimHei/Microsoft YaHei/Arial 等），不查 Windows 注册表：
        // AutoCAD 会在注册表安装 Simplex/Complex/RomanS/Txt 的 TrueType 副本（simplex_.ttf 等），
        // 绝不能因此把图纸里无扩展名的 SHX 样式（如 font=[SIMPLEX] big=[GBCBIG]）误判为 TrueType！
        std::string key = TrimAscii(family);
        while (!key.empty() && key.front() == '@') key.erase(key.begin());
        if (key.empty()) return false;
        key = LowerAscii(std::move(key));
        const auto& builtin = BuiltinTrueTypeMap();
        return builtin.find(key) != builtin.end();
    }

    std::string FontEngine::FindInDirs(const std::string& fileName) const
    {
        if (fileName.empty())
            return {};
        std::string lower = LowerAscii(fileName), upper = fileName;
        std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        std::error_code ec;
        for (const std::string& name : {fileName, lower, upper})
        {
            const std::string path = ResolvePath(name);
            if (std::filesystem::is_regular_file(Utf8ToPath(path), ec))
                return path;
        }
        if (fileName.find('/') == std::string::npos && fileName.find('\\') == std::string::npos)
            for (const std::string& dir : m_extraDirs)
                for (const std::string& name : {fileName, lower, upper})
                {
                    const std::string path = dir + name;
                    if (std::filesystem::is_regular_file(Utf8ToPath(path), ec))
                        return path;
                }
        return {};
    }

    // 依次试原名、清洗后文件名（剥旧盘符路径与 @/@@/# 前缀）、TrueType 族名映射及 .ttf/.ttc/.otf 扩展名互试；没有返回空串
    std::string FontEngine::FindExisting(const std::string& fontFile) const
    {
        if (fontFile.empty())
            return {};
        if (std::string path = FindInDirs(fontFile); !path.empty())
            return path;

        const std::string clean = CleanFontFileName(fontFile);
        if (!clean.empty() && clean != fontFile)
            if (std::string path = FindInDirs(clean); !path.empty())
                return path;

        const std::string target = clean.empty() ? fontFile : clean;
        const std::string ext = ExtLower(target);
        if (ext == ".ttf" || ext == ".ttc" || ext == ".otf" || ext.empty())
        {
            const std::string stem = ext.empty() ? target : target.substr(0, target.size() - ext.size());
            std::string mapped;
            if (LookupTrueTypeMapping(stem, mapped))
            {
                if (std::string path = FindInDirs(mapped); !path.empty())
                    return path;
                const std::string mappedClean = CleanFontFileName(mapped);
                if (!mappedClean.empty() && mappedClean != mapped)
                    if (std::string path = FindInDirs(mappedClean); !path.empty())
                        return path;
            }
            for (const char* altExt : { ".ttf", ".ttc", ".otf" })
            {
                if (ext == altExt) continue;
                if (std::string path = FindInDirs(stem + altExt); !path.empty())
                    return path;
            }
        }
        return {};
    }

    // 字体文件不在字体目录中时（图纸引用了 gbenor、complex、gbcbig 等未随程序提供的字体），
    // 换成程序自带的替代字体（与 AutoCAD 的 FONTALT 类似）：SHX 主字体 → simplex.shx，SHX 大字体 → TSSDCHN.SHX
    std::string FontEngine::FindPath(const std::string& fontFile, const char* substitute, bool* found) const
    {
        if (found) *found = true;
        if (std::string path = FindExisting(fontFile); !path.empty())
            return path;
        if (found) *found = false;
        LOG_WARN_TR("字体 {0} 不存在，以 {1} 代替", fontFile.c_str(), substitute);
        return ResolvePath(substitute);
    }

    // 缺失的 TrueType 字体换成同一种文字的字体（新細明體 → 微软正黑体等），都没有时用自带的 GB2312.ttf
    std::string FontEngine::SubstituteTrueType(CjkScript script, int& face) const
    {
        for (const FallbackFont& f : ScriptFonts(script))
            if (std::string path = FindExisting(f.file); !path.empty())
            {
                face = f.face;
                return path;
            }
        face = 0;
        return ResolvePath("GB2312.ttf");
    }

    std::shared_ptr<TTFFallbackChain> FontEngine::FallbackChain(CjkScript script)
    {
        auto& chain = m_chains[static_cast<int>(script)];
        if (chain)
            return chain;
        // 本文字的字体在前，其余按简、繁、日、韩，最后是 Droid Sans Fallback
        std::vector<FallbackFont> fonts = ScriptFonts(script);
        for (CjkScript other : { CjkScript::Simplified, CjkScript::Traditional, CjkScript::Japanese, CjkScript::Korean })
            if (other != script)
                for (const FallbackFont& f : ScriptFonts(other))
                    fonts.push_back(f);
        fonts.push_back({ "DroidSansFallbackFull.ttf", 0 });
        chain = std::make_shared<TTFFallbackChain>(fonts.size(), [this, fonts](size_t i) -> std::shared_ptr<TTFFont>
        {
            std::string path;
            uint64_t    id = 0;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                path = FindExisting(fonts[i].file);
                if (path.empty())
                    return nullptr;
                id = m_nextRuntimeFontId++;
            }
            return std::make_shared<TTFFont>(fonts[i].file, path, id, fonts[i].face);
        });
        return chain;
    }

    // SHX 缺字只找单线字体：本文字的在前，再按繁、简、日、韩（汉字的繁体字形与日文旧字形接近）
    std::shared_ptr<SHXFallbackChain> FontEngine::ShxFallbackChain(CjkScript script)
    {
        auto& chain = m_shxChains[static_cast<int>(script)];
        if (chain)
            return chain;
        static const char* const kOrder[4][4] = {
            { "minicad_sc.shx", "minicad_tc.shx", "minicad_jp.shx", "minicad_kr.shx" },
            { "minicad_tc.shx", "minicad_sc.shx", "minicad_jp.shx", "minicad_kr.shx" },
            { "minicad_jp.shx", "minicad_tc.shx", "minicad_sc.shx", "minicad_kr.shx" },
            { "minicad_kr.shx", "minicad_tc.shx", "minicad_sc.shx", "minicad_jp.shx" },
        };
        const char* const* files = kOrder[static_cast<int>(script)];
        chain = std::make_shared<SHXFallbackChain>(4, [this, files](size_t i) -> std::shared_ptr<SHXFont>
        {
            std::string path;
            uint64_t    id = 0;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                path = FindExisting(files[i]);
                if (path.empty())
                    return nullptr;
                id = m_nextRuntimeFontId++;
            }
            return std::make_shared<SHXFont>(files[i], path, id);
        });
        return chain;
    }

    void FontEngine::AddSearchDir(std::string dir)
    {
        if (dir.empty()) return;
        if (dir.back() != '/' && dir.back() != '\\') dir += '/';
        std::lock_guard<std::mutex> lock(m_mutex);
        m_extraDirs.push_back(std::move(dir));
    }

    std::string FontEngine::BuildKey(const FontStyle& style) const
    {
        return style.name + "|" + style.fontFile + "|" + style.bigFontFile + "|" + (style.isShx ? (style.shapesOnly ? "shp" : "shx") : "ttf");
    }

    // ──────────────────────────────────────────────────────────────────────
    // 解析字体（缓存命中直接返回）
    // ──────────────────────────────────────────────────────────────────────

    IFont& FontEngine::Resolve(const FontStyle& style)
    {
        std::lock_guard<std::mutex> lock(m_mutex);

        const std::string key = BuildKey(style);
        auto it = m_cache.find(key);
        if (it != m_cache.end())
        {
            // 缓存里的 SHX 字体如果当时没读进来（字体目录还没就绪、文件被占用等），
            // 不能一直用这份空字体 —— 否则字体文件后来可用了也不会重试，
            // 表现为「第一次打开的图纸线型没有符号，切换图纸后才正常」。
            bool stale = false;
            if (const auto* shx = dynamic_cast<SHXFont*>(it->second.get()))
                stale = !shx->IsLoaded();
            else if (const auto* comp = dynamic_cast<SHXCompositeFont*>(it->second.get()))
                stale = !comp->IsLoaded();
            if (!stale)
                return *(it->second);
            m_cache.erase(it);      // 读失败的缓存作废，下面重新解析
        }

        bool found = true;
        int face = 0;
        std::string path;
        if (style.isShx)
        {
            const char* mainSub = (IsEngineeringMainStem(StemLower(style.fontFile)) && !FindExisting("tssdeng.shx").empty())
                ? "tssdeng.shx"
                : "simplex.shx";
            path = FindPath(style.fontFile, mainSub, &found);
        }
        else if (path = FindExisting(style.fontFile); path.empty())
        {
            found = false;
            path  = SubstituteTrueType(ScriptOfFont(style.fontFile.empty() ? style.name : style.fontFile), face);
            LOG_WARN_TR("字体 {0} 不存在，以 {1} 代替", style.fontFile.c_str(), path);
        }

        std::shared_ptr<IFont> font;
        // 缺失的 SHX 主字体可能本身含汉字（如 hztxt.shx），替代时同时配上中文大字体
        if (style.isShx && (!style.bigFontFile.empty() || !found))
        {
            bool bigFound = false;
            const std::string big = style.bigFontFile.empty()
                ? ResolvePath("TSSDCHN.SHX")
                : FindPath(style.bigFontFile, "TSSDCHN.SHX", &bigFound);
            // 缺失窄步进中文大字体（如 hztxt.shx，步进 0.728）退回 TSSDCHN.SHX（步进 1.000）时做精确宽度收敛，
            // 避免天正 _t3 分段混排表向右砸穿后段数字；若宿主机已装正版 hztxt.shx（bigFound=true）则保持 1.0 原样
            const std::string requestedBig = style.bigFontFile.empty() ? style.fontFile : style.bigFontFile;
            const double bigWidthScale = (!bigFound && IsNarrowBigFontStem(StemLower(requestedBig))) ? 0.728 : 1.0;

            auto mainFont = std::make_shared<SHXFont>(style.fontFile, path, m_nextRuntimeFontId++);
            auto bigFont  = std::make_shared<SHXFont>(style.bigFontFile.empty() ? std::string("TSSDCHN.SHX") : style.bigFontFile, big, m_nextRuntimeFontId++);
            // 大字体缺的字（简体大字体里的繁体字等）按原大字体的文字找单线字体
            uint16_t codePage = SHXFont::DetectBigFontCodePage(style.bigFontFile.empty() ? style.fontFile : style.bigFontFile, {});
            if (codePage == 936)
                codePage = bigFont->GetCodePage();
            font = std::make_shared<SHXCompositeFont>(style.name, mainFont, bigFont, m_nextRuntimeFontId++,
                                                      ShxFallbackChain(ScriptOfCodePage(codePage)), bigWidthScale);
        }
        else if (style.isShx)
        {
            auto mainFont = std::make_shared<SHXFont>(style.name, path, m_nextRuntimeFontId++);
            font = std::make_shared<SHXCompositeFont>(style.name, mainFont, nullptr, m_nextRuntimeFontId++,
                                                      style.shapesOnly ? nullptr : ShxFallbackChain(ScriptOfFont(style.fontFile)));
        }
        else
        {
            auto ttf = std::make_shared<TTFFont>(style.name, path, m_nextRuntimeFontId++, face);
            // 缺字（Arial 等西文字体里的汉字、宋体里的韩文）按字体的文字找回退字体，不画成方块
            ttf->SetFallback(FallbackChain(ScriptOfFont(style.fontFile.empty() ? style.name : style.fontFile)));
            font = std::move(ttf);
        }

        auto [iter, _] = m_cache.emplace(key, std::move(font));
        return *(iter->second);
    }

    void FontEngine::Clear()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_cache.clear();
        for (auto& chain : m_chains)
            chain.reset();
        for (auto& chain : m_shxChains)
            chain.reset();
    }

    void FontEngine::RescanFallbacks()
    {
        std::vector<std::shared_ptr<TTFFallbackChain>> chains;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            chains.assign(std::begin(m_chains), std::end(m_chains));
        }
        for (auto& chain : chains)
            if (chain)
                chain->Rescan();
    }
}
