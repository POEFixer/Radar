// The Radar plugin: monsters, NPCs, chests, area transitions, the player and the walkable map on
// the in-game large map, through SDK services only (no memory read, no offset).
//
// PLUGIN_EXPORTS (set in the vcxproj) makes PluginSDK.h emit the PluginSDK_AttachHost export and
// define PLUGIN_API as __declspec(dllexport).
//
// After editing lang/en.json run python tools/plugin_i18n/gen.py Plugins/Radar (it writes
// lang_en.generated.h, the English every language falls back to: PluginI18n.h).

#include "../../../POEFixer/plugin_sdk/PluginSDK.h"
#include "lang_en.generated.h"   // once per DLL, after PluginSDK.h

#include "RadarSettings.h"
#include "SettingsFile.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace I18n = PluginSDK::I18n;

class RadarPlugin : public PluginSDK::Plugin {
public:
    const char* GetName() const override { return "Radar"; }
    bool        WantsOverlay() const override { return true; }

    void OnEnable(bool /*isGameAttached*/) override {
        if (ctx()->ImGuiContext) {
            ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
        }
        LoadSettings();

        // No grid load here and no OnAreaChange: the event fires when the host's worker sees the
        // area change, before the new walkable grid may be parsed. DrawUI polls the grid pointer
        // instead (RefreshWalkableCache).

        ctx()->Log.Info("Radar v6 enabled");
    }

    void OnDisable() override {
        m_walkable.Reset();
        for (auto& level : m_levels) std::vector<WalkPoint>().swap(level);
        std::vector<ImVec2>().swap(m_dots);
        std::vector<PluginSDK::Entity>().swap(m_entities);
        m_heightFactor = 0.f;
        ctx()->Log.Info("Radar v6 disabled");
    }

    void DrawSettings() override {
        // A separate menu window draws the settings in its own ImGui context.
        if (ctx()->ImGuiContext) {
            ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
        }
        // TrId: "<text>###<key>", so each widget keeps its ImGui id in every language.
        ImGui::Checkbox(I18n::TrId("settings_draw_walkable"),   &m_s.DrawWalkable);
        ImGui::Checkbox(I18n::TrId("settings_draw_monsters"),   &m_s.DrawMonsters);
        ImGui::Checkbox(I18n::TrId("settings_draw_npcs"),       &m_s.DrawNpcs);
        ImGui::Checkbox(I18n::TrId("settings_draw_chests"),     &m_s.DrawChests);
        ImGui::Checkbox(I18n::TrId("settings_draw_transitions"), &m_s.DrawTransitions);
        ImGui::Separator();
        // Labels are built every frame (they follow the language), and the inputs give up width
        // so the longest translated label still fits beside them in a narrow tab.
        const char* const colorLabels[] = {
            I18n::TrId("color_normal_monster"),
            I18n::TrId("color_magic_monster"),
            I18n::TrId("color_rare_monster"),
            I18n::TrId("color_unique_monster"),
            I18n::TrId("color_npc"),
            I18n::TrId("color_chest"),
            I18n::TrId("color_chest_opened"),
            I18n::TrId("color_transition"),
            I18n::TrId("color_player"),
            I18n::TrId("color_walkable_tile"),
        };
        ImVec4* const colors[] = {
            &m_s.RarityColor[0], &m_s.RarityColor[1], &m_s.RarityColor[2], &m_s.RarityColor[3],
            &m_s.NpcColor, &m_s.ChestColor, &m_s.ChestOpenedColor, &m_s.TransitionColor,
            &m_s.PlayerColor, &m_s.WalkableColor,
        };
        static_assert(sizeof(colorLabels) / sizeof(colorLabels[0]) == sizeof(colors) / sizeof(colors[0]),
                      "one label per color");
        float labelWidth = 0.0f;
        for (const char* label : colorLabels) {
            labelWidth = (std::max)(labelWidth, ImGui::CalcTextSize(label, nullptr, true).x);
        }
        const float fitWidth = ImGui::GetContentRegionAvail().x - labelWidth - ImGui::GetStyle().ItemInnerSpacing.x;
        const float inputsWidth = (std::max)(ImGui::GetFrameHeight() * 6.0f, (std::min)(ImGui::CalcItemWidth(), fitWidth));
        ImGui::PushItemWidth(inputsWidth);
        for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
            ImGui::ColorEdit4(colorLabels[i], &colors[i]->x);
        }
        ImGui::PopItemWidth();
    }

    void DrawUI() override {
        if (!ctx()->Game.IsInGame()) return;
        if (ctx()->ImGuiContext) {
            ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
        }
        // Checked before the entities are fetched: that is wasted work while the large map is closed.
        const PluginSDK::MapTransform t = ctx()->Render.GetLargeMapTransform();
        if (!t.IsVisible) return;
        if (!std::isfinite(t.ScaleX) || !std::isfinite(t.ScaleY) ||
            t.ScaleX == 0.f || t.ScaleY == 0.f) return;
        MapView view{ t, HeightFactor(t) };

        const PluginSDK::Entity player = CollectEntities();
        view.playerZ = player.IsValid ? player.TerrainHeight : 0.f;

        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        if (!dl) return;
        view.clipMin = dl->GetClipRectMin();
        view.clipMax = dl->GetClipRectMax();

        if (m_s.DrawWalkable) {
            RefreshWalkableCache();
            DrawWalkable(dl, view);
        } else if (m_walkable.Valid()) {
            // Do not keep an old area's grid pinned while the layer is off.
            m_walkable.Reset();
            for (auto& level : m_levels) level.clear();
        }
        DrawEntities(dl, view);
        // The map is centred on the player: the transform's centre is the player's own point.
        if (player.IsValid) {
            dl->AddCircleFilled(ImVec2(t.CenterX, t.CenterY), 6.f,
                                ImGui::ColorConvertFloat4ToU32(m_s.PlayerColor));
        }
    }

    void SaveSettings() override {
        const std::string text = m_s.ToText();
        if (m_file.ShouldReadAgain(text)) LoadSettings();
        else m_file.Save(text);
    }

private:
    void LoadSettings() {
        m_file.Load(DirectoryPath() / "config" / "settings.json",
                    [this](const std::string& text) { return m_s.FromText(text); },
                    [this] { return m_s.ToText(); });
        if (const std::string problem = m_file.TakeProblem(); !problem.empty())
            ctx()->Log.Warn(("[Radar] " + problem).c_str());
    }

    // This frame's large map. Every point is projected here with the one transform DrawUI took
    // (the math of Render.GridToLargeMap): a host call per point costs a bridge crossing each, and
    // the calls after a new game tick would use another place of the player than those before it.
    struct MapView {
        PluginSDK::MapTransform t;
        float heightFactor = 0.f;   // see HeightFactor
        float playerZ = 0.f;
        ImVec2 clipMin, clipMax;

        // Heights count from the player's (the map is centred on the player): an absolute
        // height would shift every point.
        ImVec2 Project(float gridX, float gridY, float z) const {
            const float dX = gridX - t.PlayerGridX;
            const float dY = gridY - t.PlayerGridY;
            return ImVec2(t.CenterX + t.ScaleX * (dX - dY),
                          t.CenterY + t.ScaleY * ((z - playerZ) * heightFactor - (dX + dY)));
        }
        // On screen, or within `margin` pixels of it.
        bool Shows(const ImVec2& p, float margin) const {
            return p.x >= clipMin.x - margin && p.x <= clipMax.x + margin &&
                   p.y >= clipMin.y - margin && p.y <= clipMax.y + margin;
        }
    };

    // Every kStep-th cell on each axis is a walkable dot.
    static constexpr int   kStep = 4;
    // Neighbouring walkable dots are at least this far apart on screen: the lattice is thinned
    // (by powers of two) until they are.
    static constexpr float kMinDotSpacingPx = 12.f;
    // At most this many walkable dots per frame. A zoomed-out large map has hundreds of thousands of
    // samples on screen; drawing them all costs the whole program its frame rate even when DrawUI
    // itself is fast (the vertices are rebuilt and uploaded every frame).
    static constexpr size_t kMaxDots = 20000;
    // Lattice levels: a point is in level L when ix and iy are both multiples of
    // 2^L but not both of 2^(L+1) (the last level keeps the rest), so levels >= L
    // form an even lattice with step kStep * 2^L.
    static constexpr int kLevels = 6;

    struct WalkPoint {
        uint16_t ix, iy;   // grid cell = (ix * kStep, iy * kStep)
        float    z;        // terrain height of that cell
    };

    static int LevelOf(unsigned ix, unsigned iy) {
        const unsigned v = ix | iy;
        int level = 0;
        while (level < kLevels - 1 && (v & (1u << level)) == 0) ++level;
        return level;
    }

    // Fetches the player and the entity types the radar draws into m_entities. GetSnapshot() without
    // a filter copies every entity with its strings, about 10 us each: 55-85 ms per frame on a map
    // with 6000+ entities (measured). The type filter skips the others before their strings are read.
    PluginSDK::Entity CollectEntities() {
        const PluginSDK::EntityType types[] = {
            PluginSDK::EntityType::Monster, PluginSDK::EntityType::NPC,
            PluginSDK::EntityType::Chest,   PluginSDK::EntityType::AreaTransition,
        };
        const bool wanted[] = { m_s.DrawMonsters, m_s.DrawNpcs, m_s.DrawChests, m_s.DrawTransitions };
        m_entities.clear();
        PluginSDK::Entity player;
        bool havePlayer = false;
        for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
            if (!wanted[i]) continue;
            PluginSDK::Snapshot part = ctx()->Game.GetSnapshot(types[i]);
            if (!havePlayer) {
                player = std::move(part.Player);
                havePlayer = true;
            }
            for (auto& e : part.Entities) m_entities.push_back(std::move(e));
        }
        if (!havePlayer) player = ctx()->Entities.GetPlayer();
        return player;
    }

    // m_entities holds only the types whose layer is on (CollectEntities).
    void DrawEntities(ImDrawList* dl, const MapView& view) {
        constexpr float kRadius = 4.f;
        ImU32 rarity[4];
        for (int i = 0; i < 4; ++i) rarity[i] = ImGui::ColorConvertFloat4ToU32(m_s.RarityColor[i]);
        const ImU32 npc = ImGui::ColorConvertFloat4ToU32(m_s.NpcColor);
        const ImU32 chest = ImGui::ColorConvertFloat4ToU32(m_s.ChestColor);
        const ImU32 chestOpened = ImGui::ColorConvertFloat4ToU32(m_s.ChestOpenedColor);
        const ImU32 transition = ImGui::ColorConvertFloat4ToU32(m_s.TransitionColor);

        for (const auto& e : m_entities) {
            if (!e.IsValid) continue;
            ImU32 color = 0;
            switch (e.EntityType) {
                case PluginSDK::EntityType::Monster:
                    // The player's own minions and other allies are Monster entities too.
                    if (e.CurrentHP <= 0 || e.EntityState == PluginSDK::EntityState::MonsterFriendly) continue;
                    color = rarity[std::clamp(e.Rarity, 0, 3)];
                    break;
                case PluginSDK::EntityType::NPC:            color = npc; break;
                case PluginSDK::EntityType::Chest:          color = e.IsChestOpened ? chestOpened : chest; break;
                case PluginSDK::EntityType::AreaTransition: color = transition; break;
                default: continue;
            }
            const ImVec2 at = view.Project(e.GridPositionX, e.GridPositionY, e.TerrainHeight);
            if (view.Shows(at, kRadius)) dl->AddCircleFilled(at, kRadius, color);
        }
    }

    // The walkable dots are sampled once per grid, not per frame: two host calls per sampled cell
    // (height and projection) on every frame grow with the area and pass the host's 50 ms DrawUI
    // budget on a large one. The host parses the grid again on an area change and the buffer pointer
    // moves; the pinned handle keeps the old address from being reused.
    void RefreshWalkableCache() {
        auto current = ctx()->Terrain.GetWalkableGrid();
        if (current.Data() == m_walkable.Data()) return;
        PluginSDK::HeightGridHandle heights = ctx()->Terrain.GetHeightGrid();
        // A publish between the two calls would pair this grid with another area's heights: try again
        // on the next frame.
        if (ctx()->Terrain.GetWalkableGrid().Data() != current.Data()) return;
        m_walkable = std::move(current);
        BuildWalkPoints(heights);
    }

    void BuildWalkPoints(const PluginSDK::HeightGridHandle& heights) {
        for (auto& level : m_levels) level.clear();
        if (!m_walkable.Valid()) return;
        const uint8_t* grid = m_walkable.Data();
        const int w = m_walkable.Width();
        const int h = m_walkable.Height();
        const size_t sizeBytes = m_walkable.SizeBytes();
        if (!grid || w <= 0 || h <= 0 || sizeBytes == 0) return;
        if (w / kStep > 0xFFFF || h / kStep > 0xFFFF) return;

        const float* hd = heights.Valid() ? heights.Data() : nullptr;
        const int hw = heights.Width();
        const int hh = heights.Height();

        // 4 bits per cell: an even column is the low nibble, an odd one the high nibble; non-zero is
        // walkable. The host's radar decodes it the same way (ComputeWalkablePixelsImpl in
        // POEFixer/radar/radar/Radar.cpp).
        const size_t rowStrideBytes = static_cast<size_t>(w / 2);
        for (int gy = 0; gy < h; gy += kStep) {
            for (int gx = 0; gx < w; gx += kStep) {
                // Bounded by the buffer too, should its size and the dimensions ever disagree.
                const size_t byteIdx = static_cast<size_t>(gy) * rowStrideBytes
                                     + static_cast<size_t>(gx / 2);
                if (byteIdx >= sizeBytes) continue;
                const uint8_t cell = (gx & 1) ? (grid[byteIdx] >> 4)
                                              : (grid[byteIdx] & 0x0F);
                if (cell == 0) continue;
                // The height grid has its own dimensions; outside it the height is 0, as
                // Terrain.GetTerrainHeight answers.
                float z = 0.f;
                if (hd && gx < hw && gy < hh)
                    z = hd[static_cast<size_t>(gy) * static_cast<size_t>(hw) + static_cast<size_t>(gx)];
                const unsigned ix = static_cast<unsigned>(gx / kStep);
                const unsigned iy = static_cast<unsigned>(gy / kStep);
                m_levels[LevelOf(ix, iy)].push_back(
                    { static_cast<uint16_t>(ix), static_cast<uint16_t>(iy), z });
            }
        }
    }

    // The projection's height factor is the host's world-to-grid constant (about 0.092), NOT
    // Terrain.GetWorldToGridConvertor() (world units per cell, about 10.9). It is read back from the
    // host's projection: at the player's own cell only the height term moves the point. Both probes
    // match the transform exactly when they saw the same host frame; otherwise the last value stays.
    float HeightFactor(const PluginSDK::MapTransform& t) {
        constexpr float kProbeZ = 1000.f;
        float ax = 0.f, ay = 0.f, bx = 0.f, by = 0.f;
        if (ctx()->Render.GridToLargeMap(t.PlayerGridX, t.PlayerGridY, 0.f, ax, ay) &&
            ctx()->Render.GridToLargeMap(t.PlayerGridX, t.PlayerGridY, kProbeZ, bx, by) &&
            ax == t.CenterX && ay == t.CenterY && bx == t.CenterX) {
            const float f = (by - ay) / (kProbeZ * t.ScaleY);
            if (std::isfinite(f)) m_heightFactor = f;
        }
        if (m_heightFactor == 0.f) {
            const float conv = ctx()->Terrain.GetWorldToGridConvertor();
            if (conv > 0.f) m_heightFactor = 1.f / conv;
        }
        return m_heightFactor;
    }

    void DrawWalkable(ImDrawList* dl, const MapView& view) {
        const float size = 2.f;
        const float spacing = kStep * std::hypot(view.t.ScaleX, view.t.ScaleY);

        // Coarse to fine: a finer level is added only while the dots stay at least kMinDotSpacingPx
        // apart and the frame stays within kMaxDots.
        m_dots.clear();
        for (int level = kLevels - 1; level >= 0; --level) {
            if (spacing * static_cast<float>(1u << level) < kMinDotSpacingPx) break;
            const size_t before = m_dots.size();
            for (const WalkPoint& p : m_levels[level]) {
                const ImVec2 at = view.Project(static_cast<float>(p.ix * kStep), static_cast<float>(p.iy * kStep), p.z);
                if (!view.Shows(at, size)) continue;
                m_dots.push_back(at);
                if (m_dots.size() > kMaxDots) break;   // too many: this level is dropped below
            }
            if (m_dots.size() > kMaxDots) {
                m_dots.resize(before);
                break;
            }
        }

        const ImU32 color = ImGui::ColorConvertFloat4ToU32(m_s.WalkableColor);
        for (const ImVec2& d : m_dots) {
            // StrokeLegacy keeps the 4-vertex rectangle: since ImGui 1.93 a rectangle at fractional
            // coordinates otherwise takes the anti-aliased fill (8 vertices, 30 indices), about three
            // times the cost.
            dl->AddRectFilled(d, ImVec2(d.x + size, d.y + size), color,
                              0.0f, ImDrawFlags_StrokeLegacy);
        }
    }

    RadarSettings                   m_s;
    SettingsFile                    m_file;
    PluginSDK::WalkableGridHandle   m_walkable;
    std::vector<WalkPoint>          m_levels[kLevels];
    std::vector<ImVec2>             m_dots;   // this frame's walkable dots
    std::vector<PluginSDK::Entity>  m_entities;   // this frame's drawn entity types
    float                           m_heightFactor = 0.f;
};

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() {
    return new RadarPlugin();
}

extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* p) {
    delete p;
}

// Plugin info: the host checks it before CreatePlugin; the publish tool reads it.
POEFIXER_PLUGIN_INFO(
    "Radar",
    "Radar",
    "1.0.9",
    "POEFixer",
    "Draws nearby monsters, NPCs, chests, area transitions and the walkable map on the in-game large map.")
