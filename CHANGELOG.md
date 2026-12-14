# SimpleBleedoutKO - changelog

## 2.4.0

**Bring a knocked-out NPC round (API)**
- `SBKO_API.KnockOut` has a new type, `awake` (ApiVersion 3): another mod can bring round an NPC this mod holds. She wakes at once
  with a short daze - only the coming-to's last stage, about a minute - instead of three minutes of confusion. The aggressor is who
  brought her round: SkyrimNet's line says "X brings Y round". `SBKO_WokeUp` says `brought`; a request that cannot be done (she is not
  knocked out by this mod, or already coming round) gets `SBKO_KnockedOut "awake|<source>|<why>"` with 0.
- Wake narration `0` with `awake` means the calling mod tells this wake: no SkyrimNet line from this mod, and its coming-to prompt stays
  quiet for it, so the caller's own prompt or narration is the only one the AI reads.
- A wake another mod asked for (`WakeUp` or `awake`) names that mod as a third part of `SBKO_WokeUp`: `reason|whose knock-out|who
  asked`. Mods that read only the first two parts keep working.
- Every wake request is answered once and in order, also when several mods ask for the same NPC at the same moment.
- Console test: `sbko api awake [wake0-2]`. Both API guides are updated.

**SkyrimNet**
- The coming-to prompt has a "just brought round" text: alert, a little dazed, knows someone woke her (still hoarse after a choke, still
  heavy-headed after the Sleep spell).

**Settings page**
- A page option you never saved (one added to the page after your last save - "Choke marks" in 2.3.0) now uses the page's default, the
  value the page shows, instead of the ini file's. A page you never saved at all still leaves the ini files in charge.

## 2.3.0

**An API for other mods**
- `SBKO_API.KnockOut(target, aggressor, source, type, hours, marks, narrateKO, narrateWake)`: another mod can have an NPC knocked out
  by this mod - `bleedout`, `combat`, `choke` or `sleep` - or killed (`dead`; `dead_all` also kills essential / protected NPCs, unless a
  quest keeps them alive). It chooses the time until the timer wake, whether the knock-out leaves its own mark, and how SkyrimNet is told
  at the knock-out and the wake (off, out loud, quietly, or this mod's own setting). Also `WakeUp`, `GetKOType` and `Holds`.
- Two SKSE mod events for EVERY knock-out this mod makes: `SBKO_KnockedOut` (it happened / it did not, and why) and `SBKO_WokeUp` (awake
  again / lost: died, taken by another mod, gone). Other mods react to them - VRTouchEvents' choke now works this way.
- Guides: `docs/SBKO_API_Guide.md` (for mod authors) and `docs/SBKO_API_for_AI_Agents.md` (a reference for AI coding agents).
- Console test: `sbko api <type> [hours] [ko0-2] [wake0-2] [nomarks]`, `sbko api wake`, `sbko api type`.

**A settings page inside SkyrimNet**
- SkyrimNet 0.29 or later: Settings -> SimpleBleedoutKO. Every everyday option, explained, with sliders for the chances. A change works
  while you play (the few that need a restart say so). "Use this page" (on by default): the page wins over `SBKO_Setting.ini`; off: the
  file is used. The follower death chance stays 0 by default.

**Settings**
- The quiet wake-up share is now a percent: `fWakeQuietPercent` (0-100) in `SBKO_Setting.ini`. The old `fWakeNarrationAsEvent` (0-1)
  is still read.
- The choke's neck bruise (`bChokeMark`) is an everyday option, **on** by default (needs RaceMenu's face overlays at 17 or more).

## 2.2.2

**Knocked-out followers are no longer dragged through doors**
- While a follower is knocked out she is set to wait (as with "Wait here"). The game's follow behaviour used to move her to you through
  load doors while she lay ragdolled, which could leave her body behind - stuck in the floor, with an invisible "ghost" of her you could
  talk to. She follows again once she is up and you are near; her own wait / follow choice is kept (and saved with the game).
- New in `SBKO_Setting.ini` `[WhoGetsKnockedOut]`: `bKnockedOutFollowersWait` (default 1). Like any follower told to wait, she goes home
  if you stay away about 3 game days. Nether's Follower Framework users: 0 (its own wait timer could dismiss her).

**A knock-out waits until you are near**
- Someone who drops outside the area you are in (you indoors and she outside, another interior, or her cell not loaded) keeps the
  game's own bleedout until you come near; then she is knocked out. A ragdoll made where the game is not running physics could come
  apart from its NPC.

**DeD Defeat (Delectatio et Dominium) is respected**
- Anyone DeD Defeat holds down is left to it: this mod never knocks them out, and lets go if it already had them - DeD's kneeling pose
  and its hold on their health are left alone, and this mod's own changes come back after DeD lets them up. Before, the two mods fought
  over the same NPC (a "ragdoll dance"). Not yet run in game together - please report.
- New small script `SBKO_DeD` (used only while DeD_Framework.esp is loaded).

2.2.1 was not released; its changes are part of 2.2.2.

## 2.2.0

**A knock-out chance for followers and protected NPCs**
- New in `SBKO_Setting.ini` `[WhoGetsKnockedOut]`: `fKnockOutChanceFollowers` and `fKnockOutChanceProtected` (percent, default 100 =
  always knocked out, as before). Each time a follower / protected NPC drops, ONE roll decides: a win = knocked out as before; a loss =
  the game's own kneeling bleedout this time (she gets up by herself). The roll is kept until she is back up, so it never repeats while
  she kneels; her next drop rolls again. Your own bash, mace or Sleep spell still knocks out a follower who lost the roll.
- With Follower Death and Injury Chance, a follower who loses the roll gets its normal bleedout turn.

**A built-in follower death chance (off by default)**
- `fFollowerDeathChance` (percent, default 0): each time a follower drops, ONE death roll comes first; if she survives, the knock-out
  chance decides. A death has no killer (no crime); a follower a quest keeps alive survives and kneels, her flags as they were. Your own
  bash, mace or Sleep spell never rolls it. No other mod needed.

**Quieter SkyrimNet wake-ups for big parties**
- `fWakeNarrationAsEvent` (0 to 1, default 0): the share of wake-up lines told QUIETLY (the NPCs know and remember it, no dialogue),
  spread evenly: 0.5 = every 2nd, 0.2 = 1 in 5, 1 = all.
- `fWakeNarrationCooldownSeconds` (default 0): after one wake-up line, the next ones are not told until this many seconds have passed
  (the on-screen message still shows).

**A simpler settings file**
- `SBKO_Setting.ini` rewritten in plain words: one short line per option. Same option names and defaults as 2.1.0.

## 2.1.0

**An easy settings file**
- New `SKSE/Plugins/SBKO_Setting.ini`: the everyday options under plain names, each explained (who gets knocked out, healing, waking,
  your hits, the Sleep spell, extras). It is read after `SimpleBleedoutKO.ini` and its values win; the moved options are commented out in
  `SimpleBleedoutKO.ini`, which keeps the advanced ones. The log names the file each value came from and warns when the two disagree.

**Choose who gets knocked out**
- `bKnockOutFollowers`, `bKnockOutProtected`, `bKnockOutNormalNPCs`: a group switched off gets the game's own bleedout again (someone
  already knocked out is never affected; your own bash / mace / Sleep knock-outs keep their own switches).
- `fNormalNPCKnockOutHealthPercent`: how low an ordinary NPC's Health must be for the knock-out roll (default 15).

**Loot a knocked-out NPC while sneaking**
- Crouch and activate a knocked-out NPC: her inventory opens - free looting, never a crime. Standing up, the click works as before.
  The inventory closes if she wakes, dies or is let go, and never opens over another menu. With MageVR Reborn's VR Backpack pickpocket
  on, its pickpocket panel shows instead (items marked stolen). Switch: `bLootKnockedOut`.

**Followers stay hurt after a fight on SE / AE too**
- The skip of the game's full heal of essential NPCs at the end of a fight, and of the full heal when this mod wakes someone, now works on
  Skyrim SE 1.5.97 and AE 1.6.x / 1.7.x as well as VR. Each patch finds its exact place in the game at load and installs only there; on a
  game build it does not recognise it stays off and says so in the log.

## 2.0.0 - first public release

Compared with the earlier private, Papyrus-only version (v10):

**Rebuilt as an SKSE plugin**
- One DLL for Skyrim SE, AE and VR. The old SPID line and the ability on every NPC are gone (an empty stub of the old script stays, so old
  saves load cleanly). All settings live in `SKSE/Plugins/SimpleBleedoutKO.ini`, each one explained.

**A real unconscious state**
- A downed protected / essential NPC is truly unconscious: ragdolled, Health held, no natural regeneration, no potion drinking.
- Another mod's "wake" is refused with "<name> is too injured to wake up." - Diary of Mine's Bag, Abduct and Tie-up still take her.

**Waking**
- Only a real heal (any healing spell, staff, scroll or potion, from anyone) or a 6-12 game-hour timer wakes her; she then comes round in
  three stages. A timer wake is narrated through SkyrimNet.
- She wakes with at least 25 % of her Health.

**Safer saves and loads**
- Knocked-out NPCs left in unloaded cells are released when a game loads; lost or stuck knock-outs are found and fixed.

**Followers stay hurt**
- The game's out-of-combat regeneration for essential / protected NPCs is set low (game-wide; the ini value), the killing-blow regain is
  lowered, and in Skyrim VR the engine's full heal at the end of every fight is skipped.

**Ordinary NPCs**
- Instead of every bleedout, a knock-out ROLL when a hit leaves them at 15 % Health or less - from their armour, the level gap and the
  size of the hit.

**Your own knock-outs**
- Your bash, or your mace / warhammer (to the head in VR with PLANCK, anywhere without it), knocks an NPC out for certain on a sneak attack,
  when they do not see you, or at 10 % Health or less. A real helmet protects; hoods, circlets and wigs do not (wig mods listed in the ini).

**The Sleep spell**
- Illusion, Apprentice; sold by Drevis Neloren (with SkyPatcher). A sleeper wakes on any hit, when you talk to her, with Diary of Mine's
  Wake, a heal or the timer.

**Skin marks**
- With Injury Engine, RaceMenu and Battle Wounds: the matching mark on every wounded part, on when Injury Engine lists the wound, off when it
  heals. Wrist / ankle bands for grip and fall wounds.

**SkyrimNet**
- Prompt pack 1.2.1: unconscious, coming-to, onlooker, Sleep-spell and choke lines; "woken to talk" narration when you wake a sleeper in a
  bed.

**For other mods**
- `SBKO_API`: VRTouchEvents can hand a choked-out NPC to this mod (waits for a VRTouchEvents update).

**Performance**
- The skin-mark check asks Injury Engine about everyone in one script call instead of one per NPC.
