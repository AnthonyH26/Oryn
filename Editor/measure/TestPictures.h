#pragma once

#include "check/GameTest.h"

#include <memory>

// Draws a test of the game without being seen, so that its steps can take pictures. Needs a graphics card. Throws std::exception.
std::unique_ptr<gametest::Pictures> makeTestPictures();
