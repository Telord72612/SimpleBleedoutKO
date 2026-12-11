#pragma once
//
// 2.3.0: the one function of SkyrimNet.dll's public C++ API that SBKO's settings page needs - PublicGetPluginConfigValue (API v3+).
// Declaration as in SkyrimNet's own MIT header (CppAPI/PublicAPI.h). Same binding shape as the Animation Engine's (SkyrimNetAPI.h) and
// the Captive Bridge's, both running in VR; CommonLib's REX::W32 wrappers instead of <Windows.h> (as SBKO's other module lookups).
//
// GetModuleHandle, not LoadLibrary: without SkyrimNet, SBKO never looks for it - the page stays unread and SBKO_Setting.ini is used.
// ABI: std::string comes back BY VALUE across the DLL boundary (SkyrimNet links the static runtime, SBKO /MD). It works because the STL
// ABI is one since VS2015 and every RELEASE runtime allocates from the one process heap (the Captive Bridge receives long strings this
// way). Never build SBKO Debug against a Release SkyrimNet.
//
#include <string>
#include <type_traits>

namespace SBKO::SN
{
    inline int (*PublicGetVersion)() = nullptr;

    // One value of SBKO's settings page (SkyrimNet/external/telord.simplebleedoutko/settings/SimpleBleedoutKO.yaml -> the player's
    // config/plugins/SimpleBleedoutKO/settings.yaml), by path, as a string; defaultValue when the path does not exist.
    inline std::string (*PublicGetPluginConfigValue)(const char* pluginName, const char* path, const char* defaultValue) = nullptr;

    // v3+. The whole config of a registered plugin as JSON, or "{}" when SkyrimNet has not registered it (yet).
    inline std::string (*PublicGetPluginConfig)(const char* pluginName) = nullptr;

    // Resolve the pointers. Returns SkyrimNet's API version (> 0), or 0 if SkyrimNet.dll is not loaded / too old for the page.
    inline int Bind()
    {
        const auto h = REX::W32::GetModuleHandleA("SkyrimNet.dll");
        if (!h) return 0;
        PublicGetVersion = reinterpret_cast<int (*)()>(REX::W32::GetProcAddress(h, "PublicGetVersion"));
        if (!PublicGetVersion) return 0;
        const int version = PublicGetVersion();
        if (version >= 3) {
            PublicGetPluginConfigValue =
                reinterpret_cast<std::decay_t<decltype(PublicGetPluginConfigValue)>>(REX::W32::GetProcAddress(h, "PublicGetPluginConfigValue"));
            PublicGetPluginConfig =
                reinterpret_cast<std::decay_t<decltype(PublicGetPluginConfig)>>(REX::W32::GetProcAddress(h, "PublicGetPluginConfig"));
        }
        return PublicGetPluginConfigValue ? version : 0;
    }
}
