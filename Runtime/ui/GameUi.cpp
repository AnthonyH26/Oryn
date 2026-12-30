#include "ui/GameUi.h"

#include "render/TextureLibrary.h"
#include "scene/Scene.h"
#include "ui/Font.h"

#include <algorithm>
#include <cmath>

namespace {

using Kind   = UiElement::Kind;
using Layout = UiElement::Layout;

constexpr float kHeight = 1080.0f, kLowestWidth = 1440.0f;
constexpr int   kDeepest = 64;
constexpr float kBar = 8.0f, kBarZone = 24.0f, kWheel = 90.0f;  // units: how wide bars are, and from where on one can take them; for a step of the wheel

bool within(const glm::vec4& clip, const glm::vec2& p) { return p.x >= clip.x && p.y >= clip.y && p.x < clip.z && p.y < clip.w; }

bool inside(const GameUi::Item& i, const glm::vec2& p) {
    return p.x >= i.position.x && p.y >= i.position.y && p.x < i.position.x + i.size.x && p.y < i.position.y + i.size.y;
}
float part(const UiElement& e) { return e.max > e.min ? std::clamp((e.value - e.min) / (e.max - e.min), 0.0f, 1.0f) : 0.0f; }
float     onPage(const font::Glyph& g) { return -2.0f - static_cast<float>(g.page); }  // until finish() puts the texture there
glm::vec3 lighter(const glm::vec3& c, float by) { return by >= 0.0f ? glm::mix(c, glm::vec3(1.0f), by) : c * (1.0f + by); }

}  // namespace

// ---- Where everything is ----

const std::vector<GameUi::Line>& GameUi::wrap(const std::string& text, int font, float size, float width) {
    // Most texts are the same as in the last frame.
    static std::unordered_map<std::string, std::vector<Line>> known;
    static std::string                                        key;
    static uint64_t                                           revision = 0;
    if (revision != font::revision()) known.clear(), revision = font::revision();
    key.assign(reinterpret_cast<const char*>(&font), sizeof(font)).append(reinterpret_cast<const char*>(&size), sizeof(size)).append(reinterpret_cast<const char*>(&width), sizeof(width)).append(text);
    if (const auto it = known.find(key); it != known.end()) return it->second;
    if (known.size() > 4000) known.clear();
    return known[key] = split(text, font, size, width);
}

std::vector<GameUi::Line> GameUi::split(const std::string& text, int font, float size, float width) {
    const std::u32string s = font::decode(text);
    std::vector<Line>    lines(1);
    size_t               space = 0;       // in the current line: after the last space
    float                before = 0.0f;   // width of the line up to that space
    char32_t             last = 0;
    for (const char32_t c : s) {
        if (c == U'\r') continue;
        if (c == U'\n') {
            lines.emplace_back();
            space = 0, last = 0;
            continue;
        }
        float add = (font::glyph(c, font).advance + (last ? font::kerning(last, c, font) : 0.0f)) * size;
        if (width > 0.0f && c != U' ' && lines.back().width + add > width + 0.01f && !lines.back().text.empty()) {
            Line next;
            if (space > 0) {
                next.text  = lines.back().text.substr(space);
                next.width = lines.back().width - before;
                lines.back().text.resize(space);
                lines.back().width = before;
            }
            lines.push_back(std::move(next));
            space = 0;
            add   = font::glyph(c, font).advance * size;
        }
        lines.back().text += c;
        lines.back().width += add;
        if (c == U' ') space = lines.back().text.size(), before = lines.back().width;
        last = c;
    }
    return lines;
}

std::span<const entt::entity> GameUi::childrenOf(const Scene& scene, entt::entity e) const {
    const auto [it, fresh] = families_.try_emplace(e, children_.size(), 0);
    auto& [first, count]   = it->second;
    if (fresh) {
        const auto all   = scene.subtree(e);
        const int  level = scene.depth(e) + 1;
        bool       ordered = true;
        for (size_t i = 1; i < all.size(); ++i) {
            if (scene.depth(all[i]) != level) continue;
            const UiElement* el = scene.find<UiElement>(all[i]);
            if (!el || !el->visible || (veil && scene.has<Hidden>(all[i]))) continue;
            children_.push_back(all[i]);  // there is room for all, so that those handed out stay where they are
            ordered = ordered && el->order == 0;
        }
        count = children_.size() - first;
        if (!ordered) std::stable_sort(children_.begin() + static_cast<std::ptrdiff_t>(first), children_.end(), [&](entt::entity a, entt::entity b) { return scene.find<UiElement>(a)->order < scene.find<UiElement>(b)->order; });
    }
    return {children_.data() + first, count};
}

// What an element needs inside of its padding, if it may be `width` wide (0 = as it likes).
glm::vec2 GameUi::contentSize(const Scene& scene, entt::entity e, const UiElement& el, const glm::vec2& inner, float width) const {
    glm::vec2 need(0.0f);
    if (el.kind == Kind::Picture) {
        if (el.imageId >= 0) {
            const auto& t = TextureLibrary::get(el.imageId);
            need          = {t.width, t.height};
            if (width > 0.0f && t.width > 0) need = need * (width / need.x);  // keeps its proportions
        } else need = glm::vec2(100.0f);
    } else if (!el.text.empty()) {
        const auto& lines = wrap(said(el), el.fontId, el.fontSize, width);
        for (const Line& l : lines) need.x = std::max(need.x, l.width);
        need.y = static_cast<float>(lines.size()) * font::lineHeight(el.fontId) * el.fontSize;
        if (el.kind == Kind::Toggle) need.x += el.fontSize * 2.4f;
    } else if (el.kind == Kind::Toggle) need = glm::vec2(1.9f, 1.05f) * el.fontSize;
    const auto children = childrenOf(scene, e);
    glm::vec2  sum(0.0f), most(0.0f);
    for (const entt::entity c : children) {
        const UiElement& child = *scene.find<UiElement>(c);
        const glm::vec2  size  = sizeOf(scene, c, child, inner);
        sum += size;
        most = glm::max(most, size + (el.layout == Layout::Free ? glm::abs(child.offset) : glm::vec2(0.0f)));
    }
    const float gaps = children.empty() ? 0.0f : el.gap * static_cast<float>(children.size() - 1);
    if (el.layout == Layout::Column) most.y = sum.y + gaps;
    if (el.layout == Layout::Row) most.x = sum.x + gaps;
    return glm::max(need, most);
}

glm::vec2 GameUi::sizeOf(const Scene& scene, entt::entity e, const UiElement& el, const glm::vec2& parent) const {
    glm::vec2 size = el.size + el.stretch * parent;
    if (size.x > 0.0f && size.y > 0.0f) return size;
    const glm::vec2 content = contentSize(scene, e, el, glm::max(size - 2.0f * el.padding, glm::vec2(0.0f)), std::max(size.x - 2.0f * el.padding, 0.0f)) + 2.0f * el.padding;
    for (int i = 0; i < 2; ++i) {
        if (size[i] > 0.0f) continue;
        size[i] = content[i];
        if (el.scroll && parent[i] > 0.0f && i == (el.layout == Layout::Row ? 0 : 1)) size[i] = std::min(size[i], parent[i]);
    }
    return size;
}

void GameUi::place(const Scene& scene, entt::entity e, const UiElement& el, const glm::vec2& position, const glm::vec2& size, bool enabled, const glm::vec4& clip, EntityId scroller) {
    enabled         = enabled && el.enabled;
    const size_t me = items_.size();
    index_[scene.id(e)] = items_.size();
    items_.push_back({e, scene.id(e), position, size, enabled, clip, scroller});
    items_[me].end = me + 1;
    interactive_ |= reacts(el) && enabled;
    const auto children = childrenOf(scene, e);
    if (children.empty()) return;

    glm::vec2 from = position + el.padding, inner = glm::max(size - 2.0f * el.padding, glm::vec2(0.0f));
    glm::vec4 seen = clip;
    if (el.scroll) {
        const int   way    = el.layout == Layout::Row ? 0 : 1;
        const float length = contentSize(scene, e, el, inner, inner.x)[way];
        if (length > inner[way] + 0.5f) {
            Item& own    = items_[me];
            own.along    = way;
            own.content  = length;
            own.room     = inner[way];
            own.scrolled = std::clamp(el.scrolled, 0.0f, length - inner[way]);
            from[way] -= own.scrolled;
            inner[way]   = length;
            seen         = glm::vec4(glm::max(glm::vec2(clip), position), glm::min(glm::vec2(clip.z, clip.w), position + size));
            scroller     = own.id;
            interactive_ |= enabled;
        }
    }
    if (el.layout == Layout::Free) {
        for (const entt::entity c : children) {
            const UiElement& child = *scene.find<UiElement>(c);
            const glm::vec2  s     = sizeOf(scene, c, child, inner);
            place(scene, c, child, from + (inner - s) * child.anchor + child.offset, s, enabled, seen, scroller);
        }
        items_[me].end = items_.size();
        return;
    }
    // One after the other. Those that stretch along the way share what the others leave.
    const int              along = el.layout == Layout::Column ? 1 : 0;
    std::vector<glm::vec2> sizes;
    float                  left = inner[along] - el.gap * static_cast<float>(children.size() - 1), shares = 0.0f;
    for (const entt::entity c : children) {
        const UiElement& child = *scene.find<UiElement>(c);
        glm::vec2        room  = inner;
        if (child.stretch[along] > 0.0f) room[along] = 0.0f;
        glm::vec2 s = sizeOf(scene, c, child, room);
        if (child.stretch[along] > 0.0f) s[along] = child.size[along], shares += child.stretch[along];
        left -= s[along];
        sizes.push_back(s);
    }
    float at = 0.0f;
    for (size_t i = 0; i < children.size(); ++i) {
        const UiElement& child = *scene.find<UiElement>(children[i]);
        glm::vec2        s     = sizes[i], p;
        if (child.stretch[along] > 0.0f) s[along] = std::max(s[along] + std::max(left, 0.0f) * child.stretch[along] / shares, 0.0f);
        p[along]     = at;
        p[1 - along] = (inner[1 - along] - s[1 - along]) * child.anchor[1 - along];
        place(scene, children[i], child, from + p + child.offset, s, enabled, seen, scroller);
        at += s[along] + el.gap;
    }
    items_[me].end = items_.size();
}

void GameUi::layout(const Scene& scene, const glm::vec2& pixels) {
    items_.clear();
    index_.clear();
    interactive_    = false;
    scale_          = std::max(std::min(pixels.y / kHeight, pixels.x / kLowestWidth), 1e-3f);
    units_          = pixels / scale_;
    const auto view = scene.registry().view<const UiElement>();
    if (view.empty()) return;
    families_.clear();
    children_.clear();
    children_.reserve(view.size());
    // Those that are not in another one belong to the screen.
    roots_.clear();
    for (const entt::entity e : view) {
        if (!scene.find<UiElement>(e)->visible || (veil && scene.hidden(e)) || scene.depth(e) > kDeepest) continue;
        const entt::entity parent = scene.parent(e);
        if (parent == entt::null || !scene.has<UiElement>(parent)) roots_.push_back(e);
    }
    if (roots_.size() > 1) {
        std::unordered_map<entt::entity, size_t> places;
        for (const entt::entity r : roots_) places[r] = 0;
        size_t n = 0;
        for (const entt::entity e : scene.entities()) if (const auto it = places.find(e); it != places.end()) it->second = n++;
        std::sort(roots_.begin(), roots_.end(), [&](entt::entity a, entt::entity b) {
            const int x = scene.find<UiElement>(a)->order, y = scene.find<UiElement>(b)->order;
            return x != y ? x < y : places[a] < places[b];
        });
    }
    for (const entt::entity e : roots_) {
        const UiElement& el = *scene.find<UiElement>(e);
        const glm::vec2  s  = sizeOf(scene, e, el, units_);
        place(scene, e, el, (units_ - s) * el.anchor + el.offset, s, true, {-1e6f, -1e6f, 1e6f, 1e6f}, 0);
    }
}

const GameUi::Item* GameUi::find(EntityId id) const {
    const auto it = index_.find(id);
    return it == index_.end() ? nullptr : &items_[it->second];
}

const GameUi::Item* GameUi::at(const glm::vec2& p, const Scene& scene) const {
    for (size_t i = items_.size(); i-- > 0;) {
        const UiElement* el = scene.find<UiElement>(items_[i].entity);
        if (!el || !inside(items_[i], p) || !within(items_[i].clip, p)) continue;
        if (items_[i].content > 0.0f || reacts(*el) || el->kind == Kind::Picture || (el->kind != Kind::Text && el->opacity > 0.01f)) return &items_[i];
    }
    return nullptr;
}

// ---- What it does ----

bool GameUi::seen(const Item& item) { return within(item.clip, item.position + item.size * 0.5f); }

const GameUi::Item* GameUi::scrollerOf(const Item* item) const { return !item || item->content > 0.0f ? item : find(item->scroller); }

void GameUi::scrollTo(Scene& scene, const Item& item, float place) { scene.find<UiElement>(item.entity)->scrolled = std::clamp(place, 0.0f, item.content - item.room); }

void GameUi::reveal(Scene& scene, const Item& item) {
    const Item* around = find(item.scroller);
    if (!around) return;
    const float begin = item.position[around->along] - around->position[around->along] - scene.find<UiElement>(around->entity)->padding + around->scrolled;
    const float size  = item.size[around->along];
    if (begin < around->scrolled) scrollTo(scene, *around, begin);
    else if (begin + size > around->scrolled + around->room) scrollTo(scene, *around, std::min(begin, begin + size - around->room));
    reveal(scene, *around);
}

glm::vec2 GameUi::bar(const Item& i) {
    const float track = std::max(i.size[i.along] - 2.0f * kBar, 1.0f), length = std::clamp(track * i.room / i.content, std::min(40.0f, track), track);
    const float from  = i.position[i.along] + kBar + (track - length) * i.scrolled / (i.content - i.room);
    return {from, from + length};
}

bool GameUi::reachable(const Scene& scene, const Item& item) const {
    if (item.scroller && !seen(item)) {
        const Item* around = find(item.scroller);
        return around && reachable(scene, *around);
    }
    const Item* top = at(item.position + item.size * 0.5f, scene);
    // Something on the button, such as a picture, belongs to it.
    for (entt::entity e = top ? top->entity : entt::entity{entt::null}; e != entt::null; e = scene.parent(e)) if (e == item.entity) return true;
    return false;
}

void GameUi::setValue(Scene& scene, const Item& item, float value, std::vector<Action>& actions) {
    UiElement& el = *scene.find<UiElement>(item.entity);
    if (el.step > 0.0f) value = el.min + std::round((value - el.min) / el.step) * el.step;
    value = std::clamp(value, el.min, std::max(el.min, el.max));
    if (value == el.value) return;
    el.value = value;
    actions.push_back({item.id, true});
}

void GameUi::activate(Scene& scene, const Item& item, std::vector<Action>& actions) {
    UiElement& el = *scene.find<UiElement>(item.entity);
    if (el.kind == Kind::Toggle) {
        el.value = el.value > 0.5f ? 0.0f : 1.0f;
        actions.push_back({item.id, true});
    } else if (el.kind == Kind::Button) actions.push_back({item.id, false});
    else if (el.kind == Kind::Field) typing_ = item.id;
}

bool GameUi::press(Scene& scene, EntityId id, std::vector<Action>& actions, std::string& problem) {
    const Item*      item = find(id);
    const UiElement* el   = item ? scene.find<UiElement>(item->entity) : nullptr;
    if (!el) problem = "it is not shown";
    else if (el->kind != Kind::Button && el->kind != Kind::Toggle && el->kind != Kind::Field) problem = "only buttons, toggles and fields can be clicked";
    else if (!item->enabled) problem = "it is not enabled";
    else if (const glm::vec2 c = item->position + item->size * 0.5f; (!item->scroller || seen(*item)) && (c.x < 0.0f || c.y < 0.0f || c.x > units_.x || c.y > units_.y)) problem = "it is outside of the screen";
    else if (!reachable(scene, *item)) problem = "it is covered by another element";
    else {
        reveal(scene, *item);
        activate(scene, *item, actions);
        return true;
    }
    return false;
}

// To the nearest one in this direction, or to the first one.
bool GameUi::moveFocus(Scene& scene, const glm::vec2& direction) {
    const Item* from = find(focus_);
    if (from && (!from->enabled || !reachable(scene, *from))) from = nullptr;
    const Item* best  = nullptr;
    float       least = 1e9f;
    // Within a list that scrolls first; from outside, only to what can be seen of it.
    for (const bool list : {true, false}) for (const Item& i : items_) {
        if (!list && best && best->scroller && from && best->scroller == from->scroller) break;  // found in the list
        if (list ? !from || !from->scroller || i.scroller != from->scroller : i.scroller && !seen(i)) continue;
        if (!i.enabled || &i == from || !reacts(*scene.find<UiElement>(i.entity)) || !reachable(scene, i)) continue;
        float cost;
        if (!from) cost = i.position.y * 4.0f + i.position.x;
        else {
            // Between the edges that face each other, so that wide elements are as near as they look.
            const glm::vec2 d     = (i.position + i.size * 0.5f) - (from->position + from->size * 0.5f);
            const float     ahead = glm::dot(d, direction);
            const glm::vec2 side(std::abs(direction.y), std::abs(direction.x));
            if (ahead < 1.0f) continue;
            const float beside = std::max(std::abs(glm::dot(d, side)) - 0.5f * glm::dot(i.size + from->size, side), 0.0f);
            if (beside > ahead * 2.0f + 1.0f) continue;
            cost = ahead + beside * 3.0f + std::abs(glm::dot(d, side)) * 0.1f;
        }
        if (cost < least) least = cost, best = &i;
    }
    if (best) {
        focus_ = best->id;
        reveal(scene, *best);
    }
    return best != nullptr;
}

void GameUi::type(Scene& scene, const std::string& text, std::vector<Action>& actions) {
    constexpr size_t kMost = 200;  // bytes
    const Item*      item  = find(typing_);
    UiElement*       el    = item && item->enabled ? scene.find<UiElement>(item->entity) : nullptr;
    if (!el || el->kind != Kind::Field) return;
    const std::string before = el->text;
    bool              done   = false;
    for (size_t i = 0; i < text.size() && !done; ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        if (c == '\b') {
            while (!el->text.empty() && (static_cast<unsigned char>(el->text.back()) & 0xC0) == 0x80) el->text.pop_back();
            if (!el->text.empty()) el->text.pop_back();
        } else if (c == '\n' || c == 0x1B) {
            done = true;
        } else if (c >= 0x20 && c != 0x7F) {
            size_t n = 1;
            while (i + n < text.size() && (static_cast<unsigned char>(text[i + n]) & 0xC0) == 0x80) ++n;
            if (el->text.size() + n <= kMost) el->text.append(text, i, n);
            i += n - 1;
        }
        if (done) {
            if (el->text != before) actions.push_back({typing_, true});
            if (c == '\n') actions.push_back({typing_, false});
            typing_  = 0;
            keyDown_ = true;  // the key that ended it does nothing else
            return;
        }
    }
    if (el->text != before) actions.push_back({typing_, true});
}

void GameUi::ignoreInput() {
    pointerWasDown_ = keyDown_ = true;
    pressed_ = 0, pressedByKey_ = false;
    mine_.fill(true);
}

void GameUi::input(Scene& scene, RawInput& raw, const std::optional<glm::vec2>& pointer, float dt, std::vector<Action>& actions) {
    using S = InputSource;
    const auto value = [&](S s) -> float& { return raw[static_cast<size_t>(s)]; };
    const auto take  = [&](S s) {  // the game gets it again when it is pressed the next time
        mine_[static_cast<size_t>(s)] = true;
    };
    const auto finish = [&] {
        for (size_t i = 0; i < raw.size(); ++i) {
            if (!mine_[i]) continue;
            if (std::abs(raw[i]) < 0.3f) mine_[i] = false;
            raw[i] = 0.0f;
        }
    };
    const bool down = value(S::MouseLeft) > 0.5f;
    if (!interactive_) {
        hovered_ = pressed_ = focus_ = typing_ = dragged_ = 0;
        pointerWasDown_ = keyDown_ = fresh_ = true;  // what is held down when a menu appears doesn't click it
        lastPointer_ = glm::vec2(-1.0f);
        if (pointer) value(S::MouseWheel) = 0.0f;  // the game isn't looking
        return finish();
    }

    // The pointer.
    const auto usable = [&](const Item* i) { return i && i->enabled && scene.find<UiElement>(i->entity) && reacts(*scene.find<UiElement>(i->entity)) ? i : nullptr; };
    const Item* under  = nullptr;
    const Item* scrolls = scrollerOf(find(focus_));  // what the keys and the wheel move
    if (pointer) {
        const glm::vec2   p    = *pointer / scale_;
        const Item* const top  = at(p, scene);
        const Item* const list = scrollerOf(top);
        if (list) scrolls = list;
        if (list && down && !pointerWasDown_ && p[1 - list->along] >= list->position[1 - list->along] + list->size[1 - list->along] - kBarZone) {
            const glm::vec2 taken = bar(*list);
            const float     x     = p[list->along];
            dragged_ = list->id;
            grab_    = x >= taken.x && x < taken.y ? x - taken.x : (taken.y - taken.x) * 0.5f;
        }
        if (const Item* i = find(dragged_); i && down && i->content > 0.0f) {
            const glm::vec2 now   = bar(*i);
            const float     track = i->size[i->along] - 2.0f * kBar, length = now.y - now.x;
            if (track > length) scrollTo(scene, *i, (p[i->along] - grab_ - i->position[i->along] - kBar) / (track - length) * (i->content - i->room));
        }
        if (top && !dragged_) {
            // A picture on a button belongs to the button.
            for (entt::entity e = top->entity; e != entt::null && !under; e = scene.parent(e)) under = usable(find(scene.id(e)));
        }
        if (*pointer != lastPointer_ && lastPointer_.x >= 0.0f) focus_ = 0;  // the mouse is used again
        lastPointer_ = *pointer;
        if (down && !pointerWasDown_) pressed_ = under ? under->id : 0, pressedByKey_ = false, typing_ = typing_ == pressed_ ? typing_ : 0;
        if (const Item* i = usable(find(pressed_)); i && down && !pressedByKey_) {
            const UiElement& el = *scene.find<UiElement>(i->entity);
            if (el.kind == Kind::Slider && i->size.x > i->size.y) {
                const float knob = i->size.y;
                setValue(scene, *i, el.min + (el.max - el.min) * std::clamp((p.x - i->position.x - knob * 0.5f) / (i->size.x - knob), 0.0f, 1.0f), actions);
            }
        }
    }
    hovered_ = under ? under->id : 0;
    if (!down) dragged_ = 0;
    if (!scrolls) for (const Item& i : items_) if (i.content > 0.0f && i.enabled && reachable(scene, i)) scrolls = &i;
    const float turned = value(S::MouseWheel) * kWheel + (std::abs(value(S::PadRightY)) > 0.2f ? value(S::PadRightY) * 900.0f * dt : 0.0f);
    if (scrolls && turned != 0.0f) scrollTo(scene, *scrolls, scrolls->scrolled - turned);
    if (!down && !pressedByKey_ && pressed_) {
        if (under && under->id == pressed_) activate(scene, *under, actions);
        pressed_ = 0;
    }
    pointerWasDown_ = down;

    // While somebody writes, the keys are for that only.
    if (typing_ && !usable(find(typing_))) typing_ = 0;
    if (typing_) for (int k = 0; k <= static_cast<int>(S::Escape); ++k) take(static_cast<S>(k)), raw[static_cast<size_t>(k)] = 0.0f;

    // Keyboard and gamepads.
    glm::vec2 direction(value(S::Right) + value(S::PadRight) - value(S::Left) - value(S::PadLeft), value(S::Down) + value(S::PadDown) - value(S::Up) - value(S::PadUp));
    if (std::abs(value(S::PadLeftX)) > 0.5f) direction.x += value(S::PadLeftX);
    if (std::abs(value(S::PadLeftY)) > 0.5f) direction.y -= value(S::PadLeftY);
    direction = std::abs(direction.x) > std::abs(direction.y) ? glm::vec2(glm::sign(direction.x), 0.0f) : glm::vec2(0.0f, glm::sign(direction.y));
    if (fresh_) lastDirection_ = direction, repeat_ = 0.45f, fresh_ = false;
    bool go = direction != glm::vec2(0.0f) && direction != lastDirection_;
    if (go) repeat_ = 0.45f;
    else if (direction != glm::vec2(0.0f) && (repeat_ -= dt) <= 0.0f) go = true, repeat_ = 0.09f;
    lastDirection_ = direction;
    if (go) {
        const Item* i = usable(find(focus_));
        if (i && direction.x != 0.0f && scene.find<UiElement>(i->entity)->kind == Kind::Slider) {
            const UiElement& el = *scene.find<UiElement>(i->entity);
            setValue(scene, *i, el.value + direction.x * (el.step > 0.0f ? el.step : (el.max - el.min) * 0.05f), actions);
        } else if (!moveFocus(scene, direction) && scrolls && direction[scrolls->along] != 0.0f) scrollTo(scene, *scrolls, scrolls->scrolled + direction[scrolls->along] * kWheel);
    }
    const bool key = value(S::Enter) > 0.5f || value(S::Space) > 0.5f || value(S::PadA) > 0.5f;
    if (key && !keyDown_) {
        if (const Item* i = usable(find(focus_))) pressed_ = i->id, pressedByKey_ = true;
        else moveFocus(scene, {0.0f, 0.0f});
    }
    if (!key && pressedByKey_ && pressed_) {
        if (const Item* i = usable(find(pressed_)); i && pressed_ == focus_) activate(scene, *i, actions);
        pressed_ = 0;
    }
    if (!key) pressedByKey_ = false;
    keyDown_ = key;

    for (const S s : {S::MouseLeft, S::MouseRight, S::MouseMiddle, S::Enter, S::Space, S::Up, S::Down, S::Left, S::Right, S::PadA, S::PadUp, S::PadDown, S::PadLeft, S::PadRight, S::PadLeftX, S::PadLeftY}) take(s);
    for (const S s : {S::MouseX, S::MouseY, S::MouseWheel, S::PadRightX, S::PadRightY}) value(s) = 0.0f;
    finish();
}

// ---- What it looks like ----

const std::vector<UiQuad>& GameUi::draw(const Scene& scene, const glm::vec2& origin) {
    quads_.clear();
    if (items_.empty()) return quads_;
    const auto box = [&](glm::vec2 p, glm::vec2 s, const glm::vec3& color, float alpha, float radius, float line = 0.0f) {
        if (s.x <= 0.0f || s.y <= 0.0f || alpha <= 0.0f) return;
        // On whole pixels, so that edges are sharp.
        const glm::vec2 from = glm::round(p * scale_), to = glm::max(glm::round((p + s) * scale_), from + 1.0f);
        const float     r    = std::min(radius * scale_, std::min(to.x - from.x, to.y - from.y) * 0.5f);
        quads_.push_back({glm::vec4(origin + from, to - from), {0.0f, 0.0f, 1.0f, 1.0f}, glm::vec4(color, alpha), {r, UiQuad::Box, -1.0f, line * scale_}});
    };
    const auto write = [&](const UiElement& el, glm::vec2 p, const glm::vec2& s, float align, float alpha) {
        if (el.text.empty() || el.fontSize * scale_ < 1.0f) return;
        const auto& lines  = wrap(said(el), el.fontId, el.fontSize, s.x);
        const float height = font::lineHeight(el.fontId) * el.fontSize;
        const float range  = std::max(font::kRange * el.fontSize * scale_, 1.0f);
        p.y += (s.y - height * static_cast<float>(lines.size())) * 0.5f;
        for (const Line& line : lines) {
            float width = line.width;
            if (!line.text.empty() && line.text.back() == U' ') width -= font::glyph(U' ', el.fontId).advance * el.fontSize;
            glm::vec2 pen(p.x + (s.x - width) * align, p.y + font::ascent(el.fontId) * el.fontSize);
            pen.y         = std::round(pen.y * scale_) / scale_;
            char32_t last = 0;
            for (const char32_t c : line.text) {
                if (last) pen.x += font::kerning(last, c, el.fontId) * el.fontSize;
                last                 = c;
                const font::Glyph& g = font::glyph(c, el.fontId);
                if (g.drawn) quads_.push_back({glm::vec4(origin + (pen + g.from * el.fontSize) * scale_, (g.to - g.from) * el.fontSize * scale_), g.uv, glm::vec4(el.textColor, alpha), {range, UiQuad::Character, onPage(g), 0.0f}});
                pen.x += g.advance * el.fontSize;
            }
            p.y += height;
        }
    };
    // Bars are drawn over everything that is in the list.
    std::vector<size_t> lists;
    const auto          clipped = [&](size_t first, const glm::vec4& clip) {
        if (clip.x <= -1e6f && clip.z >= 1e6f && clip.y <= -1e6f && clip.w >= 1e6f) return;
        for (size_t n = first; n < quads_.size(); ++n) quads_[n].clip = glm::vec4(origin, origin) + glm::round(clip * scale_);
    };
    const auto finishLists = [&](size_t next) {
        for (; !lists.empty() && items_[lists.back()].end <= next; lists.pop_back()) {
            const Item&      i     = items_[lists.back()];
            const UiElement* el    = scene.find<UiElement>(i.entity);
            const glm::vec2  taken = bar(i);
            const size_t     first = quads_.size();
            glm::vec2        p(taken.x), s(taken.y - taken.x);
            p[1 - i.along] = i.position[1 - i.along] + i.size[1 - i.along] - kBar * 2.0f, s[1 - i.along] = kBar;
            if (el) box(p, s, el->textColor, dragged_ == i.id ? 0.75f : 0.4f, kBar);
            clipped(first, i.clip);
        }
    };
    for (size_t index = 0; index < items_.size(); ++index) {
        const Item& i = items_[index];
        finishLists(index);
        if (i.content > 0.0f) lists.push_back(index);
        const UiElement* found = scene.find<UiElement>(i.entity);
        if (!found || i.position.x >= i.clip.z || i.position.y >= i.clip.w || i.position.x + i.size.x <= i.clip.x || i.position.y + i.size.y <= i.clip.y) continue;
        const size_t first = quads_.size();
        const UiElement& el      = *found;
        const float      alpha   = i.enabled ? 1.0f : 0.4f;
        const bool       held    = pressed_ == i.id && (pressedByKey_ || hovered_ == i.id || el.kind == Kind::Slider);
        const float      light   = !i.enabled || !reacts(el) ? 0.0f : held ? -0.18f : hovered_ == i.id || focus_ == i.id ? 0.14f : 0.0f;
        const glm::vec2  textAt  = i.position + el.padding, textSize = glm::max(i.size - 2.0f * el.padding, glm::vec2(0.0f));
        const float      align   = 0.5f * static_cast<float>(el.align);
        switch (el.kind) {
            case Kind::Picture: {
                const glm::vec2 from = glm::round(i.position * scale_), to = glm::round((i.position + i.size) * scale_);
                quads_.push_back({glm::vec4(origin + from, to - from), {0.0f, 0.0f, 1.0f, 1.0f}, glm::vec4(el.color, el.opacity * alpha),
                                  {std::min(el.radius * scale_, std::min(to.x - from.x, to.y - from.y) * 0.5f), UiQuad::Picture, static_cast<float>(el.imageId), 0.0f}});
                write(el, textAt, textSize, align, alpha);
                break;
            }
            case Kind::Slider: {
                const float     knob = i.size.y, thick = std::max(knob * 0.3f, 2.0f), at = part(el) * std::max(i.size.x - knob, 0.0f);
                const glm::vec2 line(i.position.x + knob * 0.5f, i.position.y + (i.size.y - thick) * 0.5f);
                box(line, {i.size.x - knob, thick}, el.color, el.opacity * alpha, el.radius);
                box(line, {at, thick}, el.fillColor, alpha, el.radius);
                box({i.position.x + at + knob * 0.1f, i.position.y + knob * 0.1f}, glm::vec2(knob * 0.8f), lighter(el.textColor, light), alpha, knob);
                break;
            }
            case Kind::Toggle: {
                const float     h = el.fontSize * 1.05f, w = el.fontSize * 1.9f, gap = h * 0.12f;
                const bool      on = el.value > 0.5f;
                const glm::vec2 p(i.position.x + el.padding, i.position.y + (i.size.y - h) * 0.5f);
                box(p, {w, h}, lighter(on ? el.fillColor : el.color, light), (on ? 1.0f : el.opacity) * alpha, h);
                box({p.x + (on ? w - h + gap : gap), p.y + gap}, glm::vec2(h - 2.0f * gap), el.textColor, alpha, h);
                const float before = el.fontSize * 2.4f;
                write(el, {textAt.x + before, textAt.y}, {std::max(textSize.x - before, 1.0f), textSize.y}, 0.0f, alpha);
                break;
            }
            case Kind::Bar:
                box(i.position, i.size, el.color, el.opacity * alpha, el.radius);
                box(textAt, {textSize.x * part(el), textSize.y}, el.fillColor, alpha, std::max(el.radius - el.padding, 0.0f));
                write(el, i.position, i.size, align, alpha);
                break;
            case Kind::Field: {  // one line, of which the end can be seen
                UiElement shown = el;
                float     width = 0.0f;
                for (std::u32string line = font::decode(el.text);;) {
                    width         = 0.0f;
                    char32_t last = 0;
                    for (const char32_t c : line) width += (font::glyph(c, el.fontId).advance + (last ? font::kerning(last, c, el.fontId) : 0.0f)) * el.fontSize, last = c;
                    if (width <= textSize.x || line.empty()) break;
                    line.erase(0, 1);
                    size_t n = 1;
                    while (n < shown.text.size() && (static_cast<unsigned char>(shown.text[n]) & 0xC0) == 0x80) ++n;
                    shown.text.erase(0, n);
                }
                box(i.position, i.size, lighter(el.color, light), el.opacity * alpha, el.radius);
                write(shown, textAt, {textSize.x + 1.0f, textSize.y}, align, alpha);
                if (typing_ == i.id) {
                    box(i.position, i.size, el.fillColor, alpha, el.radius, 3.0f);
                    box({textAt.x + (textSize.x - width) * align + width + 2.0f, textAt.y + (textSize.y - el.fontSize) * 0.5f}, {3.0f, el.fontSize}, el.textColor, alpha, 0.0f);
                }
                break;
            }
            default:
                box(i.position, i.size, lighter(el.color, light), el.opacity * alpha, el.radius);
                write(el, textAt, textSize, align, alpha);
        }
        if (focus_ == i.id) box(i.position - 5.0f, i.size + 10.0f, el.textColor, 0.9f, el.radius + 5.0f, 3.0f);
        clipped(first, i.clip);
    }
    finishLists(items_.size());
    finish(quads_);
    return quads_;
}

float GameUi::write(std::vector<UiQuad>& quads, const std::string& text, const glm::vec2& place, float size, const glm::vec4& color) {
    glm::vec2   pen(place.x, std::round(place.y + font::ascent() * size));
    const float range = std::max(font::kRange * size, 1.0f);
    char32_t    last  = 0;
    for (const char32_t c : font::decode(text)) {
        if (last) pen.x += font::kerning(last, c) * size;
        last                 = c;
        const font::Glyph& g = font::glyph(c);
        if (g.drawn && color.a > 0.0f) quads.push_back({glm::vec4(pen + g.from * size, (g.to - g.from) * size), g.uv, color, {range, UiQuad::Character, onPage(g), 0.0f}});
        pen.x += g.advance * size;
    }
    return pen.x - place.x;
}

void GameUi::finish(std::vector<UiQuad>& quads) {
    // Only now is it known which characters are needed.
    std::vector<float> textures;
    for (UiQuad& q : quads) {
        if (q.params.y != UiQuad::Character || q.params.z > -1.5f) continue;
        const auto page = static_cast<size_t>(-2.0f - q.params.z);
        while (textures.size() <= page) textures.push_back(static_cast<float>(font::texture(static_cast<int>(textures.size()))));
        q.params.z = textures[page];
    }
}
