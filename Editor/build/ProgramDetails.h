#pragma once

#include <string>

// What Windows shows about a program: its icon in the Explorer and the taskbar, and the page "Details" of its properties.
struct ProgramDetails {
    std::string name, version, author, file;  // file: how the program is called
    std::string icon;                         // a picture, or ""
};

// Changes the program. Throws std::exception with a readable message.
void writeDetails(const std::string& program, const ProgramDetails& details);
