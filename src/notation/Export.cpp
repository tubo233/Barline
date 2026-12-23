#include "NotationCommon.h"
#include "ScoreRender.h"
#include "core/Paths.h"
#include "core/ProjectEditor.h"

#include <atomic>
#include <fstream>
#include <set>

#ifdef _WIN32
#include <process.h>
#endif

namespace bl
{

namespace
{

std::string extensionForFormat (ScoreFormat fmt)
{
    switch (fmt)
    {
        case ScoreFormat::Pdf:      return ".pdf";
        case ScoreFormat::Svg:      return ".svg";
        case ScoreFormat::MusicXml: return ".musicxml";
        default:                    return ".pdf";
    }
}

void writeAtomic (const std::filesystem::path& dest, const std::string& bytes)
{
    static std::atomic<unsigned long long> seq { 0 };
    const auto parent = dest.parent_path();
    if (! parent.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories (parent, ec);
        if (ec)
            throw EditError ("无法创建导出目录：" + toUtf8 (parent));
    }

#ifdef _WIN32
    const unsigned long long pid = static_cast<unsigned long long> (_getpid());
#else
    const unsigned long long pid = 0;
#endif
    const auto tmpName = "." + toUtf8 (dest.filename()) + ".tmp." + std::to_string (pid)
                       + "." + std::to_string (++seq);
    const std::filesystem::path tmp = parent / fromUtf8 (tmpName);

    {
        std::ofstream out (tmp, std::ios::binary | std::ios::trunc);
        if (! out.good())
            throw EditError ("无法创建临时文件：" + toUtf8 (tmp));
        if (! bytes.empty())
            out.write (bytes.data(), static_cast<std::streamsize> (bytes.size()));
        out.flush();
        if (! out.good())
        {
            out.close();
            std::error_code rmEc;
            std::filesystem::remove (tmp, rmEc);
            throw EditError ("写入导出文件失败：" + toUtf8 (dest));
        }
    }

    std::error_code ec;
    std::filesystem::rename (tmp, dest, ec);
    if (ec)
    {
        std::error_code rmEc;
        std::filesystem::remove (tmp, rmEc);
        throw EditError ("无法保存导出文件（重命名失败）：" + toUtf8 (dest) + "（" + ec.message() + "）");
    }
}

std::filesystem::path uniqueDestination (const std::filesystem::path& desired,
                                         std::set<std::string>& usedLower)
{
    const auto parent = desired.parent_path();
    const std::string stem = notation_internal::sanitizeFilename (toUtf8 (desired.stem()));
    const std::string ext = toUtf8 (desired.extension());

    for (int n = 1; n < 10000; ++n)
    {
        const std::string name = (n == 1) ? (stem + ext) : (stem + "_" + std::to_string (n) + ext);
        const std::filesystem::path cand = parent / fromUtf8 (name);
        std::string key = toUtf8 (cand);
        for (char& c : key)
            if (c >= 'A' && c <= 'Z')
                c = static_cast<char> (c - 'A' + 'a');

        std::error_code ec;
        if (! usedLower.contains (key) && ! std::filesystem::exists (cand, ec))
        {
            usedLower.insert (std::move (key));
            return cand;
        }
    }
    throw EditError ("无法为导出文件生成不重名的路径：" + toUtf8 (desired));
}

std::vector<std::filesystem::path> writeOneScore (const Score& score, const ScoreExport& opts,
                                                  const std::filesystem::path& basePath,
                                                  std::set<std::string>& usedLower)
{
    std::vector<std::filesystem::path> written;
    const std::string ext = extensionForFormat (opts.format);
    const std::filesystem::path parent = basePath.parent_path();
    const std::string stem = notation_internal::sanitizeFilename (toUtf8 (basePath.stem()));
    const std::filesystem::path cleanBase = parent / fromUtf8 (stem + ext);

    if (opts.format == ScoreFormat::MusicXml)
    {
        const std::string xml = toMusicXml (score);
        const auto dest = uniqueDestination (cleanBase, usedLower);
        writeAtomic (dest, xml);
        written.push_back (dest);
        return written;
    }

    auto pages = (opts.kind == NotationKind::Jianpu)
        ? engraveJianpu (score, opts.page, opts.jianpu)
        : engraveStaff (score, opts.page);

    if (! pages || pages->count() <= 0)
        throw EditError ("排版没有生成任何页面。");

    if (opts.format == ScoreFormat::Pdf)
    {
        const std::string author = ! score.composer.empty() ? score.composer : score.arranger;
        PdfCanvas pdf (score.title, author);
        for (int i = 0; i < pages->count(); ++i)
            pages->draw (i, pdf);
        const auto dest = uniqueDestination (cleanBase, usedLower);
        writeAtomic (dest, pdf.finish());
        written.push_back (dest);
        return written;
    }

    // SVG: single page writes directly to target; multi-page writes "<stem>_<page>.svg".
    SvgCanvas svg;
    for (int i = 0; i < pages->count(); ++i)
        pages->draw (i, svg);

    const auto& docs = svg.pages();
    if (docs.size() == 1)
    {
        const auto dest = uniqueDestination (cleanBase, usedLower);
        writeAtomic (dest, docs.front());
        written.push_back (dest);
    }
    else
    {
        for (std::size_t i = 0; i < docs.size(); ++i)
        {
            const std::string name = stem + "_" + std::to_string (i + 1) + ".svg";
            const auto dest = uniqueDestination (parent / fromUtf8 (name), usedLower);
            writeAtomic (dest, docs[i]);
            written.push_back (dest);
        }
    }
    return written;
}

} // namespace

std::vector<std::filesystem::path> exportScore (const Project& project, const ScoreExport& opts,
                                                const std::filesystem::path& target)
{
    if (target.empty())
        throw EditError ("导出路径为空。");

    const Score mainScore = buildScore (project, opts.score);
    if (mainScore.parts.empty())
        throw EditError ("没有可导出的声部。");

    std::set<std::string> usedLower;
    auto written = writeOneScore (mainScore, opts, target, usedLower);

    if (opts.parts)
    {
        const auto parent = target.parent_path();
        const std::string stem = notation_internal::sanitizeFilename (toUtf8 (target.stem()));
        const std::string ext = extensionForFormat (opts.format);

        for (const auto& part : mainScore.parts)
        {
            ScoreOptions partOpts = opts.score;
            partOpts.tracks = { part.track };
            const Score partScore = buildScore (project, partOpts);
            const std::string trackName = notation_internal::sanitizeFilename (part.name);
            const std::filesystem::path partPath = parent / fromUtf8 (stem + "_" + trackName + ext);
            auto more = writeOneScore (partScore, opts, partPath, usedLower);
            written.insert (written.end(), more.begin(), more.end());
        }
    }

    return written;
}

} // namespace bl
