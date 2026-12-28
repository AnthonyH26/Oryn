#pragma once

#include <string>

// What went wrong, in a file of the user: editor_log.txt, and that of the time before in editor_log_previous.txt.
// It never leaves the computer. Can be written to from any thread.
namespace editorLog {

void        start();  // also notes crashes of the program from now on, with a small memory dump in crash.dmp
void        write(const std::string& text);
std::string file();

}  // namespace editorLog
