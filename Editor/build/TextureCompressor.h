#pragma once

#include "assets/Image.h"

#include <cstdint>
#include <memory>

// Compresses the textures of the editor in the background, with the same result as in finished games: they need a quarter of the
// memory of the graphics card. Until then they are shown as they are. The results go to the TextureCache, which has to be open.
class TextureCompressor {
public:
    TextureCompressor();  // from now on it gets all textures that were copied to the GPU
    ~TextureCompressor();
    TextureCompressor(const TextureCompressor&) = delete;
    TextureCompressor& operator=(const TextureCompressor&) = delete;

    void update();         // each frame: hands finished ones to the TextureLibrary
    int  waiting() const;  // that are not done yet

private:
    struct State;
    std::unique_ptr<State> state_;
};
