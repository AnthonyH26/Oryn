#include "game/Texts.h"

#include "assets/Files.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

std::string lower(std::string s) {
    std::ranges::transform(s, s.begin(), [](unsigned char c) { return static_cast<char>(c < 128 ? std::tolower(c) : c); });
    return s;
}
std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t"), b = s.find_last_not_of(" \t");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

}  // namespace

TextTable TextTable::read(const std::string& csv) {
    TextTable t;
    size_t    at = csv.starts_with("\xEF\xBB\xBF") ? 3 : 0;
    // The first line says what is between the columns.
    size_t counts[3]{};
    bool   quoted = false;
    for (size_t i = at; i < csv.size() && (quoted || (csv[i] != '\n' && csv[i] != '\r')); ++i) {
        if (csv[i] == '"') quoted = !quoted;
        else if (!quoted) counts[0] += csv[i] == ',', counts[1] += csv[i] == ';', counts[2] += csv[i] == '\t';
    }
    t.separator = counts[1] > counts[0] && counts[1] >= counts[2] ? ';' : counts[2] > counts[0] ? '\t' : ',';

    std::vector<std::string> cells(1);
    const auto               finish = [&] {
        if (cells.size() == 1 && trimmed(cells[0]).empty()) return cells.assign(1, "");  // an empty line
        if (t.languages.empty()) {
            for (std::string& c : cells) c = trimmed(c);
            while (cells.size() > 1 && cells.back().empty()) cells.pop_back();
            t.languages = cells;
        } else {
            cells.resize(t.languages.size());
            if (!cells[0].empty()) t.rows.push_back({cells});
        }
        cells.assign(1, "");
    };
    quoted = false;
    for (; at < csv.size(); ++at) {
        const char c = csv[at];
        if (quoted) {
            if (c != '"') cells.back() += c;
            else if (at + 1 < csv.size() && csv[at + 1] == '"') cells.back() += '"', ++at;
            else quoted = false;
        } else if (c == '"' && cells.back().empty()) quoted = true;
        else if (c == t.separator) cells.emplace_back();
        else if (c == '\n') finish();
        else if (c != '\r') cells.back() += c;
    }
    if (quoted) throw std::runtime_error("a text begins with \" and has no end");
    finish();
    // Line ends within texts are the same whoever has written the file.
    for (Row& r : t.rows) for (std::string& s : r.texts) std::erase(s, '\r');
    if (const std::string p = t.problem(); !p.empty()) throw std::runtime_error(p);
    return t;
}

std::string TextTable::write() const {
    std::string out  = "\xEF\xBB\xBF";  // or Excel takes it for something else than UTF-8
    const auto  line = [&](const std::vector<std::string>& cells) {
        for (size_t i = 0; i < cells.size(); ++i) {
            const std::string& c = cells[i];
            if (i) out += separator;
            if (c.find_first_of(std::string("\"\n\r,;\t")) == std::string::npos && trimmed(c) == c) {
                out += c;
                continue;
            }
            out += '"';
            for (const char x : c) out += x == '"' ? std::string("\"\"") : std::string(1, x);
            out += '"';
        }
        out += "\r\n";
    };
    line(languages);
    for (const Row& r : rows) line(r.texts);
    return out;
}

std::string TextTable::problem() const {
    if (languages.empty() || languages[0].empty()) return "the first row has to name the languages";
    std::set<std::string> names, texts;
    for (const std::string& l : languages) {
        if (l.empty()) return "a language has no name";
        if (lower(l) == "automatic") return "a language cannot be called Automatic";
        if (!names.insert(lower(l)).second) return "there are two columns for " + l;
    }
    for (const Row& r : rows) if (!texts.insert(r.texts.at(0)).second) return "there are two rows for \"" + r.texts[0].substr(0, 60) + "\"";
    return "";
}

TextTable::Row* TextTable::find(const std::string& text) {
    const auto it = std::ranges::find_if(rows, [&](const Row& r) { return r.texts[0] == text; });
    return it == rows.end() ? nullptr : &*it;
}

TextTable::Row& TextTable::add(const std::string& text) {
    if (Row* r = find(text)) return *r;
    rows.push_back({std::vector<std::string>(languages.size())});
    rows.back().texts[0] = text;
    return rows.back();
}

void TextTable::addLanguage(const std::string& name) {
    languages.push_back(name);
    for (Row& r : rows) r.texts.resize(languages.size());
}

size_t TextTable::column(const std::string& language) const {
    const auto named = [&](const std::string& name) {
        const auto it = std::ranges::find_if(languages, [&](const std::string& l) { return lower(l) == lower(name); });
        return it == languages.end() ? languages.size() : static_cast<size_t>(it - languages.begin());
    };
    if (!language.empty() && lower(language) != "automatic") {
        const size_t i = named(language);
        return i < languages.size() ? i : 0;
    }
    for (const std::string& name : texts::ofSystem()) if (const size_t i = named(name); i < languages.size()) return i;
    return 0;
}

namespace texts {

std::shared_ptr<const TextTable> load(const std::string& path, std::string* problem) {
    struct Known {
        files::Stamp                     stamp;
        std::shared_ptr<const TextTable> table;
        std::string                      problem;
    };
    static std::map<std::string, Known> all;  // main thread only
    if (path.empty()) return nullptr;
    const files::Stamp now = files::stamp(path);
    Known&             k   = all[path];
    if (k.stamp.path.empty() || !(k.stamp == now)) {
        k = {now, nullptr, ""};
        try {
            const std::vector<uint8_t> data = files::read(path);
            k.table                         = std::make_shared<const TextTable>(TextTable::read({data.begin(), data.end()}));
        } catch (const std::exception& e) {
            k.problem = e.what();
        }
        k.stamp.path = path;
    }
    if (problem) *problem = k.problem;
    return k.table;
}

std::vector<std::string> ofSystem() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> all;
#ifdef _WIN32
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
        // What Windows is written in, not how it writes dates.
        ULONG   count = 0, length = LOCALE_NAME_MAX_LENGTH;
        if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &length) || length > 4096) return all;
        std::wstring list(length, L'\0');
        if (!GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, list.data(), &length) || count == 0) return all;
        wcsncpy_s(locale, list.c_str(), _TRUNCATE);
        const auto add = [&](const std::wstring& text) {
            const int   n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<size_t>(std::max(n, 0)), '\0');
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), s.data(), n, nullptr, nullptr);
            if (!s.empty()) all.push_back(s);
        };
        add(locale);
        const std::wstring whole = locale;
        for (const LCTYPE what : {LOCALE_SISO639LANGNAME, LOCALE_SNATIVELANGUAGENAME, LOCALE_SENGLISHLANGUAGENAME}) {
            wchar_t text[128]{};
            if (GetLocaleInfoEx(whole.c_str(), what, text, 128) > 0) add(text);
        }
#endif
        return all;
    }();
    return names;
}

Language::Language(std::shared_ptr<const TextTable> table, const std::string& name) : table_(std::move(table)) {
    if (!table_) return;
    const size_t column = table_->column(name);
    name_               = table_->languages[column];
    if (column == 0) return;
    for (const TextTable::Row& r : table_->rows) if (!r.texts[column].empty()) known_[r.texts[0]] = &r.texts[column];
}

const std::string& Language::operator()(const std::string& text) const {
    if (known_.empty() || text.empty()) return text;
    const auto it = known_.find(text);
    return it == known_.end() ? text : *it->second;
}

}  // namespace texts
