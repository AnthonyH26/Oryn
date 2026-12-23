# To do

Known limits, roughly in order of importance.

## Rendering

- [ ] **Occlusion culling**: objects hidden behind others are still drawn. Matters most for indoor scenes and cities.
      Idea: test against a depth pyramid of the previous frame in `shaders/cull.comp`.
- [ ] **Streaming**: large worlds cannot be loaded in pieces, and textures are always loaded at full size.
- [ ] **Transparent objects** are sorted on the CPU and drawn one by one (`Renderer::prepare`, `drawDirect`).
- [ ] **Compressed textures in GPU memory**: KTX2 textures are unpacked to RGBA when loaded.

## Memory

- [ ] **Small scenes use about 90 MB more RAM** than before the GPU-driven renderer (529 MB instead of 436 MB with 400 objects).
      The cause has not been measured. One candidate: the 32 shadow maps for lights (128 MB of GPU memory) are always
      allocated, and could be made when needed.

## Physics

- [ ] **Slow motion when physics cannot keep up**: about 10,000 bodies in one pile take around 15 ms per step.
