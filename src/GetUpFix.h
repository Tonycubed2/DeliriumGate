#pragma once

// 16: an actor left in Skyrim's "getting up" knock state while she is already standing. Seen on Herika
// (Bloodlet Throne, 2026-12-26): frost knocked her down (02:05:12), Skyrim Delirium took her over during the get-up
// with its own stagger and "standing recovery" (02:05:15-02:05:19), and Skyrim's own get-up never finished: a
// minute later her knock state was still 6 (kGetUp), not ragdolled, on the ground, and she did not move at all
// (an actor's AI does not move her while she is knocked/getting up).
//
// Skyrim ends a knock state by clearing those 3 bits of ActorState1 (Actor +0xC8, bits 25-27, mask 0x0E000000):
// SkyrimSE.exe 1.6.1170 does "and dword ptr [actor+0xC8], 0xF1FFFFFF" itself at 0x140711204 and 0x1407116D0.
// The repair does the same for an actor that has been in kGetUp, standing, out of ragdoll and not held by
// Delirium, for fStuckGetUpSeconds (a real get-up animation takes 2-3 s), then has her AI pick its package again.
namespace GetUpFix
{
	void Tick();  // main thread, from the watch
}
