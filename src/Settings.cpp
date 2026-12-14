#include "PCH.h"
#include "Settings.h"
#include "SkyrimNetConfig.h"   // 2.3.0: the SkyrimNet settings page

#include <optional>

// The hand ini parser - shape copied from the SkyrimNetMouthBridge plugin:
// strip ;# comments, `key = value`, case-insensitive keys, unknown keys warned, a bad value keeps the earlier value. Sections
// are tracked only so each logged line says where the key sat; a key is accepted in any section (the names are unique).
namespace SBKO::Settings
{
    namespace
    {
        Values g_values;
        // 2.3.0: what Get() returns - g_values until the SkyrimNet page publishes its first snapshot. A published snapshot is
        // IMMUTABLE and never freed (g_kept), so a caller holding `const auto& cfg = Get()` across a lock or a VM call stays valid.
        std::atomic<const Values*>               g_cur{ &g_values };
        Values                                   g_ini;          // the ini files' result (Load) - the base every page read starts from
        bool                                     g_iniChanceKO = true;   // bChanceKO BEFORE Load's "no ordinary NPC" rule (the page may turn them on)
        bool                                     g_pageSeen    = false;  // SkyrimNet has registered the page (its values can be read)
        bool                                     g_notReadyLogged = false;
        std::vector<std::unique_ptr<const Values>> g_kept;       // every published snapshot (tiny; only a CHANGED page publishes)
        std::mutex                               g_pageMtx;      // one page read at a time
        std::string                              g_lastPageSig;  // the page's values at the last read (nothing changed = nothing done)
        int                                      g_snApi = 0;    // SkyrimNet's API version (0 = no page: SkyrimNet missing or too old)

        std::string Trim(const std::string& s)
        {
            const auto b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return {};
            const auto e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        }

        std::string Lower(std::string s)
        {
            for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        bool ParseBool(const std::string& v)
        {
            if (_stricmp(v.c_str(), "true") == 0) return true;
            if (_stricmp(v.c_str(), "false") == 0) return false;
            return std::stoi(v) != 0;
        }

        // Input sanity only (not gameplay limits): a value that cannot work is raised to the smallest that can, and the
        // log says so. Nothing is capped from above.
        float AtLeast(const char* a_key, float a_value, float a_min)
        {
            if (a_value >= a_min) return a_value;
            logger::warn("[ini] {} = {} cannot work - raised to {}", a_key, a_value, a_min);
            return a_min;
        }
        int AtLeast(const char* a_key, int a_value, int a_min)
        {
            if (a_value >= a_min) return a_value;
            logger::warn("[ini] {} = {} cannot work - raised to {}", a_key, a_value, a_min);
            return a_min;
        }

        // u6g: "a, b , c" -> {"a","b","c"} (each trimmed; empty pieces dropped; a repeated name - case-insensitive - kept once)
        std::vector<std::string> SplitList(const std::string& a_val)
        {
            std::vector<std::string> out;
            std::size_t              start = 0;
            while (start <= a_val.size()) {
                const auto        comma = a_val.find(',', start);
                const std::string piece = Trim(a_val.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
                if (!piece.empty() &&
                    std::none_of(out.begin(), out.end(), [&](const std::string& s) { return _stricmp(s.c_str(), piece.c_str()) == 0; }))
                    out.push_back(piece);
                if (comma == std::string::npos) break;
                start = comma + 1;
            }
            return out;
        }

        std::string JoinList(const std::vector<std::string>& a_list)
        {
            std::string s;
            for (const auto& n : a_list) s += (s.empty() ? "" : ", ") + n;
            return s;
        }
    }

    const Values& Get() noexcept { return *g_cur.load(std::memory_order_acquire); }

    namespace
    {
        enum class Applied : std::uint8_t
        {
            kOk,         // the key is known and its value was taken
            kUnknown,    // no such key
            kRejected,   // a known key whose value cannot work - its own line said why; the earlier value stays
        };

        // One `key = value` onto v. The names are unique, so a key works in any section. Throws on a value that does not parse
        // (the caller logs it and keeps the earlier value).
        Applied ApplyKey(Values& v, const std::string& key, const std::string& val, const std::string& section)
        {
            const auto is = [&](const char* k) { return _stricmp(key.c_str(), k) == 0; };
                    // 2.1.0 [WhoGetsKnockedOut]
                    if (is("bKnockOutFollowers"))        v.koFollowers        = ParseBool(val);
                    else if (is("bKnockOutProtected"))   v.koProtected        = ParseBool(val);
                    else if (is("bKnockOutNormalNPCs"))  v.koNormal           = ParseBool(val);
                    else if (is("fWakeNarrationCooldownSeconds"))   // 2.2.0: real seconds, 0 = none
                        v.wakeNarrationCooldown = AtLeast("fWakeNarrationCooldownSeconds", std::stof(val), 0.0f);
                    else if (is("fWakeNarrationAsEvent")) {   // 2.2.0: a SHARE, 0 to 1
                        const float s = std::stof(val);
                        if (s < 0.0f || s > 1.0f) {
                            logger::warn("[ini] [{}] fWakeNarrationAsEvent = {} is not between 0 and 1 (0 = out loud, 1 = quiet, 0.2 = 1 in 5) - kept "
                                         "the earlier value", section, val);
                            return Applied::kRejected;
                        }
                        v.wakeNarrationEvent = s;
                    }
                    else if (is("fWakeQuietPercent")) {   // 2.3.0: the same share as a PERCENT (0 = all out loud, 100 = all quiet); the old key still read
                        const float s = std::stof(val);
                        if (s < 0.0f || s > 100.0f) {
                            logger::warn("[ini] [{}] fWakeQuietPercent = {} is not between 0 and 100 (0 = out loud, 100 = quiet, 20 = 1 in 5) - kept "
                                         "the earlier value", section, val);
                            return Applied::kRejected;
                        }
                        v.wakeNarrationEvent = s / 100.0f;
                    }
                    else if (is("fKnockOutChanceFollowers") || is("fKnockOutChanceProtected") || is("fFollowerDeathChance")) {   // 2.2.0: a PERCENT, 0-100
                        const float p = std::stof(val);
                        if (p < 0.0f || p > 100.0f) {
                            logger::warn("[ini] [{}] {} = {} is not a percent from 0 to 100 - kept the earlier value", section, key, val);
                            return Applied::kRejected;
                        }
                        if (p > 0.0f && p < 1.0f)
                            logger::warn("[ini] [{}] {} = {} looks like a fraction - this key is a PERCENT (50 = 50 %); it is taken as {} %",
                                         section, key, val, val);
                        (is("fKnockOutChanceFollowers")   ? v.koChanceFollowers
                         : is("fKnockOutChanceProtected") ? v.koChanceProtected
                                                          : v.deathChanceFollowers) = p;
                    }
                    else if (is("bLootKnockedOut"))      v.lootKnockedOut     = ParseBool(val);
                    else if (is("bKnockedOutFollowersWait")) v.koFollowersWait = ParseBool(val);   // 2.2.1
                    else if (is("fWakeHealthFraction"))   v.wakeHealthFraction = AtLeast("fWakeHealthFraction", std::stof(val), 0.0f);
                    else if (is("iGraceChecks"))     v.graceChecks        = AtLeast("iGraceChecks", std::stoi(val), 0);
                    else if (is("fRecoverMinHours")) v.recoverMinHours    = AtLeast("fRecoverMinHours", std::stof(val), 0.0f);
                    else if (is("fRecoverMaxHours")) v.recoverMaxHours    = AtLeast("fRecoverMaxHours", std::stof(val), 0.0f);
                    else if (is("fCheckSeconds"))    v.checkSeconds       = AtLeast("fCheckSeconds", std::stof(val), 0.1f);
                    else if (is("fStageSeconds"))    v.stageSeconds       = AtLeast("fStageSeconds", std::stof(val), 0.0f);
                    else if (is("fBleedoutGraceSeconds")) v.bleedoutGraceSeconds = AtLeast("fBleedoutGraceSeconds", std::stof(val), 0.0f);
                    else if (is("fEssentialNonCombatHealRateBonus")) v.essentialRegenBonus = std::stof(val);   // < 0 = not touched
                    else if (is("fEssentialHealthPercentReGain")) v.essentialLethalHitHealth = std::stof(val);   // u2f; < 0 = not touched
                    else if (is("iCombatEndRefill")) {
                        const int m = std::stoi(val);
                        if (m < 0 || m > 2) {
                            logger::warn("[ini] [{}] iCombatEndRefill = {} is not 0, 1 or 2 - kept {}", section, val,
                                         v.combatEndRefill);
                            return Applied::kRejected;
                        }
                        v.combatEndRefill = m;
                    }
                    else if (is("bNotify"))          v.notify             = ParseBool(val);
                    else if (is("bVerboseChecks"))   v.verboseChecks      = ParseBool(val);
                    else if (is("fUnconsciousHealthFraction"))
                        v.unconsciousHealthFraction = AtLeast("fUnconsciousHealthFraction", std::stof(val), 0.01f);
                    else if (is("bSeverActionsGuard"))  v.severActionsGuard  = ParseBool(val);
                    else if (is("bPotionsOff"))         v.potionsOff         = ParseBool(val);
                    else if (is("bLogEffects"))         v.logEffects         = ParseBool(val);
                    else if (is("bLogFootsteps"))       v.logFootsteps       = ParseBool(val);
                    else if (is("bRepairWalkingGraph")) v.repairWalkingGraph = ParseBool(val);
                    else if (is("bHealWake"))           v.healWake           = ParseBool(val);
                    // U6 [HeadHit]
                    else if (is("bHeadHit"))              v.headHit               = ParseBool(val);
                    else if (is("bHeadHitBash"))          v.headHitBash           = ParseBool(val);
                    else if (is("bHeadHitBlunt"))         v.headHitBlunt          = ParseBool(val);
                    else if (is("bHeadHitSneak"))         v.headHitSneak          = ParseBool(val);
                    else if (is("bHeadHitLowHealth"))     v.headHitLowHealth      = ParseBool(val);
                    else if (is("fHeadHitHealthThreshold"))
                        v.headHitHealthThreshold = AtLeast("fHeadHitHealthThreshold", std::stof(val), 0.0f);
                    else if (is("bHeadHitHelmetProtects")) v.headHitHelmetProtects = ParseBool(val);
                    else if (is("sHelmetIgnorePlugins"))  v.helmetIgnorePlugins   = SplitList(val);   // u6g
                    else if (is("bHeadHitFollowers"))     v.headHitFollowers      = ParseBool(val);
                    else if (is("bLogHeadHits"))          v.logHeadHits           = ParseBool(val);
                    // u6b (U5) [ChanceKO]
                    else if (is("bChanceKO"))             v.chanceKO              = ParseBool(val);
                    else if (is("fChanceKOHealthBelow"))
                        v.chanceKOHealthBelow = AtLeast("fChanceKOHealthBelow", std::stof(val), 0.0f);
                    else if (is("bChanceKOCreatureHits")) v.chanceKOCreatureHits  = ParseBool(val);
                    else if (is("bLogChanceKO"))          v.logChanceKO           = ParseBool(val);
                    else if (is("fChanceKOHelmetOn"))     v.chanceKOHelmetOn      = std::stof(val);
                    else if (is("fChanceKOHelmetOff"))    v.chanceKOHelmetOff     = std::stof(val);
                    else if (is("fChanceKOFeetHeavy"))    v.chanceKOFeetHeavy     = std::stof(val);
                    else if (is("fChanceKOFeetLight"))    v.chanceKOFeetLight     = std::stof(val);
                    else if (is("fChanceKOFeetNone"))     v.chanceKOFeetNone      = std::stof(val);
                    else if (is("fChanceKOHandsHeavy"))   v.chanceKOHandsHeavy    = std::stof(val);
                    else if (is("fChanceKOHandsLight"))   v.chanceKOHandsLight    = std::stof(val);
                    else if (is("fChanceKOHandsNone"))    v.chanceKOHandsNone     = std::stof(val);
                    else if (is("fChanceKOBodyHeavy"))    v.chanceKOBodyHeavy     = std::stof(val);
                    else if (is("fChanceKOBodyLight"))    v.chanceKOBodyLight     = std::stof(val);
                    else if (is("fChanceKOBodyClothes"))  v.chanceKOBodyClothes   = std::stof(val);
                    else if (is("fChanceKOPointsPerLevel")) v.chanceKOPointsPerLevel = std::stof(val);
                    else if (is("fChanceKOLevelMax"))
                        v.chanceKOLevelMax = AtLeast("fChanceKOLevelMax", std::stof(val), 0.0f);
                    else if (is("fChanceKODamageMax"))    v.chanceKODamageMax     = std::stof(val);
                    // u6c [Sleep]
                    else if (is("bSleep"))                v.sleep                 = ParseBool(val);
                    else if (is("bSleepFollowers"))       v.sleepFollowers        = ParseBool(val);
                    else if (is("bLogSleep"))             v.logSleep              = ParseBool(val);
                    // u6f [Sleep]
                    else if (is("bSleepWakeOnHit"))       v.sleepWakeOnHit        = ParseBool(val);
                    else if (is("bSleepWakeOnTalk"))      v.sleepWakeOnTalk       = ParseBool(val);
                    // u7a [FDC] (U4)
                    else if (is("bFdcRerollOnHit"))       v.fdcRerollOnHit        = ParseBool(val);
                    else if (is("bFdcRerollPlayerHits"))  v.fdcRerollPlayerHits   = ParseBool(val);
                    else if (is("bFdcRerollDeathOnly"))   v.fdcRerollDeathOnly    = ParseBool(val);
                    else if (is("bLogFdcReroll"))         v.logFdcReroll          = ParseBool(val);
                    // u7a [TakeOver] (U7)
                    else if (is("bTakeOver"))             v.takeOver              = ParseBool(val);
                    else if (is("bLogTakeOver"))          v.logTakeOver           = ParseBool(val);
                    // u7a [Woken] (M2)
                    else if (is("bWokenNarration"))       v.wokenNarration        = ParseBool(val);
                    else if (is("bWokenOnTalk"))          v.wokenOnTalk           = ParseBool(val);
                    else if (is("bWokenOnDomWake"))       v.wokenOnDomWake        = ParseBool(val);
                    else if (is("iWokenTalkMode")) {
                        const int m = std::stoi(val);
                        if (m < 0 || m > 1) {
                            logger::warn("[ini] [{}] iWokenTalkMode = {} is not 0 or 1 - kept {}", section, val, v.wokenTalkMode);
                            return Applied::kRejected;
                        }
                        v.wokenTalkMode = m;
                    }
                    else if (is("bLogWoken"))             v.logWoken              = ParseBool(val);
                    else if (is("bLogWokenProbe"))        v.logWokenProbe         = ParseBool(val);
                    // m34 [Marks] (build 3)
                    else if (is("bMarks"))                v.marks                 = ParseBool(val);
                    else if (is("bMarkPlayer"))           v.markPlayer            = ParseBool(val);
                    else if (is("bBeastFaceMarks"))       v.beastFaceMarks        = ParseBool(val);
                    else if (is("bWristAnkleBands"))      v.wristAnkleBands       = ParseBool(val);
                    else if (is("bFaceLayers"))           v.faceLayers            = ParseBool(val);
                    else if (is("bStandIns"))             v.standIns              = ParseBool(val);
                    else if (is("iFaceFirst"))            v.faceFirst             = AtLeast("iFaceFirst", std::stoi(val), 0);
                    else if (is("iFaceLast"))             v.faceLast              = AtLeast("iFaceLast", std::stoi(val), 0);
                    else if (is("iBodyFirst"))            v.bodyFirst             = AtLeast("iBodyFirst", std::stoi(val), 0);
                    else if (is("iBodyLast"))             v.bodyLast              = AtLeast("iBodyLast", std::stoi(val), 0);
                    else if (is("iHandsSlot"))            v.handsSlot             = AtLeast("iHandsSlot", std::stoi(val), 0);
                    else if (is("iFeetSlot"))             v.feetSlot              = AtLeast("iFeetSlot", std::stoi(val), 0);
                    else if (is("iChokeSlot"))            v.chokeSlot             = AtLeast("iChokeSlot", std::stoi(val), 0);
                    else if (is("sStageAlphas")) {
                        const auto parts = SplitList(val);
                        if (parts.size() != 3) {
                            logger::warn("[ini] [{}] sStageAlphas = {} is not three numbers (light, medium, severe) - kept the earlier value", section, val);
                            return Applied::kRejected;
                        }
                        float a[3] = {};
                        for (int i = 0; i < 3; ++i) a[i] = AtLeast("sStageAlphas", std::stof(parts[i]), 0.0f);
                        for (int i = 0; i < 3; ++i) v.stageAlphas[i] = a[i];
                    }
                    else if (is("fAlphaFloor"))           v.alphaFloor            = AtLeast("fAlphaFloor", std::stof(val), 0.0f);
                    else if (is("fAlphaScale"))           v.alphaScale            = AtLeast("fAlphaScale", std::stof(val), 0.0f);
                    else if (is("bChokeMark"))            v.chokeMark             = ParseBool(val);
                    else if (is("sChokeSteps")) {
                        const auto parts = SplitList(val);
                        if (parts.size() != 2) {
                            logger::warn("[ini] [{}] sChokeSteps = {} is not two numbers of seconds - kept the earlier value", section, val);
                            return Applied::kRejected;
                        }
                        const float s0 = AtLeast("sChokeSteps", std::stof(parts[0]), 0.0f);
                        const float s1 = AtLeast("sChokeSteps", std::stof(parts[1]), s0);
                        v.chokeSteps[0] = s0;
                        v.chokeSteps[1] = s1;
                    }
                    else if (is("fChokeHoursPerStep"))    v.chokeHoursPerStep     = AtLeast("fChokeHoursPerStep", std::stof(val), 0.0f);
                    else if (is("fChokeHealShare"))       v.chokeHealShare        = AtLeast("fChokeHealShare", std::stof(val), 0.0f);
                    else if (is("bChokeMarkBeforePassout")) v.chokeMarkBeforePassout = ParseBool(val);
                    else if (is("fChokePassoutSeconds"))  v.chokePassoutSeconds   = AtLeast("fChokePassoutSeconds", std::stof(val), 0.1f);
                    else if (is("sMarksFile"))            v.marksFile             = val;
                    else if (is("bLogMarks"))             v.logMarks              = ParseBool(val);
                    else if (is("bPerfMarks"))            v.perfMarks             = ParseBool(val);
                    else
                        return Applied::kUnknown;
            return Applied::kOk;
        }

        // 2.1.0: SBKO_Setting.ini - the everyday options under friendly names. Each maps onto the key SimpleBleedoutKO.ini uses;
        // a percent key is divided by 100 in double (15 -> "0.15", which reads back as exactly the built-in 0.15f). Every canonical key and the new [WhoGetsKnockedOut] keys work there too.
        struct UserKey
        {
            const char* name;
            const char* canonical;
            double      divisor;   // 100 = a percent key (15 -> 0.15), 1 = taken as written
        };
        constexpr UserKey kUserKeys[] = {
            { "fNormalNPCKnockOutHealthPercent", "fChanceKOHealthBelow", 100.0 },
            { "fRegenRate", "fEssentialNonCombatHealRateBonus", 1.0 },
            { "iBlockCombatEndHeal", "iCombatEndRefill", 1.0 },
            { "bHealWakes", "bHealWake", 1.0 },
            { "fWakeHealthPercent", "fWakeHealthFraction", 100.0 },
            { "fWakeAfterHoursMin", "fRecoverMinHours", 1.0 },
            { "fWakeAfterHoursMax", "fRecoverMaxHours", 1.0 },
            { "bNotifications", "bNotify", 1.0 },
            { "bHitKnockOut", "bHeadHit", 1.0 },
            { "bBashKnockOut", "bHeadHitBash", 1.0 },
            { "bBluntKnockOut", "bHeadHitBlunt", 1.0 },
            { "bSneakKnockOut", "bHeadHitSneak", 1.0 },
            { "bLowHealthKnockOut", "bHeadHitLowHealth", 1.0 },
            { "fLowHealthKnockOutPercent", "fHeadHitHealthThreshold", 100.0 },
            { "bHelmetProtects", "bHeadHitHelmetProtects", 1.0 },
            { "bHitKnockOutFollowers", "bHeadHitFollowers", 1.0 },
            { "bSleepSpell", "bSleep", 1.0 },
            { "bSleepSpellFollowers", "bSleepFollowers", 1.0 },
            { "bSkinMarks", "bMarks", 1.0 },
            { "bSkinMarksOnPlayer", "bMarkPlayer", 1.0 },
            { "bWokenToTalk", "bWokenNarration", 1.0 },
        };

        struct Source
        {
            std::string file;    // the file that set the key last
            std::string value;   // the value it set (after a percent conversion)
        };
        using ReadFrom = std::unordered_map<std::string, Source>;   // lower-case canonical key -> where its value came from

        // two ini values mean the same: both numbers and equal (6 = 6.0), else the same comma list (case-insensitive, spaces ignored)
        bool SameValue(const std::string& a_x, const std::string& a_y)
        {
            try {
                std::size_t  ix = 0, iy = 0;
                const double dx = std::stod(a_x, &ix);
                const double dy = std::stod(a_y, &iy);
                if (ix == a_x.size() && iy == a_y.size()) return std::fabs(dx - dy) <= 1e-6 * (std::max)(1.0, std::fabs(dx));
            } catch (...) {
            }
            return Lower(JoinList(SplitList(a_x))) == Lower(JoinList(SplitList(a_y)));
        }

        // One ini file onto v (a later file's value replaces an earlier one). Missing file = nothing read.
        void ReadFile(const std::filesystem::path& a_path, bool a_userFile, Values& v, ReadFrom& a_readFrom)
        {
            const std::string file = a_path.filename().string();
            std::ifstream     in(a_path);
            if (!in) {
                logger::info("[ini] no {} - nothing read from it", a_path.generic_string());
                return;
            }
            logger::info("[ini] reading {}", a_path.generic_string());
            std::string line;
            std::string section = "(none)";
            int         n       = 0;
            while (std::getline(in, line)) {
                if (const auto c = line.find_first_of(";#"); c != std::string::npos) line.erase(c);
                const std::string t = Trim(line);
                if (t.empty()) continue;
                if (t.front() == '[') {
                    const auto close = t.find(']');
                    section          = close == std::string::npos ? t.substr(1) : t.substr(1, close - 1);
                    continue;
                }
                const auto eq = t.find('=');
                if (eq == std::string::npos) {
                    logger::warn("[ini] {} [{}] line '{}' has no '=' - ignored", file, section, t);
                    continue;
                }
                const std::string shown = Trim(t.substr(0, eq));
                const std::string val   = Trim(t.substr(eq + 1));
                if (shown.empty()) continue;
                std::string key   = shown;
                double      divisor = 1.0;
                if (a_userFile) {
                    for (const auto& u : kUserKeys) {
                        if (_stricmp(shown.c_str(), u.name) == 0) {
                            key   = u.canonical;
                            divisor = u.divisor;
                            break;
                        }
                    }
                }
                // 2.1.0 (an upgrade from 2.0.0): the everyday file REPLACING a different value an older SimpleBleedoutKO.ini set is said once
                auto noteReplace = [&](const std::string& a_use) {
                    if (!a_userFile) return;
                    const auto it = a_readFrom.find(Lower(key));
                    if (it != a_readFrom.end() && it->second.file != file && !SameValue(it->second.value, a_use))
                        logger::warn("[ini] {} [{}] {} = {} replaces {}'s {} = {} - the everyday options live in {} now (its values win)",
                                     file, section, shown, a_use, it->second.file, key, it->second.value, file);
                };
                if (val.empty() && _stricmp(key.c_str(), "sHelmetIgnorePlugins") == 0) {   // u6g: empty = a real value (no plugin)
                    v.helmetIgnorePlugins.clear();
                    ++n;
                    noteReplace("");
                    a_readFrom[Lower(key)] = Source{ file, "" };
                    logger::info("[ini] {} [{}] {} = (empty) (read) - no plugin is ignored", file, section, shown);
                    continue;
                }
                if (val.empty()) {
                    logger::warn("[ini] {} [{}] {} has no value - kept the earlier value", file, section, shown);
                    continue;
                }
                try {
                    std::string use = val;
                    if (divisor != 1.0) {
                        const double d = std::stod(val);
                        if (d > 0.0 && d < 1.0)
                            logger::warn("[ini] {} [{}] {} = {} looks like a fraction - this key is a PERCENT (25 = 25 %); it is taken as {} %",
                                         file, section, shown, val, val);
                        use = std::format("{}", d / divisor);
                    }
                    const Applied r = ApplyKey(v, key, use, section);
                    if (r == Applied::kUnknown) {
                        logger::warn("[ini] {} [{}] unknown key '{}' ignored", file, section, shown);
                        continue;
                    }
                    if (r == Applied::kRejected) continue;
                    ++n;
                    noteReplace(use);
                    a_readFrom[Lower(key)] = Source{ file, use };
                    if (_stricmp(shown.c_str(), key.c_str()) != 0)
                        logger::info("[ini] {} [{}] {} = {} (read) = {} {}", file, section, shown, val, key, use);
                    else
                        logger::info("[ini] {} [{}] {} = {} (read)", file, section, key, val);
                } catch (...) {
                    logger::warn("[ini] {} [{}] bad value for '{}': '{}' - kept the earlier value", file, section, shown, val);
                }
            }
            logger::info("[ini] {}: {} value(s) read", file, n);
        }
    }

    void Load()
    {
        Values   v;   // the built-in defaults
        ReadFrom readFrom;
        // Relative to the game's working directory; MO2's VFS maps Data/ as usual. The everyday file last: its values win.
        ReadFile("Data/SKSE/Plugins/SimpleBleedoutKO.ini", false, v, readFrom);
        ReadFile("Data/SKSE/Plugins/SBKO_Setting.ini", true, v, readFrom);
        g_iniChanceKO = v.chanceKO;   // 2.3.0: before the rule below - every page read starts from it
        if (!v.koNormal && v.chanceKO) {
            v.chanceKO = false;
            logger::info("[ini] bKnockOutNormalNPCs 0 -> bChanceKO 0 as well: an ordinary NPC is never knocked out (no roll, and her "
                         "bleedout does not knock her out either)");
        }
        if (v.recoverMaxHours < v.recoverMinHours)
            logger::warn("[ini] fRecoverMaxHours {} is below fRecoverMinHours {} - the timer will always be {} game hours "
                         "(v10's rule: max <= min -> min)",
                         v.recoverMaxHours, v.recoverMinHours, v.recoverMinHours);

        // m34c: the [Marks] slot bands must make sense TOGETHER - each in order (first <= last), every slot
        // 0..127 (the co-save keeps a slot in one signed byte), and the choke slot outside the IE face band (both are Face slots: an
        // overlap lets the face marks take the choke's slot). Any violation = a warning and ALL the slot keys back to their defaults.
        {
            const Values d;
            const bool   inRange = v.faceFirst <= 127 && v.faceLast <= 127 && v.bodyFirst <= 127 && v.bodyLast <= 127 && v.handsSlot <= 127 &&
                                 v.feetSlot <= 127 && v.chokeSlot <= 127;
            const bool   ordered = v.faceFirst <= v.faceLast && v.bodyFirst <= v.bodyLast;
            const bool   apart   = v.chokeSlot < v.faceFirst || v.chokeSlot > v.faceLast;
            if (!inRange || !ordered || !apart) {
                logger::warn("[ini] [Marks] slot bands do not fit together (Face {}-{}, Body {}-{}, Hands {}, Feet {}, choke Face {}: {}) - every slot key "
                             "goes back to its default (Face {}-{}, Body {}-{}, Hands {}, Feet {}, choke Face {})",
                             v.faceFirst, v.faceLast, v.bodyFirst, v.bodyLast, v.handsSlot, v.feetSlot, v.chokeSlot,
                             !inRange ? "a slot above 127" : !ordered ? "a band's first slot is after its last" : "the choke slot is inside the face band",
                             d.faceFirst, d.faceLast, d.bodyFirst, d.bodyLast, d.handsSlot, d.feetSlot, d.chokeSlot);
                v.faceFirst = d.faceFirst;
                v.faceLast  = d.faceLast;
                v.bodyFirst = d.bodyFirst;
                v.bodyLast  = d.bodyLast;
                v.handsSlot = d.handsSlot;
                v.feetSlot  = d.feetSlot;
                v.chokeSlot = d.chokeSlot;
            }
        }

        g_values        = v;
        g_ini           = v;   // 2.3.0: the base of every SkyrimNet page read
        const auto from = [&](const char* k) {
            const auto it = readFrom.find(Lower(k));
            return it != readFrom.end() ? std::format("from {}", it->second.file) : std::string("default");
        };
        logger::info("[ini] in effect: [WhoGetsKnockedOut] bKnockOutFollowers = {} ({}) | bKnockOutProtected = {} ({}) | "
                     "bKnockOutNormalNPCs = {} ({}) - a group switched off keeps the game's own bleedout",
                     v.koFollowers ? 1 : 0, from("bKnockOutFollowers"), v.koProtected ? 1 : 0, from("bKnockOutProtected"),
                     v.koNormal ? 1 : 0, from("bKnockOutNormalNPCs"));
        logger::info("[ini] in effect: [WhoGetsKnockedOut] fKnockOutChanceFollowers = {:g} % ({}) | fKnockOutChanceProtected = {:g} % ({}) - "
                     "ONE roll each time she drops; a lost roll = the game's own bleedout this time; 100 = always (no roll)",
                     v.koChanceFollowers, from("fKnockOutChanceFollowers"), v.koChanceProtected, from("fKnockOutChanceProtected"));
        logger::info("[ini] in effect: [Waking] fWakeNarrationAsEvent = {:g} ({}) - {}", v.wakeNarrationEvent, from("fWakeNarrationAsEvent"),
                     v.wakeNarrationEvent <= 0.0f   ? "every SkyrimNet wake-up line out loud (DirectNarration - nearby NPCs react)"
                     : v.wakeNarrationEvent >= 1.0f ? "every SkyrimNet wake-up line quiet (RegisterPersistentEvent - known, no dialogue)"
                                                    : "a share of the SkyrimNet wake-up lines quiet, spread evenly (the rest out loud)");
        logger::info("[ini] in effect: [Waking] fWakeNarrationCooldownSeconds = {:g} ({}) - {}", v.wakeNarrationCooldown,
                     from("fWakeNarrationCooldownSeconds"),
                     v.wakeNarrationCooldown > 0.0f ? "after one SkyrimNet wake-up line, the next ones are NOT sent until this many real seconds "
                                                      "have passed (the on-screen line still shows)"
                                                    : "no cooldown (every SkyrimNet wake-up line is sent)");
        logger::info("[ini] in effect: [WhoGetsKnockedOut] bKnockedOutFollowersWait = {} ({}) - {}", v.koFollowersWait ? 1 : 0,
                     from("bKnockedOutFollowersWait"),
                     v.koFollowersWait ? "a knocked-out follower waits (no door / catch-up carry); her own value back once she is up and near you"
                                       : "off: a knocked-out follower keeps her follow state (the game may carry her through doors)");
        logger::info("[ini] in effect: [WhoGetsKnockedOut] fFollowerDeathChance = {:g} % ({}){}", v.deathChanceFollowers, from("fFollowerDeathChance"),
                     v.deathChanceFollowers > 0.0f
                         ? " - ONE death roll each time a follower drops, before the knock-out chance; a death = SBKO_Helper.KillFollower"
                         : " - off (no follower ever dies of a drop through SBKO)");
        logger::info("[ini] in effect: [Extras] bLootKnockedOut = {} ({}){}", v.lootKnockedOut ? 1 : 0, from("bLootKnockedOut"),
                     v.lootKnockedOut ? " - activating a knocked-out NPC WHILE SNEAKING opens her inventory (free looting, never a crime)" : "");
        logger::info("[ini] in effect: [Knockout] fWakeHealthFraction = {} ({})", v.wakeHealthFraction, from("fWakeHealthFraction"));
        logger::info("[ini] in effect: [Knockout] iGraceChecks = {} ({})", v.graceChecks, from("iGraceChecks"));
        logger::info("[ini] in effect: [Knockout] fRecoverMinHours = {} ({})", v.recoverMinHours, from("fRecoverMinHours"));
        logger::info("[ini] in effect: [Knockout] fRecoverMaxHours = {} ({})", v.recoverMaxHours, from("fRecoverMaxHours"));
        logger::info("[ini] in effect: [Knockout] fCheckSeconds = {} ({})", v.checkSeconds, from("fCheckSeconds"));
        logger::info("[ini] in effect: [Knockout] fStageSeconds = {} ({})", v.stageSeconds, from("fStageSeconds"));
        logger::info("[ini] in effect: [Knockout] bNotify = {} ({})", v.notify ? 1 : 0, from("bNotify"));
        logger::info("[ini] in effect: [Knockout] fBleedoutGraceSeconds = {} ({})", v.bleedoutGraceSeconds, from("fBleedoutGraceSeconds"));
        logger::info("[ini] in effect: [Regen] fEssentialNonCombatHealRateBonus = {} ({}){}", v.essentialRegenBonus,
                     from("fEssentialNonCombatHealRateBonus"), v.essentialRegenBonus < 0.0f ? " - the game setting is not touched" : "");
        logger::info("[ini] in effect: [Regen] fEssentialHealthPercentReGain = {} ({}){}", v.essentialLethalHitHealth,
                     from("fEssentialHealthPercentReGain"), v.essentialLethalHitHealth < 0.0f ? " - the game setting is not touched" : "");
        logger::info("[ini] in effect: [Regen] iCombatEndRefill = {} ({}) - the engine's full heal at combat end is skipped for {}",
                     v.combatEndRefill, from("iCombatEndRefill"),
                     v.combatEndRefill >= 2 ? "every essential / protected NPC"
                     : v.combatEndRefill == 1 ? "followers (player teammates)"
                                              : "nobody but the NPCs SBKO itself knocks out / wakes");
        logger::info("[ini] in effect: [Unconscious] fUnconsciousHealthFraction = {} ({})", v.unconsciousHealthFraction,
                     from("fUnconsciousHealthFraction"));
        logger::info("[ini] in effect: [Unconscious] bSeverActionsGuard = {} ({})", v.severActionsGuard ? 1 : 0, from("bSeverActionsGuard"));
        logger::info("[ini] in effect: [Unconscious] bPotionsOff = {} ({})", v.potionsOff ? 1 : 0, from("bPotionsOff"));
        logger::info("[ini] in effect: [Unconscious] bRepairWalkingGraph = {} ({})", v.repairWalkingGraph ? 1 : 0,
                     from("bRepairWalkingGraph"));
        logger::info("[ini] in effect: [HealWake] bHealWake = {} ({})", v.healWake ? 1 : 0, from("bHealWake"));
        // U6
        logger::info("[ini] in effect: [HeadHit] bHeadHit = {} ({}){}", v.headHit ? 1 : 0, from("bHeadHit"),
                     v.headHit ? "" : " - the player's hits never knock out; the hit sink is not registered");
        logger::info("[ini] in effect: [HeadHit] bHeadHitBash = {} ({})", v.headHitBash ? 1 : 0, from("bHeadHitBash"));
        logger::info("[ini] in effect: [HeadHit] bHeadHitBlunt = {} ({})", v.headHitBlunt ? 1 : 0, from("bHeadHitBlunt"));
        logger::info("[ini] in effect: [HeadHit] bHeadHitSneak = {} ({})", v.headHitSneak ? 1 : 0, from("bHeadHitSneak"));
        logger::info("[ini] in effect: [HeadHit] bHeadHitLowHealth = {} ({})", v.headHitLowHealth ? 1 : 0, from("bHeadHitLowHealth"));
        logger::info("[ini] in effect: [HeadHit] fHeadHitHealthThreshold = {} ({})", v.headHitHealthThreshold,
                     from("fHeadHitHealthThreshold"));
        logger::info("[ini] in effect: [HeadHit] bHeadHitHelmetProtects = {} ({})", v.headHitHelmetProtects ? 1 : 0,
                     from("bHeadHitHelmetProtects"));
        logger::info("[ini] in effect: [HeadHit] sHelmetIgnorePlugins = {} ({}) - {}",   // u6g
                     v.helmetIgnorePlugins.empty() ? std::string("(empty)") : JoinList(v.helmetIgnorePlugins), from("sHelmetIgnorePlugins"),
                     v.helmetIgnorePlugins.empty() ? std::string("no plugin is ignored")
                                                   : std::format("a piece defined by one of these {} plugin(s) is never a helmet (U6 + U5)",
                                                                 v.helmetIgnorePlugins.size()));
        logger::info("[ini] in effect: [HeadHit] bHeadHitFollowers = {} ({})", v.headHitFollowers ? 1 : 0, from("bHeadHitFollowers"));
        logger::info("[ini] in effect: [HeadHit] bLogHeadHits = {} ({})", v.logHeadHits ? 1 : 0, from("bLogHeadHits"));
        // u6b (U5)
        logger::info("[ini] in effect: [ChanceKO] bChanceKO = {} ({}){}", v.chanceKO ? 1 : 0,
                     !v.koNormal ? std::string("forced off by bKnockOutNormalNPCs 0") : from("bChanceKO"),
                     v.chanceKO   ? ""
                     : !v.koNormal ? " - an ordinary NPC is never knocked out (no roll, no bleedout knock-out)"
                                   : " - no damage hook; every NPC that bleeds out is knocked out (as before u6b)");
        logger::info("[ini] in effect: [ChanceKO] fChanceKOHealthBelow = {} ({})", v.chanceKOHealthBelow, from("fChanceKOHealthBelow"));
        logger::info("[ini] in effect: [ChanceKO] bChanceKOCreatureHits = {} ({})", v.chanceKOCreatureHits ? 1 : 0,
                     from("bChanceKOCreatureHits"));
        logger::info("[ini] in effect: [ChanceKO] bLogChanceKO = {} ({})", v.logChanceKO ? 1 : 0, from("bLogChanceKO"));
        logger::info("[ini] in effect: [ChanceKO] formula: helmet on {} ({}) / off {} ({}) | boots heavy {} ({}) / light {} ({}) / none {} "
                     "({}) | gloves heavy {} ({}) / light {} ({}) / none {} ({}) | body heavy {} ({}) / light {} ({}) / clothes {} ({}) | "
                     "{} per level ({}) within +-{} ({}) | damage up to {} ({})",
                     v.chanceKOHelmetOn, from("fChanceKOHelmetOn"), v.chanceKOHelmetOff, from("fChanceKOHelmetOff"),
                     v.chanceKOFeetHeavy, from("fChanceKOFeetHeavy"), v.chanceKOFeetLight, from("fChanceKOFeetLight"),
                     v.chanceKOFeetNone, from("fChanceKOFeetNone"), v.chanceKOHandsHeavy, from("fChanceKOHandsHeavy"),
                     v.chanceKOHandsLight, from("fChanceKOHandsLight"), v.chanceKOHandsNone, from("fChanceKOHandsNone"),
                     v.chanceKOBodyHeavy, from("fChanceKOBodyHeavy"), v.chanceKOBodyLight, from("fChanceKOBodyLight"),
                     v.chanceKOBodyClothes, from("fChanceKOBodyClothes"), v.chanceKOPointsPerLevel, from("fChanceKOPointsPerLevel"),
                     v.chanceKOLevelMax, from("fChanceKOLevelMax"), v.chanceKODamageMax, from("fChanceKODamageMax"));
        // u6c
        logger::info("[ini] in effect: [Sleep] bSleep = {} ({}){}", v.sleep ? 1 : 0, from("bSleep"),
                     v.sleep ? "" : " - the Sleep spell does nothing");
        logger::info("[ini] in effect: [Sleep] bSleepFollowers = {} ({})", v.sleepFollowers ? 1 : 0, from("bSleepFollowers"));
        logger::info("[ini] in effect: [Sleep] bLogSleep = {} ({})", v.logSleep ? 1 : 0, from("bLogSleep"));
        // u6f
        logger::info("[ini] in effect: [Sleep] bSleepWakeOnHit = {} ({}){}", v.sleepWakeOnHit ? 1 : 0, from("bSleepWakeOnHit"),
                     v.sleepWakeOnHit ? " - any hit wakes a Sleep-spell sleeper" : " - a hit never wakes a sleeper");
        logger::info("[ini] in effect: [Sleep] bSleepWakeOnTalk = {} ({}){}", v.sleepWakeOnTalk ? 1 : 0, from("bSleepWakeOnTalk"),
                     v.sleepWakeOnTalk ? " - activating (talking to) a sleeper wakes her"
                                       : " - talking to a sleeper never wakes her (another mod's 'Wake' still does)");
        // u7a (U4 / U7 / M2)
        logger::info("[ini] in effect: [FDC] bFdcRerollOnHit = {} ({}){}", v.fdcRerollOnHit ? 1 : 0, from("bFdcRerollOnHit"),
                     v.fdcRerollOnHit ? " - a qualifying hit on a follower SBKO holds after a bleedout knock-out = one more FDC roll"
                                      : " - no FDC re-roll on a hit");
        logger::info("[ini] in effect: [FDC] bFdcRerollPlayerHits = {} ({}){}", v.fdcRerollPlayerHits ? 1 : 0, from("bFdcRerollPlayerHits"),
                     v.fdcRerollPlayerHits ? " - your own hits re-roll too" : " - only OTHER people's hits re-roll (yours never)");
        logger::info("[ini] in effect: [FDC] bFdcRerollDeathOnly = {} ({}){}", v.fdcRerollDeathOnly ? 1 : 0, from("bFdcRerollDeathOnly"),
                     v.fdcRerollDeathOnly ? " - a re-roll that misses does nothing" : " - a re-roll that misses = FDC's full roll (small injury)");
        logger::info("[ini] in effect: [FDC] bLogFdcReroll = {} ({})", v.logFdcReroll ? 1 : 0, from("bLogFdcReroll"));
        logger::info("[ini] in effect: [TakeOver] bTakeOver = {} ({}){}", v.takeOver ? 1 : 0, from("bTakeOver"),
                     v.takeOver ? " - SBKO_API.TakeOver accepts a choked-out NPC from VRTouchEvents" : " - TakeOver always answers False");
        logger::info("[ini] in effect: [TakeOver] bLogTakeOver = {} ({})", v.logTakeOver ? 1 : 0, from("bLogTakeOver"));
        logger::info("[ini] in effect: [Woken] bWokenNarration = {} ({})", v.wokenNarration ? 1 : 0, from("bWokenNarration"));
        logger::info("[ini] in effect: [Woken] bWokenOnTalk = {} ({})", v.wokenOnTalk ? 1 : 0, from("bWokenOnTalk"));
        logger::info("[ini] in effect: [Woken] bWokenOnDomWake = {} ({})", v.wokenOnDomWake ? 1 : 0, from("bWokenOnDomWake"));
        logger::info("[ini] in effect: [Woken] iWokenTalkMode = {} ({}) - {}", v.wokenTalkMode, from("iWokenTalkMode"),
                     v.wokenTalkMode == 1 ? "she answers you (DirectNarration)" : "she only knows it (RegisterPersistentEvent)");
        logger::info("[ini] in effect: [Woken] bLogWoken = {} ({})", v.logWoken ? 1 : 0, from("bLogWoken"));
        logger::info("[ini] in effect: [Woken] bLogWokenProbe = {} ({})", v.logWokenProbe ? 1 : 0, from("bLogWokenProbe"));
        // m34 (build 3)
        logger::info("[ini] in effect: [Marks] bMarks = {} ({}){} | bMarkPlayer = {} ({}) | bBeastFaceMarks = {} ({}) | bWristAnkleBands = {} ({}) | "
                     "bFaceLayers = {} ({}) | bStandIns = {} ({})",
                     v.marks ? 1 : 0, from("bMarks"), v.marks ? "" : " - no skin mark is read, painted or kept", v.markPlayer ? 1 : 0,
                     from("bMarkPlayer"), v.beastFaceMarks ? 1 : 0, from("bBeastFaceMarks"), v.wristAnkleBands ? 1 : 0, from("bWristAnkleBands"),
                     v.faceLayers ? 1 : 0, from("bFaceLayers"), v.standIns ? 1 : 0, from("bStandIns"));
        logger::info("[ini] in effect: [Marks] slots Face {}-{} ({}/{}) | Body {}-{} ({}/{}) | Hands {} ({}) | Feet {} ({}) | choke Face {} ({})",
                     v.faceFirst, v.faceLast, from("iFaceFirst"), from("iFaceLast"), v.bodyFirst, v.bodyLast, from("iBodyFirst"), from("iBodyLast"),
                     v.handsSlot, from("iHandsSlot"), v.feetSlot, from("iFeetSlot"), v.chokeSlot, from("iChokeSlot"));
        logger::info("[ini] in effect: [Marks] sStageAlphas = {:.2f},{:.2f},{:.2f} ({}) | fAlphaFloor = {:.2f} ({}) | fAlphaScale = {:.2f} ({})",
                     v.stageAlphas[0], v.stageAlphas[1], v.stageAlphas[2], from("sStageAlphas"), v.alphaFloor, from("fAlphaFloor"), v.alphaScale,
                     from("fAlphaScale"));
        logger::info("[ini] in effect: [Marks] bChokeMark = {} ({}) | sChokeSteps = {:.0f},{:.0f} ({}) | fChokeHoursPerStep = {} ({}) | "
                     "fChokeHealShare = {} ({}) | bChokeMarkBeforePassout = {} ({}){} | fChokePassoutSeconds = {} ({})",
                     v.chokeMark ? 1 : 0, from("bChokeMark"), v.chokeSteps[0], v.chokeSteps[1], from("sChokeSteps"), v.chokeHoursPerStep,
                     from("fChokeHoursPerStep"), v.chokeHealShare, from("fChokeHealShare"), v.chokeMarkBeforePassout ? 1 : 0,
                     from("bChokeMarkBeforePassout"),
                     v.chokeMarkBeforePassout ? " - a choke let go before the passout leaves a light mark (0.30 floor, a shorter life)"
                                              : " - only a choke that knocked her out leaves a mark",
                     v.chokePassoutSeconds, from("fChokePassoutSeconds"));
        logger::info("[ini] in effect: [Marks] sMarksFile = {} ({}) | bLogMarks = {} ({}) | bPerfMarks = {} ({})", v.marksFile, from("sMarksFile"),
                     v.logMarks ? 1 : 0, from("bLogMarks"), v.perfMarks ? 1 : 0, from("bPerfMarks"));
        logger::info("[ini] in effect: [Log] bVerboseChecks = {} ({})", v.verboseChecks ? 1 : 0, from("bVerboseChecks"));
        logger::info("[ini] in effect: [Log] bLogEffects = {} ({})", v.logEffects ? 1 : 0, from("bLogEffects"));
        logger::info("[ini] in effect: [Log] bLogFootsteps = {} ({})", v.logFootsteps ? 1 : 0, from("bLogFootsteps"));
    }
    // ==== 2.3.0: the SkyrimNet settings page ============================================================================================
    // SkyrimNet draws the page from SkyrimNet/external/telord.simplebleedoutko/settings/SimpleBleedoutKO.yaml and keeps the values the player
    // saves. SBKO reads them (PublicGetPluginConfigValue, strings) at the data load, at every save load and every few seconds of play; the
    // keys are the everyday file's names and go through the SAME path (the friendly name -> its key + the percent conversion, ApplyKey's
    // checks). "Use this page" (bUseThisPage, on by default) on: the page's values over the ini files' result; off: the ini files alone.
    // SkyrimNet registers its plugin pages on a worker thread some time after it starts - when SBKO's data load comes first, the page's
    // STORED file is read directly, so the options SBKO uses only at the start follow the page too.
    namespace
    {
        constexpr const char* kPageName   = "SimpleBleedoutKO";
        constexpr const char* kPageFile   = "Data/SKSE/Plugins/SkyrimNet/config/plugins/SimpleBleedoutKO/settings.yaml";
        constexpr const char* kAbsent     = "\x01";   // "not on the page" (an EMPTY value is a real one: an emptied helmet list)
        // 2.4.0: every page key with the page's OWN default (= defaultValue in the page yaml, same text as SkyrimNet saves). SkyrimNet
        // hands back a field the player never saved as ABSENT (a field added to the page after the last save): once the page has been
        // saved, such a field takes this default - what the menu shows - never the ini's value. Keep equal to the yaml's defaultValue list.
        struct PageKey
        {
            const char* key;
            const char* def;
        };
        constexpr PageKey kPageKeys[] = {
            { "bKnockOutFollowers", "true" },
            { "bKnockOutProtected", "true" },
            { "bKnockOutNormalNPCs", "true" },
            { "fKnockOutChanceFollowers", "100" },
            { "fKnockOutChanceProtected", "100" },
            { "fFollowerDeathChance", "0" },
            { "bKnockedOutFollowersWait", "true" },
            { "fNormalNPCKnockOutHealthPercent", "15" },
            { "fRegenRate", "0.1" },
            { "iBlockCombatEndHeal", "2 - Everyone protected" },
            { "bHealWakes", "true" },
            { "fWakeHealthPercent", "25" },
            { "fWakeAfterHoursMin", "6" },
            { "fWakeAfterHoursMax", "12" },
            { "bNotifications", "true" },
            { "fWakeQuietPercent", "0" },
            { "fWakeNarrationCooldownSeconds", "0" },
            { "bWokenToTalk", "true" },
            { "bHitKnockOut", "true" },
            { "bBashKnockOut", "true" },
            { "bBluntKnockOut", "true" },
            { "bSneakKnockOut", "true" },
            { "bLowHealthKnockOut", "true" },
            { "fLowHealthKnockOutPercent", "10" },
            { "bHelmetProtects", "true" },
            { "sHelmetIgnorePlugins", "KSWigsSMP.esp, Xing SMP Hairs and Wigs - Dint999.esp, [ELLE] Roca.esp, [ELLE] Warrior.esp, [ELLE] Knight Elaine.esp, [ELLE] SK Shinobi.esp, DreadGirl.esp, Skyrim On Skooma.esp" },
            { "bHitKnockOutFollowers", "true" },
            { "bSleepSpell", "true" },
            { "bSleepSpellFollowers", "true" },
            { "bSleepWakeOnHit", "true" },
            { "bSleepWakeOnTalk", "true" },
            { "bSkinMarks", "true" },
            { "bSkinMarksOnPlayer", "true" },
            { "bChokeMark", "true" },
            { "bLootKnockedOut", "true" },
        };
        constexpr const char* kPageDefaultNote = " (the page's default - not saved yet)";

        using PageGet = std::function<std::optional<std::string>(const char*)>;

        // a stored value as plain text: surrounding quotes off ("..." or '...', with '' inside single quotes = ')
        std::string Unquote(std::string a_s)
        {
            a_s = Trim(a_s);
            if (a_s.size() >= 2 && ((a_s.front() == '"' && a_s.back() == '"') || (a_s.front() == '\'' && a_s.back() == '\''))) {
                const char q = a_s.front();
                a_s          = a_s.substr(1, a_s.size() - 2);
                if (q == '\'') {
                    std::string o;
                    for (std::size_t i = 0; i < a_s.size(); ++i) {
                        o += a_s[i];
                        if (a_s[i] == '\'' && i + 1 < a_s.size() && a_s[i + 1] == '\'') ++i;
                    }
                    a_s = std::move(o);
                }
            }
            return a_s;
        }

        std::optional<std::string> ApiValue(const char* a_key)
        {
            if (!SN::PublicGetPluginConfigValue) return std::nullopt;
            const std::string s = SN::PublicGetPluginConfigValue(kPageName, a_key, kAbsent);
            if (s == kAbsent) return std::nullopt;
            return Unquote(s);
        }

        // SkyrimNet knows the page (PublicGetPluginConfig gives "{}" until it registered it)
        bool PageRegistered()
        {
            if (!SN::PublicGetPluginConfig) return true;   // an API without it: trust the value reads
            const std::string j = Trim(SN::PublicGetPluginConfig(kPageName));
            return !j.empty() && j != "{}";
        }

        // the page's stored file (what SkyrimNet saved), read directly: its top-level "key: value" lines
        std::unordered_map<std::string, std::string> ReadPageFile()
        {
            std::unordered_map<std::string, std::string> out;
            std::ifstream                                in(kPageFile);
            if (!in) return out;
            std::string line;
            while (std::getline(in, line)) {
                if (line.empty() || line[0] == ' ' || line[0] == '\t' || line[0] == '#') continue;
                const auto c = line.find(':');
                if (c == std::string::npos) continue;
                std::string val = Trim(line.substr(c + 1));
                if (!val.empty() && val.front() != '"' && val.front() != '\'') {
                    if (const auto h = val.find(" #"); h != std::string::npos) val = Trim(val.substr(0, h));   // a comment after a plain value
                }
                out[Lower(Trim(line.substr(0, c)))] = Unquote(val);
            }
            return out;
        }

        // one read of the page (a_get) -> a new snapshot when its values changed. Caller holds g_pageMtx.
        const Values* Publish(const PageGet& a_get, const char* a_why, const char* a_from)
        {
            bool on = true;
            if (const auto u = a_get("bUseThisPage"); u && !u->empty()) {
                try {
                    on = ParseBool(*u);
                } catch (...) {
                }
            }
            struct PageVal
            {
                const char* name;
                std::string val;
                bool        isDefault;
            };
            std::vector<PageVal> vals;
            std::string          sig = on ? "on" : "off";
            int                  defaults = 0;
            if (on) {
                // 2.4.0: the page counts as SAVED when SkyrimNet gives back any of its values; then a missing field = the page's default.
                // Nothing saved yet = the ini files keep every value (2.3.0's way: an upgrade never overrides a customised ini unasked).
                std::vector<std::optional<std::string>> got;
                bool saved = a_get("bUseThisPage").has_value();
                for (const auto& k : kPageKeys) {
                    got.push_back(a_get(k.key));
                    if (got.back()) saved = true;
                }
                for (std::size_t i = 0; i < std::size(kPageKeys); ++i) {
                    std::optional<std::string> s = got[i];
                    bool isDef = false;
                    if (!s && saved) {
                        s     = std::string(kPageKeys[i].def);
                        isDef = true;
                        ++defaults;
                    }
                    sig += '|';
                    sig += s ? *s : std::string(kAbsent);
                    if (s) vals.push_back(PageVal{ kPageKeys[i].key, *s, isDef });
                }
            }
            if (sig == g_lastPageSig) return nullptr;   // nothing changed since the last read
            const bool first = g_lastPageSig.empty();
            g_lastPageSig    = sig;

            Values v   = g_ini;
            v.chanceKO = g_iniChanceKO;   // before Load's rule: the page may turn ordinary NPCs back on
            int         applied = 0;
            std::string shown;
            for (const auto& [name, val, isDef] : vals) {
                if (_stricmp(name, "sHelmetIgnorePlugins") == 0 && val.empty()) {   // an emptied list = no plugin ignored
                    v.helmetIgnorePlugins.clear();
                    ++applied;
                    shown += std::format("{}{} = (empty){}", shown.empty() ? "" : " | ", name, isDef ? kPageDefaultNote : "");
                    continue;
                }
                if (val.empty()) continue;
                std::string key     = name;
                double      divisor = 1.0;
                for (const auto& u : kUserKeys) {
                    if (_stricmp(name, u.name) == 0) {
                        key     = u.canonical;
                        divisor = u.divisor;
                        break;
                    }
                }
                try {
                    const std::string valUse = divisor != 1.0 ? std::format("{}", std::stod(val) / divisor) : val;
                    if (ApplyKey(v, key, valUse, "SkyrimNet page") == Applied::kOk) {
                        ++applied;
                        shown += std::format("{}{} = {}{}", shown.empty() ? "" : " | ", name, val, isDef ? kPageDefaultNote : "");
                    }
                } catch (...) {
                    logger::warn("[settings] SkyrimNet page: bad value for {}: '{}' - the ini's value kept", name, val);
                }
            }
            if (!v.koNormal && v.chanceKO) v.chanceKO = false;   // Load's rule (the hook itself is decided at the start)
            if (v.recoverMaxHours < v.recoverMinHours)
                logger::warn("[settings] SkyrimNet page: the longest wake time {} is below the shortest {} - the timer uses the shortest",
                             v.recoverMaxHours, v.recoverMinHours);

            const Values* old = g_cur.load(std::memory_order_acquire);
            auto          nv  = std::make_unique<const Values>(v);
            const Values* np  = nv.get();
            g_kept.push_back(std::move(nv));
            g_cur.store(np, std::memory_order_release);
            if (on)
                logger::info("[settings] SkyrimNet page ({}, {}{}): ON - its {} value(s) win over the ini files{}: {}", a_why, a_from,
                             first ? ", first read" : ", changed", applied,
                             defaults ? std::format(" ({} of them the page's default: fields not saved yet)", defaults) : std::string(),
                             shown.empty() ? std::string("(none saved yet - the ini files' values)") : shown);
            else
                logger::info("[settings] SkyrimNet page ({}, {}{}): OFF (Use this page) - SBKO_Setting.ini / SimpleBleedoutKO.ini are used", a_why,
                             a_from, first ? ", first read" : ", changed");
            return old;
        }
    }

    const Values* PageRefresh(const char* a_why)
    {
        if (!g_snApi) return nullptr;
        std::scoped_lock lk(g_pageMtx);
        if (!g_pageSeen) {
            if (!PageRegistered()) {
                if (!g_notReadyLogged) {
                    g_notReadyLogged = true;
                    logger::info("[settings] SkyrimNet page ({}): SkyrimNet has not registered it yet - read again at the next chance", a_why);
                }
                return nullptr;
            }
            g_pageSeen = true;
        }
        return Publish(ApiValue, a_why, "SkyrimNet");
    }

    void PageStart()
    {
        g_snApi = SN::Bind();
        if (!g_snApi) {
            logger::info("[settings] SkyrimNet page: SkyrimNet.dll not loaded or older than its C++ API 3 - the ini files are used");
            return;
        }
        logger::info("[settings] SkyrimNet page: SkyrimNet C++ API {} - SBKO reads its page '{}' now, at every load and every few seconds",
                     g_snApi, kPageName);
        std::scoped_lock lk(g_pageMtx);
        if (PageRegistered()) {
            g_pageSeen = true;
            Publish(ApiValue, "the data load", "SkyrimNet");
            return;
        }
        // SkyrimNet has not registered its pages yet: the stored file, so the options used only at the start follow the page too
        const auto file = ReadPageFile();
        if (file.empty()) {
            logger::info("[settings] SkyrimNet page: not registered yet and no saved page file ({}) - the ini files for now; the page is read "
                         "as soon as SkyrimNet has it", kPageFile);
            return;
        }
        logger::info("[settings] SkyrimNet page: not registered yet - its saved file is read directly ({}, {} value(s))", kPageFile, file.size());
        Publish(
            [&file](const char* a_key) -> std::optional<std::string> {
                const auto it = file.find(Lower(a_key));
                if (it == file.end()) return std::nullopt;
                return it->second;
            },
            "the data load", "its saved file");
    }

}
