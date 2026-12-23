#pragma once

#include <iostream>

extern int failures;

#define CHECK(expr) \
    do { if (!(expr)) { ++failures; std::cerr << "FAILED " << __FILE__ << ":" << __LINE__ << ": " #expr "\n"; } } while (0)
