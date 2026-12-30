#pragma once

// Pictures of the scene for agents, from anywhere and with explanations drawn into them.

#include "agent/EngineHost.h"
#include "game/Game.h"
#include "physics/Placement.h"
#include "render/Renderer.h"

class NavMesh;
class Particles;
class Runtime;
class Scene;

namespace explain {

uint32_t packed(const glm::vec3& color, float alpha);  // as lines have it
void     texts(std::vector<UiQuad>& quads, const oryn::Drawings& drawings, const glm::mat4& toClip, const glm::vec2& from, const glm::vec2& size, float high);  // what game code has written into the world
void     outline(std::vector<DebugLine>& lines, const WorldBox& box, uint32_t color);  // its edges

// `game` may be null; `ground` is used while there is none. `usual` is what the user sees, for a picture without a view of its own.
void draw(Renderer& renderer, const Scene& scene, Runtime* game, Particles& particles, NavMesh& ground, const PictureRequest& picture, const Camera& usual, CaptureCallback done);

}  // namespace explain
