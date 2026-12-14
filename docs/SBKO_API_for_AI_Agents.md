# SimpleBleedoutKO knock-out API - reference for AI coding agents

Purpose: let an agent integrate a Skyrim mod (Papyrus or SKSE C++) with SimpleBleedoutKO (SBKO) without reading SBKO's source.
Scope: SBKO **2.3.0+** (`SBKO_API.ApiVersion() >= 2`); the `awake` type needs **2.4.0+** (`ApiVersion() >= 3`). Runtimes: Skyrim SE 1.5.97, AE 1.6.x / 1.7.x, VR 1.4.15 (one DLL).
Normative words: MUST / MUST NOT / SHOULD.

## 1. Contract in one paragraph
A caller asks SBKO to knock out (or kill) an NPC with `SBKO_API.KnockOut`, wake one with `SBKO_API.WakeUp` (gentle) or
`KnockOut` type `awake` (brought round, ApiVersion 3), or reads state with
`SBKO_API.GetKOType` / `SBKO_API.Holds`. Calls return immediately; the real outcome arrives as SKSE mod events `SBKO_KnockedOut` and
`SBKO_WokeUp`, which SBKO sends for EVERY knock-out it makes (callers', other mods', and its own combat knock-outs). Events are for
scripts/plugins only; SkyrimNet (the AI) does not receive them.

## 2. Natives (script `SBKO_API`, all `Global Native`, plugin `SimpleBleedoutKO.dll`)
```papyrus
Int    ApiVersion()                                              ; 2 (2.3.0) | 3 (2.4.0: + asType "awake")
Bool   KnockOut(Actor akTarget, Actor akAggressor, String asSource, String asType, Float afDurationHours, Bool abMarks, Int aiNarrateKO, Int aiNarrateWake)
Bool   WakeUp(Actor akTarget, String asSource)
String GetKOType(Actor akTarget)                                 ; "bleedout" | "combat" | "choke" | "sleep" | "" (not held)
Bool   Holds(Actor akTarget)                                     ; held now, or a KnockOut / TakeOver for her is pending
; ApiVersion 1 (unchanged): TakeOver(Actor, Actor, String, Float), ChokeReleased(Actor, Float)
```

| Arg | Domain | Semantics |
|---|---|---|
| `asSource` | any string; `""` → `"unnamed mod"` | echoed in every event of this knock-out; MUST be unique per caller (e.g. `"ModName.feature"`) |
| `asType` | `bleedout` `combat` `choke` `sleep` `dead` `dead_all` `awake` (case-insensitive) | `dead`: refused on essential/protected; `dead_all`: base essential/protected/invulnerable flags off → `Kill(akAggressor)` → flags restored; a quest alias that keeps the NPC alive wins; `awake` (v3): only on an NPC SBKO holds - wakes it with the coming-to's LAST stage only (~`fStageSeconds`, default 60 s, instead of 3 stages); `akAggressor` = who brought it round; `afDurationHours`, `abMarks`, `aiNarrateKO` ignored |
| `afDurationHours` | float; `<= 0` → SBKO's roll (default 6-12 game h) | timer wake; a heal still wakes earlier when SBKO's heal-wake is on |
| `abMarks` | bool | False suppresses SBKO's own mark for this knock-out (today: the choke neck bruise) |
| `aiNarrateKO`, `aiNarrateWake` | `-1` SBKO setting, `0` off, `1` out loud (SkyrimNet DirectNarration), `2` quiet (RegisterPersistentEvent) | out of range → refused. With `awake`: `1`/`2` = SBKO's line "<aggressor> brings <NPC> round"; `0` = the caller narrates this wake: no SBKO line AND SBKO's coming-to prompt context silent for it |

Return values: `KnockOut` True = accepted (lands next frame) / False = refused now (an event still follows with the reason, when the
target is not None). `WakeUp` True = SBKO holds the NPC; the wake happens at once or at SBKO's next check (≤ ~1.5 s) if the knock-out is
still landing. `KnockOut` `awake` True = accepted and queued the same way; the outcome is `SBKO_WokeUp brought|…` 1 or
`SBKO_KnockedOut awake|SOURCE|REASON` 0. Natives are safe from any Papyrus thread and never block.

## 3. Events (SKSE ModCallbackEvent; Papyrus `RegisterForModEvent`)
Signature: `Event X(String asEventName, String asArg, Float afNum, Form akSender)`; `akSender` = the NPC (None if not in memory).

```
SBKO_KnockedOut  asArg := KIND "|" SOURCE [ "|" REASON ]     afNum := 1 (happened) | 0 (did not happen; REASON present)
SBKO_WokeUp      asArg := WHY  "|" SOURCE [ "|" REQUESTER ] afNum := 1 (awake + free) | 0 (SBKO lost the NPC)
KIND   := bleedout | combat | choke | sleep | dead | dead_all | awake (awake: afNum 0 only - a refused bring-round)
WHY    := heal | timer | woken | api | brought | load | other   (afNum 1)
        | died | taken | gone                                   (afNum 0)
SOURCE := whose knock-out: the caller's asSource | "SimpleBleedoutKO" (SBKO's own) | "VRTouchEvents.choke" (v1 TakeOver)
          (on SBKO_KnockedOut 0 for `awake`: the asSource of the awake request)
REQUESTER := the asSource of the WakeUp / awake call that caused this wake (v3; WHY api | brought only)
REASON := free text for logs; MUST NOT be parsed for logic
```
Parse by splitting on `|` (field 0 = kind/why, field 1 = source, field 2 = requester when present). Filter knock-outs on field 1 ==
your source; filter the wakes you asked for on field 2 == your source. A v2 parser that reads fields 0-1 only keeps working.

## 4. Guarantees and ordering
- G1. Per accepted `KnockOut` of a knock-out type: exactly one `SBKO_KnockedOut` (1 or 0). Known gap: a game save during the ~0.1 s
  while it lands can lose it.
- G2. Per landed knock-out (`SBKO_KnockedOut` 1): at most one `SBKO_WokeUp`; it is 1 (woke) or 0 (died / taken / gone).
- G3. A `dead`/`dead_all` on an NPC SBKO holds yields `SBKO_WokeUp died|…|0` FIRST (death detected) and then, ~1 s later,
  `SBKO_KnockedOut dead*|…|1` (kill confirmed). Callers MUST accept both orders.
- G4. A death before the knock-out lands yields `SBKO_KnockedOut KIND|SOURCE|she died before the knock-out landed` with afNum 0.
- G5. `taken` → if the other mod hands the NPC back unconscious, SBKO re-holds it as source `SimpleBleedoutKO` (a new
  `SBKO_KnockedOut … 1`).
- G6. Caller options (type, narrateWake, marks, source) persist in the SKSE co-save; narrateKO is used once at landing.
- G7. (v3) Per accepted `awake`: exactly one of `SBKO_WokeUp brought|SOURCE|REQUESTER` 1, or `SBKO_KnockedOut awake|REQUESTER|REASON` 0
  (e.g. the NPC died, was let go, or was already coming round before SBKO's next settled check). Several wake requests for one NPC
  are kept in arrival order and each is answered once: the first wakes her, a later `awake` is refused "she is already coming
  round". Known gaps: a game load inside that ≤ ~1.5 s window drops the request without an event; a save made in the split second
  of the wake itself, when loaded, finishes it as an ordinary heal wake (`heal|SOURCE`, full coming-to). The `brought` wake is the
  one `SBKO_WokeUp` of G2.

## 5. Refusals (event afNum 0, REASON examples)
Target None / the player / dead / unloaded (no 3D) / not ActorTypeNPC / child / rider / ghost / commanded (summon) / reanimated /
unconscious by another mod / in a brawl (DGIntimidateFaction) / already held by SBKO (knock-out types) / a request already pending /
`dead` on essential-protected / narration value out of range / unknown type / taken by another mod (Diary of Mine capture, tie, bag;
VRTouchEvents choke slot; DeD Defeat down; disabled) / game loading / SBKO_Helper.pex missing. `awake` only: not held by SBKO ("not
knocked out by SBKO (nothing to wake)") / already coming round / SBKO is letting the NPC go to another mod. On ApiVersion 2, `awake`
is refused as an unknown type.

## 6. SkyrimNet interaction (do not duplicate)
Independent of the narration arguments, SBKO's prompt context is live while the NPC is down: "unconscious, only breathes and groans",
onlookers "see X lying unconscious", and while coming to "confused"; for `choke` also "hoarse, a vague memory of a hand around the
throat". A caller with narration 0 SHOULD add only information SBKO does not provide, preferably as `RegisterPersistentEvent` (memory).
Exception (v3): `awake` with `aiNarrateWake 0` also silences SBKO's coming-to context for that wake - the caller owns it (its own
`.prompt` in its own SkyrimNet bundle, gated on `SBKO_StateFaction` rank 1-3 and the caller's own state, and/or a line pushed from
`SBKO_WokeUp`). With `awake` and `1`/`2`, SBKO's context tells a sharp wake ("just brought round, alert, a little dazed").

## 7. Integration checklist
1. Gate script with Global wrappers; compile against a copy of `SBKO_API.psc`; MUST NOT ship that copy.
2. Call only if `Game.GetFormFromFile(0x803, "SimpleBleedoutKO_001.esp") != None` and `ApiVersion() >= 2` (`>= 3` for `awake`).
   The ESP is ESL-flagged:
   MUST NOT use `Game.GetModByName` (it does not see light plugins).
3. Register both events in OnInit AND OnPlayerLoadGame.
4. Filter events on your source; handle `akSender == None`.
5. Treat `KnockOut`'s Bool as "accepted", not "done"; act on `SBKO_KnockedOut` 1.
6. For a follow-up kill use `dead_all` (or `dead`); accept G3 ordering.
7. Choose narration: `0/0` + your own SkyrimNet lines, or `1`/`2` for SBKO's lines; never both for the same moment.

## 8. Verification (console, NPC selected; log `Documents/My Games/<game>/SKSE/SimpleBleedoutKO.log`)
| Command | Expected log line (regex) |
|---|---|
| `sbko api combat ko1 wake1` | `\[api\] event SBKO_KnockedOut on 0x[0-9A-F]{8} \('combat\|console\.api', 1\)` |
| `sbko api wake` | `\[api\] event SBKO_WokeUp on 0x[0-9A-F]{8} \('api\|[^|]+\|console\.api', 1\)` |
| `sbko api awake` (v3) | `\[api\] event SBKO_WokeUp on 0x[0-9A-F]{8} \('brought\|[^|]+\|console\.api', 1\)` |
| `sbko api awake` on an NPC SBKO does not hold | `\('awake\|console\.api\|not knocked out by SBKO.*', 0\)` |
| `sbko api type` | prints the kind or `""` |
| `sbko api dead_all` | `\('dead_all\|console\.api', 1\)` |
| refused case | `\[api\] KnockOut .* - NOT done: <reason>` and `SBKO_KnockedOut … 0` |
Console options after the type: number = hours, `ko0..ko2`, `wake0..wake2`, `nomarks` (max three).

## 9. Do not
- Do not call `SBKO_API` from a script that must load without SBKO.
- Do not assume synchronous completion or a fixed event order beyond §4.
- Do not parse REASON.
- Do not edit SBKO's files or factions (`SBKO_StateFaction`, `SBKO_SleepFaction`); read state through `GetKOType` / `Holds`.
