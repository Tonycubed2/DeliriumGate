#include "KillMoveWatch.h"
#include "DeathCheck.h"
#include "GameCalls.h"
#include "Rules.h"
#include "Settings.h"

namespace KillMoveWatch
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		bool              g_inKillMove = false;
		Clock::time_point g_started{};
		bool              g_checkPending = false;
		Clock::time_point g_ended{};
		int               g_attempts = 0;

		// the NPCs in the player's kill move (flagged "in a kill move" next to the player while it runs)
		std::vector<RE::ActorHandle> g_victims;
		bool                         g_victimCheckPending = false;
		constexpr double             kVictimCheckSeconds = 1.5;   // after the kill move ends
		constexpr float              kVictimRange = 600.0f;       // game units from the player

		void NoteVictims(RE::PlayerCharacter* a_player)
		{
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			const auto at = a_player->GetPosition();
			for (auto& handle : lists->highActorHandles) {
				auto ptr = handle.get();
				auto* actor = ptr.get();
				if (!actor || actor == a_player || !actor->IsInKillMove() || actor->GetPosition().GetDistance(at) > kVictimRange) {
					continue;
				}
				if (std::find(g_victims.begin(), g_victims.end(), handle) == g_victims.end()) {
					g_victims.push_back(handle);
					logger::info("Player kill move: on {:08X} {}", actor->GetFormID(), actor->GetName());
				}
			}
		}

		// A kill move always kills its victim. When it is broken off (seen: the victim thrown into a ragdoll in
		// the middle of it, Maximum Carnage having already cut her head off) the game never kills her, and she
		// gets up again. Finish the death the kill move should have dealt.
		void CheckVictims(RE::PlayerCharacter* a_player)
		{
			for (auto& handle : g_victims) {
				auto ptr = handle.get();
				auto* actor = ptr.get();
				if (!actor) {
					continue;
				}
				const auto id = actor->GetFormID();
				const char* name = actor->GetName();
				if (DeathCheck::IsReallyDead(actor)) {
					continue;
				}
				if (actor->IsInKillMove()) {
					logger::info("Player kill move: {:08X} {} is in another kill move: left to it", id, name);
					continue;
				}
				if (actor->IsEssential()) {
					logger::info("Player kill move: {:08X} {} survived it, but is essential: left alive", id, name);
					continue;
				}
				auto* process = actor->GetActorRuntimeData().currentProcess;
				if (actor->IsDeleted() || actor->IsMarkedForDeletion() || actor->IsDisabled() || !actor->Is3DLoaded() || !process ||
					!process->InHighProcess()) {
					logger::info("Player kill move: {:08X} {} survived it, but is being unloaded: left to the game", id, name);
					continue;
				}
				const bool dead = DeathCheck::FinishDeath(actor, a_player);
				logger::info("Player kill move: {:08X} {} still alive {:.1f} s after it ended: killed by DeliriumGate{}", id, name,
					kVictimCheckSeconds, dead ? "" : " - but she is STILL ALIVE");
			}
			g_victims.clear();
		}

		double Seconds(Clock::duration a_d)
		{
			return std::chrono::duration<double>(a_d).count();
		}

		bool Synced(RE::Actor* a_actor)
		{
			static const RE::BSFixedString kIsSynced{ "bIsSynced" };
			bool synced = false;
			return a_actor->GetGraphVariableBool(kIsSynced, synced) && synced;
		}

		bool ControlsOk()
		{
			auto* controls = RE::ControlMap::GetSingleton();
			return !controls || (controls->IsFightingControlsEnabled() && controls->IsMenuControlsEnabled());
		}

		void EnablePlayerControls()
		{
			auto* factory = RE::IFormFactory::GetConcreteFormFactoryByType<RE::Script>();
			auto* script = factory ? factory->Create() : nullptr;
			if (!script) {
				logger::error("Player kill move: could not create a script to run EnablePlayerControls");
				return;
			}
			script->SetCommand("EnablePlayerControls");
			script->CompileAndRun(nullptr);
			delete script;
		}

		// ---------------------------------------------------------------- 5: NPCs
		struct NpcState
		{
			Clock::time_point killMoveSince{};
			bool              inKillMove = false;
			Clock::time_point headlessSince{};
			bool              headless = false;
			std::uint32_t     seen = 0;
		};
		std::unordered_map<RE::FormID, NpcState> g_npcs;
		std::uint32_t                            g_npcTick = 0;

		bool HeadCut(RE::Actor* a_actor)
		{
			if (auto* limbs = a_actor->extraList.GetByType<RE::ExtraDismemberedLimbs>()) {
				if (limbs->limbs & (1u << RE::BGSBodyPartDefs::LIMB_ENUM::kHead)) {
					return true;
				}
			}
			if (auto* root = a_actor->Get3D(false)) {
				static const RE::BSFixedString kHeadBone{ "NPC Head [Head]" };
				if (auto* head = root->GetObjectByName(kHeadBone); head && head->local.scale < 0.01f) {
					return true;
				}
			}
			return false;
		}

		RE::Actor* KillerOf(RE::Actor* a_actor)
		{
			auto& rt = a_actor->GetActorRuntimeData();
			if (auto k = rt.myKiller.get(); k) {
				return k.get();
			}
			if (auto t = rt.currentCombatTarget.get(); t) {
				return t.get();
			}
			return nullptr;
		}

		void NpcTick(RE::PlayerCharacter* a_player, Clock::time_point a_now)
		{
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			++g_npcTick;
			for (auto& handle : lists->highActorHandles) {
				auto ptr = handle.get();
				auto* actor = ptr.get();
				if (!actor || actor == a_player || !actor->Is3DLoaded() || actor->IsDisabled() || actor->IsDeleted()) {
					continue;
				}
				if (DeathCheck::IsReallyDead(actor)) {
					g_npcs.erase(actor->GetFormID());
					continue;
				}
				const auto id = actor->GetFormID();
				auto&      st = g_npcs[id];
				st.seen = g_npcTick;
				const char* name = actor->GetName();

				// stuck kill move flag
				const bool km = actor->IsInKillMove();
				if (km && !st.inKillMove) {
					st.killMoveSince = a_now;
				}
				st.inKillMove = km;
				if (km && Settings::npcKillMoveWatch && Seconds(a_now - st.killMoveSince) > Settings::npcKillMoveStuckSeconds && !Synced(actor)) {
					actor->GetActorRuntimeData().boolFlags.reset(RE::Actor::BOOL_FLAGS::kIsInKillMove);
					logger::info("NPC kill move: {:08X} {} still flagged after {:.1f} s with no paired animation running: flag cleared (she can be hurt again)",
						id, name, Seconds(a_now - st.killMoveSince));
					st.inKillMove = false;
				}

				// alive without a head
				if (!Settings::headlessKill) {
					continue;
				}
				const bool cut = HeadCut(actor);
				if (!cut) {
					st.headless = false;
					continue;
				}
				if (!st.headless) {
					st.headless = true;
					st.headlessSince = a_now;
					logger::info("Headless: {:08X} {} has her head cut off but is alive", id, name);
				}
				if (actor->IsInKillMove() || Synced(actor)) {
					st.headlessSince = a_now;  // a paired animation still has her: it may still kill her itself
					continue;
				}
				if (Seconds(a_now - st.headlessSince) < Settings::headlessSeconds) {
					continue;
				}
				if (actor->IsEssential()) {
					logger::info("Headless: {:08X} {} is alive without a head, but essential: left alive", id, name);
					st.headlessSince = a_now + std::chrono::hours(1);
					continue;
				}
				auto* process = actor->GetActorRuntimeData().currentProcess;
				if (!process || !process->InHighProcess()) {
					continue;
				}
				auto* killer = KillerOf(actor);
				const bool dead = DeathCheck::FinishDeath(actor, killer);
				logger::info("Headless: {:08X} {} alive {:.1f} s without a head: killed by DeliriumGate (credited to {}){}", id, name,
					Seconds(a_now - st.headlessSince), killer ? killer->GetName() : "nobody", dead ? "" : " - but she is STILL ALIVE");
				st.headlessSince = a_now;  // if it did not take, try again after the same wait
			}
			for (auto it = g_npcs.begin(); it != g_npcs.end();) {
				it = it->second.seen != g_npcTick ? g_npcs.erase(it) : std::next(it);
			}
		}
	}

	void Tick()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !player->Get3D()) {
			return;
		}
		const auto now = Clock::now();
		if (Settings::npcKillMoveWatch || Settings::headlessKill) {
			if (auto* ui = RE::UI::GetSingleton(); !ui || !ui->GameIsPaused()) {
				NpcTick(player, now);
			}
		}
		if (!Settings::playerKillMoveWatch) {
			return;
		}
		const bool inKillMove = player->IsInKillMove();

		if (inKillMove && !g_inKillMove) {
			g_started = now;
			g_checkPending = false;
			if (!g_victimCheckPending) {
				g_victims.clear();
			}
		}
		if (inKillMove) {
			NoteVictims(player);
			const auto age = Seconds(now - g_started);
			if (age > Settings::playerKillMoveStuckSeconds && !Synced(player)) {
				player->GetActorRuntimeData().boolFlags.reset(RE::Actor::BOOL_FLAGS::kIsInKillMove);
				logger::info("Player kill move: still flagged after {:.1f} s with no paired animation running: flag cleared", age);
				g_inKillMove = false;
				g_checkPending = true;
				g_ended = now;
				g_attempts = 0;
				g_victimCheckPending = true;
				return;
			}
		} else if (g_inKillMove) {
			logger::info("Player kill move ended after {:.1f} s", Seconds(now - g_started));
			g_checkPending = true;
			g_ended = now;
			g_attempts = 0;
			g_victimCheckPending = true;
		}
		g_inKillMove = inKillMove;

		if (g_victimCheckPending && !inKillMove && Seconds(now - g_ended) >= kVictimCheckSeconds) {
			g_victimCheckPending = false;
			if (Settings::enabled) {
				CheckVictims(player);
			}
			g_victims.clear();
		}

		if (!g_checkPending || inKillMove) {
			return;
		}
		const auto since = Seconds(now - g_ended);
		if (since < Settings::playerKillMoveControlsAfter) {
			return;
		}
		if (ControlsOk()) {
			g_checkPending = false;
			return;
		}
		if (const char* reason = Rules::StartReason(player)) {
			logger::info("Player kill move: controls off {:.1f} s after it ended, but {}: left alone", since, reason + 14);
			g_checkPending = false;
			return;
		}
		if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) {
			return;  // a menu has the game: look again when it closes
		}
		EnablePlayerControls();
		++g_attempts;
		logger::info("Player kill move: fighting / menu controls still off {:.1f} s after it ended: EnablePlayerControls (attempt {}) -> {}",
			since, g_attempts, ControlsOk() ? "controls back" : "still off");
		if (ControlsOk() || g_attempts >= 3) {
			g_checkPending = false;
		} else {
			g_ended = now;  // try again after the same wait
		}
	}
}
