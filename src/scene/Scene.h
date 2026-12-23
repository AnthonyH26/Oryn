#pragma once

#include "render/Mesh.h"

#include <glm/glm.hpp>

#include <string>
#include <vector>

enum class EntityKind : int { Mesh, PointLight, Count };
enum class BodyType : int { None, Static, Dynamic, Count };

struct Entity {
    std::string   name;
    EntityKind    kind = EntityKind::Mesh;
    PrimitiveType type = PrimitiveType::Cube;
    std::string   meshPath;     // imported model (absolute, UTF-8); empty for primitives
    int           meshId = -1;  // MeshLibrary id of meshPath; -1 draws `type` instead

    glm::vec3 position{0.0f};
    glm::vec3 rotation{0.0f};  // Euler angles in degrees (same convention as ImGuizmo)
    glm::vec3 scale{1.0f};

    glm::vec3 color{0.8f};     // sRGB; also the colour of a light
    bool      gradient  = false;
    float     roughness = 0.45f;
    float     metallic  = 0.0f;
    float     emissive  = 0.0f;

    float lightIntensity = 4.0f;
    float lightRange     = 8.0f;

    BodyType body       = BodyType::Dynamic;
    float    mass       = 1.0f;
    float    friction   = 0.6f;
    float    bounciness = 0.2f;

    bool  player     = false;  // driven by WASD + Space in play mode
    float moveSpeed  = 5.0f;
    float jumpHeight = 1.2f;

    bool operator==(const Entity&) const = default;

    glm::mat4       modelMatrix() const;
    void            setFromMatrix(const glm::mat4& m);
    const MeshData& mesh() const;
};

struct Environment {
    float     sunAzimuth   = 52.0f;  // degrees
    float     sunElevation = 60.0f;
    glm::vec3 sunColor{1.0f, 0.985f, 0.965f};
    float     sunIntensity = 1.0f;
    float     ambient      = 1.0f;
    bool      shadows      = true;
    glm::vec3 background{0.105f, 0.11f, 0.125f};

    float gravity         = 9.81f;
    bool  groundCollision = true;  // invisible floor at y = 0

    bool operator==(const Environment&) const = default;

    glm::vec3 directionToSun() const;
};

// Everything that is saved, undone and restored after play mode.
struct SceneState {
    std::vector<Entity> entities;
    Environment         environment;

    bool operator==(const SceneState&) const = default;
};

class Scene : public SceneState {
public:
    int selected = -1;

    int  add(PrimitiveType type, const glm::vec3& position);
    int  addLight(const glm::vec3& position);
    int  addPlayer(const glm::vec3& position);
    int  addModel(int meshId, const glm::vec3& position);
    int  duplicate(int index);
    void remove(int index);
    void clear();

    const SceneState& state() const { return *this; }
    void              setState(const SceneState& state, int selection);

    Entity*       selectedEntity();
    const Entity* selectedEntity() const;

private:
    int         insert(Entity e);
    std::string uniqueName(const std::string& base) const;

    int colorIndex_ = 0;
};
