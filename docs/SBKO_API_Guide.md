# Using SimpleBleedoutKO's API in your mod

A step-by-step guide for mod authors. With a few lines of Papyrus your mod can knock an NPC out through SimpleBleedoutKO (SBKO),
wake them again, or kill them, and SBKO tells your mod when each of those really happened.

SBKO then does everything else for you: the ragdoll, holding them down, the healing rules, the timer that wakes them, the coming-to,
and - with SkyrimNet - what the AI and the people around them know about it.

> **Needs:** SimpleBleedoutKO **2.3.0 or later** (`SBKO_API.ApiVersion()` returns **2**). The `"awake"` type (bring someone round)
> needs **2.4.0** (`ApiVersion()` **3**). Everything below is Papyrus.

---

## 1. What you can do

| You call | What happens |
|---|---|
| `SBKO_API.KnockOut(...)` | SBKO knocks the NPC out (or kills them - see "types") |
| `SBKO_API.WakeUp(...)` | an NPC SBKO holds wakes up |
| `SBKO_API.KnockOut(...)` with type `"awake"` | an NPC SBKO holds is **brought round**: awake at once, only briefly dazed (2.4.0) |
| `SBKO_API.GetKOType(...)` | how SBKO holds them right now ("" = not knocked out by SBKO) |
| `SBKO_API.Holds(...)` | True while SBKO holds them knocked out |

And two **events** your mod can listen to:

| Event | When |
|---|---|
| `SBKO_KnockedOut` | a knock-out (or a kill you asked for) happened - or did NOT happen, with the reason |
| `SBKO_WokeUp` | the NPC is awake again - or SBKO lost them (they died, another mod took them) |

These events fire for **every** knock-out SBKO makes - your own, other mods', and SBKO's normal combat knock-outs - so a mod can also
just *listen* without ever calling `KnockOut`.

The events are **SKSE mod events** for your scripts. They are not SkyrimNet events: the AI does not see them. If you want the AI to know
something, your script pushes its own SkyrimNet line when the event arrives (section 6).

---

## 2. Step 1 - a gate script (so your mod still loads without SBKO)

Never call `SBKO_API` from your main script directly: if a player does not have SBKO, Papyrus would complain. Put the calls in a small
**gate script** of global functions, and only call it when SBKO is installed.

```papyrus
Scriptname MyMod_SBKOGate Hidden
; Compile against a COPY of SBKO's Scripts/Source/SBKO_API.psc (in your compile path only - never ship that copy;
; SBKO's own SBKO_API.pex comes with SBKO).

Int Function ApiVersion() Global
    Return SBKO_API.ApiVersion()
EndFunction

Bool Function KnockOut(Actor akTarget, Actor akBy, String asType, Float afHours, Bool abMarks, Int aiNarrateKO, Int aiNarrateWake) Global
    Return SBKO_API.KnockOut(akTarget, akBy, "MyMod", asType, afHours, abMarks, aiNarrateKO, aiNarrateWake)
EndFunction

Bool Function WakeUp(Actor akTarget) Global
    Return SBKO_API.WakeUp(akTarget, "MyMod")
EndFunction

Bool Function BringRound(Actor akTarget, Actor akBy, Int aiNarrateWake) Global   ; SBKO 2.4.0+ (ApiVersion 3)
    Return SBKO_API.KnockOut(akTarget, akBy, "MyMod", "awake", 0.0, True, 0, aiNarrateWake)
EndFunction

String Function GetKOType(Actor akTarget) Global
    Return SBKO_API.GetKOType(akTarget)
EndFunction
```

In your main script:

```papyrus
Bool Function SBKOReady()
    ; SimpleBleedoutKO_001.esp is a LIGHT (ESL) plugin: Game.GetModByName does not see it - look for one of its records instead
    If Game.GetFormFromFile(0x803, "SimpleBleedoutKO_001.esp") == None
        Return False
    EndIf
    Return MyMod_SBKOGate.ApiVersion() >= 2
EndFunction
```

`"MyMod"` is your **source name**. Pick something unique (e.g. `"MyMod.dart"`): it comes back in both events, so you can tell your own
knock-outs from everyone else's.

---

## 3. Step 2 - knock someone out

```papyrus
If SBKOReady()
    Bool bAsked = MyMod_SBKOGate.KnockOut(akVictim, Game.GetPlayer(), "combat", 0.0, True, 1, 1)
EndIf
```

The arguments, in order:

| Argument | What to pass |
|---|---|
| target | the NPC |
| aggressor | who did it (`None` = nobody). SkyrimNet's line names them; for a kill, they are the killer |
| type | see the table below |
| hours | game hours until SBKO's timer wakes them; `0` = SBKO's own 6-12 hours. A heal always wakes them sooner |
| marks | `False` = this knock-out leaves no mark of its own (today that is the choke's neck bruise) |
| narrate KO | how SkyrimNet is told they went down: `0` off, `1` out loud (nearby NPCs react), `2` quietly (they know and remember it), `-1` SBKO's own setting |
| narrate wake | the same, for when they wake up |

**Types:**

| Type | What it is |
|---|---|
| `"bleedout"` | SBKO's ordinary knock-out |
| `"combat"` | a hit knock-out (held at the Health they had) |
| `"choke"` | choked unconscious: SkyrimNet's prompts say so; a neck bruise if marks are on |
| `"sleep"` | a deep magical sleep: a hit or talking to them wakes them |
| `"dead"` | kills an ordinary NPC (refused for essential / protected NPCs) |
| `"dead_all"` | kills essential / protected NPCs too - a quest that keeps them alive still wins |
| `"awake"` | **brings round** an NPC SBKO holds (2.4.0) - see section 5. The aggressor is who brought them round |

`KnockOut` answers at once: **True** = accepted, the knock-out lands on the next frame; **False** = refused right away. Either way, the
`SBKO_KnockedOut` event follows with the real outcome and, on a refusal, the reason.

---

## 4. Step 3 - listen to SBKO's events

Register once per game load - from a quest or a player alias script (`OnInit` + `OnPlayerLoadGame`):

```papyrus
Function RegisterSBKO()
    RegisterForModEvent("SBKO_KnockedOut", "OnSBKOKnockedOut")
    RegisterForModEvent("SBKO_WokeUp", "OnSBKOWokeUp")
EndFunction

Event OnSBKOKnockedOut(String asEventName, String asArg, Float afNum, Form akSender)
    Actor akNpc = akSender as Actor
    If akNpc == None || StringUtil.Find(asArg, "|MyMod") < 0
        Return   ; not one of ours
    EndIf
    If afNum >= 1.0
        ; it happened. asArg = "<type>|MyMod" - e.g. "combat|MyMod", or "dead|MyMod" for a kill
    Else
        ; it did NOT happen. asArg = "<type>|MyMod|<the reason>"
    EndIf
EndEvent

Event OnSBKOWokeUp(String asEventName, String asArg, Float afNum, Form akSender)
    Actor akNpc = akSender as Actor
    If akNpc == None || StringUtil.Find(asArg, "|MyMod") < 0
        Return
    EndIf
    If afNum >= 1.0
        ; they are awake and free. asArg = "<reason>|MyMod": heal / timer / woken / api / brought / load
        ; a wake YOU asked for (WakeUp or "awake") adds a third part: "<reason>|<whose knock-out>|MyMod"
    Else
        ; SBKO lost them. asArg = "died|MyMod", "taken|MyMod" (another mod took them) or "gone|MyMod"
    EndIf
EndEvent
```

(`StringUtil` is SKSE's: `StringUtil.Split(asArg, "|")` gives the parts - `[0]` the type or reason, `[1]` the source; on
`SBKO_WokeUp`, `[2]` is who asked for the wake, when a mod did. The `"|MyMod"` test above matches both your knock-outs and the wakes
you asked for.)

---

## 5. Step 4 - wake them, or finish them

```papyrus
MyMod_SBKOGate.WakeUp(akNpc)                                                  ; -> SBKO_WokeUp "api|MyMod|MyMod", 1
MyMod_SBKOGate.BringRound(akNpc, Game.GetPlayer(), 1)                          ; -> SBKO_WokeUp "brought|MyMod|MyMod", 1
MyMod_SBKOGate.KnockOut(akNpc, Game.GetPlayer(), "dead_all", 0.0, True, 0, 0)  ; -> SBKO_KnockedOut "dead_all|MyMod", 1
```

- `WakeUp` returns True when SBKO holds them. If their knock-out is still landing, SBKO wakes them at its next check (within about
  1.5 s) - the event comes then.
- **`WakeUp` vs `"awake"`.** `WakeUp` is a gentle wake: the full coming-to (three stages of confusion, about 3 minutes with SBKO's
  defaults). `"awake"` **brings them round**: someone slapped, shook or splashed them awake, so only the last, short stage of the
  coming-to runs (about 1 minute, mildly dazed), SBKO's line names who did it ("Lydia brings Zora round"), and the reason is
  `brought`. Use it for your own "revive" / "bring to" feature; the hours, marks and narrate-KO arguments are ignored for it.
- `"awake"` on someone SBKO does not hold is refused: `SBKO_KnockedOut "awake|MyMod|<reason>" 0` (e.g. "not knocked out by SBKO",
  "she is already coming round"). On SBKO 2.3.0 it is refused as an unknown type - check `ApiVersion() >= 3` first.
- A kill of someone SBKO holds sends **two** events: first `SBKO_WokeUp "died|…" 0` (SBKO lost them, the moment they die), then about a
  second later `SBKO_KnockedOut "dead_all|…" 1` (your kill is confirmed). Handle them in either order.

---

## 6. Who talks to SkyrimNet?

You choose with the two narration numbers:

- **Let SBKO talk** (`1` or `2`): SBKO sends a line when they go down ("X has been knocked out by Y and lies unconscious on the ground")
  and when they wake ("X wakes up after N hours").
- **Do it yourself** (`0`, `0`): SBKO stays silent, and your script pushes its own lines from the two events - for example with
  `SkyrimNetApi.RegisterPersistentEvent` (a memory) or `SkyrimNetApi.DirectNarration` (said out loud).

Either way, SBKO's own **prompt context** stays on while the NPC is down: SkyrimNet is told they are unconscious (they only breathe and
groan), what onlookers see, and - while they come to - that they are confused. For a `"choke"` it already says they are hoarse, with a
vague memory of a hand around their throat. Your own lines should add what SBKO does not say, or the AI reads it twice.

The one exception is `"awake"` with narrate wake **`0`**: that means *your mod tells this wake*. SBKO then sends no line **and** keeps
its own coming-to context silent for that wake, so the AI reads only your version. Ship your own SkyrimNet `.prompt` in your own
bundle (it can test SBKO's `SBKO_StateFaction` rank 1-3 = coming to, and your own state), or push a line from `SBKO_WokeUp`.
With `1` / `2`, SBKO's prompt tells a sharp wake ("someone has just brought them round, alert, a little dazed").

---

## 7. Good to know

- SBKO **refuses**: (for `"awake"`) anyone SBKO does not hold, or who is already coming round; the player; a dead, unloaded or non-NPC target; children and riders; ghosts; summons; someone another mod already
  holds unconscious; a brawl; someone SBKO already holds (for the knock-out types); `"dead"` on an essential / protected NPC. The reason
  is in the event (and in SBKO's log).
- Two `KnockOut` calls for the same NPC in the same moment: the second is refused ("already on its way").
- An NPC who is not in memory when an event is sent (after a load, or deleted) comes with **no sender**.
- If another mod takes the NPC (`"taken"`) and later hands them back still unconscious, SBKO holds them again as **its own** knock-out
  (source `SimpleBleedoutKO`).
- A save made in the split second while a knock-out lands can lose that one `SBKO_KnockedOut` event. The same goes for `"awake"`:
  a load right after the call can drop it with no answer, and a save made in the split second of the wake finishes, on load, as an
  ordinary heal wake (`heal|…`, the full coming-to).
- Several wake requests for the same NPC are all answered, in order: the first one wakes them; a later `"awake"` is refused with
  "she is already coming round".
- Your choices (type, narration, marks) are saved with the game.

---

## 8. Test it with the console

Select an NPC in the console, then type:

| Command | What to look for in `Documents/My Games/<game>/SKSE/SimpleBleedoutKO.log` |
|---|---|
| `sbko api combat ko1 wake1` | `[api] event SBKO_KnockedOut on 0x… ('combat\|console.api', 1)` |
| `sbko api wake` | `[api] event SBKO_WokeUp on 0x… ('api\|console.api\|console.api', 1)` |
| `sbko api awake` | `('brought\|console.api\|console.api', 1)` - you are the one who brought them round |
| `sbko api awake wake0` | the same, with no SkyrimNet line and SBKO's coming-to context silent |
| `sbko api type` | the type, or "" |
| `sbko api dead_all` | `('dead_all\|console.api', 1)` |

The options after the type: a number = hours, `ko0`-`ko2` / `wake0`-`wake2` = narration, `nomarks` = no marks (up to three of them).

---

## 9. A complete little example - a "knock-out dart"

```papyrus
Scriptname MyMod_DartEffect extends ActiveMagicEffect

Event OnEffectStart(Actor akTarget, Actor akCaster)
    If Game.GetFormFromFile(0x803, "SimpleBleedoutKO_001.esp") == None || MyMod_SBKOGate.ApiVersion() < 2
        Return   ; no SBKO: do nothing (or your own fallback)
    EndIf
    ; a 2-hour sleep; SBKO tells SkyrimNet quietly; no marks
    MyMod_SBKOGate.KnockOut(akTarget, akCaster, "sleep", 2.0, False, 2, 2)
EndEvent
```

The full reference is the header of `Scripts/Source/SBKO_API.psc`.
