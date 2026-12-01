// Turn StepManiaX panel auto-lights and underglow off or back on, then exit.
//
//   smxlights off [1p|2p]
//   smxlights on  [1p|2p]
//
// With no pad argument, every connected pad is changed. The previous auto-light
// mask and underglow color are stored in %LOCALAPPDATA%\smxlights so "on" can
// restore them. Panel step colors are left alone on firmware 5 and newer.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "SMX.h"

#include <fstream>
#include <string>

using namespace std;

// Exported by SMX.dll for the configuration tool. Not declared in SMX.h.
// lightData is 2 pads * 44 LEDs * 3 RGB bytes.
extern "C" __declspec(dllimport) void SMX_SetPlatformLights(const char *lightData, int lightDataSize);

static const int kStripLeds = 44;
static const int kWaitMs = 5000;
static const int kConfigFlushMs = 2000;

static void OnUpdate(int, SMXUpdateCallbackReason, void *)
{
}

static void LogCallback(const char *log)
{
    fputs(log, stderr);
}

static void PrintUsage()
{
    fprintf(stderr,
        "Usage:\n"
        "  smxlights off [1p|2p]\n"
        "  smxlights on  [1p|2p]\n"
        "\n"
        "Turn panel auto-lights and underglow off or back on, then exit.\n"
        "Omit the pad to change every connected pad. 1P is pad 0 and 2P is pad 1.\n");
}

static const char *PadName(int pad)
{
    return pad == 0 ? "1P" : "2P";
}

static string Trim(const string &text)
{
    size_t start = 0;
    while(start < text.size() && (text[start] == ' ' || text[start] == '\t' || text[start] == '\r'))
        ++start;
    size_t end = text.size();
    while(end > start && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r'))
        --end;
    return text.substr(start, end - start);
}

static bool StripIsBlack(const uint8_t rgb[3])
{
    return rgb[0] == 0 && rgb[1] == 0 && rgb[2] == 0;
}

static bool StepColorIsBlack(const uint8_t stepColor[3 * 9])
{
    for(int i = 0; i < 3 * 9; ++i)
    {
        if(stepColor[i] != 0)
            return false;
    }
    return true;
}

static bool ParseByteList(const string &text, uint8_t *out, int count)
{
    const char *cursor = text.c_str();
    for(int i = 0; i < count; ++i)
    {
        if(*cursor == 0)
            return false;
        char *end = NULL;
        unsigned long value = strtoul(cursor, &end, 10);
        if(end == cursor || value > 255)
            return false;
        out[i] = (uint8_t) value;
        if(i + 1 < count)
        {
            if(*end != ',')
                return false;
            cursor = end + 1;
        }
        else if(*end != 0)
        {
            return false;
        }
    }
    return true;
}

static string FormatByteList(const uint8_t *bytes, int count)
{
    string text;
    for(int i = 0; i < count; ++i)
    {
        if(i != 0)
            text += ",";
        char buf[8];
        sprintf(buf, "%u", bytes[i]);
        text += buf;
    }
    return text;
}

struct SavedLights
{
    bool haveMask;
    unsigned mask;
    bool haveStrip;
    uint8_t strip[3];
    bool haveStepColor;
    uint8_t stepColor[3 * 9];
    bool havePressedAnimations;
    bool usePressedAnimations;

    SavedLights()
    {
        haveMask = false;
        mask = 0xFFFF;
        haveStrip = false;
        memset(strip, 0, sizeof(strip));
        haveStepColor = false;
        memset(stepColor, 0, sizeof(stepColor));
        havePressedAnimations = false;
        usePressedAnimations = false;
    }
};

static string SanitizeSerial(const char *serial)
{
    string out;
    for(int i = 0; i < 32 && serial[i] != 0; ++i)
    {
        char c = serial[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_';
        out.push_back(ok ? c : '_');
    }
    return out;
}

// Empty string if %LOCALAPPDATA% is missing or the folder cannot be created.
static string SaveDirectory()
{
    const char *localAppData = getenv("LOCALAPPDATA");
    if(localAppData == NULL || localAppData[0] == 0)
    {
        fprintf(stderr, "LOCALAPPDATA is not set, so the previous lights cannot be saved.\n");
        return "";
    }

    string dir = string(localAppData) + "\\smxlights";
    if(!CreateDirectoryA(dir.c_str(), NULL))
    {
        DWORD err = GetLastError();
        if(err != ERROR_ALREADY_EXISTS)
        {
            fprintf(stderr, "Could not create %s (error %lu).\n", dir.c_str(), err);
            return "";
        }
    }
    return dir;
}

static string SavePathForPad(int pad, const SMXInfo &info)
{
    string dir = SaveDirectory();
    if(dir.empty())
        return "";

    string name = SanitizeSerial(info.m_Serial);
    if(name.empty())
        name = pad == 0 ? "pad0" : "pad1";
    return dir + "\\" + name + ".txt";
}

static bool SaveLights(const string &path, const SavedLights &saved)
{
    ofstream out(path.c_str(), ios::trunc);
    if(!out)
    {
        fprintf(stderr, "Could not write %s.\n", path.c_str());
        return false;
    }

    if(saved.haveMask)
        out << "autoLightPanelMask=" << saved.mask << "\n";
    if(saved.haveStrip)
        out << "platformStripColor=" << FormatByteList(saved.strip, 3) << "\n";
    if(saved.haveStepColor)
        out << "stepColor=" << FormatByteList(saved.stepColor, 3 * 9) << "\n";
    if(saved.havePressedAnimations)
        out << "usePressedAnimations=" << (saved.usePressedAnimations ? 1 : 0) << "\n";

    out.flush();
    if(!out)
    {
        fprintf(stderr, "Could not write %s.\n", path.c_str());
        return false;
    }
    return true;
}

static bool LoadLights(const string &path, SavedLights &saved, bool &missing)
{
    missing = false;
    ifstream in(path.c_str());
    if(!in)
    {
        missing = true;
        return false;
    }

    string line;
    while(getline(in, line))
    {
        line = Trim(line);
        if(line.empty() || line[0] == '#')
            continue;

        size_t eq = line.find('=');
        if(eq == string::npos)
            continue;

        string key = Trim(line.substr(0, eq));
        string value = Trim(line.substr(eq + 1));
        if(key == "autoLightPanelMask")
        {
            char *end = NULL;
            unsigned long mask = strtoul(value.c_str(), &end, 10);
            if(end == value.c_str() || *end != 0 || mask > 0xFFFF)
                continue;
            saved.haveMask = true;
            saved.mask = (unsigned) mask;
        }
        else if(key == "platformStripColor")
        {
            if(ParseByteList(value, saved.strip, 3))
                saved.haveStrip = true;
        }
        else if(key == "stepColor")
        {
            if(ParseByteList(value, saved.stepColor, 3 * 9))
                saved.haveStepColor = true;
        }
        else if(key == "usePressedAnimations")
        {
            if(value == "1")
            {
                saved.havePressedAnimations = true;
                saved.usePressedAnimations = true;
            }
            else if(value == "0")
            {
                saved.havePressedAnimations = true;
                saved.usePressedAnimations = false;
            }
        }
    }

    return saved.haveMask || saved.haveStrip || saved.haveStepColor || saved.havePressedAnimations;
}

struct PadChange
{
    bool wroteConfig;
    // When set, the live underglow strip should be pushed to this color.
    bool pushStrip;
    uint8_t strip[3];

    PadChange()
    {
        wroteConfig = false;
        pushStrip = false;
        memset(strip, 0, sizeof(strip));
    }
};

static bool FirmwarePersistsLights(const SMXInfo &info)
{
    return info.m_iFirmwareVersion >= 5;
}

static bool FirmwareHasUnderglow(const SMXInfo &info)
{
    return info.m_iFirmwareVersion >= 4;
}

// Firmware older than 5 drops autoLightPanelMask and platformStripColor on write.
// Clearing stepColor and the pressed-animation flag is what actually stays dark.
static bool PadIsAlreadyOff(const SMXInfo &info, const SMXConfig &config)
{
    if(FirmwarePersistsLights(info))
        return config.autoLightPanelMask == 0 && StripIsBlack(config.platformStripColor);

    bool animationsOff = (config.flags & PlatformFlags_AutoLightingUsePressedAnimations) == 0;
    return animationsOff && StepColorIsBlack(config.stepColor);
}

// Returns false when the pad was left unchanged because the previous colors
// could not be saved. A second off does not write the pad again.
static bool ApplyOff(int pad, const SMXInfo &info, SMXConfig &config, PadChange &change)
{
    const char *name = PadName(pad);
    bool legacy = !FirmwarePersistsLights(info);
    bool underglow = FirmwareHasUnderglow(info);
    bool alreadyOff = PadIsAlreadyOff(info, config);

    if(!alreadyOff)
    {
        string path = SavePathForPad(pad, info);
        if(path.empty())
            return false;

        SavedLights saved;
        saved.haveMask = true;
        saved.mask = config.autoLightPanelMask;
        if(!legacy)
        {
            saved.haveStrip = true;
            memcpy(saved.strip, config.platformStripColor, 3);
        }
        else
        {
            saved.haveStepColor = true;
            memcpy(saved.stepColor, config.stepColor, sizeof(saved.stepColor));
            saved.havePressedAnimations = true;
            saved.usePressedAnimations = (config.flags & PlatformFlags_AutoLightingUsePressedAnimations) != 0;
        }

        if(!SaveLights(path, saved))
            return false;
        printf("%s: saved lights to %s\n", name, path.c_str());

        config.autoLightPanelMask = 0;
        if(!legacy)
            memset(config.platformStripColor, 0, sizeof(config.platformStripColor));
        else
        {
            memset(config.stepColor, 0, sizeof(config.stepColor));
            config.flags = (uint8_t) (config.flags & ~PlatformFlags_AutoLightingUsePressedAnimations);
        }

        SMX_SetConfig(pad, &config);
        change.wroteConfig = true;
    }
    else
    {
        printf("%s: already off, kept the saved colors\n", name);
    }

    if(underglow)
    {
        change.pushStrip = true;
        memset(change.strip, 0, sizeof(change.strip));
        if(!alreadyOff && legacy)
            printf("%s: firmware %u underglow was turned off and may come back after a reboot\n",
                name, info.m_iFirmwareVersion);
        else if(!alreadyOff)
            printf("%s: panel auto-lights and underglow off\n", name);
    }
    else if(!alreadyOff)
    {
        printf("%s: panel auto-lights off (no underglow on firmware %u)\n",
            name, info.m_iFirmwareVersion);
    }
    return true;
}

static bool ApplyOn(int pad, const SMXInfo &info, SMXConfig &config, PadChange &change)
{
    const char *name = PadName(pad);
    bool missing = false;
    string path = SavePathForPad(pad, info);
    if(path.empty())
        return false;

    SavedLights saved;
    if(!LoadLights(path, saved, missing))
    {
        if(missing)
            printf("%s: no saved lights state; pad left unchanged\n", name);
        else
            fprintf(stderr, "%s: could not read %s; pad left unchanged\n", name, path.c_str());
        return false;
    }

    bool legacy = !FirmwarePersistsLights(info);
    bool underglow = FirmwareHasUnderglow(info);

    if(saved.haveMask)
        config.autoLightPanelMask = (uint16_t) saved.mask;
    if(!legacy && saved.haveStrip)
        memcpy(config.platformStripColor, saved.strip, 3);
    if(legacy && saved.haveStepColor)
        memcpy(config.stepColor, saved.stepColor, sizeof(config.stepColor));
    if(legacy && saved.havePressedAnimations)
    {
        if(saved.usePressedAnimations)
            config.flags = (uint8_t) (config.flags | PlatformFlags_AutoLightingUsePressedAnimations);
        else
            config.flags = (uint8_t) (config.flags & ~PlatformFlags_AutoLightingUsePressedAnimations);
    }

    SMX_SetConfig(pad, &config);
    change.wroteConfig = true;

    if(underglow && saved.haveStrip)
    {
        change.pushStrip = true;
        memcpy(change.strip, saved.strip, 3);
    }

    if(legacy)
    {
        printf("%s: restored panel lights on firmware %u\n", name, info.m_iFirmwareVersion);
        if(underglow && !saved.haveStrip)
            printf("%s: underglow color was not saved and may come back after a reboot\n", name);
    }
    else if(saved.haveStrip)
    {
        printf("%s: restored auto-light mask %u and underglow %u,%u,%u\n",
            name, saved.haveMask ? saved.mask : config.autoLightPanelMask,
            saved.strip[0], saved.strip[1], saved.strip[2]);
    }
    else
    {
        printf("%s: restored auto-light mask %u\n",
            name, saved.haveMask ? saved.mask : config.autoLightPanelMask);
    }
    return true;
}

// Fill one pad's half of the strip buffer. Pads we did not change keep the
// color already stored in their configuration.
static bool StripColorForPad(int pad, const bool targeted[2], const PadChange changes[2], uint8_t rgb[3], bool &unknown)
{
    unknown = false;
    memset(rgb, 0, 3);

    SMXInfo info;
    memset(&info, 0, sizeof(info));
    SMX_GetInfo(pad, &info);
    if(!info.m_bConnected || !FirmwareHasUnderglow(info))
        return false;

    if(targeted[pad] && changes[pad].pushStrip)
    {
        memcpy(rgb, changes[pad].strip, 3);
        return true;
    }

    // Firmware 5+ stores the strip color. Older firmware leaves this field unset.
    if(!FirmwarePersistsLights(info))
    {
        unknown = true;
        return false;
    }

    SMXConfig config;
    memset(&config, 0, sizeof(config));
    if(!SMX_GetConfig(pad, &config))
    {
        unknown = true;
        return false;
    }

    memcpy(rgb, config.platformStripColor, 3);
    return true;
}

static bool PushStrip(const bool targeted[2], const PadChange changes[2])
{
    bool anyPush = false;
    for(int pad = 0; pad < 2; ++pad)
    {
        if(targeted[pad] && changes[pad].pushStrip)
            anyPush = true;
    }
    if(!anyPush)
        return false;

    char lightData[2 * kStripLeds * 3];
    memset(lightData, 0, sizeof(lightData));

    for(int pad = 0; pad < 2; ++pad)
    {
        uint8_t rgb[3];
        bool unknown = false;
        StripColorForPad(pad, targeted, changes, rgb, unknown);
        if(unknown)
        {
            printf("Left the underglow strip unchanged so the other pad's color is preserved.\n");
            return false;
        }
        for(int led = 0; led < kStripLeds; ++led)
        {
            char *dest = lightData + (pad * kStripLeds + led) * 3;
            dest[0] = (char) rgb[0];
            dest[1] = (char) rgb[1];
            dest[2] = (char) rgb[2];
        }
    }

    SMX_SetPlatformLights(lightData, (int) sizeof(lightData));
    return true;
}

static bool WaitForPads(const bool wantSpecific[2], bool ready[2])
{
    bool anySpecific = wantSpecific[0] || wantSpecific[1];
    ULONGLONG start = GetTickCount64();

    for(;;)
    {
        for(int pad = 0; pad < 2; ++pad)
        {
            SMXInfo info;
            memset(&info, 0, sizeof(info));
            SMXConfig config;
            memset(&config, 0, sizeof(config));
            SMX_GetInfo(pad, &info);
            ready[pad] = info.m_bConnected && SMX_GetConfig(pad, &config);
        }

        if(anySpecific)
        {
            if((!wantSpecific[0] || ready[0]) && (!wantSpecific[1] || ready[1]))
                return true;
        }
        else if(ready[0] && ready[1])
        {
            return true;
        }

        if(GetTickCount64() - start >= kWaitMs)
            return !anySpecific && (ready[0] || ready[1]);

        Sleep(50);
    }
}

int main(int argc, char **argv)
{
    if(argc < 2 || argc > 3)
    {
        PrintUsage();
        return 1;
    }

    bool turnOff;
    if(_stricmp(argv[1], "off") == 0)
        turnOff = true;
    else if(_stricmp(argv[1], "on") == 0)
        turnOff = false;
    else
    {
        PrintUsage();
        return 1;
    }

    bool wantSpecific[2] = { false, false };
    if(argc == 3)
    {
        if(_stricmp(argv[2], "1p") == 0)
            wantSpecific[0] = true;
        else if(_stricmp(argv[2], "2p") == 0)
            wantSpecific[1] = true;
        else
        {
            PrintUsage();
            return 1;
        }
    }

    SMX_SetLogCallback(LogCallback);
    SMX_Start(OnUpdate, NULL);

    bool ready[2] = { false, false };
    if(!WaitForPads(wantSpecific, ready))
    {
        if(wantSpecific[0] || wantSpecific[1])
        {
            for(int pad = 0; pad < 2; ++pad)
            {
                if(wantSpecific[pad] && !ready[pad])
                    fprintf(stderr, "%s: not connected\n", PadName(pad));
            }
        }
        else
        {
            fprintf(stderr, "No pads connected.\n");
        }
        SMX_Stop();
        return 1;
    }

    bool targeted[2];
    if(wantSpecific[0] || wantSpecific[1])
    {
        targeted[0] = wantSpecific[0];
        targeted[1] = wantSpecific[1];
    }
    else
    {
        targeted[0] = ready[0];
        targeted[1] = ready[1];
    }

    bool failed = false;
    bool wroteConfig = false;
    PadChange changes[2];

    for(int pad = 0; pad < 2; ++pad)
    {
        if(!targeted[pad])
            continue;
        if(!ready[pad])
        {
            fprintf(stderr, "%s: not connected\n", PadName(pad));
            failed = true;
            continue;
        }

        SMXInfo info;
        memset(&info, 0, sizeof(info));
        SMXConfig config;
        memset(&config, 0, sizeof(config));
        SMX_GetInfo(pad, &info);
        if(!info.m_bConnected || !SMX_GetConfig(pad, &config))
        {
            fprintf(stderr, "%s: configuration is not available\n", PadName(pad));
            failed = true;
            continue;
        }

        if(turnOff)
        {
            if(!ApplyOff(pad, info, config, changes[pad]))
                failed = true;
        }
        else if(!ApplyOn(pad, info, config, changes[pad]))
            failed = true;

        if(changes[pad].wroteConfig)
            wroteConfig = true;
    }

    bool pushedStrip = PushStrip(targeted, changes);
    if(wroteConfig || pushedStrip)
    {
        SMX_ReenableAutoLights();
        if(wroteConfig)
        {
            printf("Waiting for the pad to store the change...\n");
            Sleep(kConfigFlushMs);
        }
        else
        {
            // The strip command is queued on the SDK thread. Give it time to send.
            Sleep(500);
        }
    }

    SMX_Stop();
    return failed ? 1 : 0;
}
