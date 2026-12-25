// The Radar plugin's settings and their text, <PluginDirectory>/config/settings.json.
//
// The JSON is written and read by hand (no library), so the plugin DLL stays self-contained: a flat
// object of true / false and four-number colours. A new setting is one more line in ForEach. Reading
// is tolerant: a key that is absent (an older file, a key of a later version) or malformed keeps the
// setting's current value. When the file is written and what happens to one that cannot be read:
// SettingsFile.h.

#pragma once

#include <imgui.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <string>
#include <string_view>

struct RadarSettings {
    bool DrawWalkable    = true;
    bool DrawMonsters    = true;
    bool DrawNpcs        = true;
    bool DrawChests      = true;
    bool DrawTransitions = true;

    ImVec4 RarityColor[4] = {
        {1.f, 1.f, 1.f, 1.f},     // normal
        {0.4f, 0.7f, 1.f, 1.f},   // magic
        {1.f, 1.f, 0.4f, 1.f},    // rare
        {1.f, 0.5f, 0.f, 1.f},    // unique
    };
    ImVec4 NpcColor         {0.4f, 1.f,  0.4f, 1.f};
    ImVec4 ChestColor       {0.f,  1.f,  1.f,  1.f};
    ImVec4 ChestOpenedColor {0.3f, 0.5f, 0.5f, 1.f};
    ImVec4 TransitionColor  {0.8f, 0.4f, 1.f,  1.f};
    ImVec4 PlayerColor      {1.f,  1.f,  0.f,  1.f};
    ImVec4 WalkableColor    {1.0f, 1.0f, 1.0f, 200.0f / 255.0f};

    std::string ToText() const;
    bool FromText(const std::string& text);   // false: not a settings text, nothing was taken

private:
    // Every setting with its key: the writer and the reader both walk this list.
    template <class Settings, class Visit>
    static void ForEach(Settings& s, Visit&& visit) {
        visit("DrawWalkable", s.DrawWalkable);
        visit("DrawMonsters", s.DrawMonsters);
        visit("DrawNpcs", s.DrawNpcs);
        visit("DrawChests", s.DrawChests);
        visit("DrawTransitions", s.DrawTransitions);
        visit("NormalMonsterColor", s.RarityColor[0]);
        visit("MagicMonsterColor", s.RarityColor[1]);
        visit("RareMonsterColor", s.RarityColor[2]);
        visit("UniqueMonsterColor", s.RarityColor[3]);
        visit("NpcColor", s.NpcColor);
        visit("ChestColor", s.ChestColor);
        visit("ChestOpenedColor", s.ChestOpenedColor);
        visit("TransitionColor", s.TransitionColor);
        visit("PlayerColor", s.PlayerColor);
        visit("WalkableColor", s.WalkableColor);
    }

    struct Writer {
        std::string& out;
        void Key(const char* key) {
            out += out.size() > 1 ? ",\n  \"" : "\n  \"";
            out += key;
            out += "\": ";
        }
        void operator()(const char* key, bool value) {
            Key(key);
            out += value ? "true" : "false";
        }
        void operator()(const char* key, const ImVec4& color) {
            Key(key);
            const float parts[] = { color.x, color.y, color.z, color.w };
            for (int i = 0; i < 4; ++i) {
                // The shortest text that reads back as the same float, with a point in every locale.
                char number[32];
                const auto end = std::to_chars(number, number + sizeof(number), parts[i]).ptr;
                out += i ? ", " : "[";
                out.append(number, end);
            }
            out += "]";
        }
    };

    // Each call takes one key's value, or leaves the setting as it is.
    struct Reader {
        std::string_view text;

        static void SkipSpaces(std::string_view& at) {
            const size_t next = at.find_first_not_of(" \t\r\n");
            at.remove_prefix(next == std::string_view::npos ? at.size() : next);
        }
        static bool Take(std::string_view& at, std::string_view token) {
            SkipSpaces(at);
            if (at.substr(0, token.size()) != token) return false;
            at.remove_prefix(token.size());
            return true;
        }
        // Moves `at` to the value of "key"; false when the text has no such key.
        bool Find(const char* key, std::string_view& at) const {
            const std::string quoted = "\"" + std::string(key) + "\"";
            const size_t pos = text.find(quoted);
            if (pos == std::string_view::npos) return false;
            at = text.substr(pos + quoted.size());
            return Take(at, ":");
        }
        void operator()(const char* key, bool& value) const {
            std::string_view at;
            if (!Find(key, at)) return;
            if (Take(at, "true")) value = true;
            else if (Take(at, "false")) value = false;
        }
        void operator()(const char* key, ImVec4& color) const {
            std::string_view at;
            if (!Find(key, at)) return;
            float parts[4] = {};
            for (int i = 0; i < 4; ++i) {
                if (!Take(at, i ? "," : "[")) return;
                SkipSpaces(at);
                const auto read = std::from_chars(at.data(), at.data() + at.size(), parts[i]);
                if (read.ec != std::errc{} || !std::isfinite(parts[i])) return;
                parts[i] = std::clamp(parts[i], 0.0f, 1.0f);
                at.remove_prefix(static_cast<size_t>(read.ptr - at.data()));
            }
            if (Take(at, "]")) color = ImVec4(parts[0], parts[1], parts[2], parts[3]);
        }
    };
};

inline std::string RadarSettings::ToText() const {
    std::string out = "{";
    ForEach(*this, Writer{ out });
    return out + "\n}\n";
}

inline bool RadarSettings::FromText(const std::string& text) {
    // A cut or zero-filled file has lost its last brace: it is damaged, not a file without keys.
    const size_t first = text.find_first_not_of(" \t\r\n"), last = text.find_last_not_of(" \t\r\n");
    if (first == std::string::npos || text[first] != '{' || last == first || text[last] != '}') return false;
    ForEach(*this, Reader{ text });
    return true;
}
