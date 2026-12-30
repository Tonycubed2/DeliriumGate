#pragma once

// 20: a knock-down that never ends: ragdolled, no usable controls (a follower: lies there) until a loading screen.
// Seen on the player (Treva's Watch, 2026-12-30 00:55:36 to 00:56:15 at least).
//
// How Skyrim 1.6.1170 does it (Address Library AE IDs):
//   39895 knocks an actor down: knock state 2, ragdoll into the physics world, action KnockDown = behavior event
//         "Ragdoll", which must bring Master_Behavior (0_master.hkx) into its state FullyRagdoll (23).
//   39896 every frame: 2 -> 1; once the body lies still, 40150: action GetUp = event "GetUpBegin", knock state 5.
//   Only FullyRagdoll listens to "GetUpBegin": 0.5 s later its timer sends "GetUpStart", which moves the behavior to
//         GetUpFromRagdoll (24) and, through 42879, the knock state to 6. "GetUpEnd" ends it all (39897).
// Knock state 5 therefore waits for an event only the behavior's ragdoll state can send, with no time limit. When the
// behavior missed "Ragdoll" (or left that state), it never comes. That is what the log showed: the player's behavior was
// back on its feet from 00:55:34.828 (idle, turning, shouting) while his body was still an 18-body ragdoll in state 5.
//
// The repair gives the behavior the event it missed, and Skyrim then does its own get-up:
//   - knocked down (1-5), but the behavior is in none of its ragdoll states: "RagdollInstant"; once it is there and the
//     get-up had already been asked for (5), the knock state goes back to 1 so that Skyrim asks again;
//   - in FullyRagdoll and state 5 without a "GetUpStart": "GetUpBegin" again, later "GetUpStart";
//   - state 6 with the behavior already back on its feet, or nothing of this helped: Skyrim's own end (39897).
// 21: the behavior's state is read from the graph's active nodes (20 read the shared template and always got "unknown", so
// its first two repairs never ran), and a repair counts only when it is checked afterwards: knock state normal, not
// ragdolled, the behavior out of its ragdoll and get-up states, the player's body drawn at its place. If not, the actor goes
// through a genuine knock-down with force 0 (Skyrim's own function, what PushActorAway ends in) and so through the whole
// get-up; at most 3 times, then "FAILED" in the log and left alone for a minute. An actor already left like that (a save
// made while stuck) is found by her behavior sitting in a ragdoll state while Skyrim has her standing.
// Every case is logged, with who called Skyrim's knock-down (module and address) and the last hits.
namespace KnockFix
{
	void Install();  // data loaded: knock-down hook (log only) and the player's hits
	void Tick();     // main thread, from the watch
	void Reset(RE::Actor* a_actor, const std::string& a_why);  // main thread: a complete reset (GetUpFix, when its own repairs did not hold)
	void Verify(RE::Actor* a_actor, const std::string& a_why);  // main thread: check her in a second, reset her if she is not all right
	void Clear();    // a loading screen opens
}
