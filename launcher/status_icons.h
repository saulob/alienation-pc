// The small drawn marks of the launcher's pages (Rankings cards, Lobby status): shapes in a unit square, filled or
// stroked in one colour, so they follow the theme and need no image.
#pragma once

#include <algorithm>
#include <cmath>
#include <span>

#include "imgui.h"

namespace aln {

inline void DrawStar(ImDrawList* draw, ImVec2 center, float radius, ImU32 color) {
    ImVec2 points[10];
    for (int i = 0; i < 10; ++i) {
        const float r = i % 2 ? radius * 0.45f : radius;
        const float a = -1.5707963f + float(i) * 0.6283185f;
        points[i] = ImVec2(center.x + std::cos(a) * r, center.y + std::sin(a) * r);
    }
    draw->AddConcavePolyFilled(points, 10, color);
}

inline void DrawShield(ImDrawList* draw, ImVec2 at, float size, ImU32 color) {
    const float w = size * 0.78f, x = at.x + (size - w) * 0.5f, y = at.y + size * 0.06f, h = size * 0.88f;
    const ImVec2 points[] = {{x, y + h * 0.16f}, {x + w * 0.5f, y}, {x + w, y + h * 0.16f},
                             {x + w, y + h * 0.48f}, {x + w * 0.5f, y + h}, {x, y + h * 0.48f}};
    draw->AddConvexPolyFilled(points, 6, color);
}

enum class Icon { kNone, kGlobe, kTrophy, kClock, kGroup, kShield, kStar, kSwords };

struct MarkShape {
    enum class Kind { kDisc, kRect, kLine, kRing } kind;
    float v[5];
};

namespace marks {
using Kind = MarkShape::Kind;
constexpr MarkShape kGlobeMark[] = {{Kind::kRing, {0.5f, 0.5f, 0.38f, 0.09f}}, {Kind::kLine, {0.12f, 0.5f, 0.88f, 0.5f, 0.07f}},
                                    {Kind::kLine, {0.5f, 0.12f, 0.5f, 0.88f, 0.07f}}, {Kind::kRing, {0.5f, 0.5f, 0.17f, 0.07f}}};
constexpr MarkShape kTrophyMark[] = {{Kind::kRect, {0.24f, 0.08f, 0.52f, 0.40f}}, {Kind::kDisc, {0.50f, 0.48f, 0.26f}},
                                     {Kind::kRing, {0.22f, 0.26f, 0.12f, 0.06f}}, {Kind::kRing, {0.78f, 0.26f, 0.12f, 0.06f}},
                                     {Kind::kRect, {0.44f, 0.70f, 0.12f, 0.12f}}, {Kind::kRect, {0.28f, 0.84f, 0.44f, 0.10f}}};
constexpr MarkShape kClockMark[] = {{Kind::kRing, {0.50f, 0.50f, 0.38f, 0.09f}}, {Kind::kLine, {0.50f, 0.50f, 0.50f, 0.26f, 0.08f}},
                                    {Kind::kLine, {0.50f, 0.50f, 0.68f, 0.60f, 0.08f}}, {Kind::kDisc, {0.50f, 0.50f, 0.05f}}};
constexpr MarkShape kGroupMark[] = {{Kind::kDisc, {0.18f, 0.40f, 0.10f}}, {Kind::kRect, {0.04f, 0.56f, 0.26f, 0.26f}},
                                    {Kind::kDisc, {0.82f, 0.40f, 0.10f}}, {Kind::kRect, {0.70f, 0.56f, 0.26f, 0.26f}},
                                    {Kind::kDisc, {0.50f, 0.30f, 0.14f}}, {Kind::kRect, {0.30f, 0.50f, 0.40f, 0.34f}}};

constexpr MarkShape kSwordsMark[] = {{Kind::kLine, {0.86f, 0.14f, 0.14f, 0.86f, 0.09f}}, {Kind::kLine, {0.14f, 0.14f, 0.86f, 0.86f, 0.09f}},
                                     {Kind::kLine, {0.20f, 0.56f, 0.44f, 0.80f, 0.08f}}, {Kind::kLine, {0.56f, 0.80f, 0.80f, 0.56f, 0.08f}}};
} // namespace marks

inline void DrawIcon(ImDrawList* draw, ImVec2 at, float size, Icon icon, ImU32 color) {
    const auto point = [&](float x, float y) { return ImVec2(at.x + x * size, at.y + y * size); };
    if (icon == Icon::kShield) {
        DrawShield(draw, at, size, color);
        return;
    }
    if (icon == Icon::kStar) {
        DrawStar(draw, point(0.5f, 0.54f), size * 0.5f, color);
        return;
    }
    std::span<const MarkShape> shapes;
    switch (icon) {
    case Icon::kGlobe: shapes = marks::kGlobeMark; break;
    case Icon::kTrophy: shapes = marks::kTrophyMark; break;
    case Icon::kClock: shapes = marks::kClockMark; break;
    case Icon::kGroup: shapes = marks::kGroupMark; break;
    case Icon::kSwords: shapes = marks::kSwordsMark; break;
    default: return;
    }
    for (const MarkShape& shape : shapes) {
        const float* v = shape.v;
        switch (shape.kind) {
        case MarkShape::Kind::kDisc: draw->AddCircleFilled(point(v[0], v[1]), v[2] * size, color, 20); break;
        case MarkShape::Kind::kRect: draw->AddRectFilled(point(v[0], v[1]), point(v[0] + v[2], v[1] + v[3]), color, size * 0.08f); break;
        case MarkShape::Kind::kLine: draw->AddLine(point(v[0], v[1]), point(v[2], v[3]), color, std::max(1.0f, v[4] * size)); break;
        case MarkShape::Kind::kRing: draw->AddCircle(point(v[0], v[1]), v[2] * size, color, 24, std::max(1.0f, v[3] * size)); break;
        }
    }
}

} // namespace aln
