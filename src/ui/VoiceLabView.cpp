// Voices: every voice preset as a tile, fine-tuning of the chosen voice
// (pitch & formant or pitch correction), noise & echo cleanup, and the
// optional AI voice panel.
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <future>
#include <cstdio>
#include <filesystem>

#include "ai/AiVoiceEffect.h"
#include "ai/GirlVoiceEffect.h"
#include "ai/RvcVoice.h"
#include "audio/Download.h"
#include "audio/OrtInstall.h"
#include "ai/OrtRuntime.h"
#include "core/Text.h"
#include "dsp/MusicTheory.h"
#include "dsp/NoiseSuppressorInfo.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_stdlib.h"
#include "session/Paths.h"
#include "session/StudioSinger.h"
#include "ui/App.h"
#include "ui/EffectVisuals.h"
#include "ui/Icons.h"
#include "ui/Pop.h"
#include "ui/Theme.h"
#include "ui/Widgets.h"

namespace echo::ui {

namespace {

std::vector<ai::ModelManifest> g_models;
bool g_modelsScanned = false;
bool g_aiOpen = false;
bool g_singerMore = false; // UI snapshot: Studio Singer's More settings open
// Your presets: the one being renamed or deleted, and the new name.
std::string g_presetTarget, g_presetName, g_presetDesc;

Effect* findEffect(StripModel& s, const char* type) {
    for (auto& e : s.chain)
        if (std::string(e->typeId()) == type) return e.get();
    return nullptr;
}

bool isCleanup(const Effect& e) {
    const std::string t = e.typeId();
    return t == noiseSuppressorTypeId() || t == echoCancellerTypeId();
}

// Index after the input's echo canceller / noise suppressor.
int afterCleanup(const StripModel& s) {
    int pos = 0;
    while (pos < static_cast<int>(s.chain.size()) && isCleanup(*s.chain[pos])) ++pos;
    return pos;
}

// The n-th effect of a type that a voice put on the input.
Effect* voiceEffect(StripModel& s, const std::string& voice, const std::string& type, int n = 0) {
    for (auto& e : s.chain)
        if (e->voice == voice && type == e->typeId() && n-- == 0) return e.get();
    return nullptr;
}

float getp(const Effect& e, const char* id) {
    const int i = e.paramIndex(id);
    return i >= 0 ? e.param(i) : 0.0f;
}

void setp(Effect& e, const char* id, float v) {
    const int i = e.paramIndex(id);
    if (i >= 0) e.setParam(i, v);
}

void drawStudioSingerMore(Effect& at, Effect* toneEq, Effect* sat, Effect* comp, Effect* dbl, Effect* harm, Effect* dly, Effect* rev,
                          Effect* out, int key, int scale);

// The Girl Voice isn't for songs: its network makes a melody of its own, and the
// quick one goes by the middle of the speaker's, which a song moves
// (docs/TESTING.md, section 6).
void girlCantSing() {
    pop::TextColoredWrapped(pal().warn, ICON_WARNING " Girl Voice doesn't stay on your tune. For singing, pick Feminine-style Voice instead.");
}

// The Studio Singer panel: key, autotune feel, reverb, echo and doubling up
// front; the rest under More settings. Every control is a setting of one of
// the voice's effects (session/StudioSinger.h), saved with the input.
void drawStudioSinger(StripModel& s, const std::string& voice, const std::string& title, Effect& at, Effect* toneEq, Effect* sat) {
    const float sc = uiScale();
    const float w = ImGui::GetContentRegionAvail().x;
    Effect* comp = voiceEffect(s, voice, "compressor");
    Effect* dbl = voiceEffect(s, voice, "doubler");
    Effect* harm = voiceEffect(s, voice, "harmonizer");
    Effect* dly = voiceEffect(s, voice, "delay");
    Effect* rev = voiceEffect(s, voice, "reverb");
    Effect* out = voiceEffect(s, voice, "gain");
    char v[64];
    pop::CardTitle(title.c_str());
    if (const Effect* girl = findEffect(s, "girl_voice"); girl && !girl->bypass.load()) girlCantSing();

    // Key and scale (the harmony voices follow them too).
    const float half = (w - 10.0f * sc) * 0.5f;
    int key = static_cast<int>(getp(at, "key")), scale = static_cast<int>(getp(at, "scale"));
    const float rowY = ImGui::GetCursorPosY();
    ImGui::BeginGroup();
    pop::Label("Key");
    ImGui::SetNextItemWidth(half * 0.6f);
    const bool keyChanged = ImGui::Combo("##sgkey", &key, music::kNoteNames, 12);
    ImGui::EndGroup();
    ImGui::SameLine();
    ImGui::SetCursorPosY(rowY);
    ImGui::BeginGroup();
    pop::Label("Scale");
    ImGui::SetNextItemWidth(half * 1.4f);
    const bool scaleChanged = ImGui::Combo("##sgscale", &scale, music::kScaleNames, music::NumScales);
    ImGui::EndGroup();
    if (keyChanged || scaleChanged) singer::setKey(at, harm, key, scale);
    pop::Hint("Pick your song's key for the most polished sound. Chromatic fits any song.");

    float feel = singer::tuneFeel(at);
    if (pop::SliderRow("Autotune", singer::tuneFeelName(feel), "##sgfeel", &feel, 0.0f, 100.0f, 70.0f, w))
        singer::setTuneFeel(at, std::round(feel));
    pop::Hint("How quickly notes snap: Natural keeps your own slides between notes; Robotic snaps every note and "
              "flattens vibrato, the classic hard-tune sound.");
    // Natural vibrato (the Robotic end flattens it anyway).
    const bool robotic = getp(at, "speed") < 12.0f;
    float vib = getp(at, "vibrato");
    ImGui::BeginDisabled(robotic);
    if (pop::SliderRow("Vibrato", robotic ? "Flattened" : vib < 10.0f ? "Removed" : vib < 75.0f ? "Reduced" : vib <= 115.0f ? "Natural" : "Deeper",
                       "##sgvib", &vib, 0.0f, 150.0f, 100.0f, w))
        setp(at, "vibrato", std::round(vib));
    ImGui::EndDisabled();
    pop::Hint(robotic ? "Robotic flattens vibrato. Move Autotune down a little to keep yours."
                      : "How much of your own vibrato stays on long notes: none, as you sing it, or deeper.");
    if (rev) {
        float mix = getp(*rev, "mix");
        std::snprintf(v, sizeof(v), "%.0f%%", mix);
        if (pop::SliderRow("Reverb", v, "##sgrev", &mix, 0.0f, 40.0f, 16.0f, w)) setp(*rev, "mix", std::round(mix));
    }
    if (dly) {
        float mix = getp(*dly, "mix");
        std::snprintf(v, sizeof(v), "%.0f%%", mix);
        if (pop::SliderRow("Echo", v, "##sgecho", &mix, 0.0f, 35.0f, 10.0f, w)) setp(*dly, "mix", std::round(mix));
    }
    if (dbl) {
        bool on = !dbl->bypass.load();
        if (pop::SwitchRow("Doubling", "A second, slightly different you, for a fuller sound", &on, false)) dbl->bypass = !on;
    }
    drawPitchGraph(at, ImVec2(w, 120.0f * sc));

    ImGui::Dummy(ImVec2(0, 4.0f * sc));
    if (g_singerMore) ImGui::SetNextItemOpen(true, ImGuiCond_Always); // UI snapshot
    if (!ImGui::TreeNode("More Studio Singer settings")) return;
    drawStudioSingerMore(at, toneEq, sat, comp, dbl, harm, dly, rev, out, key, scale);
    ImGui::TreePop();
}

// Under More settings: tuning detail, tone, dynamics, space, doubling,
// harmony and the output level.
void drawStudioSingerMore(Effect& at, Effect* toneEq, Effect* sat, Effect* comp, Effect* dbl, Effect* harm, Effect* dly, Effect* rev,
                          Effect* out, int key, int scale) {
    const float w = ImGui::GetContentRegionAvail().x;
    char v[64];
    float strength = getp(at, "strength");
    std::snprintf(v, sizeof(v), "%.0f%%", strength);
    if (pop::SliderRow("Correction strength", v, "##sgstr", &strength, 0.0f, 100.0f, 100.0f, w)) setp(at, "strength", std::round(strength));
    float human = getp(at, "humanize");
    std::snprintf(v, sizeof(v), "%.0f%%", human);
    if (pop::SliderRow("Humanize", v, "##sghum", &human, 0.0f, 100.0f, 35.0f, w)) setp(at, "humanize", std::round(human));
    pop::Hint("Held notes keep their natural vibrato; quick notes still land on the note.");
    int range = static_cast<int>(getp(at, "range"));
    const char* ranges[] = {"Low", "Mid", "High", "Wide"};
    pop::Label("Voice range");
    if (pop::Segmented("##sgrange", &range, ranges, 4, w)) setp(at, "range", static_cast<float>(range));
    Tip("Low: bass voices. Mid: most men and women. High: high voices. Wide: every voice, a little later.");
    if (toneEq) {
        float t = singer::tone(*toneEq);
        std::snprintf(v, sizeof(v), "%s", t < -5.0f ? "Darker" : t > 5.0f ? "Brighter" : "Neutral");
        if (pop::SliderRow("Tone", v, "##sgtone", &t, -100.0f, 100.0f, 0.0f, w)) singer::setTone(*toneEq, std::round(t));
    }
    if (comp) {
        float c = singer::compression(*comp);
        if (pop::SliderRow("Compression", c < 30.0f ? "Light" : c < 70.0f ? "Medium" : "Heavy", "##sgcomp", &c, 0.0f, 100.0f, 50.0f, w))
            singer::setCompression(*comp, std::round(c));
        pop::Hint("Keeps quiet and loud lines closer in level.");
    }
    if (sat) {
        float a = singer::saturation(*sat);
        if (pop::SliderRow("Saturation", a < 5.0f ? "Off" : a < 45.0f ? "Warm" : a < 75.0f ? "Rich" : "Gritty", "##sgsat", &a, 0.0f, 100.0f,
                           33.0f, w))
            singer::setSaturation(*sat, std::round(a));
    }
    if (rev) {
        float d = getp(*rev, "decay");
        std::snprintf(v, sizeof(v), "%.1f s", d);
        if (pop::SliderRow("Reverb length", v, "##sgdecay", &d, 0.4f, 3.0f, 1.3f, w)) setp(*rev, "decay", std::round(d * 10.0f) / 10.0f);
        if (g_singerMore) ImGui::ScrollToItem(ImGuiScrollFlags_AlwaysCenterY); // UI snapshot: these settings in view
    }
    if (dly) {
        static const char* const syncs[] = {"Free", "1/2", "1/4", "Dotted 1/8", "1/8", "1/8 triplet", "1/16"};
        int sync = static_cast<int>(getp(*dly, "sync"));
        pop::Label("Echo timing");
        ImGui::SetNextItemWidth(w);
        if (ImGui::Combo("##sgsync", &sync, syncs, 7)) setp(*dly, "sync", static_cast<float>(sync));
        if (sync == 0) {
            float t = getp(*dly, "time") / 1000.0f;
            std::snprintf(v, sizeof(v), "%.2f s", t);
            if (pop::SliderRow("Echo time", v, "##sgtime", &t, 0.06f, 0.8f, 0.26f, w)) setp(*dly, "time", std::round(t * 100.0f) * 10.0f);
        } else {
            float bpm = getp(*dly, "bpm");
            std::snprintf(v, sizeof(v), "%.0f BPM", bpm);
            if (pop::SliderRow("Song tempo", v, "##sgbpm", &bpm, 60.0f, 180.0f, 100.0f, w)) setp(*dly, "bpm", std::round(bpm));
        }
        float fb = getp(*dly, "feedback");
        std::snprintf(v, sizeof(v), "%.0f%%", fb);
        if (pop::SliderRow("Echo repeats", v, "##sgfb", &fb, 0.0f, 60.0f, 18.0f, w)) setp(*dly, "feedback", std::round(fb));
    }
    if (dbl && !dbl->bypass.load()) {
        float lvl = getp(*dbl, "level");
        std::snprintf(v, sizeof(v), "%.0f dB", lvl);
        if (pop::SliderRow("Doubling level", v, "##sgdbl", &lvl, -24.0f, 0.0f, -12.0f, w)) setp(*dbl, "level", std::round(lvl));
        float width = getp(*dbl, "width");
        std::snprintf(v, sizeof(v), "%.0f%%", width);
        if (pop::SliderRow("Doubling width", v, "##sgwidth", &width, 0.0f, 100.0f, 70.0f, w)) setp(*dbl, "width", std::round(width));
    }
    if (harm) {
        int h = static_cast<int>(singer::harmony(*harm));
        const char* names[static_cast<int>(singer::Harmony::Count)];
        for (int i = 0; i < static_cast<int>(singer::Harmony::Count); ++i) names[i] = singer::harmonyName(static_cast<singer::Harmony>(i));
        pop::Label("Harmony");
        ImGui::SetNextItemWidth(w);
        if (ImGui::Combo("##sgharm", &h, names, static_cast<int>(singer::Harmony::Count)))
            singer::setHarmony(*harm, static_cast<singer::Harmony>(h), key, scale);
        pop::Hint(scale == 0 ? "Extra voices singing with you, quieter. With Chromatic they keep fixed intervals; pick your key for "
                               "harmonies that fit the song."
                             : "Extra voices singing with you, quieter, on the notes of your key.");
    }
    if (out) {
        float g = getp(*out, "gain");
        std::snprintf(v, sizeof(v), "%+.1f dB", g);
        if (pop::SliderRow("Output", v, "##sgout", &g, -12.0f, 6.0f, 0.0f, w)) setp(*out, "gain", std::round(g * 2.0f) / 2.0f);
        pop::Hint("The voice's final level; its limiter keeps peaks under -1 dBFS.");
    }
}

std::string signedText(float v, const char* unit);

// The controls of the quick Girl Voice.
void drawQuickGirl(Effect& fx) {
    float st = getp(fx, "pitch");
    if (pop::SliderRow("Pitch", signedText(st, "semitones").c_str(), "##lvpitch", &st, -8.0f, 8.0f, 0.0f))
        setp(fx, "pitch", std::round(st * 2.0f) / 2.0f);
    float lively = getp(fx, "lively");
    if (pop::SliderRow("Expression", lively < 15.0f ? "Flat" : lively < 75.0f ? "Calm" : lively <= 125.0f ? "Natural" : "Lively", "##lvlively", &lively,
                       0.0f, 200.0f, 100.0f))
        setp(fx, "lively", std::round(lively));
    float size = getp(fx, "size");
    if (pop::SliderRow("Tone", size < -0.2f ? "Darker" : size > 0.2f ? "Brighter" : "Neutral", "##lvsize", &size, -2.0f, 2.0f, 0.0f))
        setp(fx, "size", std::round(size * 10.0f) / 10.0f);
    float breath = getp(fx, "breath");
    if (pop::SliderRow("Breath", breath < 40.0f ? "Clear" : breath <= 130.0f ? "Natural" : "Breathy", "##lvbreath", &breath, 0.0f, 200.0f, 100.0f))
        setp(fx, "breath", std::round(breath));
    pop::Hint("Talk normally; there's no need to change your voice. Echo learns how you speak in the first few seconds, then remembers it.");
    if (pop::SmallButton("Learn my voice again")) fx.loadState("");
    Tip("For when someone else speaks, or with a new microphone");
}

std::string signedText(float v, const char* unit) {
    char buf[48];
    if (std::fabs(v) < 0.05f) std::snprintf(buf, sizeof(buf), "0 %s", unit);
    else std::snprintf(buf, sizeof(buf), "%s%.1f %s", v > 0 ? "+" : "\xe2\x88\x92", std::fabs(v), unit);
    return buf;
}

const char* const kCategoryLabels[] = {"All", "Voice changer", "Pitch correction", "Clean voice", "Your presets"};
const char* const kCategoryNames[] = {"", "Voice changer", "Pitch correction", "Voice processing", ""};

bool inCategory(const ChainPreset& p, int cat) {
    if (p.category == "Music") return false; // bus presets, not voices
    if (cat == 0) return true;
    if (cat == 4) return !p.factory;
    return p.category == kCategoryNames[cat];
}

} // namespace

std::string bufferSizeName(int blockSize, int sampleRate) {
    const double t = blockSize / static_cast<double>(std::max(1, sampleRate));
    std::string name = t < 0.004 ? "Tiny" : t < 0.008 ? "Small" : t <= 0.0111 ? "Normal" : t <= 0.022 ? "Large" : "Extra large";
    if (blockSize == 480 && sampleRate == 48000) name += " (recommended)";
    else if (t < 0.004) name += " (needs a fast PC)";
    else if (t > 0.022) name += " (safest)";
    return name;
}

const char* presetIcon(const std::string& name) {
    auto has = [&](const char* s) { return name.find(s) != std::string::npos; };
    if (name.empty()) return ICON_MIC;
    if (name == "Pain") return ICON_WARNING;
    if (has("Robot") || has("Whisper") || has("Alien") || has("8-bit")) return ICON_ROBOT;
    if (has("Deep") || has("Monster") || has("Giant") || has("Masculine") || has("Octave")) return ICON_DOWN;
    if (has("Chipmunk") || has("Child") || has("Feminine") || has("Girl")) return ICON_UP;
    if (has("Radio") || has("Telephone") || has("Walkie") || has("Megaphone") || has("Stadium") || has("DJ")) return ICON_SPEAKERS;
    if (has("Autotune") || has("Correction") || has("Singer") || has("Harmony") || has("Doubled")) return ICON_TONE;
    if (has("Cave") || has("Cathedral") || has("Underwater")) return ICON_AUDIO;
    if (has("Gaming")) return ICON_HEADPHONES;
    return ICON_MIC;
}

void EchoApp::drawVoiceLab() {
    const Palette& p = pal();
    const float sc = uiScale();
    Session& s = mc_->session();
    if (!s.strip(voiceTarget_)) {
        voiceTarget_ = 0;
        if (StripModel* mic = primaryMic()) voiceTarget_ = mic->id;
        else if (!s.strips.empty()) voiceTarget_ = s.strips.front().id;
    }
    StripModel* target = s.strip(voiceTarget_);
    pop::PageTitle("Voices", "Pick a voice, or mix several.");
    if (!target) {
        pop::Caption("Add a microphone input to use the voice changer.");
        if (pop::Button("Choose a microphone", pop::Btn::Primary)) navigate(Page::Devices);
        return;
    }
    const float avail = ImGui::GetContentRegionAvail().x;
    const float gap = 20.0f * sc;

    // Category chips, and which input the voice applies to.
    bool anyUser = false;
    for (const auto& pr : presets_.all()) anyUser |= !pr.factory;
    for (int c = 0; c < (anyUser ? 5 : 4); ++c) {
        if (c) ImGui::SameLine(0, 6.0f * sc);
        if (pop::Chip(kCategoryLabels[c], voiceCategory_ == c)) voiceCategory_ = c;
    }
    {
        // One voice at a time, or several mixed.
        const float segW = 230.0f * sc;
        const float comboSpace = s.strips.size() > 1 ? 220.0f * sc + 104.0f * sc : 0.0f;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f * sc, ImGui::GetStyle().WindowPadding.x + avail - segW - comboSpace));
        int mix = voiceMix_ ? 1 : 0;
        const char* modes[] = {"One voice", "Mix voices"};
        if (pop::Segmented("##voicemix", &mix, modes, 2, segW)) voiceMix_ = mix == 1;
        Tip("Mix voices: click voices to add them to the mix or take them out, e.g. Deep Voice + Cave Echo.");
    }
    if (s.strips.size() > 1) {
        const float comboW = 220.0f * sc;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + 12.0f * sc, ImGui::GetStyle().WindowPadding.x + avail - comboW - 92.0f * sc));
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 5.0f * sc);
        ImGui::TextColored(toVec4(p.text2), "Voice for");
        ImGui::SameLine();
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() - 4.0f * sc);
        ImGui::SetNextItemWidth(comboW);
        if (ImGui::BeginCombo("##voicetarget", target->name.c_str())) {
            for (auto& st : s.strips)
                if (ImGui::Selectable(st.name.c_str(), st.id == voiceTarget_)) voiceTarget_ = st.id;
            ImGui::EndCombo();
        }
    }
    ImGui::Dummy(ImVec2(0, 4.0f * sc));

    const bool wide = avail > 980.0f * sc;
    const float rightW = wide ? 400.0f * sc : avail;
    const float leftW = wide ? avail - rightW - gap : avail;

    // ------------------------------------------------------------------ tiles
    ImGui::BeginChild("##voiceleft", ImVec2(leftW, 0), ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar);
    {
        bool voiceFx = false;
        for (const auto& e : target->chain) voiceFx |= !isCleanup(*e);
        std::vector<const ChainPreset*> list;
        for (const auto& pr : presets_.all())
            if (inCategory(pr, voiceCategory_)) list.push_back(&pr);
        // Voice changers first, then pitch correction, clean voice, your own.
        auto rank = [](const ChainPreset* pr) {
            if (!pr->factory) return 3;
            return pr->category == "Voice changer" ? 0 : pr->category == "Pitch correction" ? 1 : 2;
        };
        std::stable_sort(list.begin(), list.end(), [&](const ChainPreset* a, const ChainPreset* b) { return rank(a) < rank(b); });
        if (voiceCategory_ == 0) list.insert(list.begin(), nullptr);
        const float tgap = 12.0f * sc;
        const int cols = pop::columnsFor(leftW, 150.0f * sc, tgap);
        const float tw = (leftW - tgap * (cols - 1)) / cols;
        const bool isMainMic = primaryMic() == target;
        // Each row as tall as its tile with the most text, so no description
        // is cut off (at any width or interface size).
        std::vector<float> rowH((list.size() + cols - 1) / cols, 118.0f * sc);
        for (size_t i = 0; i < list.size(); ++i)
            rowH[i / cols] = std::max(rowH[i / cols], pop::TileHeight(ICON_ADD, list[i] ? list[i]->name.c_str() : "Original voice",
                                                                      list[i] ? list[i]->description.c_str()
                                                                              : "Your voice, with its noise and echo cleanup",
                                                                      tw));
        bool openRename = false, openDelete = false;
        for (size_t i = 0; i < list.size(); ++i) {
            if (i % cols) ImGui::SameLine(0, tgap);
            const ChainPreset* pr = list[i];
            const bool on = pr && std::find(target->voices.begin(), target->voices.end(), pr->name) != target->voices.end();
            const bool sel = pr ? (voiceFx && on) : !voiceFx;
            // The key that switches exactly this voice, if any.
            std::string corner;
            if (pr && isMainMic)
                for (const auto& vk : s.hotkeys.voiceKeys)
                    if (!vk.key.empty() && vk.voices.size() == 1 && vk.voices[0] == pr->name) {
                        corner = keyBindingName(vk.key);
                        break;
                    }
            ImGui::PushID(static_cast<int>(i));
            const std::string name = pr ? pr->name : "Original voice";
            const std::string desc = pr ? pr->description : "Your voice, with its noise and echo cleanup";
            if (pop::Tile("##tile", voiceMix_ && pr ? (on ? ICON_CHECK : ICON_ADD) : presetIcon(pr ? pr->name : ""), name.c_str(), desc.c_str(),
                          corner.c_str(), sel, ImVec2(tw, rowH[i / cols]))) {
                if (voiceMix_ && pr) toggleVoice(*target, pr->name);
                else applyVoice(*target, pr);
            }
            Tip(voiceMix_ && pr ? (on ? "Click to take it out of the mix." : "Click to add it to the mix.")
                                : pr && !pr->factory ? (desc + (desc.empty() ? "" : "\n") + "Right-click to rename, duplicate or delete.").c_str()
                                                     : desc.c_str());
            if (pr && !pr->factory && ImGui::BeginPopupContextItem("##presetmenu")) {
                if (ImGui::MenuItem("Rename...")) {
                    g_presetTarget = pr->name;
                    g_presetName = pr->name;
                    openRename = true;
                }
                if (ImGui::MenuItem("Duplicate")) {
                    std::string err;
                    if (!presets_.duplicate(pr->name, &err)) toast(err, 3);
                }
                if (ImGui::MenuItem("Delete...")) {
                    g_presetTarget = pr->name;
                    openDelete = true;
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        if (list.empty()) pop::Hint("No presets here yet. Pick a voice, change it, then use Save as a new preset.");
        if (openRename) ImGui::OpenPopup("##renamepreset");
        if (openDelete) ImGui::OpenPopup("##deletepreset");
        if (ImGui::BeginPopup("##renamepreset")) {
            pop::Label(("Rename '" + g_presetTarget + "'").c_str());
            ImGui::SetNextItemWidth(280.0f * sc);
            const bool enter = ImGui::InputText("##rnname", &g_presetName, ImGuiInputTextFlags_EnterReturnsTrue);
            if (pop::SmallButton("Rename") || enter) {
                renameUserPreset(g_presetTarget, g_presetName);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (pop::SmallButton("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##deletepreset")) {
            ImGui::TextUnformatted(("Delete '" + g_presetTarget + "'?").c_str());
            pop::Hint("Its file is removed from your presets folder.");
            if (pop::SmallButton("Delete")) {
                deleteUserPreset(g_presetTarget);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (pop::SmallButton("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

        ImGui::Dummy(ImVec2(0, 8.0f * sc));
        pop::BeginCard("##ai", 0.0f, 0.0f, true);
        pop::CardTitle("AI voice (optional)");
        pop::Caption("Use RVC voice models (from RVC or Applio) on this PC. Echo doesn't include voices: you add your own.");
        if (pop::SmallButton(g_aiOpen ? "Hide" : "Set up AI voice")) g_aiOpen = !g_aiOpen;
        if (snapshotShowAi_) g_aiOpen = true; // UI snapshot: the AI voice setup in view
        if (g_aiOpen) {
            pop::Divider();
            drawAiPanel(*target);
            if (snapshotShowAi_) {
                ImGui::Dummy(ImVec2(1, 1));
                ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
            }
        }
        pop::EndCard();
    }
    ImGui::EndChild();

    // ------------------------------------------------------------ right column
    if (wide) ImGui::SameLine(0, gap);
    ImGui::BeginChild("##voiceright", ImVec2(rightW, 0), ImGuiChildFlags_AutoResizeY, ImGuiWindowFlags_NoScrollbar);
    const ChainTarget t{false, target->id};
    // Quick controls the voice's preset gives its effects ("ui" key, e.g.
    // Pain): Intensity = a distortion stage's drive, Bit-crush = an optional
    // bit-crusher. The n-th effect of a type in the preset is the n-th of that
    // type in the chain (the noise cleanup kept in front has other types).
    Effect* clip = nullptr;
    Effect* crush = nullptr;
    const json* clipFx = nullptr; // its entry in the preset
    float clipDefault = 0.0f;
    const std::string mixLabel = voicesLabel(target->voices);
    for (const std::string& voiceName : target->voices) {
        const ChainPreset* pr = presets_.find(voiceName);
        if (!pr || clip || crush) continue;
        // The n-th effect of a type among this voice's own effects.
        auto nth = [&](const std::string& type, int n) -> Effect* {
            for (auto& e : target->chain)
                if (e->voice == voiceName && type == e->typeId() && n-- == 0) return e.get();
            return nullptr;
        };
        for (size_t i = 0; i < pr->chain.size(); ++i) {
            const json& fx = pr->chain[i];
            const std::string type = fx.value("type", ""), ui = fx.value("ui", "");
            int n = 0;
            for (size_t k = 0; k < i; ++k) n += pr->chain[k].value("type", "") == type;
            if (ui == "intensity" && type == "distortion") {
                clip = nth(type, n);
                clipFx = &fx;
                clipDefault = fx.contains("params") ? fx["params"].value("drive", 18.0f) : 18.0f;
            } else if (ui == "optional" && type == "bitcrusher") {
                crush = nth(type, n);
            }
        }
    }
    Effect* limiter = nullptr; // the limiter after the Intensity stage
    for (size_t i = 0, seen = 0; clip && i < target->chain.size(); ++i) {
        if (target->chain[i].get() == clip) seen = 1;
        else if (seen && std::string(target->chain[i]->typeId()) == "limiter" && !limiter) limiter = target->chain[i].get();
    }
    auto distortionControls = [&]() {
        if (clip) {
            float drive = clip->param(0);
            char v[24];
            std::snprintf(v, sizeof(v), "+%.0f dB", drive);
            // Double-click resets to the voice's own setting.
            if (pop::SliderRow("Intensity", v, "##intensity", &drive, 0.0f, 48.0f, clipDefault))
                applyIntensity(*clip, *clipFx, std::round(drive));
            const bool even = clipFx->value("ui_makeup", 0.0f) > 0.0f;
            const int ceil = limiter ? limiter->paramIndex("ceiling") : -1;
            char hint[200];
            if (limiter && !limiter->bypass.load() && ceil >= 0)
                std::snprintf(hint, sizeof(hint), "How much the voice is distorted%s. Peaks stay under %.1f dBFS at any setting.",
                              even ? "; it stays about as loud" : "", limiter->param(ceil));
            else if (limiter)
                std::snprintf(hint, sizeof(hint), "How much the voice is distorted. Its limiter is off, so higher settings can be louder.");
            else
                std::snprintf(hint, sizeof(hint), "How much the voice is distorted.");
            pop::Hint(hint);
        }
        if (crush) {
            bool on = !crush->bypass.load();
            if (pop::SwitchRow("Bit-crush", "Harsher, digital crunch on top", &on, false)) crush->bypass = !on;
        }
    };
    const bool hasDistortion = clip || crush;

    // Studio Singer's own panel: its preset marks its autotune "singer", its
    // tone EQ "tone" and its saturation "saturation".
    Effect* singerAt = nullptr;
    Effect* singerTone = nullptr;
    Effect* singerSat = nullptr;
    std::string singerVoice;
    for (const std::string& voiceName : target->voices) {
        if (singerAt) break;
        const ChainPreset* pr = presets_.find(voiceName);
        if (pr) // effects saved before their roles were: take them from the preset
            for (size_t i = 0; i < pr->chain.size(); ++i) {
                const std::string type = pr->chain[i].value("type", ""), ui = pr->chain[i].value("ui", "");
                int n = 0;
                for (size_t k = 0; k < i; ++k) n += pr->chain[k].value("type", "") == type;
                if (Effect* e = ui.empty() ? nullptr : voiceEffect(*target, voiceName, type, n); e && e->uiRole.empty()) e->uiRole = ui;
            }
        for (auto& e : target->chain) {
            if (e->voice != voiceName) continue;
            if (e->uiRole == "singer" && !singerAt) singerAt = e.get();
            else if (e->uiRole == "tone" && !singerTone) singerTone = e.get();
            else if (e->uiRole == "saturation" && !singerSat) singerSat = e.get();
        }
        if (singerAt) singerVoice = voiceName;
    }

    pop::BeginCard("##tune");
    Effect* pitch = findEffect(*target, "pitch");
    Effect* tune = findEffect(*target, "autotune");
    Effect* own = findEffect(*target, "girl_voice");
    const std::string label = voiceLabel(*target);
    if (singerAt) {
        if (snapshotIndex_ >= 0) g_singerMore = snapshotSingerMore_;
        drawStudioSinger(*target, singerVoice, mixLabel, *singerAt, singerTone, singerSat);
        if (own) {
            pop::Divider();
            pop::CardTitle(own->info().name);
            drawGirlVoice(*target, *own);
        }
    } else if (own) {
        pop::CardTitle(mixLabel.empty() ? own->info().name : mixLabel.c_str());
        drawGirlVoice(*target, *own);
    } else if (pitch) {
        pop::CardTitle(("Pitch & formant · " + (mixLabel.empty() ? std::string("Custom") : mixLabel)).c_str());
        float st = pitch->param(0);
        if (pop::SliderRow("Pitch", signedText(st, "semitones").c_str(), "##pitch", &st, -24.0f, 24.0f, 0.0f))
            pitch->setParam(0, std::round(st * 2.0f) / 2.0f);
        float fm = pitch->param(2);
        if (pop::SliderRow("Formant (voice size)", signedText(fm, "semitones").c_str(), "##formant", &fm, -12.0f, 12.0f, 0.0f))
            pitch->setParam(2, std::round(fm * 2.0f) / 2.0f);
        bool preserve = pitch->param(3) >= 0.5f;
        if (pop::SwitchRow("Preserve formants", "Off gives the chipmunk / giant sound", &preserve, false))
            pitch->setParam(3, preserve ? 1.0f : 0.0f);
        // The setting made for one voice (the parameter's 3) first, then the
        // three for any sound (0-2).
        const char* qs[] = {"Voice", "Fastest", "Balanced", "Smoothest"};
        int q = (static_cast<int>(pitch->param(4)) + 1) % 4;
        pop::Label("Quality");
        if (pop::Segmented("##quality", &q, qs, 4, ImGui::GetContentRegionAvail().x)) pitch->setParam(4, static_cast<float>((q + 3) % 4));
        pop::Hint(q == 0 ? "Clearest for one person speaking or singing." : "Also suits music and several voices at once.");
    } else if (tune) {
        pop::CardTitle(("Pitch correction · " + (mixLabel.empty() ? std::string("Custom") : mixLabel)).c_str());
        const float half = (ImGui::GetContentRegionAvail().x - 10.0f * sc) * 0.5f;
        int key = static_cast<int>(tune->param(0));
        const float rowY = ImGui::GetCursorPosY();
        ImGui::BeginGroup();
        pop::Label("Key");
        ImGui::SetNextItemWidth(half * 0.6f);
        if (ImGui::Combo("##key", &key, music::kNoteNames, 12)) tune->setParam(0, static_cast<float>(key));
        ImGui::EndGroup();
        ImGui::SameLine();
        ImGui::SetCursorPosY(rowY);
        ImGui::BeginGroup();
        pop::Label("Scale");
        int scale = static_cast<int>(tune->param(1));
        ImGui::SetNextItemWidth(half * 1.4f);
        if (ImGui::Combo("##scale", &scale, music::kScaleNames, music::NumScales)) tune->setParam(1, static_cast<float>(scale));
        ImGui::EndGroup();
        int style = static_cast<int>(tune->param(2));
        const char* styles[] = {"Natural", "Hard", "Custom"};
        pop::Label("Style");
        if (pop::Segmented("##style", &style, styles, 3, ImGui::GetContentRegionAvail().x)) tune->setParam(2, static_cast<float>(style));
        if (style == 2) {
            ParamControl(*tune, 3);
            ImGui::SameLine();
            ParamControl(*tune, 4);
            ImGui::SameLine();
            ParamControl(*tune, 5);
            ParamControl(*tune, 12); // humanize
            ImGui::SameLine();
            ParamControl(*tune, 13); // natural vibrato
        }
        drawPitchGraph(*tune, ImVec2(ImGui::GetContentRegionAvail().x, 120.0f * sc));
        pop::Hint("Pitch correction reaches the listener a little later than your plain voice.");
    } else if (hasDistortion) {
        pop::CardTitle(("Distortion · " + mixLabel).c_str());
        distortionControls();
    } else {
        pop::CardTitle(target->voices.empty() && label == "your own voice" ? "Original voice" : label.c_str());
        pop::Caption(label == "your own voice" ? "Your own voice. Noise removal and speaker echo removal stay on."
                                               : "This voice has no pitch control of its own. You can add one.");
        if (pop::Button("Add pitch & formant shifter")) {
            const int pos = afterCleanup(*target);
            defer([this, t, pos]() { mc_->addEffect(t, "pitch", pos); });
        }
    }
    if (!target->voices.empty()) {
        // Every voice keeps your changes when you switch to another (they
        // come back when you pick it again); here they're saved as a preset
        // of your own, or set back to the voice's own.
        pop::Divider();
        pop::Label("Your settings");
        pop::Hint("Each voice keeps your changes when you switch voices, also after Echo restarts.");
        const ChainPreset* own = target->voices.size() == 1 ? presets_.find(target->voices[0]) : nullptr;
        if (own && !own->factory) {
            if (pop::SmallButton(("Save changes to '" + own->name + "'").c_str())) saveVoicePreset(*target, own->name, own->description);
            ImGui::SameLine();
        }
        if (pop::SmallButton("Save as a new preset")) {
            g_presetName = (own && own->factory ? "My " + own->name : mixLabel + " (mine)");
            g_presetDesc.clear();
            ImGui::OpenPopup("##savevoice");
        }
        ImGui::SameLine();
        if (pop::SmallButton("Reset to default")) ImGui::OpenPopup("##resetvoice");
        if (snapshotIndex_ >= 0 && snapshotSingerSettings_) { // UI snapshot: this, saving a preset
            ImGui::ScrollToItem(ImGuiScrollFlags_AlwaysCenterY);
            if (!ImGui::IsPopupOpen("##savevoice")) {
                g_presetName = "My Studio Singer";
                ImGui::OpenPopup("##savevoice");
            }
        }
        if (ImGui::BeginPopup("##savevoice")) {
            pop::Label("Name");
            ImGui::SetNextItemWidth(280.0f * sc);
            const bool enter = ImGui::InputText("##svname", &g_presetName, ImGuiInputTextFlags_EnterReturnsTrue);
            pop::Label("Description (optional)");
            ImGui::SetNextItemWidth(280.0f * sc);
            ImGui::InputText("##svdesc", &g_presetDesc);
            if ((pop::SmallButton("Save") || enter) && saveVoicePreset(*target, g_presetName, g_presetDesc)) ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (pop::SmallButton("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("##resetvoice")) {
            ImGui::TextUnformatted(("Set " + mixLabel + " back to its own settings?").c_str());
            pop::Hint("Your changes to it are lost (presets you saved stay).");
            if (pop::SmallButton("Reset")) {
                resetVoices(*target);
                ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (pop::SmallButton("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }
    ImGui::Dummy(ImVec2(0, 4.0f * sc));
    {
        // Hold to compare with the unprocessed voice (whole chain bypassed).
        static bool holding = false, saved = false;
        const float bw = ImGui::GetContentRegionAvail().x;
        if (pop::HoldButton("Hold to hear your original voice", "Hearing your original voice", ImVec2(bw, 42.0f * sc))) {
            if (!holding) {
                saved = target->rt->fxBypass.load();
                target->rt->fxBypass = true;
                holding = true;
            }
        } else if (holding) {
            target->rt->fxBypass = saved;
            holding = false;
        }
    }
    bool on = !target->rt->fxBypass.load();
    if (pop::SwitchRow("Voice effects", "Every effect on this input on or off (Ctrl+B)", &on, false)) target->rt->fxBypass = !on;
    if (pop::Button("Edit all effects", pop::Btn::Secondary, ImVec2(-1, 0))) openEffects(t);
    pop::EndCard();

    if (hasDistortion && (pitch || tune)) {
        ImGui::Dummy(ImVec2(0, 4.0f * sc));
        pop::BeginCard("##distortion");
        pop::CardTitle("Distortion");
        distortionControls();
        pop::EndCard();
    }

    // Hotkeys for these voices (they act on the main microphone).
    if (target == primaryMic()) {
        ImGui::Dummy(ImVec2(0, 4.0f * sc));
        pop::BeginCard("##vkeys");
        pop::CardTitle("Hotkeys");
        HotkeySettings& h = s.hotkeys;
        int shown = 0;
        for (size_t i = 0; i < h.voiceKeys.size(); ++i) {
            VoiceHotkey& vk = h.voiceKeys[i];
            const bool related = std::any_of(vk.voices.begin(), vk.voices.end(), [&](const std::string& n) {
                return std::find(target->voices.begin(), target->voices.end(), n) != target->voices.end();
            });
            if (!related && !vk.key.empty()) continue;
            ImGui::PushID(static_cast<int>(i));
            keyCaptureButton("vk", 100 + static_cast<int>(i), &vk.key, 140.0f);
            ImGui::SameLine(0, 10.0f * sc);
            ImGui::BeginGroup();
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 2.0f * sc);
            pop::Label((std::string(voiceKeyModeName(vk.mode)) + " · " + (vk.voices.empty() ? std::string("no voices") : voicesLabel(vk.voices))).c_str());
            pop::Hint(vk.mode == VoiceKeyMode::Hold ? "On while you hold the key" : vk.mode == VoiceKeyMode::Switch ? "Only these voices; again for your own" : "Press to add, again to take out");
            ImGui::EndGroup();
            ImGui::PopID();
            ++shown;
        }
        if (!shown) pop::Caption(target->voices.empty() ? "Pick a voice, then give it a key to switch it on and off from a game."
                                                        : "Give these voices a key to switch them on and off from a game.");
        if (!target->voices.empty()) {
            const std::string add = "Add a key for " + mixLabel;
            if (pop::Button(add.c_str(), pop::Btn::Secondary, ImVec2(-1, 0))) {
                h.voiceKeys.push_back(VoiceHotkey{{}, VoiceKeyMode::Toggle, target->voices});
                autoCapture_ = 100 + static_cast<int>(h.voiceKeys.size() - 1);
                mc_->markDirty();
            }
        }
        if (pop::LinkButton("All hotkeys")) openSettings(SettingsTab::Hotkeys);
        pop::EndCard();
    }

    // Noise & echo.
    ImGui::Dummy(ImVec2(0, 4.0f * sc));
    pop::BeginCard("##noise", 0.0f, 0.0f, false, 20.0f, 8.0f);
    ImGui::Dummy(ImVec2(0, 4.0f * sc));
    pop::CardTitle("Noise & echo");
    Effect* ns = findEffect(*target, noiseSuppressorTypeId());
    Effect* aec = findEffect(*target, echoCancellerTypeId());
    {
        bool nsOn = ns && !ns->bypass.load();
        if (pop::SwitchRow("Noise removal", "Fans, typing, mouse clicks, hum", &nsOn, !(ns && nsOn))) {
            if (ns) ns->bypass = !nsOn;
            else if (nsOn) {
                const int pos = aec ? 1 : 0;
                defer([this, t, pos]() { mc_->addEffect(t, noiseSuppressorTypeId(), pos); });
            }
        }
        if (ns && nsOn) {
            float strength = ns->param(0);
            char v[16];
            std::snprintf(v, sizeof(v), "%.0f%%", strength);
            if (pop::SliderRow("Strength", v, "##strength", &strength, 0.0f, 100.0f, 100.0f)) ns->setParam(0, strength);
            drawCleanupStatus(*ns);
            const int clicksIdx = ns->paramIndex("clicks");
            bool clicks = clicksIdx >= 0 && ns->param(clicksIdx) >= 0.5f;
            if (clicksIdx >= 0 && pop::SwitchRow("Typing & click removal", "Keyboard and mouse sounds while you're not talking", &clicks))
                ns->setParam(clicksIdx, clicks ? 1.0f : 0.0f);
            bool gate = ns->param(2) >= 0.5f;
            if (pop::SwitchRow("Voice gate", "Complete silence while you're not talking", &gate, !gate))
                ns->setParam(2, gate ? 1.0f : 0.0f);
            if (gate) {
                float thr = ns->param(3);
                std::snprintf(v, sizeof(v), "%.0f%%", thr);
                if (pop::SliderRow("Threshold", v, "##thr", &thr, 5.0f, 95.0f, 60.0f)) ns->setParam(3, thr);
                pop::Divider(4.0f, 0.0f);
            }
        }
    }
    {
        bool aecOn = aec && !aec->bypass.load();
        if (pop::SwitchRow("Speaker echo removal", "For speakers instead of headphones", &aecOn, aecOn)) {
            if (aec) aec->bypass = !aecOn;
            else if (aecOn) {
                const uint32_t id = target->id;
                defer([this, t, id]() {
                    if (StripModel* st = mc_->session().strip(id)) {
                        if (st->reference.kind != SourceKind::RenderLoopback) {
                            st->reference = SourceRef{};
                            st->reference.kind = SourceKind::RenderLoopback;
                        }
                        mc_->addEffect(t, echoCancellerTypeId(), 0);
                    }
                });
            }
        }
        if (aec && aecOn) {
            pop::Label("Speakers to cancel");
            echoReferencePicker(*target, ImGui::GetContentRegionAvail().x);
            drawCleanupStatus(*aec);
        }
    }
    ImGui::Dummy(ImVec2(0, 4.0f * sc));
    if (ImGui::TreeNode("More noise & echo settings")) {
        drawNoiseEchoPanel(*target);
        ImGui::TreePop();
    }
    ImGui::Dummy(ImVec2(0, 4.0f * sc));
    pop::EndCard();
    ImGui::EndChild();
}

void EchoApp::startGirlDownload() {
    girlError_.clear();
    girlProgress_.cancel = false;
    girlProgress_.done = 0;
    ortProgress_.cancel = false;
    ortProgress_.done = 0;
    girlWithEngine_ = !ai::OrtRuntime::instance().ensureLoaded();
    girlDownload_ = std::async(std::launch::async, [this, engine = girlWithEngine_]() {
        std::string err;
        std::error_code ec;
        const std::wstring dir = paths::appDataDir() + L"\\ai";
        std::filesystem::create_directories(dir, ec);
        if (engine && !win::installOnnxRuntime(dir, ortProgress_, &err)) return err;
        if (!std::filesystem::exists(ai::girlVoicePath(), ec))
            win::downloadFile(ai::kGirlVoiceUrl, ai::girlVoicePath(), ai::kGirlVoiceBytes, ai::kGirlVoiceSha256, girlProgress_, &err);
        return err;
    });
}

// Girl Voice: the realistic one, with what it needs, or the quick one.
void EchoApp::drawGirlVoice(StripModel& strip, Effect& effect) {
    auto& fx = static_cast<ai::GirlVoiceEffect&>(effect);
    using Fx = ai::GirlVoiceEffect;
    using State = Fx::State;
    const Palette& p = pal();
    const float sc = pop::S(), w = ImGui::GetContentRegionAvail().x;
    State state = fx.state();
    int style = static_cast<int>(getp(fx, "style"));
    if (snapshotGirl_ >= 0) {
        state = static_cast<State>(snapshotGirl_);
        style = state == State::Quick ? Fx::Quick : Fx::Realistic;
    }
    const char* styles[] = {"Realistic", "Quick"};
    if (pop::Segmented("##girlstyle", &style, styles, 2, w)) setp(fx, "style", static_cast<float>(style));
    ImGui::Dummy(ImVec2(0, 2.0f * sc));
    // (Studio Singer's own panel says it at the top.)
    if (const Effect* tune = findEffect(strip, "autotune"); tune && !tune->bypass.load() && tune->uiRole != "singer") girlCantSing();
    if (style == Fx::Quick) {
        pop::Hint("Heard right away, on any PC. Less like a real woman than Realistic.");
        drawQuickGirl(fx);
        return;
    }
    const bool downloading = girlDownload_.valid() && girlDownload_.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    if (girlDownload_.valid() && !downloading) {
        girlError_ = girlDownload_.get();
        if (girlError_.empty()) toast("The realistic voice is downloaded", 1);
        fx.retry();
    }
    if (downloading) {
        const double engine = girlWithEngine_ ? static_cast<double>(win::kOrtBytes) : 0.0;
        const double done = (girlWithEngine_ ? static_cast<double>(ortProgress_.done.load()) : 0.0) + static_cast<double>(girlProgress_.done.load());
        const double total = engine + static_cast<double>(ai::kGirlVoiceBytes);
        char label[64];
        std::snprintf(label, sizeof(label), "%.0f of %.0f MB", done / 1048576.0, total / 1048576.0);
        pop::Label("Downloading the realistic voice");
        ImGui::ProgressBar(static_cast<float>(done / total), ImVec2(w - 84.0f * sc, 0), label);
        ImGui::SameLine();
        if (pop::SmallButton("Cancel##girl")) girlProgress_.cancel = ortProgress_.cancel = true;
        pop::Hint("You can keep talking: until it's here you have the quick voice.");
        return;
    }
    if (state == State::NeedsEngine || state == State::NeedsModel) {
        pop::Caption("An AI voice that sounds like a real woman. It needs a download (1 GB) and works best with a good graphics card. "
                     "Until then you have the quick voice.");
        if (!girlError_.empty()) pop::TextColoredWrapped(p.bad, girlError_.c_str());
        if (pop::Button(ICON_DOWNLOAD " Download", pop::Btn::Primary)) startGirlDownload();
        pop::Hint("Chatterbox by Resemble AI (free, MIT license), from Hugging Face. It runs on this PC, and the women don't exist.");
        return;
    }
    int woman = static_cast<int>(getp(fx, "woman"));
    const ParamInfo& women = fx.paramInfo(fx.paramIndex("woman"));
    pop::Label("Voice");
    ImGui::SetNextItemWidth(w);
    if (ImGui::Combo("##girlwoman", &woman, women.choices, static_cast<int>(women.max) + 1)) setp(fx, "woman", static_cast<float>(woman));
    if (state == State::Problem) {
        pop::TextColoredWrapped(p.bad, (std::string(ICON_WARNING " ") + fx.problem()).c_str());
        if (pop::SmallButton("Try again")) fx.retry();
        pop::Hint("Meanwhile you have the quick voice.");
    } else if (state == State::Running) {
        const double delay = snapshotGirl_ >= 0 ? 0.42 : fx.delay();
        char text[96];
        std::snprintf(text, sizeof(text), ICON_CHECK " Running. You're heard about %.1f s later.", delay);
        pop::TextColoredWrapped(p.good, text);
        if (fx.missed() > static_cast<uint64_t>(fx.sampleRate())) pop::Hint("While the graphics card is busy, the quick voice stands in now and then.");
        pop::Hint("Talk normally: there's no need to change your voice, and nothing it has to learn first.");
        const BusModel* phones = firstBus(BusKind::Physical);
        if (phones && strip.rt->sends[phones->slot].enabled.load()) {
            pop::Hint("You hear yourself that late, too. It's easier to talk without.");
            if (pop::SmallButton("Stop hearing myself")) mc_->setSend(strip.id, phones->id, false);
        }
    } else if (state == State::Busy) {
        pop::TextColoredWrapped(p.warn, ICON_WARNING " Your graphics card is too busy or too slow for this voice right now.");
        pop::Hint("Meanwhile you have the quick voice. This one comes back by itself.");
    } else {
        pop::TextColoredWrapped(p.warn, "Getting ready...");
        pop::Hint("Until then you have the quick voice.");
    }
}

void EchoApp::drawAiPanel(StripModel& strip) {
    const Palette& p = pal();
    const float sc = pop::S();
    auto& rt = ai::OrtRuntime::instance();
    static bool triedLoad = false;
    if (!triedLoad) {
        triedLoad = true;
        rt.ensureLoaded(); // only loads a DLL the user installed
    }
    if (!g_modelsScanned) {
        g_models = ai::scanModels(paths::modelsDir());
        g_modelsScanned = true;
    }
    std::error_code ec;
    const bool haveEncoder = std::filesystem::exists(ai::contentVecPath(), ec);

    // How to add a voice.
    pop::Label("Add a voice");
    pop::Caption("1. Open the voices folder.\n"
                 "2. Put the voice in it: the folder you downloaded, as it is, or its .pth file (and .index, if it has one).\n"
                 "3. Click Rescan, then Use on mic.");
    if (pop::SmallButton(ICON_FOLDER " Open the voices folder")) {
        std::filesystem::create_directories(paths::modelsDir(), ec);
        ShellExecuteW(nullptr, L"open", paths::modelsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    ImGui::SameLine();
    if (pop::SmallButton(ICON_REFRESH " Rescan")) g_modelsScanned = false;
    pop::Hint("Voices made with RVC or Applio work. Use only voices you have the right to use, and never to pretend to be "
              "someone.");

    // What AI voices need.
    pop::Divider();
    pop::Label("Needed once");
    const bool ortInstalling = ortInstall_.valid() && ortInstall_.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    if (ortInstall_.valid() && !ortInstalling) {
        ortError_ = ortInstall_.get();
        if (ortError_.empty()) {
            std::string err;
            if (rt.ensureLoaded(&err)) toast("The AI engine is ready", 1);
            else ortError_ = err;
        }
    }
    if (rt.loaded() && !snapshotNoOrt_) {
        ImGui::TextColored(toVec4(p.good), ICON_CHECK " AI engine (ONNX Runtime %s)%s", rt.version().c_str(),
                           rt.hasGpu() ? ", can use the graphics card" : "");
    } else if (ortInstalling) {
        const double done = ortProgress_.done.load() / 1048576.0, total = win::kOrtBytes / 1048576.0;
        char label[64];
        std::snprintf(label, sizeof(label), "Downloading the AI engine: %.0f of %.0f MB", done, total);
        ImGui::ProgressBar(static_cast<float>(done / total), ImVec2(std::min(ImGui::GetContentRegionAvail().x, 420.0f * sc), 0), label);
        ImGui::SameLine();
        if (pop::SmallButton("Cancel##ort")) ortProgress_.cancel = true;
    } else {
        ImGui::TextColored(toVec4(p.warn), ICON_WARNING " AI voices need Echo's AI engine.");
        pop::Caption("ONNX Runtime, Microsoft's free AI engine (12 MB from nuget.org, MIT license). It uses your graphics card "
                     "when it can. Echo checks the file before keeping it.");
        if (!ortError_.empty()) pop::TextColoredWrapped(p.bad, ortError_.c_str());
        if (pop::SmallButton(ICON_DOWNLOAD " Install the AI engine")) {
            ortError_.clear();
            ortProgress_.cancel = false;
            ortProgress_.done = 0;
            ortInstall_ = std::async(std::launch::async, [this]() {
                std::string err;
                std::error_code e2;
                const std::wstring dir = paths::appDataDir() + L"\\ai";
                std::filesystem::create_directories(dir, e2);
                win::installOnnxRuntime(dir, ortProgress_, &err);
                return err;
            });
        }
        pop::Hint("Or run tools\\fetch_onnxruntime.ps1 from Echo's folder.");
    }
    const bool downloading = contentVecDownload_.valid() &&
                             contentVecDownload_.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
    if (contentVecDownload_.valid() && !downloading) {
        contentVecError_ = contentVecDownload_.get();
        if (contentVecError_.empty()) toast("ContentVec is ready", 1);
    }
    if (haveEncoder) {
        ImGui::TextColored(toVec4(p.good), ICON_CHECK " ContentVec speech model");
    } else if (downloading) {
        const double done = contentVecProgress_.done.load() / 1048576.0, total = ai::kContentVecBytes / 1048576.0;
        char label[64];
        std::snprintf(label, sizeof(label), "Downloading ContentVec: %.0f of %.0f MB", done, total);
        ImGui::ProgressBar(static_cast<float>(done / total), ImVec2(std::min(ImGui::GetContentRegionAvail().x, 420.0f * sc), 0), label);
        ImGui::SameLine();
        if (pop::SmallButton("Cancel")) contentVecProgress_.cancel = true;
    } else {
        ImGui::TextColored(toVec4(p.warn), ICON_WARNING " RVC voices need ContentVec.");
        pop::Caption("A speech model every RVC voice uses (361 MB, MIT license, from the Applio project on Hugging Face). Echo "
                     "checks the file before keeping it.");
        if (!contentVecError_.empty()) ImGui::TextColored(toVec4(p.bad), "%s", contentVecError_.c_str());
        if (pop::SmallButton("Download ContentVec")) {
            contentVecError_.clear();
            contentVecProgress_.cancel = false;
            contentVecProgress_.done = 0;
            contentVecDownload_ = std::async(std::launch::async, [this]() {
                std::string err;
                win::downloadFile(ai::kContentVecUrl, ai::contentVecPath(), ai::kContentVecBytes, ai::kContentVecSha256,
                                  contentVecProgress_, &err);
                return err;
            });
        }
    }

    // The voices.
    pop::Divider();
    Effect* fx = nullptr;
    for (auto& e : strip.chain)
        if (std::string(e->typeId()) == "ai_voice") fx = e.get();
    auto* aiFx = dynamic_cast<ai::AiVoiceEffect*>(fx);
    pop::Label(("Your voices (" + std::to_string(g_models.size()) + ")").c_str());
    if (g_models.empty()) pop::Hint("None yet. Follow the steps above, then click Rescan.");
    for (const auto& m : g_models) {
        ImGui::PushID(m.id.c_str());
        const float rowW = ImGui::GetContentRegionAvail().x;
        ImGui::BeginGroup();
        ImGui::PushFont(fonts().semibold, 0.0f);
        ImGui::TextUnformatted(m.name.c_str());
        ImGui::PopFont();
        if (!m.valid) pop::TextColoredWrapped(p.bad, m.error.c_str());
        else pop::Hint((m.description.empty() ? std::to_string(m.sampleRate / 1000) + " kHz" : m.description).c_str());
        ImGui::EndGroup();
        if (!m.license.empty()) Tip(("License: " + m.license + (m.consent.empty() ? "" : "\nConsent: " + m.consent)).c_str());
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), rowW - 120.0f * sc));
        const bool needsEncoder = m.kind == "rvc" && !haveEncoder;
        ImGui::BeginDisabled(!m.valid || !rt.loaded() || needsEncoder);
        if (pop::SmallButton("Use on mic")) {
            if (!aiFx) {
                auto added = mc_->addEffect(ChainTarget{false, strip.id}, "ai_voice");
                aiFx = dynamic_cast<ai::AiVoiceEffect*>(added.get());
            }
            if (aiFx) {
                // A new AI voice runs on the graphics card when there is a real one.
                aiFx->setModel(m, fx ? aiFx->prefersGpu() : rt.gpuRecommended());
                toast("Loading '" + m.name + "'", 0);
            }
        }
        ImGui::EndDisabled();
        if (needsEncoder && m.valid) Tip("Download ContentVec first (above).");
        ImGui::PopID();
    }

    // The voice in use.
    if (!aiFx) return;
    pop::Divider();
    pop::Label(("AI voice on " + strip.name).c_str());
    const ai::AiStatus st = aiFx->status();
    const ImU32 col = st == ai::AiStatus::Running ? p.good : st == ai::AiStatus::Error ? p.bad : p.warn;
    pop::TextColoredWrapped(col, aiFx->statusText().c_str());
    if (st == ai::AiStatus::Running) {
        const float rtf = aiFx->realtimeFactor.load();
        if (rtf > 0.9f)
            pop::TextColoredWrapped(p.bad, ICON_WARNING " This voice is too heavy for this PC: parts of your plain voice will come "
                                           "through.");
        else if (aiFx->underrunSamples.load() > static_cast<uint64_t>(aiFx->sampleRate()))
            pop::Hint("Now and then your plain voice comes through while the PC is busy.");
    }
    const float w = std::min(ImGui::GetContentRegionAvail().x, 520.0f * sc);
    float pitch = aiFx->param(0);
    char v[32];
    std::snprintf(v, sizeof(v), "%+.0f semitones", pitch);
    if (pop::SliderRow("Pitch", v, "##aipitch", &pitch, -24.0f, 24.0f, 0.0f, w)) aiFx->setParam(0, std::round(pitch));
    pop::Hint("Moves your voice up or down before the AI voice takes over. +12 suits a deep voice using a high voice.");
    const int ix = aiFx->paramIndex("index");
    if (ix >= 0) {
        float match = aiFx->param(ix);
        std::snprintf(v, sizeof(v), "%.0f%%", match);
        if (pop::SliderRow("Voice match", v, "##aiindex", &match, 0.0f, 100.0f, 50.0f, w)) aiFx->setParam(ix, match);
        pop::Hint("For voices with an .index file: higher sounds more like the voice, lower keeps your words clearer.");
    }
    float mix = aiFx->param(1);
    std::snprintf(v, sizeof(v), "%.0f%%", mix);
    if (pop::SliderRow("Mix", v, "##aimix", &mix, 0.0f, 100.0f, 100.0f, w)) aiFx->setParam(1, mix);
    const int rx = aiFx->paramIndex("response");
    if (rx >= 0 && aiFx->modelKind() == "rvc") {
        static const char* const names[] = {"Fastest", "Fast", "Balanced", "Smooth", "Smoothest"};
        float q = aiFx->param(rx);
        const int step = std::clamp(static_cast<int>(std::lround(q)), 0, 4);
        char qv[64];
        std::snprintf(qv, sizeof(qv), "%s · about %.2f s", names[step], aiFx->delayWith(step));
        if (pop::SliderRow("Quality", qv, "##aiquality", &q, 0.0f, 4.0f, 2.0f, w)) aiFx->setParam(rx, std::round(q));
        pop::Hint("Smoother sounds cleaner, but you're heard a little later. Each step reloads the voice.");
    }
    if (rt.hasGpu()) {
        bool gpu = aiFx->prefersGpu();
        if (pop::SwitchRow("Use the graphics card", "Faster, so you're heard sooner", &gpu, false)) aiFx->setPreferGpu(gpu);
    }
    if (pop::SmallButton("Remove the AI voice")) {
        const uint32_t id = fx->instanceId;
        defer([this, t = ChainTarget{false, strip.id}, id]() { mc_->removeEffect(t, id); });
    }
}

} // namespace echo::ui
