/*
 * Copyright 2026, Kris Beazley (ablyss) hTV@epluribusunix.net
 * All rights reserved. Distributed under the terms of the MIT license.
 */
 
#include <curl/curl.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>
#include <mpv/client.h>
#include <mpv/render.h>
#include <mpv/render_gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <math.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <image.h>
#include <unistd.h>

// Native Haiku (Be API) interface kit -- used for the right-click "Config"
// popup menu and the Audio Configuration window (15-band EQ / reverb / FX).
// SDL already brings up a BApplication under the hood on Haiku, so it's
// safe to create additional BWindows/BPopUpMenus from application code.
//
// This is the Haiku build; the Linux port (Qt widgets, X11/Wayland) lives
// entirely in linux/hTV_linux.cpp and linux/linux_config_ui.h/.cpp, built
// via CMakeLists.txt instead of this file's Makefile.
#include <Application.h>
#include <MessageFilter.h>
#include <Handler.h>
#include <Window.h>
#include <View.h>
#include <GroupView.h>
#include <GroupLayout.h>
#include <StringView.h>
#include <CheckBox.h>
#include <Slider.h>
#include <MenuField.h>
#include <PopUpMenu.h>
#include <MenuItem.h>
#include <Message.h>
#include <String.h>
#include <File.h>
#include <Directory.h>
#include <FindDirectory.h>
#include <Path.h>
#include <InterfaceDefs.h>
#include <Font.h>
#include <Rect.h>
#include <Point.h>
#include <Size.h>
#include <Button.h>
#include <ListView.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <FilePanel.h>
#include <Entry.h>
#include <Messenger.h>
#include <Notification.h>

// Playlist folder scanning/shuffling -- same std::filesystem-based approach
// HaikuSuperMusicThingy uses for its own MilkDrop preset list.
#include <vector>
#include <string>
#include <algorithm>
#include <filesystem>
#include <random>
#include <ctime>
#include <cctype>

// Shared, platform-independent audio config (15-band EQ, limiter, reverb,
// chorus) -- see audio_fx.h/.cpp. Both this Haiku UI and the Linux/Qt UI in
// linux/linux_config_ui.cpp drive the same gAudioCfg.
#include "audio_fx.h"

#ifdef HTV_VITRUVIAN
#include "vitruvian/htv_vos.h"
#endif

// The version comes from the VERSION file: the Makefile passes it in (-DAPP_LOCAL_VERSION="v1.3.1").
#ifndef APP_LOCAL_VERSION
#error "APP_LOCAL_VERSION is not set: build with the Makefile, which takes it from the VERSION file"
#endif

// Unified state tracker containing both graphics backend slots
struct PlayerCtx {
    SDL_Window* window;
    SDL_GLContext glContext;   // Used if driver is present
    SDL_Renderer* renderer;    // Used if fallback software pipe runs
    SDL_Texture* texture;      // Used if fallback software pipe runs
    mpv_handle* mpv;
    mpv_render_context* mpvRender;
    bool isRunning;
    bool isFullscreen;
    char currentTitle[512]; 
    int texWidth, texHeight;
};

static const char* kSettingsFileName = "hTV_settings";

// Persists gAudioCfg to a single flat BMessage on disk, the same way
// hDesktop flattens its settings BMessage straight to a BFile (repeated
// fields, e.g. "eq_band" x15, follow the same pattern hDesktop uses for its
// repeated "favorite_path" entries).
void SaveAudioConfig() {
    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK) return;
    path.Append(kSettingsFileName);

    BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
    if (file.InitCheck() != B_OK) return;

    BMessage settings;
    settings.AddBool("eq_enabled", gAudioCfg.eqEnabled);
    for (int i = 0; i < 15; i++) {
        settings.AddFloat("eq_band", gAudioCfg.eqBands[i]);
    }
    settings.AddFloat("limit_input", gAudioCfg.limitInput);
    settings.AddFloat("limit_threshold", gAudioCfg.limitThreshold);
    settings.AddFloat("limit_release", gAudioCfg.limitRelease);
    settings.AddBool("reverb_enabled", gAudioCfg.reverbEnabled);
    settings.AddInt32("reverb_type", gAudioCfg.reverbType);
    settings.AddFloat("reverb_room_size", gAudioCfg.reverbRoomSize);
    settings.AddFloat("reverb_damping", gAudioCfg.reverbDamping);
    settings.AddFloat("reverb_wet", gAudioCfg.reverbWet);
    settings.AddBool("chorus_enabled", gAudioCfg.chorusEnabled);
    settings.AddFloat("chorus_rate", gAudioCfg.chorusRate);
    settings.AddFloat("chorus_depth", gAudioCfg.chorusDepth);
    settings.AddFloat("chorus_mix", gAudioCfg.chorusMix);
    settings.AddString("playlist_folder", gAudioCfg.playlistFolder.c_str());
    settings.AddBool("random_play", gAudioCfg.randomPlay);

    ssize_t size = settings.FlattenedSize();
    char* buffer = new (std::nothrow) char[size];
    if (buffer != nullptr) {
        if (settings.Flatten(buffer, size) == B_OK) {
            file.Write(buffer, size);
        }
        delete[] buffer;
    }
}

// Loads gAudioCfg from disk, falling back to safe defaults on any failure.
void LoadAudioConfig() {
    gAudioCfg.eqEnabled = false;
    for (int i = 0; i < 15; i++) gAudioCfg.eqBands[i] = 0.0f;
    gAudioCfg.limitInput = 0.0f;
    gAudioCfg.limitThreshold = 0.0f;
    gAudioCfg.limitRelease = 100.0f;
    gAudioCfg.reverbEnabled = false;
    gAudioCfg.reverbType = 0;
    gAudioCfg.reverbRoomSize = 50.0f;
    gAudioCfg.reverbDamping = 50.0f;
    gAudioCfg.reverbWet = 30.0f;
    gAudioCfg.chorusEnabled = false;
    gAudioCfg.chorusRate = 30.0f;
    gAudioCfg.chorusDepth = 40.0f;
    gAudioCfg.chorusMix = 50.0f;
    gAudioCfg.playlistFolder = "";
    gAudioCfg.randomPlay = false;

    BPath path;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK) return;
    path.Append(kSettingsFileName);

    BFile file(path.Path(), B_READ_ONLY);
    if (file.InitCheck() != B_OK) return;

    BMessage settings;
    if (settings.Unflatten(&file) != B_OK) return;

    bool valBool;
    float valFloat;
    int32 valInt32;

    if (settings.FindBool("eq_enabled", &valBool) == B_OK) gAudioCfg.eqEnabled = valBool;
    for (int i = 0; i < 15; i++) {
        if (settings.FindFloat("eq_band", i, &valFloat) == B_OK) gAudioCfg.eqBands[i] = valFloat;
    }
    if (settings.FindFloat("limit_input", &valFloat) == B_OK) gAudioCfg.limitInput = valFloat;
    if (settings.FindFloat("limit_threshold", &valFloat) == B_OK) gAudioCfg.limitThreshold = valFloat;
    if (settings.FindFloat("limit_release", &valFloat) == B_OK) gAudioCfg.limitRelease = valFloat;
    if (settings.FindBool("reverb_enabled", &valBool) == B_OK) gAudioCfg.reverbEnabled = valBool;
    if (settings.FindInt32("reverb_type", &valInt32) == B_OK) gAudioCfg.reverbType = valInt32;
    if (settings.FindFloat("reverb_room_size", &valFloat) == B_OK) gAudioCfg.reverbRoomSize = valFloat;
    if (settings.FindFloat("reverb_damping", &valFloat) == B_OK) gAudioCfg.reverbDamping = valFloat;
    if (settings.FindFloat("reverb_wet", &valFloat) == B_OK) gAudioCfg.reverbWet = valFloat;
    if (settings.FindBool("chorus_enabled", &valBool) == B_OK) gAudioCfg.chorusEnabled = valBool;
    if (settings.FindFloat("chorus_rate", &valFloat) == B_OK) gAudioCfg.chorusRate = valFloat;
    if (settings.FindFloat("chorus_depth", &valFloat) == B_OK) gAudioCfg.chorusDepth = valFloat;
    if (settings.FindFloat("chorus_mix", &valFloat) == B_OK) gAudioCfg.chorusMix = valFloat;

    const char* valString;
    if (settings.FindString("playlist_folder", &valString) == B_OK) gAudioCfg.playlistFolder = valString;
    if (settings.FindBool("random_play", &valBool) == B_OK) gAudioCfg.randomPlay = valBool;
}

// =============================================================================
// PLAYLIST -- folder of local media files, shown as an expandable list
// (same show/hide-a-BScrollView pattern HaikuSuperMusicThingy uses for its
// MilkDrop preset list), plus a manual Shuffle/Random Play option mirroring
// HaikuSuperMusicThingy's own MSG_SHUFFLE: a one-shot random pick, not a
// continuous auto-advancing playlist (hTV doesn't listen for mpv's
// end-of-file event, and this deliberately doesn't add that).
// =============================================================================

// Broad allowlist of extensions mpv commonly plays. libmpv has no API to
// query its exact supported-format list (it ultimately depends on
// whichever ffmpeg demuxers/decoders it was built against), so this is a
// practical list covering the formats that actually show up in a media
// folder, not an exhaustive one.
static const char* kPlayableExtensions[] = {
    // Audio
    "mp3", "flac", "wav", "wv", "ape", "ogg", "oga", "opus", "m4a", "aac",
    "wma", "mka", "aiff", "aif", "ac3", "dts", "mid", "midi", "amr", "au",
    // Video
    "mp4", "m4v", "mkv", "webm", "avi", "mov", "flv", "wmv", "mpg", "mpeg",
    "m2ts", "mts", "ts", "3gp", "3g2", "ogv", "vob", "asf", "rm", "rmvb",
    "divx", "m2v", "mxf", "y4m"
};

static bool IsPlayableExtension(const std::string& extLower) {
    for (const char* ext : kPlayableExtensions) {
        if (extLower == ext) return true;
    }
    return false;
}

// Files currently shown in the playlist BListView, in the same order --
// index N here is index N there. Kept as full paths (rather than joining
// the folder path back on at play time) so a later folder change can't
// accidentally make an old selection resolve to the wrong file.
static std::vector<std::string> gPlaylistFullPaths;

// (Re)scans folderPath (non-recursive -- a playlist folder, not a nested
// preset library) for playable files and repopulates list + gPlaylistFullPaths
// to match, sorted by filename. Logs a one-line summary to stderr either
// way (run hTV from Terminal to see it) -- the first version of this
// silently produced an empty list on real hardware with no clue why, so
// this diagnostic stays rather than getting stripped out once it's
// confirmed working, the same reasoning hrecord's own diagnostics use.
static void PopulatePlaylistList(BListView* list, const std::string& folderPath) {
    list->MakeEmpty();
    gPlaylistFullPaths.clear();
    if (folderPath.empty()) return;

    std::error_code ec;
    if (!std::filesystem::exists(folderPath, ec) || ec) {
        fprintf(stderr, "[hTV] Playlist folder \"%s\" doesn't exist or isn't reachable "
            "(error: %s)\n", folderPath.c_str(), ec.message().c_str());
        return;
    }

    int totalEntries = 0, statErrors = 0, notRegularFiles = 0, wrongExtension = 0;
    std::vector<std::filesystem::directory_entry> entries;
    // A permission error or a symlink dangling mid-scan throws
    // filesystem_error even with the error_code-taking constructor, since
    // range-based for always calls the throwing operator++() -- catch it
    // so one bad entry doesn't lose whatever was already found.
    try {
        for (const auto& entry : std::filesystem::directory_iterator(folderPath, ec)) {
            if (ec) {
                fprintf(stderr, "[hTV] Playlist scan of \"%s\" stopped early: %s\n",
                    folderPath.c_str(), ec.message().c_str());
                break;
            }
            totalEntries++;

            // Per-entry error_code overload -- unlike the throwing
            // is_regular_file(), a single broken symlink or a stat
            // failure here only skips that one entry instead of aborting
            // the whole scan via the catch below.
            std::error_code statEc;
            bool isRegular = entry.is_regular_file(statEc);
            if (statEc) {
                statErrors++;
                continue;
            }
            if (!isRegular) {
                notRegularFiles++;
                continue;
            }

            std::string ext = entry.path().extension().string();
            if (!ext.empty() && ext[0] == '.') ext.erase(0, 1);
            std::transform(ext.begin(), ext.end(), ext.begin(),
                            [](unsigned char c) { return std::tolower(c); });
            if (IsPlayableExtension(ext)) {
                entries.push_back(entry);
            } else {
                wrongExtension++;
            }
        }
    } catch (const std::filesystem::filesystem_error& e) {
        fprintf(stderr, "[hTV] Playlist scan of \"%s\" threw: %s\n",
            folderPath.c_str(), e.what());
    }

    fprintf(stderr, "[hTV] Playlist folder \"%s\": %d entries seen, %d matched a playable "
        "extension, %d had a different extension, %d weren't regular files, %d couldn't be "
        "stat'd.\n", folderPath.c_str(), totalEntries, (int)entries.size(), wrongExtension,
        notRegularFiles, statErrors);

    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return a.path().filename().string() < b.path().filename().string();
    });

    for (const auto& entry : entries) {
        list->AddItem(new BStringItem(entry.path().filename().string().c_str()));
        gPlaylistFullPaths.push_back(entry.path().string());
    }
}

// Loads a specific playlist entry by its BListView index.
static void PlayPlaylistFileAt(int32 index) {
    if (index < 0 || index >= (int32)gPlaylistFullPaths.size() || g_mpv == nullptr) return;
    const char* loadCmd[] = {"loadfile", gPlaylistFullPaths[index].c_str(), nullptr};
    mpv_command(g_mpv, loadCmd);
}

// Picks and plays one random file from the current playlist -- the same
// one-shot random-pick HaikuSuperMusicThingy's own Shuffle does, not a
// continuous auto-advance.
static void PlayRandomPlaylistFile() {
    if (gPlaylistFullPaths.empty() || g_mpv == nullptr) return;
    static std::mt19937 rng(static_cast<unsigned int>(std::time(nullptr)));
    std::uniform_int_distribution<size_t> dist(0, gPlaylistFullPaths.size() - 1);
    size_t index = dist(rng);
    const char* loadCmd[] = {"loadfile", gPlaylistFullPaths[index].c_str(), nullptr};
    mpv_command(g_mpv, loadCmd);
}

// A BSlider that also responds to the mouse wheel -- same small helper
// HaikuSuperMusicThingy uses for its EQ sliders.
class WheelSlider : public BSlider {
public:
    WheelSlider(const char* name, const char* label, BMessage* msg,
                int32 min, int32 max, orientation orient, int32 multiplier = 1)
        : BSlider(name, label, msg, min, max, orient),
          fMultiplier(multiplier) {}

    virtual void MessageReceived(BMessage* msg) {
        if (msg->what == B_MOUSE_WHEEL_CHANGED) {
            float dy;
            if (msg->FindFloat("be:wheel_delta_y", &dy) == B_OK) {
                int32 min, max;
                GetLimits(&min, &max);

                int32 newValue = Value() - (int32)(dy * fMultiplier);
                if (newValue < min) newValue = min;
                if (newValue > max) newValue = max;

                SetValue(newValue);
                Invoke();
            }
        } else {
            BSlider::MessageReceived(msg);
        }
    }

private:
    int32 fMultiplier;
};

enum {
    MSG_CFG_EQ_TOGGLE      = 'cfeq',
    MSG_CFG_EQ_SLIDER      = 'cfes',
    MSG_CFG_PRESET_SELECT  = 'cfps',
    MSG_CFG_LIMITER_SLIDER = 'cfls',
    MSG_CFG_REVERB_TOGGLE  = 'cfrt',
    MSG_CFG_REVERB_TYPE    = 'cfry',
    MSG_CFG_REVERB_SLIDER  = 'cfrs',
    MSG_CFG_CHORUS_TOGGLE  = 'cfch',
    MSG_CFG_CHORUS_SLIDER  = 'cfcs',

    MSG_CFG_PLAYLIST_TOGGLE        = 'cfpt',
    MSG_CFG_PLAYLIST_FOLDER        = 'cfpb',
    MSG_CFG_PLAYLIST_DIR_CHOSEN    = 'cfpc',
    MSG_CFG_PLAYLIST_SELECTED      = 'cfpl',
    MSG_CFG_PLAYLIST_RANDOM_TOGGLE = 'cfpr',
    MSG_CFG_PLAYLIST_SHUFFLE       = 'cfpz'
};

class ConfigWindow : public BWindow {
public:
    ConfigWindow();
    virtual ~ConfigWindow();
    virtual void MessageReceived(BMessage* message);
    virtual bool QuitRequested();

private:
    void _ApplyPreset(const float* values);

    BCheckBox*  fEQToggle;
    BSlider*    fEQSliders[15];
    BMenuField* fPresetField;

    BSlider*    fLimitInputSlider;
    BSlider*    fLimitThresholdSlider;
    BSlider*    fLimitReleaseSlider;

    BCheckBox*  fReverbToggle;
    BMenuField* fReverbTypeField;
    BSlider*    fRoomSizeSlider;
    BSlider*    fDampingSlider;
    BSlider*    fWetSlider;
    BGroupView* fReverbControlsGroup;

    BCheckBox*  fChorusToggle;
    BSlider*    fChorusRateSlider;
    BSlider*    fChorusDepthSlider;
    BSlider*    fChorusMixSlider;
    BGroupView* fChorusControlsGroup;

    BButton*     fPlaylistFolderButton;
    BFilePanel*  fPlaylistFolderPanel;
    BCheckBox*   fPlaylistToggle;
    BListView*   fPlaylistList;
    BScrollView* fPlaylistScroll;
    BCheckBox*   fRandomPlayToggle;
    BButton*     fShuffleButton;
};

// Global handle to the (single) open Config window, so a second right-click
// activates the existing window instead of spawning duplicates.
static ConfigWindow* gConfigWindow = nullptr;

ConfigWindow::ConfigWindow()
    : BWindow(BRect(80, 60, 80 + 700, 60 + 400), "hTV - Audio Configuration",
              B_TITLED_WINDOW, B_NOT_ZOOMABLE | B_ASYNCHRONOUS_CONTROLS)
{
    // A window's implicit top view defaults to plain white rather than the
    // system panel color, while every native control below (BCheckBox,
    // BSlider, BMenuField, ...) already paints itself using that theme
    // color -- which is exactly why the empty space around them showed up
    // stark white against the already-dark, theme-colored controls. Wrap
    // everything in one BView explicitly tinted with the same system panel
    // color, and give the window itself a trivial single-child layout that
    // stretches that view to fill the whole window (the same technique
    // HaikuSuperMusicThingy uses via BLayoutBuilder::Group<>(this, ...)
    // with a single top-level child).
    BView* background = new BView("config_background", B_WILL_DRAW);
    background->SetViewColor(ui_color(B_PANEL_BACKGROUND_COLOR));
    background->SetLowColor(ui_color(B_PANEL_BACKGROUND_COLOR));

    BGroupLayout* windowLayout = new BGroupLayout(B_VERTICAL, 0);
    windowLayout->SetInsets(0);
    SetLayout(windowLayout);
    AddChild(background);

    BGroupLayout* rootLayout = new BGroupLayout(B_VERTICAL, 10);
    rootLayout->SetInsets(14, 14, 14, 14);
    background->SetLayout(rootLayout);

    // ---- 15-Band EQ ----
    BStringView* eqTitle = new BStringView(NULL, "15-Band Equalizer");
    eqTitle->SetFont(be_bold_font);
    background->AddChild(eqTitle);

    fEQToggle = new BCheckBox("eq_toggle", "Enable Equalizer", new BMessage(MSG_CFG_EQ_TOGGLE));
    fEQToggle->SetValue(gAudioCfg.eqEnabled ? B_CONTROL_ON : B_CONTROL_OFF);
    background->AddChild(fEQToggle);

    BPopUpMenu* presetMenu = new BPopUpMenu("Preset");
    const char* presetNames[] = { "Flat", "Rock", "Jazz", "Bass Boost" };
    for (int i = 0; i < 4; i++) {
        BMessage* msg = new BMessage(MSG_CFG_PRESET_SELECT);
        msg->AddInt32("preset", i);
        presetMenu->AddItem(new BMenuItem(presetNames[i], msg));
    }
    fPresetField = new BMenuField("preset_field", "Preset:", presetMenu);
    background->AddChild(fPresetField);

    // ---- Limiter (paired with the EQ, same as HaikuSuperMusicThingy: a
    // narrow vertical column of short horizontal sliders sitting to the
    // right of the EQ bands inside the same horizontal row, instead of
    // three full-width rows below it -- and labeled "In"/"Lmt"/"Rel", the
    // same abbreviations HaikuSuperMusicThingy uses for this exact
    // control) ----
    BGroupView* limitGroup = new BGroupView(B_VERTICAL, 5);
    BStringView* limiterTitle = new BStringView(NULL, "Limiter");
    limiterTitle->SetFont(be_bold_font);
    limitGroup->AddChild(limiterTitle);

    BMessage* limitInMsg = new BMessage(MSG_CFG_LIMITER_SLIDER);
    limitInMsg->AddInt32("param", 0);
    fLimitInputSlider = new WheelSlider("limit_in", "In", limitInMsg, -20, 20, B_HORIZONTAL, 1);
    fLimitInputSlider->SetValue((int32)gAudioCfg.limitInput);
    fLimitInputSlider->SetExplicitMinSize(BSize(90, B_SIZE_UNSET));
    limitGroup->AddChild(fLimitInputSlider);

    BMessage* limitThreshMsg = new BMessage(MSG_CFG_LIMITER_SLIDER);
    limitThreshMsg->AddInt32("param", 1);
    fLimitThresholdSlider = new WheelSlider("limit_thr", "Lmt", limitThreshMsg, -20, 0, B_HORIZONTAL, 1);
    fLimitThresholdSlider->SetValue((int32)gAudioCfg.limitThreshold);
    fLimitThresholdSlider->SetExplicitMinSize(BSize(90, B_SIZE_UNSET));
    limitGroup->AddChild(fLimitThresholdSlider);

    BMessage* limitRelMsg = new BMessage(MSG_CFG_LIMITER_SLIDER);
    limitRelMsg->AddInt32("param", 2);
    fLimitReleaseSlider = new WheelSlider("limit_rel", "Rel", limitRelMsg, 10, 1000, B_HORIZONTAL, 5);
    fLimitReleaseSlider->SetValue((int32)gAudioCfg.limitRelease);
    fLimitReleaseSlider->SetExplicitMinSize(BSize(90, B_SIZE_UNSET));
    limitGroup->AddChild(fLimitReleaseSlider);

    BGroupView* sliderRow = new BGroupView(B_HORIZONTAL, 4);
    for (int i = 0; i < 15; i++) {
        BGroupView* bandGroup = new BGroupView(B_VERTICAL, 2);

        BMessage* sliderMsg = new BMessage(MSG_CFG_EQ_SLIDER);
        sliderMsg->AddInt32("band", i);

        BString sliderName;
        sliderName.SetToFormat("eq_band_%d", i);
        fEQSliders[i] = new WheelSlider(sliderName.String(), "", sliderMsg, -15, 15, B_VERTICAL, 1);
        fEQSliders[i]->SetValue((int32)gAudioCfg.eqBands[i]);
        fEQSliders[i]->SetHashMarks(B_HASH_MARKS_LEFT);
        fEQSliders[i]->SetHashMarkCount(7);
        fEQSliders[i]->SetExplicitMinSize(BSize(28, 140));

        BStringView* lbl = new BStringView(NULL, kEqFreqLabels[i]);
        lbl->SetFontSize(9);
        lbl->SetExplicitAlignment(BAlignment(B_ALIGN_CENTER, B_ALIGN_VERTICAL_UNSET));

        bandGroup->AddChild(fEQSliders[i]);
        bandGroup->AddChild(lbl);
        sliderRow->AddChild(bandGroup);
    }
    sliderRow->AddChild(limitGroup);
    background->AddChild(sliderRow);

    // ---- Reverb & FX ----
    // Room Size/Damping/Wet (and the Type field) only matter once Reverb
    // is actually on, so they're wrapped in one group and hidden until
    // then -- same show/hide-on-checkbox idea as the Playlist file list
    // below, applied here to keep the window from always reserving space
    // for controls that don't do anything yet.
    BStringView* fxTitle = new BStringView(NULL, "Reverb & Effects");
    fxTitle->SetFont(be_bold_font);
    background->AddChild(fxTitle);

    fReverbToggle = new BCheckBox("reverb_toggle", "Enable Reverb", new BMessage(MSG_CFG_REVERB_TOGGLE));
    fReverbToggle->SetValue(gAudioCfg.reverbEnabled ? B_CONTROL_ON : B_CONTROL_OFF);
    background->AddChild(fReverbToggle);

    fReverbControlsGroup = new BGroupView(B_VERTICAL, 6);

    BPopUpMenu* reverbTypeMenu = new BPopUpMenu("Type");
    const char* reverbTypeNames[] = { "Room", "Hall", "Plate", "Canyon" };
    for (int i = 0; i < 4; i++) {
        BMessage* msg = new BMessage(MSG_CFG_REVERB_TYPE);
        msg->AddInt32("type", i);
        reverbTypeMenu->AddItem(new BMenuItem(reverbTypeNames[i], msg));
    }
    reverbTypeMenu->ItemAt(gAudioCfg.reverbType % 4)->SetMarked(true);
    fReverbTypeField = new BMenuField("reverb_type_field", "Type:", reverbTypeMenu);
    fReverbControlsGroup->AddChild(fReverbTypeField);

    BMessage* roomMsg = new BMessage(MSG_CFG_REVERB_SLIDER);
    roomMsg->AddInt32("param", 0);
    fRoomSizeSlider = new WheelSlider("reverb_room", "Room Size", roomMsg, 0, 100, B_HORIZONTAL, 1);
    fRoomSizeSlider->SetValue((int32)gAudioCfg.reverbRoomSize);
    fReverbControlsGroup->AddChild(fRoomSizeSlider);

    BMessage* dampMsg = new BMessage(MSG_CFG_REVERB_SLIDER);
    dampMsg->AddInt32("param", 1);
    fDampingSlider = new WheelSlider("reverb_damp", "Damping", dampMsg, 0, 100, B_HORIZONTAL, 1);
    fDampingSlider->SetValue((int32)gAudioCfg.reverbDamping);
    fReverbControlsGroup->AddChild(fDampingSlider);

    BMessage* wetMsg = new BMessage(MSG_CFG_REVERB_SLIDER);
    wetMsg->AddInt32("param", 2);
    fWetSlider = new WheelSlider("reverb_wet", "Wet Level", wetMsg, 0, 100, B_HORIZONTAL, 1);
    fWetSlider->SetValue((int32)gAudioCfg.reverbWet);
    fReverbControlsGroup->AddChild(fWetSlider);

    background->AddChild(fReverbControlsGroup);
    if (!gAudioCfg.reverbEnabled) fReverbControlsGroup->Hide();

    fChorusToggle = new BCheckBox("chorus_toggle", "Enable Chorus", new BMessage(MSG_CFG_CHORUS_TOGGLE));
    fChorusToggle->SetValue(gAudioCfg.chorusEnabled ? B_CONTROL_ON : B_CONTROL_OFF);
    background->AddChild(fChorusToggle);

    // Chorus gets the same dynamic Rate/Depth/Mix sliders Reverb has,
    // instead of being a fixed-parameter on/off toggle -- same hide-
    // unless-enabled treatment.
    fChorusControlsGroup = new BGroupView(B_VERTICAL, 6);

    BMessage* chorusRateMsg = new BMessage(MSG_CFG_CHORUS_SLIDER);
    chorusRateMsg->AddInt32("param", 0);
    fChorusRateSlider = new WheelSlider("chorus_rate", "Rate", chorusRateMsg, 0, 100, B_HORIZONTAL, 1);
    fChorusRateSlider->SetValue((int32)gAudioCfg.chorusRate);
    fChorusControlsGroup->AddChild(fChorusRateSlider);

    BMessage* chorusDepthMsg = new BMessage(MSG_CFG_CHORUS_SLIDER);
    chorusDepthMsg->AddInt32("param", 1);
    fChorusDepthSlider = new WheelSlider("chorus_depth", "Depth", chorusDepthMsg, 0, 100, B_HORIZONTAL, 1);
    fChorusDepthSlider->SetValue((int32)gAudioCfg.chorusDepth);
    fChorusControlsGroup->AddChild(fChorusDepthSlider);

    BMessage* chorusMixMsg = new BMessage(MSG_CFG_CHORUS_SLIDER);
    chorusMixMsg->AddInt32("param", 2);
    fChorusMixSlider = new WheelSlider("chorus_mix", "Mix", chorusMixMsg, 0, 100, B_HORIZONTAL, 1);
    fChorusMixSlider->SetValue((int32)gAudioCfg.chorusMix);
    fChorusControlsGroup->AddChild(fChorusMixSlider);

    background->AddChild(fChorusControlsGroup);
    if (!gAudioCfg.chorusEnabled) fChorusControlsGroup->Hide();

    // ---- Playlist ----
    // Folder button + label mirrors HaikuDVR's "Save Recordings To Folder"
    // button (labels itself to the currently-selected folder); the
    // expandable file list + play-on-select mirrors HaikuSuperMusicThingy's
    // MilkDrop preset list (a checkbox shows/hides a BScrollView-wrapped
    // BListView, and selecting an entry plays it).
    BStringView* playlistTitle = new BStringView(NULL, "Playlist");
    playlistTitle->SetFont(be_bold_font);
    background->AddChild(playlistTitle);

    BString folderButtonLabel("Playlist Folder: ");
    folderButtonLabel << (gAudioCfg.playlistFolder.empty()
        ? "(none selected)" : gAudioCfg.playlistFolder.c_str());
    fPlaylistFolderButton = new BButton("playlist_folder_btn", folderButtonLabel.String(),
        new BMessage(MSG_CFG_PLAYLIST_FOLDER));
    background->AddChild(fPlaylistFolderButton);

    fPlaylistFolderPanel = new BFilePanel(B_OPEN_PANEL, new BMessenger(this), NULL,
        B_DIRECTORY_NODE, false, new BMessage(MSG_CFG_PLAYLIST_DIR_CHOSEN));

    BGroupView* playlistToggleRow = new BGroupView(B_HORIZONTAL, 6);
    fPlaylistToggle = new BCheckBox("playlist_toggle", "Show Playable Files",
        new BMessage(MSG_CFG_PLAYLIST_TOGGLE));
    fRandomPlayToggle = new BCheckBox("random_play_toggle", "Random Play",
        new BMessage(MSG_CFG_PLAYLIST_RANDOM_TOGGLE));
    fRandomPlayToggle->SetValue(gAudioCfg.randomPlay ? B_CONTROL_ON : B_CONTROL_OFF);
    fShuffleButton = new BButton("shuffle_btn", "Shuffle", new BMessage(MSG_CFG_PLAYLIST_SHUFFLE));
    playlistToggleRow->AddChild(fPlaylistToggle);
    playlistToggleRow->AddChild(fRandomPlayToggle);
    playlistToggleRow->AddChild(fShuffleButton);
    background->AddChild(playlistToggleRow);

    fPlaylistList = new BListView("playlist_list");
    fPlaylistList->SetSelectionMessage(new BMessage(MSG_CFG_PLAYLIST_SELECTED));
    // Explicit, list-appropriate colors and font rather than relying on
    // whatever a freshly-constructed BListView inherits by default --
    // cheap insurance against a rendering (not data) bug, ruling that
    // class of cause out explicitly instead of assuming defaults are fine.
    fPlaylistList->SetViewColor(ui_color(B_LIST_BACKGROUND_COLOR));
    fPlaylistList->SetLowColor(ui_color(B_LIST_BACKGROUND_COLOR));
    fPlaylistList->SetHighColor(ui_color(B_LIST_ITEM_TEXT_COLOR));
    fPlaylistList->SetFont(be_plain_font);
    fPlaylistScroll = new BScrollView("playlist_scroll", fPlaylistList,
        0 /* resizingMode */, 0 /* flags */, false /* horizontal */, true /* vertical */,
        B_FANCY_BORDER);
    // Collapsed by default (same as HaikuSuperMusicThingy's preset list) --
    // keeps the window compact until the user actually wants to browse
    // files, rather than always reserving vertical space for it. Width is
    // now explicitly constrained too (previously B_SIZE_UNSET), in case an
    // empty BListView's own near-zero PreferredSize() was collapsing this
    // row to an unreadable sliver before any items ever got a chance to
    // establish a real width.
    fPlaylistScroll->Hide();
    fPlaylistScroll->SetExplicitMinSize(BSize(240, 120));
    fPlaylistScroll->SetExplicitMaxSize(BSize(B_SIZE_UNSET, 220));
    background->AddChild(fPlaylistScroll);

    PopulatePlaylistList(fPlaylistList, gAudioCfg.playlistFolder);

    // Route every control's message to this window.
    fEQToggle->SetTarget(this);
    presetMenu->SetTargetForItems(this);
    for (int i = 0; i < 15; i++) fEQSliders[i]->SetTarget(this);
    fLimitInputSlider->SetTarget(this);
    fLimitThresholdSlider->SetTarget(this);
    fLimitReleaseSlider->SetTarget(this);
    fReverbToggle->SetTarget(this);
    reverbTypeMenu->SetTargetForItems(this);
    fRoomSizeSlider->SetTarget(this);
    fDampingSlider->SetTarget(this);
    fWetSlider->SetTarget(this);
    fChorusToggle->SetTarget(this);
    fChorusRateSlider->SetTarget(this);
    fChorusDepthSlider->SetTarget(this);
    fChorusMixSlider->SetTarget(this);
    fPlaylistFolderButton->SetTarget(this);
    fPlaylistToggle->SetTarget(this);
    fRandomPlayToggle->SetTarget(this);
    fShuffleButton->SetTarget(this);

    // Grow the window to fit everything (15 vertical EQ sliders plus the
    // reverb/chorus rows need more room than a fixed guess reliably gives),
    // then center it on screen.
    BSize preferred = background->PreferredSize();
    ResizeTo(preferred.Width(), preferred.Height());
    CenterOnScreen();
}

// BFilePanel isn't a BView the window's own child hierarchy owns/deletes
// automatically (same reason HaikuDVR's own folder-panel window explicitly
// deletes its BFilePanel in its destructor), so it needs cleaning up here.
ConfigWindow::~ConfigWindow() {
    delete fPlaylistFolderPanel;
}

void ConfigWindow::_ApplyPreset(const float* values) {
    for (int i = 0; i < 15; i++) {
        gAudioCfg.eqBands[i] = values[i];
        fEQSliders[i]->SetValue((int32)values[i]);
    }
    if (!gAudioCfg.eqEnabled) {
        gAudioCfg.eqEnabled = true;
        fEQToggle->SetValue(B_CONTROL_ON);
    }
    ApplyAudioFilters(g_mpv);
    SaveAudioConfig();
}

void ConfigWindow::MessageReceived(BMessage* message) {
    switch (message->what) {
        case MSG_CFG_EQ_TOGGLE: {
            gAudioCfg.eqEnabled = (fEQToggle->Value() == B_CONTROL_ON);
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_EQ_SLIDER: {
            int32 band = 0;
            if (message->FindInt32("band", &band) == B_OK && band >= 0 && band < 15) {
                gAudioCfg.eqBands[band] = (float)fEQSliders[band]->Value();
            }
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_LIMITER_SLIDER: {
            int32 param = 0;
            message->FindInt32("param", &param);
            switch (param) {
                case 0: gAudioCfg.limitInput     = (float)fLimitInputSlider->Value(); break;
                case 1: gAudioCfg.limitThreshold = (float)fLimitThresholdSlider->Value(); break;
                case 2: gAudioCfg.limitRelease    = (float)fLimitReleaseSlider->Value(); break;
                default: break;
            }
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_PRESET_SELECT: {
            int32 preset = 0;
            if (message->FindInt32("preset", &preset) == B_OK) {
                switch (preset) {
                    case 1:  _ApplyPreset(kEqPresetRock); break;
                    case 2:  _ApplyPreset(kEqPresetJazz); break;
                    case 3:  _ApplyPreset(kEqPresetBass); break;
                    default: _ApplyPreset(kEqPresetFlat); break;
                }
            }
            break;
        }
        case MSG_CFG_REVERB_TOGGLE: {
            gAudioCfg.reverbEnabled = (fReverbToggle->Value() == B_CONTROL_ON);
            if (gAudioCfg.reverbEnabled) {
                fReverbControlsGroup->Show();
            } else {
                fReverbControlsGroup->Hide();
            }
            InvalidateLayout(true);
            ResizeToPreferred();
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_REVERB_TYPE: {
            int32 type = 0;
            if (message->FindInt32("type", &type) == B_OK) {
                gAudioCfg.reverbType = type;
                ApplyAudioFilters(g_mpv);
                SaveAudioConfig();
            }
            break;
        }
        case MSG_CFG_REVERB_SLIDER: {
            int32 param = 0;
            message->FindInt32("param", &param);
            switch (param) {
                case 0: gAudioCfg.reverbRoomSize = (float)fRoomSizeSlider->Value(); break;
                case 1: gAudioCfg.reverbDamping  = (float)fDampingSlider->Value(); break;
                case 2: gAudioCfg.reverbWet      = (float)fWetSlider->Value(); break;
                default: break;
            }
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_CHORUS_TOGGLE: {
            gAudioCfg.chorusEnabled = (fChorusToggle->Value() == B_CONTROL_ON);
            if (gAudioCfg.chorusEnabled) {
                fChorusControlsGroup->Show();
            } else {
                fChorusControlsGroup->Hide();
            }
            InvalidateLayout(true);
            ResizeToPreferred();
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_CHORUS_SLIDER: {
            int32 param = 0;
            message->FindInt32("param", &param);
            switch (param) {
                case 0: gAudioCfg.chorusRate  = (float)fChorusRateSlider->Value(); break;
                case 1: gAudioCfg.chorusDepth = (float)fChorusDepthSlider->Value(); break;
                case 2: gAudioCfg.chorusMix   = (float)fChorusMixSlider->Value(); break;
                default: break;
            }
            ApplyAudioFilters(g_mpv);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_PLAYLIST_FOLDER: {
            if (fPlaylistFolderPanel) fPlaylistFolderPanel->Show();
            break;
        }
        case MSG_CFG_PLAYLIST_DIR_CHOSEN: {
            entry_ref ref;
            if (message->FindRef("refs", &ref) == B_OK) {
                BEntry entry(&ref, true);
                BPath path;
                if (entry.GetPath(&path) == B_OK) {
                    gAudioCfg.playlistFolder = path.Path();
                    BString newLabel("Playlist Folder: ");
                    newLabel << gAudioCfg.playlistFolder.c_str();
                    fPlaylistFolderButton->SetLabel(newLabel.String());
                    PopulatePlaylistList(fPlaylistList, gAudioCfg.playlistFolder);
                    SaveAudioConfig();
                }
            }
            break;
        }
        case MSG_CFG_PLAYLIST_TOGGLE: {
            bool show = (fPlaylistToggle->Value() == B_CONTROL_ON);
            if (show) {
                PopulatePlaylistList(fPlaylistList, gAudioCfg.playlistFolder);
                fPlaylistList->Invalidate();
                fPlaylistScroll->Show();
            } else {
                fPlaylistScroll->Hide();
            }
            InvalidateLayout(true);
            ResizeToPreferred();

            if (show) {
                // Confirmed on real hardware: BScrollView resolves its
                // own size through the layout system fine, but doesn't
                // propagate that down to a target that was never given
                // an explicit frame before being wrapped -- fPlaylistList
                // was rendering at Haiku's canonical invalid/zero-size
                // rect (right < left) despite genuinely holding items.
                // Force the sync directly rather than rely on whatever
                // internal mechanism isn't firing for this target.
                BRect scrollBounds = fPlaylistScroll->Bounds();
                if (scrollBounds.IsValid()) {
                    fPlaylistList->ResizeTo(scrollBounds.Width(), scrollBounds.Height());
                }
                fPlaylistList->Invalidate();
            }
            break;
        }
        case MSG_CFG_PLAYLIST_SELECTED: {
            int32 index = fPlaylistList->CurrentSelection();
            if (index >= 0) {
                // Random Play changes what a click does: instead of
                // playing the file actually clicked, it plays a random
                // one from the list. Manual, one-shot -- no auto-advance
                // when a track ends (see the top of this section).
                if (gAudioCfg.randomPlay) {
                    PlayRandomPlaylistFile();
                } else {
                    PlayPlaylistFileAt(index);
                }
            }
            break;
        }
        case MSG_CFG_PLAYLIST_RANDOM_TOGGLE: {
            gAudioCfg.randomPlay = (fRandomPlayToggle->Value() == B_CONTROL_ON);
            SaveAudioConfig();
            break;
        }
        case MSG_CFG_PLAYLIST_SHUFFLE: {
            PlayRandomPlaylistFile();
            break;
        }
        default:
            BWindow::MessageReceived(message);
            break;
    }
}

bool ConfigWindow::QuitRequested() {
    SaveAudioConfig();
    gConfigWindow = nullptr;
    return true;
}

// Shows the Config window, or activates it if it's already open.
static void ShowConfigWindow() {
    if (gConfigWindow != nullptr) {
        if (gConfigWindow->IsHidden()) gConfigWindow->Show();
        gConfigWindow->Activate();
        return;
    }
    gConfigWindow = new ConfigWindow();
    gConfigWindow->Show();
}

enum {
    MSG_OPEN_CONFIG = 'ocfg'
};

// Asked to quit by the registrar when the system shuts down or reboots, an application has to answer "yes" and
// then quit; any "no" aborts the whole shutdown. SDL answers "no": its windows turn the request into an
// SDL_QUIT event for the main loop and refuse to close themselves. So the request is answered here, with yes,
// and SDL_QUIT is queued; the main loop then ends the program as it does for a closed window.
static filter_result ShutdownRequestFilter(BMessage* message, BHandler**, BMessageFilter*) {
    bool shutdown = false;
    if (message->what != B_QUIT_REQUESTED
        || message->FindBool("_shutdown_", &shutdown) != B_OK || !shutdown)
        return B_DISPATCH_MESSAGE;

    BMessage reply(B_REPLY);
    reply.AddBool("result", true);
    reply.AddInt32("thread", be_app->Thread());
    message->SendReply(&reply);

    SDL_Event quit;
    SDL_zero(quit);
    quit.type = SDL_QUIT;
    SDL_PushEvent(&quit);
    return B_SKIP_MESSAGE;
}

// Target for the context menu's "Config" item. Calling BPopUpMenu::Go()
// synchronously blocks the calling thread until the menu is dismissed --
// on the SDL main-loop thread that means SDL_WaitEvent()/mpv rendering
// stop dead, which is exactly the frozen-video-behind-the-menu behavior.
// Routing the menu item's message to this BHandler (attached to be_app's
// own looper, which already has its own thread from SDL) instead lets
// Go() run asynchronously: it returns immediately, the SDL loop keeps
// pumping events and rendering frames while the menu is open, and the
// selection arrives here later as an ordinary posted message.
class ContextMenuHandler : public BHandler {
public:
    ContextMenuHandler() : BHandler("hTVContextMenuHandler") {}

    virtual void MessageReceived(BMessage* message) {
        if (message->what == MSG_OPEN_CONFIG) {
            ShowConfigWindow();
        } else {
            BHandler::MessageReceived(message);
        }
    }
};

static ContextMenuHandler* gContextMenuHandler = nullptr;

// Builds and runs the right-click "apps screen" popup menu. `screenPoint`
// must be in screen coordinates. Run asynchronously (see ContextMenuHandler
// above) so the video keeps playing/rendering behind the menu instead of
// freezing until it's dismissed. In async mode BPopUpMenu deletes itself
// once it closes, so it must not be deleted here.
static void ShowMainContextMenu(BPoint screenPoint) {
    BPopUpMenu* contextMenu = new BPopUpMenu("hTVContextMenu", false, false);

    BMenuItem* configItem = new BMenuItem("Config", new BMessage(MSG_OPEN_CONFIG));
    if (gContextMenuHandler != nullptr) {
        configItem->SetTarget(gContextMenuHandler);
    }
    contextMenu->AddItem(configItem);

    contextMenu->Go(screenPoint, true /* deliversMessage */, false /* openAnyway */, true /* async */);
}

// mpv ends every frame it draws with an OpenGL fence, and frees those only when it swaps the window's buffers
// itself. Drawing through the render API it never does, so they pile up (about 1 GB an hour at 60 frames a
// second). The frame's last fence is that one: it is noted here, and deleted once the frame is drawn.
// Only up to mpv 0.41: a later mpv makes no such fence, and the last one would be one it still waits for.
typedef void* (APIENTRY *FenceSyncFunc)(unsigned int, unsigned int);
typedef void (APIENTRY *DeleteSyncFunc)(void*);
static FenceSyncFunc gFenceSync = nullptr;
static DeleteSyncFunc gDeleteSync = nullptr;
static void* gLastFence = nullptr;
static bool gFreeFences = false;

// is this a released mpv up to 0.41? ("mpv v0.41.0"; a build from git has "-<commits>-g<hash>" after it)
static bool MpvKeepsItsFences(mpv_handle* mpv) {
    char* version = mpv_get_property_string(mpv, "mpv-version");
    int major = 0, minor = 0;
    bool keeps = version != nullptr && strstr(version, "-g") == nullptr
        && sscanf(version, "mpv v%d.%d", &major, &minor) == 2 && major == 0 && minor <= 41;
    printf("[DEBUG] %s%s\n", version != nullptr ? version : "mpv, version unknown",
        keeps ? ": hTV frees the fence of each frame" : "");
    mpv_free(version);
    return keeps;
}

static void* APIENTRY NoteFenceSync(unsigned int condition, unsigned int flags) {
    return gLastFence = gFenceSync(condition, flags);
}

static void APIENTRY NoteDeleteSync(void* fence) {
    if (fence == gLastFence) gLastFence = nullptr;   // (mpv freed it itself)
    gDeleteSync(fence);
}

// Wake up the main loop on a new video frame arrival
void on_mpv_render_update(void* ctx) {
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_USEREVENT;
    SDL_PushEvent(&event);
}

void UpdatePlayerWindowTitle(PlayerCtx* ctx) {
    if (!ctx->mpv || !ctx->window) return;

    char* titleStr = nullptr;
    mpv_get_property(ctx->mpv, "media-title", MPV_FORMAT_STRING, &titleStr);

    int isBuffering = 0;
    int64_t bufferPercent = 0;
    mpv_get_property(ctx->mpv, "paused-for-cache", MPV_FORMAT_FLAG, &isBuffering);
    mpv_get_property(ctx->mpv, "cache-buffering-state", MPV_FORMAT_INT64, &bufferPercent);

    const char* activeName = "Ready to Stream";
    char* pathStr = nullptr;
    mpv_get_property(ctx->mpv, "path", MPV_FORMAT_STRING, &pathStr);

    if (pathStr == nullptr || pathStr[0] == '\0') {
        activeName = "Idle";
    } else if (titleStr != nullptr && titleStr[0] != '\0') { 
        activeName = titleStr;
    } else {
        activeName = pathStr; 
    }

    char finalTitle[512];
    if (isBuffering && pathStr != nullptr && pathStr[0] != '\0') {
        snprintf(finalTitle, sizeof(finalTitle), "hTV - [Buffering %d%%] - %s", (int)bufferPercent, activeName);
    } else {
        snprintf(finalTitle, sizeof(finalTitle), "hTV - %s", activeName);
    }

    if (strcmp(ctx->currentTitle, finalTitle) != 0) {
        snprintf(ctx->currentTitle, sizeof(ctx->currentTitle), "%s", finalTitle);
        SDL_SetWindowTitle(ctx->window, ctx->currentTitle);
    }

    if (titleStr) mpv_free(titleStr);
    if (pathStr) mpv_free(pathStr);
}

// =========================================================================
// NATIVE ASYNCHRONOUS UPDATE ENGINE (libcurl)
// =========================================================================
static size_t UpdateCheckWriteCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    ((std::string*)userp)->append((char*)contents, size * nmemb);
    return size * nmemb;
}

// The first number of the form X.Y.Z in a text ("1.0.12", "v1.0.12", "hTV v1.0.12"), as one number to compare (three digits in
// each place); -1 when there is none.
static long long UpdateVersionNumber(const char* text) {
    for (const char* p = text; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') continue;
        int a = 0, b = 0, c = 0;
        if (sscanf(p, "%d.%d.%d", &a, &b, &c) == 3)
            return (long long)a * 1000000LL + (long long)b * 1000LL + c;
        while (p[1] >= '0' && p[1] <= '9') p++;      // (this number is not the start of X.Y.Z: go on after it)
    }
    return -1;
}

// The download window for a newer version: hTVUpdateHelper, next to this program (a build that is not installed) or among
// the installed data; run as a copy from the cache folder, as the installed one is replaced along with the rest of the package.
// false: it could not be started.
static bool StartUpdateHelper(const char* newVersion) {
    BString helper;
    const directory_which places[] = { B_USER_DATA_DIRECTORY, B_SYSTEM_DATA_DIRECTORY };
    image_info image;
    int32 cookie = 0;
    while (get_next_image_info(B_CURRENT_TEAM, &cookie, &image) == B_OK) {
        if (image.type != B_APP_IMAGE)
            continue;
        BPath own(image.name), folder;
        if (own.GetParent(&folder) == B_OK && folder.Append("hTVUpdateHelper") == B_OK && BEntry(folder.Path()).Exists())
            helper = folder.Path();
        break;
    }
    for (directory_which which : places) {
        BPath path;
        if (helper.Length() == 0 && find_directory(which, &path) == B_OK && path.Append("hTV/hTVUpdateHelper") == B_OK
            && BEntry(path.Path()).Exists())
            helper = path.Path();
    }
    BPath cache;
    if (helper.Length() == 0 || find_directory(B_USER_CACHE_DIRECTORY, &cache) != B_OK || cache.Append("hTV") != B_OK
        || create_directory(cache.Path(), 0755) != B_OK || cache.Append("hTVUpdateHelper") != B_OK
        || helper.FindFirst('\'') >= 0 || strchr(cache.Path(), '\'') != nullptr)
        return false;
    // (an earlier one may still be open: then the copy fails, and that one is the window the user sees)
    BString copy("cp -a '");
    copy << helper << "' '" << cache.Path() << "' 2>/dev/null";
    system(copy.String());
    if (!BEntry(cache.Path()).Exists())
        return false;
    const pid_t child = fork();
    if (child < 0)
        return false;
    if (child == 0) {
        // on its own: it outlives hTV, and holds none of its sockets
        setsid();
        const int nothing = open("/dev/null", O_RDWR);
        for (int fd = 0; fd < 3; fd++)
            dup2(nothing, fd);
        for (int fd = 3; fd < 1024; fd++)
            close(fd);
        execl(cache.Path(), cache.Path(), newVersion, APP_LOCAL_VERSION, (char*)NULL);
        _exit(127);
    }
    return true;
}

static int32 BackgroundUpdateChecker(void* data) {
    snooze(5000000);      // (a few seconds after the program opens)
    const char* targetUrl = "https://raw.githubusercontent.com/ablyssx74/hTV/refs/heads/main/VERSION";
    const char* localVersion = APP_LOCAL_VERSION;

    std::string buffer;
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return B_ERROR;
    }

    curl_easy_setopt(curl, CURLOPT_URL, targetUrl);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, UpdateCheckWriteCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "hTV/1.0");
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);

    const CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    // (only a good answer is looked at: an error page is not a version, and a version that is not newer is no update)
    if (result != CURLE_OK || status != 200)
        return B_OK;

    BString remoteVersionStr = buffer.c_str();
    remoteVersionStr.Trim();

    const long long remoteNumber = UpdateVersionNumber(remoteVersionStr.String());
    const long long localNumber = UpdateVersionNumber(localVersion);
    if (remoteNumber >= 0 && localNumber >= 0 && remoteNumber > localNumber) {
        // The window that downloads it, checks the checksum and installs it; where that cannot be started, the banner
        if (StartUpdateHelper(remoteVersionStr.String()))
            return B_OK;

        BNotification updateAlert(B_INFORMATION_NOTIFICATION);
        updateAlert.SetGroup("hTV");
        updateAlert.SetTitle("Update Available");

        BString alertContent;
        alertContent << "A newer version of hTV is available! (" << remoteVersionStr << ")";
        updateAlert.SetContent(alertContent.String());

        updateAlert.Send();
    }

    return B_OK;
}

#ifdef HTV_VITRUVIAN
#include <dlfcn.h>

// True when there is an NVIDIA card with its driver's video decoding library (the open driver ships libnvcuvid with the
// card's other libraries; without a card the library is not there or the device is missing).
static bool NvidiaDecoderPresent() {
    if (access("/dev/nvidiactl", F_OK) != 0) return false;
    void* lib = dlopen("libnvcuvid.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (lib == nullptr) return false;
    dlclose(lib);
    return true;
}

// mpv takes the first of a list of decoders that works, so the order is also the fallback: the NVIDIA decoder drawn without
// a copy through the card, the same with a copy back, then what mpv finds by itself. HTV_HWDEC=<mpv's name> overrides it.
static const char* ChooseHwdec() {
    if (const char* chosen = getenv("HTV_HWDEC")) return chosen;
    return NvidiaDecoderPresent() ? "nvdec,nvdec-copy,auto" : "auto";
}
#endif

int main(int argc, char* argv[]) {
    // libcurl's global init is NOT thread-safe against other concurrently running
    // threads in the process. Doing it once here, from the main thread, before any
    // background thread ever calls curl_easy_init(), avoids the implicit lazy
    // global init racing with the app's other background threads later.
    curl_global_init(CURL_GLOBAL_DEFAULT);

    setenv("BE_APP_SIGNATURE", "application/x-vnd.hTV", 1);

    const char* streamUrl = "";
    if (argc > 1 && argv[1] != nullptr) {
        streamUrl = argv[1];
    }

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_EVENTS) < 0) {
        fprintf(stderr, "SDL Could not initialize: %s\n", SDL_GetError());
        return 1;
    }

    // SDL_Init() brings up a BApplication (be_app) under the hood on Haiku.
    // Register the context menu's async message target on it now so the
    // right-click popup menu never blocks the SDL render loop (see
    // ContextMenuHandler above).
    gContextMenuHandler = new ContextMenuHandler();
    if (be_app->Lock()) {
        be_app->AddHandler(gContextMenuHandler);
        be_app->AddCommonFilter(new BMessageFilter(B_QUIT_REQUESTED, ShutdownRequestFilter));
        be_app->Unlock();
    }

    // --- CHECK FOR MESA OPENGL DRIVER CAPABILITY AT RUNTIME ---
    struct stat mesaBuffer;
    bool hasHardwareDriver = (stat("/boot/system/add-ons/opengl/egl_vendor.d/libEGL_mesa.so", &mesaBuffer) == 0);
#ifdef HTV_VITRUVIAN   // (Mesa is the system's OpenGL; HTV_RENDER=sw draws without it)
    const char* renderChoice = getenv("HTV_RENDER");
    hasHardwareDriver = renderChoice == nullptr || strcmp(renderChoice, "sw") != 0;
#endif

    PlayerCtx ctx;
    ctx.isRunning = true;
    ctx.isFullscreen = false;
    ctx.glContext = nullptr;
    ctx.renderer = nullptr;
    ctx.texture = nullptr;
    ctx.texWidth = 0;
    ctx.texHeight = 0;
    memset(ctx.currentTitle, 0, sizeof(ctx.currentTitle));
    snprintf(ctx.currentTitle, sizeof(ctx.currentTitle), "hTV Player");

    if (hasHardwareDriver) {
        printf("[DEBUG] Drivers detected. Requesting hardware OpenGL context...\n");
        SDL_GL_MakeCurrent(NULL, NULL);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
#ifndef HTV_VITRUVIAN   // (the drivers there do not all reach 4.6; take what they give)
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 6);
#endif
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    } else {
        printf("[DEBUG] Drivers missing. Initializing fallback 2D blit engine...\n");
    }

    ctx.window = SDL_CreateWindow(
        ctx.currentTitle,
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        740, 520,
        (hasHardwareDriver ? SDL_WINDOW_OPENGL : 0) | SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN
    );

    if (!ctx.window && hasHardwareDriver) {
        // Requesting an OpenGL-capable window outright failed (as opposed to
        // the window succeeding but context creation failing below) --
        // some video driver truly has no GL support. Retry once without it
        // instead of giving up, falling back to the software blit path.
        fprintf(stderr, "OpenGL window creation failed: %s\nRetrying without OpenGL...\n", SDL_GetError());
        hasHardwareDriver = false;
        ctx.window = SDL_CreateWindow(
            ctx.currentTitle,
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
            740, 520,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN
        );
    }

    if (!ctx.window) {
        fprintf(stderr, "Failed to create window wrapper: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    // as small as a thumbnail, but never gone
    SDL_SetWindowMinimumSize(ctx.window, 160, 90);

    // Allocate graphics subsystems conditionally based on our runtime flag
    if (hasHardwareDriver) {
        ctx.glContext = SDL_GL_CreateContext(ctx.window);
        if (!ctx.glContext) {
            fprintf(stderr, "OpenGL Context creation failed: %s\nFallback to SW mode...\n", SDL_GetError());
            hasHardwareDriver = false; // Graceful fallback if creation error triggers
        } else {
            SDL_GL_MakeCurrent(ctx.window, ctx.glContext);
#ifdef HTV_VITRUVIAN
            printf("[DEBUG] OpenGL: %s, %s\n", (const char*)glGetString(GL_RENDERER), (const char*)glGetString(GL_VERSION));
#endif
        }
    }

    if (!hasHardwareDriver) {
        ctx.renderer = SDL_CreateRenderer(ctx.window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
        if (!ctx.renderer) {
            ctx.renderer = SDL_CreateRenderer(ctx.window, -1, SDL_RENDERER_SOFTWARE);
        }
    }

    ctx.mpv = mpv_create();
    if (!ctx.mpv) {
        fprintf(stderr, "Failed to create mpv handle instance\n");
        return 1;
    }
    g_mpv = ctx.mpv;
    LoadAudioConfig();

    if (hasHardwareDriver) {
        mpv_set_option_string(ctx.mpv, "vo", "libmpv");
#ifdef HTV_VITRUVIAN
        // The video decoder: the NVIDIA card's (NVDEC) when the driver has one, else whatever mpv finds
        const char* hwdec = ChooseHwdec();
        printf("[DEBUG] Video decoding: %s\n", hwdec);
        mpv_set_option_string(ctx.mpv, "hwdec", hwdec);
#else
        mpv_set_option_string(ctx.mpv, "hwdec", "yes");
#endif
    } else {
        mpv_set_option_string(ctx.mpv, "vo", "libmpv");
        mpv_set_option_string(ctx.mpv, "profile", "sw-fast");
        mpv_set_option_string(ctx.mpv, "hwdec", "no"); 
    }

#ifdef HTV_VITRUVIAN   // (HTV_MPV_LOG=1 lets mpv talk, for finding out which decoder it took)
    if (getenv("HTV_MPV_LOG") != nullptr) {
        mpv_set_option_string(ctx.mpv, "terminal", "yes");
        mpv_set_option_string(ctx.mpv, "msg-level", "all=v");
    } else
#endif
    {
    mpv_set_option_string(ctx.mpv, "terminal", "no");
    mpv_set_option_string(ctx.mpv, "msg-level", "all=no");
    }
    mpv_set_option_string(ctx.mpv, "osd-level", "1");

    mpv_set_option_string(ctx.mpv, "cache", "yes");               
    mpv_set_option_string(ctx.mpv, "demuxer-max-bytes", "200M");  
    mpv_set_option_string(ctx.mpv, "demuxer-max-back-bytes", "150M");
    mpv_set_option_string(ctx.mpv, "force-seekable", "yes");     
    mpv_set_option_string(ctx.mpv, "video-sync", "audio");
    mpv_set_option_string(ctx.mpv, "audio-pitch-correction", "no");
    // Captions and subtitles start hidden; mpv would otherwise show a broadcast's
    // closed captions by itself. The C key turns them on and off.
    mpv_set_option_string(ctx.mpv, "sub-visibility", "no");
#ifdef HTV_VITRUVIAN
    mpv_set_option_string(ctx.mpv, "speed", "1.0");
#else
    mpv_set_option_string(ctx.mpv, "speed", "1.05");
#endif

    if (mpv_initialize(ctx.mpv) < 0) {
        fprintf(stderr, "Failed to initialize mpv client core\n");
        return 1;
    }
    
   

    // Dynamic Parameter Layout Configuration block
    mpv_opengl_init_params glParams;
    mpv_render_param* paramsPtr;

    mpv_render_param paramsHW[] = {
        {MPV_RENDER_PARAM_API_TYPE, (void*)MPV_RENDER_API_TYPE_OPENGL},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &glParams},
        {MPV_RENDER_PARAM_INVALID, nullptr}
    };

    mpv_render_param paramsSW[] = {
        {MPV_RENDER_PARAM_API_TYPE, (void*)MPV_RENDER_API_TYPE_SW},
        {MPV_RENDER_PARAM_INVALID, nullptr}
    };

    if (hasHardwareDriver) {
        glParams.get_proc_address = [](void* ctx, const char* name) -> void* {
            void* func = (void*)SDL_GL_GetProcAddress(name);
            if (func != nullptr && gFreeFences && strcmp(name, "glFenceSync") == 0) {
                gFenceSync = (FenceSyncFunc)func;
                return (void*)NoteFenceSync;
            }
            if (func != nullptr && strcmp(name, "glDeleteSync") == 0) {
                gDeleteSync = (DeleteSyncFunc)func;
                return (void*)NoteDeleteSync;
            }
            return func;
        };
        glParams.get_proc_address_ctx = nullptr;
        paramsPtr = paramsHW;
        gFreeFences = MpvKeepsItsFences(ctx.mpv);
    } else {
        paramsPtr = paramsSW;
    }

    if (mpv_render_context_create(&ctx.mpvRender, ctx.mpv, paramsPtr) < 0) {
        fprintf(stderr, "Failed to bind mpv rendering frame pipeline\n");
        return 1;
    }

    mpv_render_context_set_update_callback(ctx.mpvRender, on_mpv_render_update, nullptr);

    // Push any EQ/reverb/FX settings restored from disk before playback starts.
    ApplyAudioFilters(ctx.mpv);

    printf("[DEBUG] Launching source feed stream target: %s\n", streamUrl);
    const char* loadCmd[] = {"loadfile", streamUrl, nullptr};
    mpv_command(ctx.mpv, loadCmd);

    SDL_Event event;
    uint32_t lastTitleUpdate = 0;
    bool needsRender = false; 

#ifdef HTV_VITRUVIAN   // (Ablyss Package Manager does the updating)
	(void)BackgroundUpdateChecker;
#else
	{
	    thread_id updateThread = spawn_thread(BackgroundUpdateChecker, "htv_update_checker", B_LOW_PRIORITY, nullptr);
	    if (updateThread >= B_OK) {
	        resume_thread(updateThread);
	    }
	}
#endif

    while (ctx.isRunning) {
        if (SDL_WaitEvent(&event)) {
            switch (event.type) {
                case SDL_QUIT: {
                    ctx.isRunning = false;
                    break;
                }
                case SDL_KEYDOWN: {
                    switch (event.key.keysym.sym) {
                        case SDLK_q: ctx.isRunning = false; break;                        
                        case SDLK_UP: {
                            mpv_command_string(ctx.mpv, "add volume 5");
                            mpv_command_string(ctx.mpv, "show-text \"Volume: ${volume}%\"");
                            break;
                        }
                        case SDLK_DOWN: {
                            mpv_command_string(ctx.mpv, "add volume -5");
                            mpv_command_string(ctx.mpv, "show-text \"Volume: ${volume}%\"");
                            break;
                        }
                        case SDLK_LEFTBRACKET: mpv_command_string(ctx.mpv, "add speed -0.01"); break;
                        case SDLK_RIGHTBRACKET: mpv_command_string(ctx.mpv, "add speed 0.01"); break;
                        case SDLK_c: {
                            int shown = 0;
                            mpv_get_property(ctx.mpv, "sub-visibility", MPV_FORMAT_FLAG, &shown);
                            shown = !shown;
                            mpv_set_property(ctx.mpv, "sub-visibility", MPV_FORMAT_FLAG, &shown);
                            mpv_command_string(ctx.mpv, shown ? "show-text \"Captions: on\""
                                                              : "show-text \"Captions: off\"");
                            break;
                        }
                        case SDLK_f: {
                            ctx.isFullscreen = !ctx.isFullscreen;
                            SDL_SetWindowFullscreen(ctx.window, ctx.isFullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                            SDL_ShowCursor(ctx.isFullscreen ? SDL_DISABLE : SDL_ENABLE);
                            break;
                        }
                        case SDLK_SPACE: {
                            int pauseState = 0;
                            mpv_get_property(ctx.mpv, "pause", MPV_FORMAT_FLAG, &pauseState);
                            pauseState = !pauseState;
                            mpv_set_property(ctx.mpv, "pause", MPV_FORMAT_FLAG, &pauseState);
                            break;
                        }
                        case SDLK_LEFT: {
                            mpv_command_string(ctx.mpv, "seek -5 relative exact");
                            mpv_command_string(ctx.mpv, "show-progress");
                            break;
                        }
                        case SDLK_RIGHT: {
                            mpv_command_string(ctx.mpv, "seek 5 relative exact");
                            mpv_command_string(ctx.mpv, "show-progress");
                            break;
                        }
                        case SDLK_COMMA: {
                            mpv_command_string(ctx.mpv, "seek -10 relative exact");
                            mpv_command_string(ctx.mpv, "show-progress");
                            break;
                        }
                        case SDLK_PERIOD: {
                            mpv_command_string(ctx.mpv, "seek 10 relative exact");
                            mpv_command_string(ctx.mpv, "show-progress");
                            break;
                        }
                    }
                    break;
                }
                case SDL_MOUSEBUTTONDOWN: {
                    if (event.button.button == SDL_BUTTON_LEFT && event.button.clicks == 2) {
                        ctx.isFullscreen = !ctx.isFullscreen;
                        SDL_SetWindowFullscreen(ctx.window, ctx.isFullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                        SDL_ShowCursor(ctx.isFullscreen ? SDL_DISABLE : SDL_ENABLE);
                    } else if (event.button.button == SDL_BUTTON_MIDDLE) {
                        mpv_command_string(ctx.mpv, "cycle mute");
                    } else if (event.button.button == SDL_BUTTON_RIGHT) {
                        int windowX = 0, windowY = 0;
                        SDL_GetWindowPosition(ctx.window, &windowX, &windowY);
                        BPoint screenPoint(windowX + event.button.x, windowY + event.button.y);
                        ShowMainContextMenu(screenPoint);
                    }
                    break;
                }
                case SDL_MOUSEWHEEL: {
                    if (event.wheel.y > 0) {
                        mpv_command_string(ctx.mpv, "add volume 5");
                        mpv_command_string(ctx.mpv, "show-text \"Volume: ${volume}%\"");
                    } else if (event.wheel.y < 0) {
                        mpv_command_string(ctx.mpv, "add volume -5");
                        mpv_command_string(ctx.mpv, "show-text \"Volume: ${volume}%\"");
                    }
                    break;
                }
                case SDL_DROPFILE: {
                    char* droppedFilePath = event.drop.file;
                    if (droppedFilePath != nullptr && droppedFilePath[0] != '\0') {
                        printf("[DEBUG] File received via Drag & Drop: %s\n", droppedFilePath);
                        const char* loadCmd[] = {"loadfile", droppedFilePath, nullptr};
                        mpv_command(ctx.mpv, loadCmd);
                        SDL_RaiseWindow(ctx.window);
                    }
                    SDL_free(droppedFilePath); 
                    break;
                }
                case SDL_USEREVENT: needsRender = true; break;
                case SDL_WINDOWEVENT: {
                    if (event.window.event == SDL_WINDOWEVENT_EXPOSED || 
                        event.window.event == SDL_WINDOWEVENT_RESIZED) {
                        needsRender = true;
                    }
                    break;
                }
            }
        }

        uint32_t currentTime = SDL_GetTicks();
        if (currentTime - lastTitleUpdate > 250) {
            UpdatePlayerWindowTitle(&ctx);
            lastTitleUpdate = currentTime;
        }
        
        // --- DYNAMIC RENDERING BLOCK ---
        if (needsRender && ctx.mpvRender) {
            int w, h;
            SDL_GetWindowSize(ctx.window, &w, &h);

            if (hasHardwareDriver) {
                glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);

                mpv_opengl_fbo fbo{ 0, w, h, 0 };
#ifdef HTV_VITRUVIAN   // (read back into a bitmap, whose rows run from the top)
                int flip_y = 0;
#else
                int flip_y = 1;
#endif

                mpv_render_param renderParams[] = {
                    {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
                    {MPV_RENDER_PARAM_FLIP_Y, &flip_y},
                    {MPV_RENDER_PARAM_INVALID, nullptr}
                };

                gLastFence = nullptr;
                mpv_render_context_render(ctx.mpvRender, renderParams);
                if (gLastFence != nullptr && gDeleteSync != nullptr) {
                    gDeleteSync(gLastFence);
                    gLastFence = nullptr;
                }
                SDL_GL_SwapWindow(ctx.window);
            } else {
                if (!ctx.texture || ctx.texWidth != w || ctx.texHeight != h) {
                    if (ctx.texture) SDL_DestroyTexture(ctx.texture);
                    ctx.texture = SDL_CreateTexture(
                        ctx.renderer, 
                        SDL_PIXELFORMAT_ARGB8888, 
                        SDL_TEXTUREACCESS_STREAMING, 
                        w, h
                    );
                    ctx.texWidth = w;
                    ctx.texHeight = h;
                }

                void* pixels = nullptr;
                int pitch = 0;
                
                if (SDL_LockTexture(ctx.texture, nullptr, &pixels, &pitch) == 0) {
                    int sizeParams[] = { w, h };
                    char fmtParams[] = "bgr0"; 

                    mpv_render_param renderParams[] = {
                        {MPV_RENDER_PARAM_SW_SIZE, sizeParams},
                        {MPV_RENDER_PARAM_SW_STRIDE, &pitch},
                        {MPV_RENDER_PARAM_SW_POINTER, pixels},
                        {MPV_RENDER_PARAM_SW_FORMAT, fmtParams}, 
                        {MPV_RENDER_PARAM_INVALID, nullptr}
                    };

                    mpv_render_context_render(ctx.mpvRender, renderParams);
                    SDL_UnlockTexture(ctx.texture);
                }

                SDL_RenderClear(ctx.renderer);
                SDL_RenderCopy(ctx.renderer, ctx.texture, nullptr, nullptr);
                SDL_RenderPresent(ctx.renderer);
            }
            needsRender = false; 
        }
    }

    if (gConfigWindow != nullptr) {
        if (gConfigWindow->Lock()) gConfigWindow->Quit();
        gConfigWindow = nullptr;
    }

    if (gContextMenuHandler != nullptr) {
        if (be_app->Lock()) {
            be_app->RemoveHandler(gContextMenuHandler);
            be_app->Unlock();
        }
        delete gContextMenuHandler;
        gContextMenuHandler = nullptr;
    }

    if (ctx.texture) SDL_DestroyTexture(ctx.texture);
    if (ctx.renderer) SDL_DestroyRenderer(ctx.renderer);
    if (ctx.glContext) SDL_GL_DeleteContext(ctx.glContext);

    mpv_render_context_free(ctx.mpvRender);
    mpv_destroy(ctx.mpv);
    SDL_DestroyWindow(ctx.window);
    SDL_Quit();
    curl_global_cleanup();

    return 0;
}

