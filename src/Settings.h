#pragma once

namespace Settings
{
	// [General]
	inline bool  enabled = true;
	inline bool  logYields = true;           // log every time Delirium is made to step aside
	inline float logRepeatSeconds = 3.0f;    // same NPC + same reason is logged at most this often

	// [KillMoves]
	inline bool killMovesYield = true;         // NPC (or its attacker) in a kill move: Delirium stays out
	inline bool protectKillMoves = true;       // Delirium may not switch kill moves / kill cams off
	inline bool restoreKillMoveGlobal = true;  // on load, KillMove global 0 (left in the save by Delirium) -> 1
	inline bool yieldPlayerKills = false;      // the player's killing blows are always the game's own death (kill cams); off by default

	inline bool  playerKillMoveWatch = true;          // player left stuck after a kill move: fix it
	inline float playerKillMoveStuckSeconds = 10.0f;  // kill move flag still on after this long: cleared
	inline float playerKillMoveControlsAfter = 2.0f;  // controls still off this long after it ended: switched on

	// 5: NPCs (any kill move, not only the player's)
	inline bool  npcKillMoveWatch = true;          // NPC kill move flag stuck with no paired animation: cleared
	inline float npcKillMoveStuckSeconds = 10.0f;  // after this long
	inline bool  headlessKill = true;              // a living NPC with her head cut off is killed (the death the kill move / gore should have dealt)
	inline float headlessSeconds = 2.0f;           // after she has been headless and out of any paired animation this long

	// [TwitchWatch] corpses that never stop moving (logged), and why first person is blocked
	inline bool  twitchWatch = true;
	inline bool  settleCorpses = true;        // 5: a corpse still twitching is stopped (its bodies' speed set to 0) until it lies still
	inline bool  holdSpareSkeleton = true;    // 12: Maximum Carnage's unused second skeleton in a corpse is held still
	inline float settleAfterSeconds = 6.0f;   // dead at least this long
	inline float settleDamping = 5.0f;        // 6: linear and angular damping put on her bodies (game ragdolls: 0.1 / 0.05)
	inline float stubbornDamping = 30.0f;     // 13: a corpse still moving 5 s after she was settled gets this damping instead (0 = off)
	inline bool  stopFallenPieces = true;     // 13: a piece of a corpse that fell out of the world is held where it is

	// [Frost] 14: after frost knocked an NPC down, frost cannot knock her down again for this long once she is up (0 = off)
	inline float frostKnockdownCooldown = 6.0f;

	// [PairedAnimations]
	inline bool pairedYield = true;  // NPC in a synced/paired animation (bIsSynced): Delirium stays out

	// [Carnage]
	inline std::string carnagePlugin = "MaximumCarnage.esp";
	inline bool        carnageYieldDeaths = true;     // Carnage NPCs die the vanilla way (no "dying on her feet")
	inline bool        carnageReleaseCorpses = true;  // a Carnage NPC that dies while Delirium has her is handed back at once
	inline bool        carnageYieldAll = false;       // Carnage NPCs never get Delirium at all (not even hit reactions)

	// [Dismembering] Dismembering Framework (DismemberingFramework.dll + its .esm)
	inline std::string dfPlugin = "Dismembering Framework.esm";
	inline bool        dfYieldDeaths = true;  // a killing blow DF may dismember is the game's own death (DF needs her really dead)
	inline bool        dfCheckRaces = true;   // only races DF has limbs for (Data\SKSE\DismemberingFramework\*_DATA.json)

	// [FEC] Frozen Electrocuted Combustion (po3_FEC.dll + FEC.esp)
	inline std::string fecPlugin = "FEC.esp";
	inline bool        fecYieldDeaths = true;   // a fire / frost / shock / drain / sun death FEC may show is the game's own death
	inline bool        fecKeepCorpses = true;   // Delirium never picks those corpses up (frozen, charred, ash...)

	// [Ragdoll]
	inline bool  ragdollVanillaOnly = true;  // take over Skyrim's ragdoll only right after a real hit (shout, explosion, blow...)
	inline float ragdollHitWindow = 1.0f;    // seconds after that hit

	// [OtherMods]
	inline std::vector<std::string> factions{ "OStim.esp|0xD93" };  // NPC in one of these factions: another mod has her
	inline std::vector<std::string> keywords;                       // keyword editor IDs on the NPC or her race
	inline std::vector<std::string> effectKeywords;                 // active magic effects with one of these keywords
	inline std::vector<std::string> effectPlugins;                  // active magic effects from these plugins
	inline std::vector<std::string> sourcePlugins;                  // hits whose weapon/spell comes from these plugins
	inline float                    sourceBlockSeconds = 1.0f;      // how long such a hit keeps Delirium away

	// [DeathCheck]
	inline bool  deathCheckEnabled = true;  // a dead NPC still not in ragdoll after these times gets RagdollInstant
	inline float deathCheckFirst = 3.0f;    // seconds after death
	inline float deathCheckSecond = 8.0f;   // and once more

	inline bool  finishStuckDying = true;   // Delirium kept an NPC "dying on her feet" too long: finish her death
	inline float stuckDyingSeconds = 8.0f;  // seconds after the killing blow (Delirium's own limit is 3 s)

	// 16: an actor left in Skyrim's get-up knock state while already standing (GetUpFix.h)
	inline bool  fixStuckGetUp = true;
	inline float stuckGetUpSeconds = 6.0f;
	// 20: a knock-down that never ends (KnockFix.h)
	inline bool  fixKnockDown = true;
	inline float stuckKnockPlayerSeconds = 4.0f;  // when Skyrim's own get-up cannot be restarted: end it after this long without change
	inline float stuckKnockSeconds = 8.0f;        // the same for NPCs
	// 17: a standing actor whose ragdoll bodies move by themselves and drag her drawn body away (GetUpFix.h)
	inline bool  fixLooseRagdoll = true;
	inline float looseRagdollSeconds = 1.5f;
	inline float looseRagdollDistance = 100.0f;

	// [Stretch] 18: StandBodies.h, MeshWatch.h
	inline bool  keepBodiesOnHer = true;         // a standing NPC's ragdoll bodies in the physics world follow her animation, never the other way round
	inline float leftBehindDistance = 40.0f;     // units: a body farther than this from its bone is put back at once
	inline bool  closeTornJoints = true;         // ragdoll joints pulled apart are closed again
	inline float tornJointDistance = 20.0f;      // units
	inline float tornJointSeconds = 0.15f;
	inline bool  meshWatch = true;               // log a mesh drawn with a bone far from the NPC (changes nothing)
	inline float stretchedMeshDistance = 250.0f; // units from her COM

	// [Release]
	inline bool          releaseHeld = true;   // an NPC Delirium already has is handed back when another mod takes her
	inline std::uint32_t watchIntervalMs = 50; // how often that is checked (main thread)

	void Load();
}
