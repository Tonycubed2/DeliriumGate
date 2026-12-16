# DeliriumGate

SKSE plugin that puts [Skyrim Delirium](https://www.nexusmods.com/skyrimspecialedition/mods/196333) by Zorkanne33 last in line.
Delirium only plays its vanilla reactions and steps aside for kill moves, paired animations, OStim scenes and
Maximum Carnage deaths. Delirium itself is not modified, and none of its files are included here.

License: GPL-3.0-or-later (see `LICENSE`). Third-party notices: `THIRD_PARTY_NOTICES.txt`.

```
Targets: Skyrim SE 1.5.97, AE 1.6.1170, 1.7.99 and 1.7.104 (Address Library, version independent).
Requires: SKSE, Address Library for SKSE Plugins, Skyrim Delirium 3.2, 3.1, 2.5, 2.4, 1.4.5 or 1.4.4 (Nexus 196333).
Works with: Maximum Carnage (MaximumCarnage.esp), Dismembering Framework, Frozen Electrocuted
Combustion (FEC.esp), VioLens and vanilla kill moves, OStim Standalone.

Built against CommonLibSSE-NG 16.2.0 at C:\dllmaker\CommonLibSSE-NG
(taken from the CommonLibSSEPath_NG environment variable when it is set). Uses MinHook (vcpkg).

What it does
------------
Skyrim Delirium goes last. It only plays its vanilla reactions (blows, arrows, spells, staggers,
bumps, explosions, Skyrim's own ragdolls) and steps aside when something else has the NPC:

  Kill moves      An NPC in a kill move (victim, or her attacker is in one) is left alone, killing
                  blow included. Delirium can no longer switch kill moves / kill cams off, and the
                  KillMove global it left at 0 in your save is set back to 1 on load.
  Paired anims    An NPC in a synced animation (bIsSynced) is left alone.
  Maximum Carnage NPCs that carry a Carnage gore spell die the vanilla way: Delirium does not hold
                  them at 1 health ("dying on her feet"), so Carnage gets the death and does its
                  gore. One that dies while Delirium is driving her is handed back at once.
  Dismembering    A killing blow Dismembering Framework may dismember (by its own MCM settings:
  Framework       who, "if fatal", the killer's weapon type, races it has limbs for) is the
                  game's own death, so DF can cut. DF's dice roll still decides each time.
  FEC             A killing blow while a fire / frost / shock / drain / sun effect is on her (FEC's
                  own cause-of-death rules) is the game's own death, so Frozen Electrocuted
                  Combustion can freeze, burn or electrocute her. Delirium never picks up those
                  corpses.
  Stuck dying     An NPC Delirium keeps "dying on her feet" for more than 8 s (its own limit is
                  3 s) gets her death finished: Delirium is made to let her go, and if she is
                  still alive DeliriumGate kills her, credited to the same killer.
  Diagnostics     [TwitchWatch]: a corpse near you that never stops moving is logged with
                  everything that can hold or drive its ragdoll; first-person switch blocks too.
  Other mods      OStim scene actors (OStim.esp faction 0xD93) by default, plus any factions,
                  keywords, magic effects or hit-source plugins listed in DeliriumGate.ini.
  Ragdolls        Delirium takes over Skyrim's ragdoll only when a real hit put the NPC there.
                  A script push, a grab or another mod's ragdoll is left to that mod.

An NPC Delirium is already driving is handed back (through Delirium's own Release) within one
watch tick (50 ms) of any of these starting.

How (Delirium itself is not changed)
------------------------------------
SkyrimDelirium.dll loads a copy of SkyrimDeliriumCore.dll (so it can reload it). DeliriumGate
finds that copy by its DeliriumCore_Get export and hooks five functions in it (MinHook):
  Engine::Eligible     the check Delirium makes before taking an NPC
  Engine::Activate     where Delirium really takes an NPC
  Engine::TryTakeOver  Delirium taking over Skyrim's ragdoll
  Engine::OnKill       Delirium taking a killing blow (dying on her feet)
  Engine::NoKillMoves  Delirium switching kill moves / kill cams off
and calls Engine::Release to hand an NPC back. Addresses are from the 1.4.4 core and its PDB;
the hook bytes are checked before hooking. On another Delirium build the five hooks are found
by pattern (each one only if it is unique), and Release is off until DeliriumGate is updated.
After Delirium's console "reload" the new core is found and hooked again (checked every 2 s).

Delirium's own INI
------------------
"SkyrimDelirium.ini (kill moves on)" is Delirium 1.4.4's SkyrimDelirium.ini with
bNoKillMoves=0 and bNoKillCams=0 ([Deaths]). DeliriumGate already stops those two settings, but
with them at 0 Delirium never touches kill moves even before the gate hooks it. To use it, rename
it to SkyrimDelirium.ini and put it in place of Delirium's own (SKSE\Plugins\SkyrimDelirium.ini).

One build folder only: build
Output: build\Release\DeliriumGate.dll and .pdb

Build (Developer Command Prompt for VS 2022), one line at a time:
  cd /d C:\dllmaker\DeliriumGate
  cmake --preset vs2022-windows
  cmake --build build --config Release

Install (its own MO2 mod, any priority):
  SKSE\Plugins\DeliriumGate.dll
  SKSE\Plugins\DeliriumGate.pdb
  SKSE\Plugins\DeliriumGate.ini

11: Skyrim Delirium 3.2 is a known build, every gate and Release included (addresses from the PDB 3.2
  ships; code checked against 3.1: same layout, same core API 8).

10: Skyrim Delirium 3.1 is a known build, every gate and Release included. 3.1 ships no PDB: its
  addresses were found by matching its code against 2.5 (same layout, same core API 8).

1.0.13: Skyrim Delirium 2.4 is a known build, like 1.4.4 and 1.4.5: every gate (start, take, ragdoll,
  death, kill moves) and handing back NPCs Delirium already moves (Release) work on it. Addresses come
  from the SkyrimDeliriumCore.pdb that 2.4 ships; the engine's layout (lock, NPC list) was checked in
  its code and is unchanged. 1.0.12 on 2.4 missed the "take" gate (Engine::Activate's first bytes
  changed) and had Release off.

1.0.12: Skyrim Delirium 2.x support for the death hook. Delirium 2.x rebuilt its engine, so the
  pattern for Engine::OnKill no longer matched: deaths DeliriumGate gives to other mods (Maximum
  Carnage, Dismembering Framework, FEC) were held by Delirium instead, and the finish for NPCs left
  dying on their feet (stuck at 1 health) never ran. On builds DeliriumGate does not know by time stamp, the
  death hook now goes on the core's own exported table (DeliriumCore_Get, the onKill entry the host
  calls from Character::KillImpl): core API versions 4 to 7 (Delirium 1.4 to 2.2) and 8 (newer, 2.4 included).
  Handing back NPCs Delirium already moves (Release) is still off on 2.x: it needs the engine's
  internal layout, which changed.

1.0.11: crash fix for the stuck-dying finish (1.0.8 to 1.0.10), on SE and AE. CommonLibSSE-NG 6.7.0
  (the library DeliriumGate is built with) declares one virtual function too many in TESObjectREFR,
  so DeliriumGate's "kill her" called the slot after KillImpl: Actor::DrinkPotion, with the killer
  as the "potion". That is the crash in MagicItem::GetCostActorValue (1.0.10's "broken spell" was
  a wrong reading) and the new one in MagicCaster::DirectlyApplySpell. Checked against the Character
  vtable of SkyrimSE.exe 1.5.97 and 1.6.1170. KillImpl, IsInFaction and IsDead are now called by
  their Address Library IDs, and DeliriumGate is now built with CommonLibSSE-NG 16.2.0 (fixed there
  since 6.7.1). The 1.0.10 cast-interrupt / broken-spell checks are removed.
  [OtherMods] sFactions (OStim's scene faction) had the same fault: "is she in this faction" ran
  Actor::ForEachPerk with the faction as the visitor, which ran the faction's destructor and gave a
  random answer. Fixed the same way.
  [TwitchWatch] diagnostics only: endless-twitching corpses and first-person switch blocks are logged.

1.0.10: crash fix for the stuck-dying finish (1.0.8). Killing an NPC makes the game finish or cancel
  what her spell casters hold; a Thief whose caster held a broken spell crashed the game in
  MagicItem::GetCostActorValue. Now a stuck NPC who is casting has her cast interrupted first and is
  killed on a later tick; one whose caster holds a broken spell, or who is being unloaded or deleted,
  is not killed (she dies at the next loading screen, as without DeliriumGate). Logged.

1.0.9: [FEC] (on when FEC.esp is loaded): Frozen Electrocuted Combustion reads the cause of death
  from the victim's magic effects when she dies; Delirium's "dying on her feet" delayed the death
  until those effects were gone, so FEC showed nothing. A killing blow while a fire, frost, shock,
  drain or sun effect is on her (FEC's rules: hostile + detrimental, its keywords / Absorb, its MCM
  chances above 0, not on ghosts, children, summons or FEC_NoDeathEffects) is now the game's own
  death, and Delirium never picks those corpses up (bKeepCorpses).

1.0.8: [Dismembering] (on when Dismembering Framework.esm is loaded): a killing blow DF may
  dismember is the game's own death. Delirium's "dying on her feet" kept NPCs alive at 1 health,
  and DF only dismembers on a hit that really kills, so it never got to cut.
  [DeathCheck] bFinishStuckDying (on): Delirium sometimes never finished a death it took; the NPC
  stayed alive, not fighting, in a broken pose (T-pose) until the next loading screen (seen in logs
  for 2 and 9 minutes). 8 s after the killing blow her death is finished (Delirium's release first,
  then the game's own death). Logged as "Stuck dying: ...".
  An NPC whose killing blow Delirium took may now go into Delirium's collapse ragdoll even with no
  fresh hit: the "vanilla hit" ragdoll rule refused that and left her alive in Skyrim's ragdoll.

1.0.7: Skyrim Delirium 1.4.5 is a known build (addresses from its PDB), so handing NPCs back stays on.
  1.4.5 has the same hooked functions and the same engine layout as 1.4.4; only the addresses moved.

1.0.6: [KillMoves] bPlayerKillMoveWatch (on): after one of the player's kill moves, if fighting /
  menu controls stay off (walks, but no weapon and no menus), EnablePlayerControls is run (up to 3
  tries, not while another mod has the player or a menu pauses the game). A kill move flag stuck on
  the player for 10 s with no paired animation is cleared. Logged as "Player kill move: ...".

1.0.5: the 30 s "corpse of a death Delirium did not get" rule only applies to a really dead NPC.
  1.0.4 also applied it to essential followers (Willow, Herika, Inigo) after a "killing blow" that
  only knocked them down, keeping Delirium off them while alive.

1.0.4: a death the gate gives to the game (kill move, Carnage, player kill) stays the game's: for
  30 s Delirium may not pick the corpse up ("died into Skyrim's ragdoll: taking over" and its dying
  writhe). Dead Carnage NPCs are also refused when Delirium tries to take them directly (Activate).
  Fixes a Carnage kill-move victim writhing for 2 s after the kill (her torso kept moving).

1.0.3: [DeathCheck] (on by default): 3 s and 8 s after an NPC dies, if she is dead but still not
  in ragdoll (stuck on her feet or looping a death animation), DeliriumGate sends RagdollInstant.
  Logged as "Death check: ...". Own code (not Death Idle Fix's), which still covers loads.

1.0.2: [KillMoves] bYieldPlayerKills (off by default): when 1, Delirium never takes the player's
  killing blows, so kill cams can play on every kill.

1.0.1: "Maximum Carnage corpse" now means really dead (dying/dead life state). 1.0.0 used
  Actor::IsDead(true), which is also true for a knocked-down NPC, so Delirium lost Carnage NPCs
  right after it staggered them. Corpse ragdolls are left to Delirium (Carnage corpses excepted)
  and "ragdoll takeover" lines are logged at most every 30 s per NPC.

Log: Documents\My Games\Skyrim Special Edition\SKSE\DeliriumGate.log
  Each time Delirium is made to step aside: NPC form ID, name, where (killing blow, ragdoll
  takeover, take, handed back...) and why. Delirium's own log shows "released (DeliriumGate: ...)".
```

<!-- gpl-notice -->
## License and copyright

Copyright (C) 2026 tonycubed2

DeliriumGate is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.

It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details: `LICENSE` in this repository, or https://www.gnu.org/licenses/gpl-3.0.html.

It is built with CommonLibSSE NG, which is licensed under GPL-3.0-or-later WITH the Modding Exception AND the GPL-3.0 Linking Exception (with Corresponding Source), so the plugin is distributed under GPL-3.0. Its complete source code is this repository: https://github.com/Tonycubed2/DeliriumGate
