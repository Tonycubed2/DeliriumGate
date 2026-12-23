#pragma once

// 14: Skyrim Delirium's frost reaction on a LIVING NPC. A channelled frost spell (Frostbite) hits 10-20 times a
// second; every hit asks Delirium to "bring her in", it freezes her, she falls, shivers on the ground, gets up and
// the next tick of the same stream knocks her down again (seen: one Vampire Fledgling knocked down 6 times in a
// minute by a follower's Frostbite, looking like a twitching corpse).
//
// Where Delirium decides (SkyrimDeliriumCore.dll 3.2, from its PDB): Engine::OnHit (RVA 0xBA360) takes the
// element (1 = frost, "frost spell" from its element-name table at RVA 0x2AACE8) and, before anything else,
// calls Engine::Eligible(actor, "frost spell", quiet) at RVA 0xBA43F; false -> OnHit returns (0xBAF4D) without
// bringing her in (Activate) and without the channel reaction (Channel, RVA 0xCACB0) - on the ground or standing.
// DeliriumGate already hooks Eligible, so the gate is decided there.
//
// The rule: once frost has knocked her down, frost cannot bring her in again while she is down, nor for
// fFrostKnockdownCooldown seconds after she is back on her feet. Other hits (melee, arrows, fire...) still play.
namespace FrostGate
{
	// true: Delirium must not react to this frost hit
	bool Blocks(RE::Actor* a_actor, const char* a_why);
	// main thread, from the watch: notices her falling and getting up again
	void Tick();
}
