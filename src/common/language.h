// The game's language (game_info.cpp). The console had one language setting and a game played in it when it had that
// language: this game reads it once, when it starts, and looks for the content of German, French, Spanish and
// Italian in a folder of that language beside the English content (Content_Ger, Content_Fre, Content_Spa,
// Content_Ita). The list is the world's ten most spoken languages and those two of the game's own that are not among
// them; one the game has no content for is a placeholder, and plays in English.
#pragma once
#include <cstdint>

struct RiddickLanguage {
    const char* code;   // ISO 639-1, as the settings file and the system's locale name it
    const char* name;
    uint32_t console;   // the console's language setting (XC_LANGUAGE), 1 English where it has none of its own
    const char* folder; // where the game looks for this language's content, null when it has none
};
inline constexpr RiddickLanguage kRiddickLanguages[] = {
    {"en", "English", 1, "Content"},    {"zh", "Chinese", 8, nullptr},    {"hi", "Hindi", 1, nullptr},
    {"es", "Spanish", 5, "Content_Spa"}, {"fr", "French", 4, "Content_Fre"}, {"ar", "Arabic", 1, nullptr},
    {"bn", "Bengali", 1, nullptr},      {"pt", "Portuguese", 9, nullptr}, {"ru", "Russian", 1, nullptr},
    {"ur", "Urdu", 1, nullptr},         {"de", "German", 3, "Content_Ger"}, {"it", "Italian", 6, "Content_Ita"},
};
inline constexpr int kRiddickLanguageCount = int(sizeof(kRiddickLanguages) / sizeof(kRiddickLanguages[0]));
extern int g_language;        // the player's choice, an index into kRiddickLanguages
extern int g_language_booted; // the one the game started in: a change takes a restart
