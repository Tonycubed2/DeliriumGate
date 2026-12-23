#pragma once

// Loading screen guard: when the loading screen opens, a standing NPC whose ragdoll bodies are in the Havok world
// (Delirium's [Bodies]: it puts them in while she stands near one of its NPCs, and during a high fall) has them taken
// out again with the game's own RemoveRagdollFromWorld. Delirium lets its NPCs go at the loading screen (Engine::
// ReleaseAll) but leaves the bodies it added in the world; seen 2026-12-23: Inigo taken into a high fall by Delirium 3.2
// in Windhelm 1.4 s before the player went into Hjerim, released at the loading screen, and 0.7 s later the game
// crashed in the physics step on his head-neck ragdoll joint (SkyrimSE.exe+C04A2A, read at address 0).
namespace LoadGuard
{
	void Register();
}
