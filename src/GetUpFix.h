#pragma once

// 16: an actor left in Skyrim's "getting up" knock state while she is already standing. Seen on Herika
// (Bloodlet Throne, 2026-12-26): frost knocked her down (02:05:12), Skyrim Delirium took her over during the get-up
// with its own stagger and "standing recovery" (02:05:15-02:05:19), and Skyrim's own get-up never finished: a
// minute later her knock state was still 6 (kGetUp), not ragdolled, on the ground, and she did not move at all
// (an actor's AI does not move her while she is knocked/getting up).
//
// 17: the repair now ends the get-up the whole way Skyrim does, not only its knock state. SkyrimSE.exe 1.6.1170's
// own end of a get-up (Address Library 39897) first takes the actor's ragdoll out of the physics world (every
// behavior graph's RemoveRagdollFromWorld, BSIRagdollDriver slot 3) and, when one was taken out, sets her 3D's
// collision layer back to biped (NiAVObject::SetCollisionLayer, 77998, layer 8) and her skeleton's bodies back to
// keyframed (NiAVObject::SetMotionType, 77866, type 4, recursive, not forced, activate); when none was in the world it
// calls NiAVObject::UpdateRigidConstraints(false, 1, 1) (78103) and every graph's SetRagdollConstraintsFromBhkConstraints
// (slot 7, through 38090). Only then does it clear the knock state bits ("and dword ptr [actor+0xC8], 0xF1FFFFFF" at
// 0x1407116D0). Version 16 cleared the bits only: her ragdoll bodies stayed in the world, dynamic, on the dead-biped
// layer (32), so they simulated on their own while her AI walked her on, and her drawn body followed them
// (2026-12-29: Willow dragged along the ground and thrown into the sky after 00:17:12, Inigo drawn 5 m above his real
// place after 00:17:49, Herika drawn 145 m above hers after 00:16:47 and 00:17:57; the corpses near them were logged
// touching "a living actor ... (layer 32) x18" afterwards).
//
// 17 also repairs an actor already in that state (loose ragdoll): alive, knock state normal, not ragdolled, not held
// by Delirium, not riding, sitting or in a paired animation, with skeleton bodies in the physics world that move by
// themselves and her drawn COM bone fLooseRagdollDistance or more from where it belongs, for fLooseRagdollSeconds:
// the same end of a get-up for the body (ragdoll out of the world, biped layer, keyframed).
//
// 21: that repair was counted as done without a look at the result (2026-12-30 01:30:43 to 01:30:54: Stalleo "repaired" 7
// times, drawn 335 to 371 units off each time). Now a skeleton Skyrim is not redrawing (out of sight) is told apart and left
// alone, and a repair that does not hold is followed by another one: her bodies brought to her, then a complete reset
// (KnockFix), then nothing for a minute.
namespace GetUpFix
{
	void Tick();  // main thread, from the watch

	// for KnockFix (20), main thread
	bool        EndBody(RE::Actor* a_actor);      // ragdoll out of the physics world, body back on its animation
	std::string BodyText(RE::Actor* a_actor);     // bodies, speed, place, for the log
	float       ComOff(RE::Actor* a_actor);       // game units: her drawn COM bone from where it belongs; -1 without one
	float       FastestBody(RE::Actor* a_actor);  // m/s, of the bodies in the physics world
}
