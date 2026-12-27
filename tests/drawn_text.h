// The texts Dear ImGui drew, read back from the triangles: what a player can read, where, and whether a glyph is cut.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

struct DrawnText {
    std::string text; // without its spaces
    ImRect box;
    float size = 0.0f;
    bool cut = false;   // a glyph misses its right or lower part, or reaches out of the sides of what is shown
    bool shown = false; // nothing of it is scrolled away
};

inline void AddUtf8(std::string& text, unsigned codepoint) {
    char bytes[5];
    ImTextCharToUtf8(bytes, codepoint);
    text += bytes;
}

// One entry per run of glyphs on a line, in the order they were drawn.
inline std::vector<DrawnText> TextsOf(const ImDrawList& list) {
    struct Baked {
        const ImFontGlyph* glyph;
        float size;
    };
    std::map<std::pair<float, float>, Baked> glyphs;
    ImFontAtlasBuilder* builder = ImGui::GetIO().Fonts->Builder;
    for (int i = 0; i < builder->BakedPool.Size; ++i) {
        const ImFontBaked& baked = builder->BakedPool[i];
        if (baked.WantDestroy) continue;
        for (const ImFontGlyph& glyph : baked.Glyphs)
            if (glyph.Visible) glyphs[{glyph.U0, glyph.V0}] = {&glyph, baked.Size};
    }
    std::vector<DrawnText> texts;
    for (const ImDrawCmd& cmd : list.CmdBuffer) {
        const ImDrawIdx* index = list.IdxBuffer.Data + cmd.IdxOffset;
        const ImDrawVert* vertices = list.VtxBuffer.Data + cmd.VtxOffset;
        for (unsigned i = 0; i + 5 < cmd.ElemCount;) {
            const ImDrawIdx first = index[i];
            const bool quad = index[i + 1] == first + 1 && index[i + 2] == first + 2 && index[i + 3] == first &&
                              index[i + 4] == first + 2 && index[i + 5] == first + 3;
            const ImDrawVert &a = vertices[first], &c = vertices[quad ? first + 2 : first];
            const auto found = quad ? glyphs.find({a.uv.x, a.uv.y}) : glyphs.end();
            if (found == glyphs.end()) {
                i += 3;
                continue;
            }
            i += 6;
            const auto [glyph, size] = found->second;
            const float middle = (a.pos.y + c.pos.y) * 0.5f;
            const bool next = !texts.empty() && texts.back().size == size && a.pos.x > texts.back().box.Max.x - size * 0.5f &&
                              a.pos.x < texts.back().box.Max.x + size && std::abs(middle - texts.back().box.GetCenter().y) < size;
            if (!next) texts.push_back({{}, ImRect(a.pos, c.pos), size, false, true});
            DrawnText& text = texts.back();
            text.box.Add(ImRect(a.pos, c.pos));
            AddUtf8(text.text, glyph->Codepoint);
            const float overhang = std::max(1.0f, size * 0.1f); // a j reaches a little to the left of its line
            text.cut = text.cut || std::abs(c.uv.x - glyph->U1) > 1e-6f || std::abs(c.uv.y - glyph->V1) > 1e-6f ||
                       a.pos.x < cmd.ClipRect.x - overhang || c.pos.x > cmd.ClipRect.z + overhang;
            text.shown = text.shown && a.pos.y >= cmd.ClipRect.y && c.pos.y <= cmd.ClipRect.w;
        }
    }
    return texts;
}

inline std::string WithoutSpaces(std::string text) {
    std::erase(text, ' ');
    return text;
}
