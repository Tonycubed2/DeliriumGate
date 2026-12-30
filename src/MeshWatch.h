#pragma once

// 18: the witness for stretched meshes, whatever stretches them (ragdoll, SMP cloth, a mod's own copy of the bones).
// Every 0.5 s, each NPC near the player: the bone transforms each skinned mesh is really drawn from
// (NiSkinInstance::boneWorldTransforms) against the drawn NPC COM bone. One farther than fStretchedMeshDistance is
// logged once with its mesh and bone, who holds her, and whether the mesh reads the bone itself or somebody's copy
// of it (Delirium's meshes read a copy while it has her). It changes nothing.
namespace MeshWatch
{
	void Tick();  // main thread, from the watch
}
