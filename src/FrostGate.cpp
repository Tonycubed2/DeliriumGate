#include "FrostGate.h"
#include "GameCalls.h"
#include "Settings.h"

#include <unordered_map>

namespace FrostGate
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		constexpr double kFrostCausedWithin = 3.0;  // she went down this soon after frost was allowed on her: frost did it
		constexpr double kForgetAfter = 30.0;       // nothing happening for this long: forget her

		struct State
		{
			RE::ActorHandle   handle{};
			Clock::time_point lastAllowed{};
			Clock::time_point cooldownUntil{};
			Clock::time_point lastSeen{};
			bool              frostDown = false;  // frost knocked her down and she is not up yet
			bool              cooling = false;    // up again, inside the cooldown
			int               skipped = 0;        // frost hits kept away from Delirium in this knockdown + cooldown
		};

		std::mutex                             g_lock;
		std::unordered_map<RE::FormID, State>  g_states;

		double Seconds(Clock::duration a_d)
		{
			return std::chrono::duration<double>(a_d).count();
		}

		bool IsDown(RE::Actor* a_actor)
		{
			return a_actor->AsActorState()->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal || a_actor->IsInRagdollState();
		}

		const char* Name(RE::Actor* a_actor)
		{
			const char* n = a_actor ? a_actor->GetName() : nullptr;
			return n && *n ? n : "(no name)";
		}
	}

	bool Blocks(RE::Actor* a_actor, const char* a_why)
	{
		if (!a_actor || !a_why || Settings::frostKnockdownCooldown <= 0.0f || std::strcmp(a_why, "frost spell") != 0) {
			return false;
		}
		const auto now = Clock::now();
		const bool down = IsDown(a_actor);
		const auto id = a_actor->GetFormID();

		std::scoped_lock lock(g_lock);
		auto& s = g_states[id];
		s.handle = a_actor->GetHandle();
		s.lastSeen = now;

		const char* why = nullptr;
		double      left = 0.0;
		if (s.frostDown && down) {
			why = "still down from the last frost knockdown";
		} else if (!down && now < s.cooldownUntil) {
			why = "frost cooldown after she got up";
			left = Seconds(s.cooldownUntil - now);
		}
		if (why) {
			if (s.skipped++ == 0) {
				if (left > 0.0) {
					logger::info("Frost gate: {:08X} {}: frost re-knockdown skipped ({}, {:.1f} s left)", id, Name(a_actor), why, left);
				} else {
					logger::info("Frost gate: {:08X} {}: frost re-knockdown skipped ({})", id, Name(a_actor), why);
				}
			}
			return true;
		}
		s.lastAllowed = now;
		return false;
	}

	void Tick()
	{
		if (Settings::frostKnockdownCooldown <= 0.0f) {
			return;
		}
		const auto now = Clock::now();
		std::scoped_lock lock(g_lock);
		for (auto it = g_states.begin(); it != g_states.end();) {
			auto& s = it->second;
			auto  ptr = s.handle.get();
			auto* actor = ptr.get();
			if (!actor || GameCalls::IsDead(actor)) {
				if (s.skipped > 0) {
					logger::info("Frost gate: {:08X}: gone or dead; {} frost hits had been kept away from Delirium", it->first, s.skipped);
				}
				it = g_states.erase(it);
				continue;
			}
			const bool down = IsDown(actor);
			if (!s.frostDown && down && s.lastAllowed != Clock::time_point{} && Seconds(now - s.lastAllowed) <= kFrostCausedWithin) {
				s.frostDown = true;
				s.cooling = false;
				s.skipped = 0;
				s.lastSeen = now;
				logger::info("Frost gate: {:08X} {}: down from frost; frost cannot knock her down again until {:.0f} s after she is up",
					it->first, Name(actor), Settings::frostKnockdownCooldown);
			} else if (s.frostDown && !down) {
				s.frostDown = false;
				s.cooling = true;
				s.cooldownUntil = now + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(Settings::frostKnockdownCooldown));
				s.lastSeen = now;
				logger::info("Frost gate: {:08X} {}: back on her feet ({} frost hits kept away while she was down); frost cooldown {:.0f} s",
					it->first, Name(actor), s.skipped, Settings::frostKnockdownCooldown);
				s.skipped = 0;
			} else if (s.cooling && now >= s.cooldownUntil) {
				s.cooling = false;
				logger::info("Frost gate: {:08X} {}: frost cooldown over ({} frost hits kept away during it)", it->first, Name(actor), s.skipped);
				s.skipped = 0;
			}
			if (!s.frostDown && now >= s.cooldownUntil && Seconds(now - s.lastSeen) > kForgetAfter) {
				it = g_states.erase(it);
				continue;
			}
			++it;
		}
	}
}
