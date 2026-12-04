#pragma once

// Player kill move watchdog (main thread, from the watch):
//  - the player still flagged "in a kill move" long after any kill move lasts, and no paired animation
//    running: the flag is cleared
//  - a moment after one of the player's kill moves ends, fighting (draw weapon) and menu controls are
//    still off and no other mod has the player: controls are switched back on (EnablePlayerControls)
//  - 1.5 s after one of the player's kill moves ends, its victim still alive (the kill move was broken off,
//    e.g. she was thrown into a ragdoll mid-way): the game's own death is dealt, credited to the player
// Kill moves can leave the player like that when they are interrupted (the victim's corpse, gore,
// another hit), and they are on again now that Delirium no longer switches them off.
// 5: every NPC, not only the player's kill moves:
//  - an NPC still flagged "in a kill move" fNpcStuckSeconds after it started, with no paired animation running:
//    the flag is cleared (while it is on, the game ignores hits on her: she could not be hurt)
//  - a living NPC whose head has been cut off (the game's own dismember record, or her head bone scaled to
//    nothing by a decapitation mod), out of any paired animation for fHeadlessSeconds: killed (the game's
//    own death, credited to her killer / combat target). Seen: a kill move cut a bandit's head off, broke
//    off before its kill, and he got up and fought on headless and unhurtable.
namespace KillMoveWatch
{
	void Tick();
}
