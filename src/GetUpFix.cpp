#include "GetUpFix.h"
#include "Core.h"
#include "Settings.h"

namespace GetUpFix
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		std::unordered_map<RE::FormID, Clock::time_point> g_since;  // first seen stuck (main thread only)

		const char* Name(RE::Actor* a_actor)
		{
			const char* n = a_actor ? a_actor->GetName() : nullptr;
			return n && *n ? n : "(no name)";
		}

		bool HeldByDelirium(RE::Actor* a_actor)
		{
			const auto handle = a_actor->GetHandle();
			std::uint32_t native = 0;
			static_assert(sizeof(handle) == sizeof(native));
			std::memcpy(&native, &handle, sizeof(native));
			for (const auto h : Core::ActiveHandles()) {
				if (h == native) {
					return true;
				}
			}
			return false;
		}

		void Check(RE::Actor* a_actor, Clock::time_point a_now, std::unordered_map<RE::FormID, Clock::time_point>& a_next)
		{
			if (!a_actor || a_actor->IsDead() || !a_actor->Is3DLoaded()) {
				return;
			}
			auto* state = a_actor->AsActorState();
			if (state->GetKnockState() != RE::KNOCK_STATE_ENUM::kGetUp || a_actor->IsInRagdollState() || HeldByDelirium(a_actor)) {
				return;
			}
			if (auto* controller = a_actor->GetCharController(); controller && controller->context.currentState != RE::hkpCharacterStateType::kOnGround) {
				return;  // still falling or in the air: not standing yet
			}
			const auto id = a_actor->GetFormID();
			auto       it = g_since.find(id);
			const auto since = it != g_since.end() ? it->second : a_now;
			a_next[id] = since;
			const double stuck = std::chrono::duration<double>(a_now - since).count();
			if (stuck < Settings::stuckGetUpSeconds) {
				return;
			}
			state->actorState1.knockState = RE::KNOCK_STATE_ENUM::kNormal;  // what Skyrim's own get-up end does
			a_actor->EvaluatePackage();
			a_next.erase(id);
			logger::info("Stuck get-up: {:08X} {}: standing but still in Skyrim's get-up state after {:.1f} s (knock state 6, not ragdolled, "
			             "not held by Delirium): knock state set back to normal, AI package picked again",
				id, Name(a_actor), stuck);
		}
	}

	void Tick()
	{
		if (!Settings::fixStuckGetUp) {
			return;
		}
		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			return;
		}
		const auto now = Clock::now();
		std::unordered_map<RE::FormID, Clock::time_point> next;
		for (auto& h : lists->highActorHandles) {
			if (auto actor = h.get()) {
				Check(actor.get(), now, next);
			}
		}
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			Check(player, now, next);
		}
		g_since = std::move(next);
	}
}
