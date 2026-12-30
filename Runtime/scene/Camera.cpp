#include "scene/Camera.h"

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>

namespace {
constexpr glm::vec3 kWorldUp(0.0f, 1.0f, 0.0f);
constexpr float     kMaxPitch    = glm::radians(89.0f);
constexpr float     kMinDistance = 0.2f, kMaxDistance = 200.0f;

glm::vec3 backwards(float yaw, float pitch) { return {std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)}; }
}

glm::vec3 Camera::position() const {
    if (rotation) return eye;
    return target + backwards(yaw, pitch) * std::min(distance, arm);
}

glm::vec3 Camera::flatForward() const {
    if (!rotation) return {-std::sin(yaw), 0.0f, -std::cos(yaw)};
    glm::vec3 f = *rotation * glm::vec3(0, 0, -1);
    if (std::abs(f.y) > 0.99f) f = *rotation * glm::vec3(0, f.y < 0.0f ? 1 : -1, 0);  // straight down: up in the picture
    return glm::normalize(glm::vec3(f.x, 0.0f, f.z));
}

glm::mat4 Camera::view() const {
    if (rotation) return glm::mat4_cast(glm::conjugate(*rotation)) * glm::translate(glm::mat4(1.0f), -eye);
    return glm::lookAt(position(), target, kWorldUp);
}

glm::mat4 Camera::projection(float aspect) const {
    glm::mat4 toFrame(1.0f);
    toFrame[0][0] = frame.z;
    toFrame[1][1] = frame.w;
    toFrame[3][0] = 2.0f * frame.x + frame.z - 1.0f;
    toFrame[3][1] = 1.0f - 2.0f * frame.y - frame.w;
    if (orthographic > 0.0f) {
        const float y = orthographic * 0.5f, x = y * aspect * frame.z / frame.w;
        return toFrame * glm::ortho(-x, x, -y, y, nearPlane, farPlane);
    }
    return toFrame * glm::perspective(fovY, aspect * frame.z / frame.w, nearPlane, farPlane);
}

void Camera::orbit(float dxPixels, float dyPixels) {
    constexpr float kSpeed = 0.006f;
    yaw -= dxPixels * kSpeed;
    pitch = std::clamp(pitch + dyPixels * kSpeed, -kMaxPitch, kMaxPitch);
}

void Camera::look(float dxPixels, float dyPixels) {
    constexpr float kSpeed = 0.0035f;
    const glm::vec3 from   = target + backwards(yaw, pitch) * distance;
    yaw -= dxPixels * kSpeed;
    pitch = std::clamp(pitch + dyPixels * kSpeed, -kMaxPitch, kMaxPitch);
    moveTo(from);
}

void Camera::fly(const glm::vec3& metres) {
    target += glm::vec3(std::cos(yaw), 0.0f, -std::sin(yaw)) * metres.x + kWorldUp * metres.y - backwards(yaw, pitch) * metres.z;
}

void Camera::moveTo(const glm::vec3& position) { target = position - backwards(yaw, pitch) * distance; }

void Camera::lookFrom(const glm::vec3& position, const glm::vec3& point) {
    const glm::vec3 back   = position - point;
    const float     length = glm::length(back);
    if (length > 1e-5f) {
        if (glm::length(glm::vec2(back.x, back.z)) > length * 1e-4f) yaw = std::atan2(back.x, back.z);
        pitch = std::clamp(std::asin(std::clamp(back.y / length, -1.0f, 1.0f)), -kMaxPitch, kMaxPitch);
    }
    distance = std::clamp(length, kMinDistance, kMaxDistance);
    moveTo(position);
}

void Camera::pan(float dxPixels, float dyPixels, float viewportHeight) {
    glm::vec3 forward = glm::normalize(target - position());
    glm::vec3 right   = glm::normalize(glm::cross(forward, kWorldUp));
    glm::vec3 up      = glm::cross(right, forward);
    float worldPerPixel = 2.0f * distance * std::tan(fovY * 0.5f) / std::max(viewportHeight, 1.0f);
    target += (-dxPixels * right + dyPixels * up) * worldPerPixel;
}

void Camera::zoom(float wheelSteps) { distance = std::clamp(distance * std::pow(0.88f, wheelSteps), kMinDistance, kMaxDistance); }

void Camera::focus(const glm::vec3& point, float radius) {
    target   = point;
    distance = std::max(radius * 3.0f, 1.5f);
}

void Camera::reset() {
    target   = glm::vec3(0.0f, 0.5f, 0.0f);
    yaw      = glm::radians(35.0f);
    pitch    = glm::radians(25.0f);
    distance = 7.0f;
}

Ray Camera::screenRay(const glm::vec2& pixel, const glm::vec2& viewportSize) const {
    float aspect = viewportSize.x / std::max(viewportSize.y, 1.0f);
    float ndcX   = 2.0f * pixel.x / viewportSize.x - 1.0f;
    float ndcY   = 1.0f - 2.0f * pixel.y / viewportSize.y;
    glm::mat4 inv = glm::inverse(projection(aspect) * view());
    glm::vec4 nearPt = inv * glm::vec4(ndcX, ndcY, 0.0f, 1.0f);
    glm::vec4 farPt  = inv * glm::vec4(ndcX, ndcY, 1.0f, 1.0f);
    nearPt /= nearPt.w;
    farPt /= farPt.w;
    return {glm::vec3(nearPt), glm::normalize(glm::vec3(farPt - nearPt))};
}
