#pragma once

// Stretched bodies, and bodies drawn away from the NPC. 19 replaces 18's way (below: why it was wrong).
//
// While Delirium has anyone on her feet, it puts the ragdoll of every NPC within 600 units into the physics world
// ([Bodies] bCollide, its world::Add), so that a thrown body stops against them, and takes it out again 3 s later. It
// counts on those bodies staying keyframed on her animation. They do not. SkyrimSE.exe 1.6.1170, Address Library:
//   - 63562, each physics step: without ragdoll controls in the behavior's output it ends in the passive update, 58292;
//   - 58292 turns every keyframed body dynamic (60908, type 1) and drives none: limp;
//   - 58292 clears isRigidBodyControllerEnabled (driver +0xC8) but never isPoweredControllerEnabled (+0xC7). Once a
//     reaction set that, it stays on until the driver is reset;
//   - 63563, after the step, calls 58293: with either flag on, it writes the pose of the RAGDOLL BODIES over her
//     animated pose, and that is what is drawn.
// A bone whose bhkBlendCollisionObject has blendStrength 0 (+0x28) is led by its body as well (78910).
// So an NPC who only stood near a fight could be drawn from limp bodies while she herself walked or fell on.
//
// 18 sent those bodies onto her DRAWN bones each step. When the drawn bones come from the bodies, that is a circle with
// nothing tying it to where she is: bodies and drawn body stayed behind together (Inigo 2026-12-29 02:36:12, 397 units
// off, bodies at 0.00 m/s) or ran away together (a bandit, 4309 units), and every repair (GetUpFix) put her back only
// until Delirium added the ragdoll again.
//
// What this does, at the cause: a standing NPC nobody drives (not Delirium's, not knocked down, not dead) gets 58292's
// own "no time passes" branch. It sets both flags from the behavior's output and changes no body, so she is drawn from
// her animation. Bodies an earlier reaction left dynamic are handed back with the function Skyrim's own get-up ends
// with (keyframed, bones lead their bodies). They still are in the world, so Delirium's bodies still meet them.
// A knocked-down NPC and one Delirium has are not touched: a tumble stays a tumble.
//
// Any other living NPC whose ragdoll joints are pulled more than fTornJointDistance apart for fTornJointSeconds has them
// closed again (18): each body moved back to its joint, turned as it was.
namespace StandBodies
{
	void Install();                   // data loaded: the hook on the passive driver update
	void Tick();                      // main thread, from the watch
	void Taken(RE::Actor* a_actor);   // Delirium is taking her now: hands off at once, not at the next Tick
	bool        MoveBodies(RE::Actor* a_actor, const RE::NiPoint3& a_by);  // main thread (GetUpFix, 21): her ragdoll bodies moved, pose kept
	std::string Driven(RE::Actor* a_actor);                                // which ragdoll update runs for her, for the log
	void Clear();                     // main thread: a loading screen opens
}
