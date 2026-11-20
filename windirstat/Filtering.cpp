// WinDirStat - Windows Directory Statistics
// Copyright © WinDirStat Team
//
// SPDX-License-Identifier: GPL-3.0-or-later
// Distributed WITHOUT ANY WARRANTY; see LICENSE.md for details.

#include "pch.h"
#include "Filtering.h"
#include "StorageSource.h"
#include "HelpersInterface.h"
#include "Options.h"

// -----------------------------------------------------------------------------
// Static member definitions
// -----------------------------------------------------------------------------

std::vector<CFiltering::Pattern> CFiltering::ExcludeDirsRegex;
std::vector<CFiltering::Pattern> CFiltering::ExcludeFilesRegex;
std::vector<CFiltering::Pattern> CFiltering::IncludeDirsRegex;
std::vector<CFiltering::Pattern> CFiltering::IncludeFilesRegex;
std::vector<CFiltering::IncludeAnchor> CFiltering::IncludeDirsAnchors;
bool CFiltering::IncludeDirsMatchDescendants = true;
ULONGLONG CFiltering::SizeThreshold = 0;
FILETIME  CFiltering::MaxAgeFileTimeCutoff  = {};
bool      CFiltering::FilterActive          = false;

// -----------------------------------------------------------------------------
// Private helpers
// -----------------------------------------------------------------------------

static bool HasUnescapedTrailingDollar(const std::wstring_view pattern)
{
    if (!pattern.ends_with(L'$')) return false;

    // An even run of preceding backslashes leaves the final dollar unescaped.
    const size_t dollar = pattern.size() - 1;
    size_t start = dollar;
    while (start > 0 && pattern[start - 1] == L'\\') --start;
    return (dollar - start) % 2 == 0;
}

static bool IsRemotePattern(std::wstring_view pattern)
{
    if (pattern.starts_with(L'^')) pattern.remove_prefix(1);
    return StorageSource::IsPath(pattern);
}

struct FilterSyntaxError
{
    std::wstring_view detailKey;
};

static constexpr std::wstring_view RegexErrorDetail(const std::regex_constants::error_type code) noexcept
{
    using namespace std::regex_constants;
    switch (code)
    {
        case error_escape:    return IDS_PAGE_FILTERING_ERROR_INVALID_ESCAPE;
        case error_brack:     return IDS_PAGE_FILTERING_ERROR_MISMATCHED_BRACKETS;
        case error_paren:     return IDS_PAGE_FILTERING_ERROR_MISMATCHED_PARENS;
        case error_badrepeat: return IDS_PAGE_FILTERING_ERROR_UNEXPECTED_QUANTIFIER;
        default:              return IDS_PAGE_FILTERING_ERROR_INVALID_SYNTAX;
    }
}

static constexpr std::wstring ProcessDslAlternatives(const std::wstring_view val,
    const bool stripLeadingDots = false, const bool alwaysGroup = false)
{
    if (val.empty()) throw FilterSyntaxError{ IDS_PAGE_FILTERING_ERROR_EMPTY_VALUE };

    constexpr auto escapeLiteral = [](const std::wstring_view input) constexpr
    {
        std::wstring out;
        out.reserve(input.size() * 2);
        for (const wchar_t c : input)
        {
            if (std::wstring_view(LR"(\.^$|()[]{}+*?)").contains(c)) out += L'\\';
            out += c;
        }
        return out;
    };

    std::wstring result;
    const bool hasPipe = val.contains(L'|');
    for (size_t start = 0; start <= val.size(); )
    {
        const size_t end = val.find(L'|', start);
        auto item = (end == std::wstring_view::npos) ? val.substr(start) : val.substr(start, end - start);
        if (stripLeadingDots) while (item.starts_with(L'.')) item.remove_prefix(1);
        if (item.empty()) throw FilterSyntaxError{ IDS_PAGE_FILTERING_ERROR_EMPTY_VALUE };
        if (!result.empty()) result += L'|';
        result += escapeLiteral(item);
        if (end == std::wstring_view::npos) break;
        start = end + 1;
    }
    return (hasPipe || alwaysGroup) ? (L"(?:" + result + L")") : result;
}

static std::optional<std::vector<std::wstring>> TokenizeDslLine(const std::wstring_view line)
{
    const auto readToken = [line](size_t& i) -> std::optional<std::wstring>
    {
        std::wstring token;
        bool inQuotes = false;
        for (; i < line.size(); ++i)
        {
            const wchar_t c = line[i];
            if (!inQuotes && iswspace(c)) break;
            if (c != L'"') { token += c; continue; }
            if (inQuotes && i + 1 < line.size() && line[i + 1] == L'"') { token += L'"'; ++i; continue; }
            inQuotes = !inQuotes;
        }
        if (inQuotes) return std::nullopt;
        return token;
    };

    std::vector<std::wstring> tokens;
    for (size_t i = 0; i < line.size(); )
    {
        while (i < line.size() && iswspace(line[i])) ++i;
        if (i >= line.size()) break;
        auto token = readToken(i);
        if (!token) return std::nullopt;
        tokens.push_back(std::move(*token));
    }
    return tokens;
}

static std::optional<std::wstring> TranslateDsl(const std::wstring_view line, const bool pathFilter)
{
    if (!line.contains(L"::")) return std::nullopt;

    const auto tokens = TokenizeDslLine(line);
    if (!tokens) throw FilterSyntaxError{ IDS_PAGE_FILTERING_ERROR_UNCLOSED_QUOTE };

    struct DslPolicy
    {
        std::wstring_view tag;
        bool stripDots;
        bool alwaysGroup;
        std::wstring_view fileBefore;
        std::wstring_view fileAfter;
        std::wstring_view pathBefore;
        std::wstring_view pathAfter;
    };

    static constexpr DslPolicy policies[] = {
        // tag             stripDots  group  fileBefore                  fileAfter                pathBefore                  pathAfter
        { L"ext::",        true,      true,  LR"([\s\S]*\.)",            L"$",                    LR"([\s\S]*\.)",            LR"((?:[\\/]|$))"        },
        { L"contains::",   false,     false, LR"([\s\S]*)",              LR"([\s\S]*)",           LR"([\s\S]*)",              LR"([\s\S]*)"            },
        { L"prefix::",     false,     false, LR"([\s\S]*(?:^|[\\/]))",   LR"([^\\/]*$)",          LR"([\s\S]*[\\/])",         LR"([^\\/]*(?:[\\/]|$))" },
        { L"suffix::",     false,     false, LR"([\s\S]*)",              LR"((?:\.[^\\/.]*)?$)",  LR"([\s\S]*)",              LR"((?:[\\/]|$))"        },
        { L"exact::",      false,     false, L"^",                       L"$",                    LR"([\s\S]*(?:^|[\\/]))",   LR"((?:[\\/]|$))"        },
    };

    const auto findPolicy = [](const std::wstring_view token) -> const DslPolicy*
    {
        const auto it = std::ranges::find_if(policies, [token](const DslPolicy& p)
        {
            return token.starts_with(p.tag);
        });
        return it != std::end(policies) ? &*it : nullptr;
    };

    if (std::ranges::none_of(*tokens, [&](const std::wstring_view t) { return findPolicy(t) != nullptr; }))
    {
        return std::nullopt;
    }

    std::wstring basePattern;
    std::wstring lookaheads;
    bool hasBase = false;

    for (const auto& token : *tokens)
    {
        if (const auto* policy = findPolicy(token))
        {
            const std::wstring value = ProcessDslAlternatives(
                std::wstring_view(token).substr(policy->tag.size()), policy->stripDots, policy->alwaysGroup);
            lookaheads.append(std::format(L"(?={}{}{})",
                pathFilter ? policy->pathBefore : policy->fileBefore,
                value,
                pathFilter ? policy->pathAfter : policy->fileAfter));
        }
        else
        {
            const std::wstring globRegex = GlobToRegex(token);
            if (!hasBase) { basePattern = globRegex; hasBase = true; }
            else lookaheads.append(std::format(L"(?=^{}$)", globRegex));
        }
    }

    if (!hasBase) basePattern = L"[\\s\\S]*";
    return lookaheads + basePattern;
}

static bool PrepareFilterToken(std::wstring& token, const bool defaultUseRegex, const bool pathFilter)
{
    static constexpr std::wstring_view regexPrefix = L"regex::";
    if (const auto first = token.find_first_not_of(L' '); first == std::wstring::npos)
    {
        token.clear();
        return defaultUseRegex;
    }
    else if (first > 0) token.erase(0, first);
    while (!token.empty() && token.back() == L'\r') token.pop_back();

    const bool explicitRegex = token.starts_with(regexPrefix);
    if (explicitRegex)
    {
        token.erase(0, regexPrefix.size());
        if (token.empty()) throw FilterSyntaxError{ IDS_PAGE_FILTERING_ERROR_EMPTY_VALUE };
    }
    else if (auto dsl = TranslateDsl(token, pathFilter))
    {
        token = std::move(*dsl);
        return true;
    }

    const bool useRegex = explicitRegex || defaultUseRegex;
    if (!useRegex)
    {
        while (!token.empty() && (token.back() == L' ' || (pathFilter && token.back() == L'\\'))) token.pop_back();
    }
    return useRegex;
}

bool CFiltering::MatchesAny(const std::wstring_view value, const std::vector<Pattern>& patterns)
{
    for (const auto& pattern : patterns)
    {
        // Check literal glob boundaries and leave non-ASCII case folding to the matcher.
        if (pattern.first && (value.empty() || (value.front() < 128 && AsciiLower(value.front()) != pattern.first)))
            continue;
        if (pattern.last && (value.empty() || (value.back() < 128 && AsciiLower(value.back()) != pattern.last)))
            continue;
        if (MatchesRegex(value, pattern.expression, true)) return true;
    }
    return false;
}

// A scan must descend through the fixed directory prefix even when the parent fails the pattern.
// For C:\Windows\Sys* the prefix is C:\Windows. A leading wildcard leaves no fixed prefix.
CFiltering::IncludeAnchor CFiltering::ExtractIncludeAnchor(const std::wstring_view pattern, const bool useRegex)
{
    // An alternative can match outside the first branch's literal prefix.
    if (useRegex && pattern.contains(L'|')) return {};

    constexpr std::wstring_view literalEscapes = LR"(\.+*?^$|()[]{}/)";
    constexpr std::wstring_view regexSpecials = LR"(\.+*?^$|()[]{})";
    constexpr std::wstring_view globWildcards = L"[*?";
    const auto specials = useRegex ? regexSpecials : globWildcards;

    std::wstring literal;
    bool truncated = false;
    for (size_t i = 0; i < pattern.size(); ++i)
    {
        const wchar_t c = pattern[i];
        if (useRegex)
        {
            if (i == 0 && c == L'^') continue;
            if (c == L'\\' && i + 1 < pattern.size() &&
                (literalEscapes.contains(pattern[i + 1]) || iswspace(pattern[i + 1]) || iswpunct(pattern[i + 1])))
            {
                literal.push_back(pattern[++i]);
                continue;
            }
            if (c == L'$' && i + 1 == pattern.size()) break;
        }
        if (specials.contains(c))
        {
            // A quantifier can make the preceding directory separator optional.
            if (useRegex && !literal.empty() && (c == L'?' || c == L'*' || c == L'{')) literal.pop_back();
            truncated = true;
            break;
        }
        literal.push_back(c);
    }

    std::ptrdiff_t depth = 0;
    if (truncated)
    {
        // Drop the partial component, including an incomplete remote authority.
        const bool remote = StorageSource::IsPath(literal);
        const wchar_t separator = remote ? L'/' : L'\\';
        const auto end = literal.find_last_of(separator);
        if (end == literal.npos || (remote && end < literal.find(L"://") + 3)) return {};
        literal.resize(end);

        // A glob wildcard cannot cross a separator. A regex can span any number of levels.
        depth = useRegex ? -1 : std::ranges::count(pattern.substr(end + 1), separator);
    }
    while (literal.ends_with(L'\\')) literal.pop_back();
    literal.resize(TrimDirectoryPath(literal).size());
    return { std::move(literal), depth };
}

// Treat single backslashes as Windows separators even in regex mode, preserving valid regex escapes.
std::wstring CFiltering::NormalizePathRegex(const std::wstring_view pattern)
{
    constexpr std::wstring_view preservedEscapes = LR"(\.+*?()[]{}^$|/bBdDsSwWfnrtv0cux123456789)";
    std::wstring result;
    result.reserve(pattern.size());
    for (size_t i = 0; i < pattern.size(); ++i)
    {
        result += pattern[i];
        if (pattern[i] != L'\\') continue;

        // Consume a recognized escape as a pair. Double a literal path separator.
        if (i + 1 < pattern.size() && (preservedEscapes.contains(pattern[i + 1]) ||
            iswspace(pattern[i + 1]) || iswpunct(pattern[i + 1])))
        {
            result += pattern[++i];
        }
        else result += L'\\';
    }
    return result;
}

// -----------------------------------------------------------------------------
// Public methods
// -----------------------------------------------------------------------------

std::wregex CFiltering::CompilePattern(const std::wstring_view pattern, const bool useRegex, const bool pathFilter)
{
    const bool remote = IsRemotePattern(pattern);
    const auto flags = std::regex_constants::optimize |
        (remote ? std::regex_constants::ECMAScript : std::regex_constants::icase);
    if (useRegex && !pathFilter) return std::wregex(pattern.begin(), pattern.end(), flags);

    // Directory patterns cover the matched directory and its descendants.
    std::wstring expression = useRegex ? NormalizePathRegex(pattern) : GlobToRegex(pattern);
    if (pathFilter)
    {
        if (HasUnescapedTrailingDollar(expression)) expression.pop_back();
        expression.insert(0, L"(?:").append(remote ? L")(?:/[\\s\\S]*)?" : L")(?:\\\\[\\s\\S]*)?");
    }
    return std::wregex(expression, flags);
}

std::wstring CFiltering::FormatFilterError(
    std::wstring_view section, const size_t line, std::wstring_view token, const std::wstring_view detail)
{
    while (!section.empty() && (iswspace(section.back()) || section.back() == L':' || section.back() == L'：'))
    {
        section.remove_suffix(1);
    }
    while (!token.empty() && (token.back() == L'\r' || token.back() == L'\n'))
    {
        token.remove_suffix(1);
    }
    return detail.empty()
        ? std::format(L"[{} #{}] {}", section, line, token)
        : std::format(L"[{} #{}] {} → {}", section, line, detail, token);
}

std::vector<CFiltering::FilterError> CFiltering::ValidateFilters(
    const std::wstring_view text, const bool useRegex, const bool pathFilter)
{
    if (text.empty()) return {};
    std::vector<FilterError> errors;
    size_t lineNumber = 0;
    for (const auto& line : std::views::split(text, L'\n'))
    {
        ++lineNumber;
        const std::wstring_view rawToken(line);
        std::wstring token(rawToken);
        try
        {
            const bool tokenUseRegex = PrepareFilterToken(token, useRegex, pathFilter);
            if (token.empty()) continue;
            CompilePattern(token, tokenUseRegex, pathFilter);
        }
        catch (const FilterSyntaxError& e) { errors.push_back({ lineNumber, std::wstring(rawToken), Localization::Lookup(e.detailKey) }); }
        catch (const std::regex_error& e) { errors.push_back({ lineNumber, std::wstring(rawToken), Localization::Lookup(RegexErrorDetail(e.code())) }); }
    }
    return errors;
}

int CFiltering::MaximumSize(const int units)
{
    return static_cast<int>(std::min<ULONGLONG>(INT_MAX, ULLONG_MAX >> (10 * std::clamp(units, 0, 4))));
}

int CFiltering::MaximumAgeDays()
{
    return static_cast<int>(std::bit_cast<ULONGLONG>(CurrentSystemFileTime()) / wds::FileTimeTicksPerDay);
}

std::vector<std::wstring> CFiltering::CompileFilters()
{
    IncludeDirsAnchors.clear();
    IncludeDirsMatchDescendants = true;
    std::vector<std::wstring> invalidFilters;

    // Only directory inclusions supply anchors for descending into unmatched parents.
    enum class Target : std::uint8_t { File, Directory, IncludedDirectory };
    const bool useRegex = COptions::FilteringUseRegex;
    const auto compile = [&](const std::wstring_view text, std::vector<Pattern>& patterns,
        const Target target, const std::wstring_view sectionId)
    {
        patterns.clear();
        if (text.empty()) return;
        size_t lineNumber = 0;
        for (const auto line : std::views::split(text, L'\n'))
        {
            ++lineNumber;
            const std::wstring_view rawToken(line);
            std::wstring token(rawToken);
            bool tokenUseRegex = false;
            try
            {
                tokenUseRegex = PrepareFilterToken(token, useRegex, target != Target::File);
                if (token.empty()) continue;
                Pattern pattern{ CompilePattern(token, tokenUseRegex, target != Target::File) };
                if (!tokenUseRegex && target == Target::File)
                {
                    const auto literal = [](wchar_t c) { return c < 128 && std::iswalnum(c) ? AsciiLower(c) : L'\0'; };
                    pattern.first = literal(token.front());
                    pattern.last = literal(token.back());
                }
                patterns.push_back(std::move(pattern));
            }
            catch (const FilterSyntaxError& e)
            {
                invalidFilters.push_back(FormatFilterError(
                    Localization::Lookup(sectionId), lineNumber, rawToken, Localization::Lookup(e.detailKey)));
                continue;
            }
            catch (const std::regex_error& e)
            {
                invalidFilters.push_back(FormatFilterError(
                    Localization::Lookup(sectionId), lineNumber, rawToken, Localization::Lookup(RegexErrorDetail(e.code()))));
                continue;
            }
            if (target != Target::IncludedDirectory) continue;

            IncludeDirsAnchors.push_back(tokenUseRegex ? ExtractIncludeAnchor(NormalizePathRegex(token), true) :
                ExtractIncludeAnchor(token, false));
            if (!tokenUseRegex || !IncludeDirsMatchDescendants) continue;

            // Remote separators and end or lookahead assertions can depend on the appended filename.
            std::wstring_view expression(token);
            if (HasUnescapedTrailingDollar(expression)) expression.remove_suffix(1);
            IncludeDirsMatchDescendants = !IsRemotePattern(expression) && !expression.contains(L'$') &&
                !expression.contains(L"(?=") && !expression.contains(L"(?!");
        }
    };
    compile(COptions::FilteringExcludeDirs.Obj(), ExcludeDirsRegex, Target::Directory, IDS_PAGE_FILTERING_EXCLUDE_DIRS);
    compile(COptions::FilteringExcludeFiles.Obj(), ExcludeFilesRegex, Target::File, IDS_PAGE_FILTERING_EXCLUDE_FILES);
    compile(COptions::FilteringIncludeDirs.Obj(), IncludeDirsRegex, Target::IncludedDirectory, IDS_PAGE_FILTERING_INCLUDE_DIRS);
    compile(COptions::FilteringIncludeFiles.Obj(), IncludeFilesRegex, Target::File, IDS_PAGE_FILTERING_INCLUDE_FILES);

    // Apply the dialog bounds to persisted filters before converting units.
    const int units = COptions::FilteringSizeUnits;
    COptions::FilteringSizeMinimum = std::clamp(COptions::FilteringSizeMinimum.Obj(), 0, MaximumSize(units));
    COptions::FilteringMaxAgeDays = std::clamp(COptions::FilteringMaxAgeDays.Obj(), 0, MaximumAgeDays());
    SizeThreshold = static_cast<ULONGLONG>(COptions::FilteringSizeMinimum) << (10 * units);

    // Cache whether any filter is active so callers can short-circuit cheaply.
    FilterActive = HasDirectoryFilters() || !ExcludeFilesRegex.empty() || !IncludeFilesRegex.empty() ||
        SizeThreshold != 0 || COptions::FilteringMaxAgeDays > 0;

    // Rebuild the toolbar to reflect the applied filters.
    if (auto* frame = CMainFrame::Get()) frame->RebuildToolBar();
    return invalidFilters;
}

void CFiltering::UpdateAgeCutoff()
{
    // Pruning and enumeration use one reference time for the whole scan.
    const auto days = COptions::FilteringMaxAgeDays.Obj();
    const auto age = days * wds::FileTimeTicksPerDay;
    const auto now = std::bit_cast<ULONGLONG>(CurrentSystemFileTime());
    MaxAgeFileTimeCutoff = std::bit_cast<FILETIME>(age && age < now ? now - age : 0ull);
}

std::wstring_view CFiltering::TrimDirectoryPath(std::wstring_view path)
{
    const wchar_t separator = StorageSource::IsPath(path) ? L'/' : L'\\';
    if (separator == L'/') path = StorageSource::SplitOptions(path).first;
    while (path.ends_with(separator)) path.remove_suffix(1);
    return path;
}

bool CFiltering::MatchesAnyPath(const std::wstring_view path, const std::vector<Pattern>& patterns)
{
    if (patterns.empty()) return false;

    if (MatchesAny(path, patterns)) return true;

    // Match remote ancestors at URI boundaries, preserving connection options after each candidate path.
    if (StorageSource::IsPath(path))
    {
        auto [candidate, options] = StorageSource::SplitOptions(path);
        if (!options.empty() && MatchesAny(candidate, patterns)) return true;
        const auto rootEnd = candidate.find(L'/', candidate.find(L"://") + 3);
        std::wstring qualified;
        for (;;)
        {
            if (candidate.ends_with(L'/')) candidate.remove_suffix(1);
            else if (const auto slash = candidate.rfind(L'/'); slash != candidate.npos && slash >= rootEnd)
                candidate = candidate.substr(0, slash + 1);
            else return false;
            if (MatchesAny(candidate, patterns) || (!options.empty() &&
                MatchesAny(qualified.assign(candidate).append(options), patterns))) return true;
        }
    }

    const std::wstring_view trimmed = TrimDirectoryPath(path);
    return trimmed.size() != path.size() && MatchesAny(trimmed, patterns);
}

bool CFiltering::IsFilteredOut(const std::wstring_view directoryName, const bool scanRoot)
{
    if (!FilterActive) return false;
    if (MatchesAnyPath(directoryName, ExcludeDirsRegex)) return true;
    if (!HasDirectoryIncludes() || MatchesAnyPath(directoryName, IncludeDirsRegex)) return false;

    // Object scan roots may end within a key component rather than at a directory boundary.
    const bool objectPrefix = scanRoot &&
        (directoryName.starts_with(L"s3://") || directoryName.starts_with(L"azure://")) &&
        !StorageSource::SplitOptions(directoryName).first.ends_with(L'/');

    // Keep ancestors of the fixed prefix and descendants that can still reach a match.
    const auto directory = TrimDirectoryPath(directoryName);
    const bool remote = StorageSource::IsPath(directory);
    const wchar_t separator = remote ? L'/' : L'\\';
    return std::ranges::none_of(IncludeDirsAnchors, [&](const IncludeAnchor& anchor)
    {
        const std::wstring_view prefix = anchor.path;
        if (prefix.empty()) return true;
        if (directory.empty() || (directory.size() > prefix.size() && anchor.depth == 0)) return false;
        const auto length = std::min(directory.size(), prefix.size());
        if (remote ? directory.substr(0, length) != prefix.substr(0, length) :
            _wcsnicmp(directory.data(), prefix.data(), length) != 0) return false;

        if (directory.size() <= prefix.size())
            return directory.size() == prefix.size() || objectPrefix || prefix[length] == separator;
        return directory[length] == separator && (anchor.depth < 0 ||
            std::ranges::count(directory.substr(length + 1), separator) < anchor.depth);
    });
}

bool CFiltering::CanReuseDirectoryMatch(const std::wstring_view childPrefix)
{
    // Only children filtered by this prefix plus their names can share the directory match.
    if (childPrefix.empty() || !HasDirectoryIncludes() || !IncludeDirsMatchDescendants) return false;

    return MatchesAnyPath(TrimDirectoryPath(childPrefix), IncludeDirsRegex);
}

bool CFiltering::IsFilteredOut(const std::wstring_view fileName, const std::wstring_view filePath,
    const ULONGLONG fileSizeLogical, const FILETIME& lastWriteTime, const bool directoryIncluded)
{
    if (!FilterActive) return false;

    // A file exactly at the size boundary is retained in either comparison mode.
    if (SizeThreshold > 0 && (COptions::FilteringSizeComparison == 1
        ? fileSizeLogical > SizeThreshold : fileSizeLogical < SizeThreshold)) return true;

    // A smaller last-write timestamp denotes an older file.
    if (std::bit_cast<ULONGLONG>(MaxAgeFileTimeCutoff) != 0)
    {
        const auto ageOrder = CompareFileTime(&lastWriteTime, &MaxAgeFileTimeCutoff);
        if (COptions::FilteringMaxAgeComparison == 1 ? ageOrder < 0 : ageOrder > 0) return true;
    }

    // Exclude files matching name filter
    [[msvc::forceinline_calls]] if (MatchesAny(fileName, ExcludeFilesRegex)) return true;

    // Skip the full file path match when the parent already covers all descendants.
    if (!directoryIncluded && HasDirectoryIncludes() && !MatchesAnyPath(filePath, IncludeDirsRegex)) return true;

    // Include only files whose name matches the include name filter
    [[msvc::forceinline_calls]] return !IncludeFilesRegex.empty() && !MatchesAny(fileName, IncludeFilesRegex);
}

bool CFiltering::IsFilteredOut(const CItem* item)
{
    if (!FilterActive) return false;
    if (item->IsTypeOrFlag(IT_FILE))
    {
        // Materialize remote names and full paths only when the filter needs them.
        [[msvc::forceinline_calls]]
        return IsFilteredOut(item->IsTypeOrFlag(ITF_REMOTE) ? std::wstring_view(item->GetName()) : item->GetNameView(),
            HasDirectoryIncludes() ? std::wstring_view(item->GetPath()) : std::wstring_view{},
            item->GetSizeLogical(), item->GetLastChange());
    }
    return HasDirectoryFilters() &&
        IsFilteredOut(item->GetPath(), item->IsTypeOrFlag(ITF_REMOTE) && item->IsScanRoot());
}
