#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

// The texts of a game in several languages: a table that spreadsheets can open (.csv, UTF-8). The first row names the languages. The first
// column has the texts as they are in scenes and scripts, the others what they are called in each language; where one is empty, the first counts.
struct TextTable {
    struct Row {
        std::vector<std::string> texts;  // as many as there are languages

        bool operator==(const Row&) const = default;
    };
    std::vector<std::string> languages;
    std::vector<Row>         rows;
    char                     separator = ',';  // some spreadsheets write semicolons

    static TextTable read(const std::string& csv);  // throws std::exception
    std::string      write() const;
    std::string      problem() const;  // "" if it makes sense
    Row*             find(const std::string& text);
    Row&             add(const std::string& text);  // the one that is there, or a new one
    void             addLanguage(const std::string& name);
    // The column for a language, or for that of the system ("" or "Automatic"); 0 if there is none.
    size_t           column(const std::string& language) const;

    bool operator==(const TextTable&) const = default;
};

namespace texts {

// The table in a file, which is read again when it has changed. None without a file, or if it is no table, with the reason.
std::shared_ptr<const TextTable> load(const std::string& path, std::string* problem = nullptr);

// "de-DE", "de", "Deutsch" and "German", if that is what the user reads.
std::vector<std::string> ofSystem();

// One language of a table.
class Language {
public:
    Language() = default;
    Language(std::shared_ptr<const TextTable> table, const std::string& name);

    const std::string& operator()(const std::string& text) const;  // the text itself if nothing is known about it
    const std::string& name() const { return name_; }               // "" without a table

private:
    std::shared_ptr<const TextTable>                    table_;
    std::unordered_map<std::string, const std::string*> known_;
    std::string                                         name_;
};

}  // namespace texts
