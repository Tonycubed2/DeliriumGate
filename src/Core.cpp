#include "Core.h"
#include "FrostGate.h"
#include "DeathCheck.h"
#include "Rules.h"
#include "Settings.h"
#include "StandBodies.h"

#include <Windows.h>
#include <Psapi.h>
#include <MinHook.h>

// Reverse engineered from Skyrim Delirium 1.4.4 (Nexus 196333), SkyrimDeliriumCore.dll built
// 2026-10-27 02:10:03 UTC (PE time stamp 0x6AE0403B, image size 0x2F8000), with its own PDB.
// 1.4.5 (time stamp 0x6AE1C2B0, image size 0x2FD000): same functions, same signatures, same first bytes,
// same Engine layout; only the RVAs moved (table kKnownBuilds below). RVAs below are 1.4.4's.
//
//   delirium::Engine::Eligible(Actor*, const char* why, bool quiet) const -> bool    RVA 0x0A4360
//       the check before Delirium takes an NPC; React, OnHit, OnBump and OnKill all call it
//   delirium::Engine::Activate(Actor*, bool, bool) -> bool                           RVA 0x0C4860
//       where Delirium really takes an NPC; OnHit, React, TryTakeOver, DyingOnFeet, OnKey call it
//   delirium::Engine::TryTakeOver(Actor*, bool dead)                                 RVA 0x0C8540
//       called every frame for an NPC in Skyrim's ragdoll (from AfterAnimation)
//   delirium::Engine::OnKill(Actor* victim, Actor* killer, float, bool, bool) -> bool RVA 0x0BB060
//       true = Delirium keeps her alive at 1 health and plays the death itself ("dying on her feet")
//   delirium::Engine::NoKillMoves()                                                  RVA 0x00E060
//       sets the KillMove global to 0 (saved in the save!) and fKillCamBaseOdds / bVATSDisable
//   delirium::Engine::Release(size_t index, const char* why)                         RVA 0x0C8260
//       unshows, restores joints, erases m_active[index], updates g_count; called under the lock
//   delirium::Engine::Get() -> Engine&                                               RVA 0x00BAB0
//   std::atomic<int> delirium::g_count (NPCs Delirium drives)                        RVA 0x2D00F4
//   Engine + 0x78: std::mutex (the lock AfterAnimation takes before Release)
//   Engine + 0xC8 / 0xD0: std::vector<std::unique_ptr<Active>> begin / end
//   Active + 0x00: the NPC's handle (uint32)
//
// Delirium 2.x (Nexus 2.0 to 2.4): the engine was split and rebuilt, so the 1.4.4 first bytes of
// Engine::OnKill no longer match and the death hook was lost. Every build since 1.4 exports
// DeliriumCore_Get() -> const CoreApi*, the table the host (SkyrimDelirium.dll) calls the core
// through; its onKill entry is what the host calls from Character::KillImpl for every NPC death
// (source: github.com/YoucefNabil/skyrim-delirium, plugin/src/core_api.h and host/main.cpp).
// When the pattern search cannot find Engine::OnKill, that entry is hooked instead:
//   CoreApi + 0x00: std::uint32_t version (kCoreApi)
//   onKill: bool (*)(Actor* victim, Actor* killer, float damage, bool sendEvent, bool ragdollInstant)
//     versions 4 to 7 (1.4.x to 2.2): CoreApi + 0x68
//     version 8 (after 2.2, 2.4 included; beginStagger added before onStagger): CoreApi + 0x70
namespace Core
{
	namespace
	{
		// Builds read from their own PDBs. Engine layout: see layout below (2.5 changed it).
		struct KnownBuild
		{
			const char*   name;
			DWORD         stamp;
			DWORD         imageSize;
			std::uint32_t eligible, activate, tryTakeOver, onKill, noKillMoves;
			std::uint32_t get, release, count;
			// first 8 bytes of eligible, activate, tryTakeOver, onKill, noKillMoves in this build; all zero: the
			// build is checked against the 1.4.4 patterns in HookDefs() (1.4.4 and 1.4.5)
			std::array<std::array<std::uint8_t, 8>, 5> head{};
			// true: the host's deaths come through the core API's onKill entry, which has Engine::OnKill inlined, so a
			// hook on Engine::OnKill never runs; the death hook goes on the API entry instead
			bool onKillViaApi = false;
			// 0: 1.4.x / 2.4: one std::mutex lock_ (+0x78) and a vector<unique_ptr<Active>> active_ (+0xC8), Active + 0 the
			//    handle, release = Engine::Release(index), Activate = bool(Actor*, bool, bool).
			// 1: 2.5: lock_ is a recursive_mutex (+0x78), the NPCs are an unordered_map<FormID, shared_ptr<Active>>
			//    activeById_ (list head +0xD8) under a shared_mutex activeMapLock_ (+0xC8); each Active has its own
			//    recursive_mutex at + 0 and its ActorHandle at +0x58; release = Engine::ReleaseActive(Active&, why) with
			//    lock_ and the NPC's own lock held, found through Engine::FindActive (returns a shared_ptr);
			//    Activate = shared_ptr<Active>(Actor*, unique_lock&, bool, bool, bool).
			int           layout = 0;
			std::uint32_t findActive = 0;
		};
		constexpr KnownBuild kKnownBuilds[] = {
			{ "Skyrim Delirium 1.4.4", 0x6AE0403B, 0x2F8000, 0x0A4360, 0x0C4860, 0x0C8540, 0x0BB060, 0x00E060, 0x00BAB0, 0x0C8260, 0x2D00F4 },
			{ "Skyrim Delirium 1.4.5", 0x6AE1C2B0, 0x2FD000, 0x0A4750, 0x0C4C50, 0x0C8930, 0x0BB450, 0x00E070, 0x00BAC0, 0x0C8650, 0x2D50F4 },
			// 2.4 (Nexus file 2026-12-02): addresses from the SkyrimDeliriumCore.pdb it ships (public symbols:
			// ?Eligible/?Activate/?TryTakeOver/?OnKill/?NoKillMoves/?Get/?Release@Engine@delirium, ?g_count@delirium),
			// same signatures as 1.4.4. Engine layout checked in Engine::ReleaseAll (core+E990) and Engine::Release
			// (core+DFA10): lock_ at +0x78, active_ at +0xC8/+0xD0, unchanged; Active + 0 is still the ActorHandle,
			// and Release still erases the entry and sets g_count (core+3069CC) itself.
			{ "Skyrim Delirium 2.4", 0x6B0FF919, 0x32F000, 0x0A6EC0, 0x0DB5D0, 0x0DFD20, 0x0BE9D0, 0x00E2D0, 0x00BCC0, 0x0DFA10, 0x3069CC,
				{ { { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44 },
					{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55 },
					{ 0x48, 0x8B, 0xC4, 0x44, 0x88, 0x40, 0x18, 0x48 },
					{ 0x48, 0x85, 0xD2, 0x74, 0x3D, 0x44, 0x8B, 0x0D },
					{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74 } } },
				// 2.4: the API's onKill (core+22A0) calls DieOnFeet (core+BEA20) itself; Engine::OnKill (core+BE9D0) is
				// never called, so Carnage deaths were never yielded and Delirium killed Carnage NPCs itself
				true },
			// 2.5 (Nexus file 2026-12-05): addresses from its SkyrimDeliriumCore.pdb (?Eligible/?Activate/?TryTakeOver/
			// ?OnKill/?NoKillMoves/?Get/?ReleaseActive/?FindActive@Engine@delirium, ?g_count@delirium). Checked in its code:
			// ReleaseAll (core+F450) locks lock_ at +0x78, then each Active's mutex at Active + 0, and calls ReleaseActive
			// (core+E4750); FindActive (core+EDA0) takes activeMapLock_ (+0xC8) shared, walks activeById_ (head +0xD8,
			// node + 0x10 FormID, + 0x18 Active*, + 0x20 its control block) and reads Active + 0x58 (the handle).
			// The API's onKill (core+2160) has OnKill inlined, as in 2.4 (Engine::OnKill is never called).
			{ "Skyrim Delirium 2.5", 0x6B1456C8, 0x33F000, 0x0A9DE0, 0x0DF7A0, 0x0E4BC0, 0x0C1F50, 0x00E550, 0x00BC30, 0x0E4750, 0x313F54,
				{ { { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44 },
					{ 0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41 },
					{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48 },
					{ 0x48, 0x85, 0xD2, 0x74, 0x3D, 0x44, 0x8B, 0x0D },
					{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74 } } },
				true, 1, 0x00EDA0 },
			// 3.1 (Nexus file 2026-12-08): ships no .pdb. Found by matching against 2.5: Eligible, Activate, TryTakeOver,
			// NoKillMoves and ReleaseActive by the function names their log lines carry; Get, FindActive and ReleaseAll by
			// their code (same as 2.5 but for addresses); OnKill is the function the core API's onKill (core+2320, the
			// same code as 2.5's core+2160) wraps, and is inlined there as before; g_count is what ReleaseActive stores
			// to (core+32E214). Source (plugin/src/core/engine.h, core_api.h) and code: same layout and API 8 as 2.5:
			// lock_ +0x78, activeMapLock_ +0xC8, activeById_ head +0xD8, node + 0x10/0x18, Active + 0x58 the handle.
			{ "Skyrim Delirium 3.1", 0x6B1772A8, 0x35A000, 0x0B9AE0, 0x0EFA70, 0x0F52F0, 0x0D1990, 0x00F0C0, 0x00C490, 0x0F4E80, 0x32E214,
				{ { { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44 },
					{ 0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41 },
					{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48 },
					{ 0x48, 0x85, 0xD2, 0x74, 0x3D, 0x44, 0x8B, 0x0D },
					{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74 } } },
				true, 1, 0x00FB40 },
			// 3.2 (Nexus file 2026-12-16): addresses from the SkyrimDeliriumCore.pdb it ships again (public symbols
			// ?Eligible/?Activate/?TryTakeOver/?OnKill/?NoKillMoves/?Get/?ReleaseActive/?FindActive@Engine@delirium@@ and
			// ?g_count@delirium@@). No 3.2 source was published (GitHub still at 3.1), so the layout was checked in the
			// code: Activate, ReleaseActive, FindActive, ReleaseAll, Get, NoKillMoves and OnKill are instruction for
			// instruction the same as 3.1 (every field offset included), and the core API is still version 8 with the
			// same onKill wrapper (core+2320). Eligible and TryTakeOver gained one check: an NPC carrying another mod's
			// "DeliriumIgnore" marker is skipped. Same layout as 2.5/3.1.
			{ "Skyrim Delirium 3.2", 0x6B2213D9, 0x35D000, 0x0B9AF0, 0x0F0A60, 0x0F62E0, 0x0D2920, 0x00F0C0, 0x00C490, 0x0F5E70, 0x331414,
				{ { { 0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44 },
					{ 0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41 },
					{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48 },
					{ 0x48, 0x85, 0xD2, 0x74, 0x3D, 0x44, 0x8B, 0x0D },
					{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74 } } },
				true, 1, 0x00FB40 },
		};

		constexpr std::size_t   kOffLock = 0x78;
		constexpr std::size_t   kOffActiveBegin = 0xC8;
		constexpr std::size_t   kOffActiveEnd = 0xD0;
		// layout 1 (2.5)
		constexpr std::size_t kOffMapLock = 0xC8;    // std::shared_mutex activeMapLock_ (an SRWLOCK)
		constexpr std::size_t kOffMapHead = 0xD8;    // activeById_'s list head node
		constexpr std::size_t kOffNodeActive = 0x18;  // list node: shared_ptr<Active> (Active*, control block)
		constexpr std::size_t kOffActiveHandle = 0x58;  // Active::actor

		// ---- originals ----
		using Eligible_t = bool (*)(void*, RE::Actor*, const char*, bool);
		using Activate_t = bool (*)(void*, RE::Actor*, bool, bool);
		// 2.5: returns std::shared_ptr<Active> through a hidden pointer (rdx); the unique_lock& comes after the actor
		using Activate25_t = void* (*)(void*, void*, RE::Actor*, void*, bool, bool, bool);
		using FindActive_t = void* (*)(void*, void*, RE::Actor*);
		using ReleaseActive_t = void (*)(void*, void*, const char*);
		using TryTakeOver_t = void (*)(void*, RE::Actor*, bool);
		using OnKill_t = bool (*)(void*, RE::Actor*, RE::Actor*, float, bool, bool);
		using NoKillMoves_t = void (*)(void*);
		using ApiOnKill_t = bool (*)(RE::Actor*, RE::Actor*, float, bool, bool);
		using GetCoreApi_t = const void* (*)();
		using Release_t = void (*)(void*, std::uint64_t, const char*);
		using Get_t = void* (*)();
		using Mtx_t = int (*)(void*);

		Eligible_t    g_eligible = nullptr;
		Activate_t    g_activate = nullptr;
		Activate25_t  g_activate25 = nullptr;
		FindActive_t  g_findActive = nullptr;
		int           g_layout = 0;
		TryTakeOver_t g_tryTakeOver = nullptr;
		OnKill_t      g_onKill = nullptr;
		NoKillMoves_t g_noKillMoves = nullptr;
		ApiOnKill_t   g_apiOnKill = nullptr;
		Release_t     g_release = nullptr;
		Get_t         g_get = nullptr;
		Mtx_t         g_mtxLock = nullptr;
		Mtx_t         g_mtxUnlock = nullptr;

		std::atomic<std::uintptr_t> g_base{ 0 };
		std::atomic<void*>          g_engine{ nullptr };
		std::atomic<int>*           g_count = nullptr;
		std::atomic<bool>           g_hooked{ false };
		std::atomic<bool>           g_canRelease{ false };
		std::atomic<bool>           g_killsAtOnce{ false };
		std::mutex                  g_installLock;
		bool                        g_mhReady = false;

		void Capture(void* a_engine)
		{
			if (a_engine) {
				g_engine.store(a_engine, std::memory_order_relaxed);
			}
		}

		// ---- detours ----
		bool HookEligible(void* a_engine, RE::Actor* a_actor, const char* a_why, bool a_quiet)
		{
			Capture(a_engine);
			if (Settings::enabled) {
				if (const char* reason = Rules::StartReason(a_actor)) {
					Rules::LogYield(a_actor, a_why ? a_why : "start", reason);
					return false;
				}
				// 14: Engine::OnHit asks Eligible(actor, "frost spell") before every frost reaction (verified in 3.2)
				if (FrostGate::Blocks(a_actor, a_why)) {
					return false;
				}
			}
			return g_eligible(a_engine, a_actor, a_why, a_quiet);
		}

		bool HookActivate(void* a_engine, RE::Actor* a_actor, bool a_b1, bool a_b2)
		{
			Capture(a_engine);
			if (Settings::enabled) {
				if (const char* reason = Rules::StartReason(a_actor)) {
					Rules::LogYield(a_actor, "take", reason);
					return false;
				}
			}
			StandBodies::Taken(a_actor);
			return g_activate(a_engine, a_actor, a_b1, a_b2);
		}

		// 2.5: an empty shared_ptr is Delirium's own "can't take her" (its callers check it)
		void* HookActivate25(void* a_engine, void* a_ret, RE::Actor* a_actor, void* a_actorLock, bool a_takeover, bool a_death, bool a_canEvict)
		{
			Capture(a_engine);
			if (Settings::enabled) {
				if (const char* reason = Rules::StartReason(a_actor)) {
					Rules::LogYield(a_actor, "take", reason);
					auto* out = static_cast<void**>(a_ret);
					out[0] = nullptr;
					out[1] = nullptr;
					return a_ret;
				}
			}
			StandBodies::Taken(a_actor);
			return g_activate25(a_engine, a_ret, a_actor, a_actorLock, a_takeover, a_death, a_canEvict);
		}

		// drop one reference of an MSVC shared_ptr control block (_Ref_count_base: vtable, _Uses + 8, _Weaks + 0xC;
		// _Destroy, then _Delete_this): the same steps as the core's own shared_ptr destructor (core+17130 in 2.5)
		void DropRef(void* a_ctrl)
		{
			if (!a_ctrl) {
				return;
			}
			auto* ctrl = static_cast<std::byte*>(a_ctrl);
			auto** vtable = *reinterpret_cast<void***>(ctrl);
			if (_InterlockedDecrement(reinterpret_cast<volatile long*>(ctrl + 0x8)) == 0) {
				reinterpret_cast<void (*)(void*)>(vtable[0])(a_ctrl);
				if (_InterlockedDecrement(reinterpret_cast<volatile long*>(ctrl + 0xC)) == 0) {
					reinterpret_cast<void (*)(void*)>(vtable[1])(a_ctrl);
				}
			}
		}

		void HookTryTakeOver(void* a_engine, RE::Actor* a_actor, bool a_dead)
		{
			Capture(a_engine);
			if (Settings::enabled) {
				if (const char* reason = Rules::RagdollReason(a_actor)) {
					Rules::LogYield(a_actor, "ragdoll takeover", reason);
					return;
				}
			}
			g_tryTakeOver(a_engine, a_actor, a_dead);
		}

		// true: another mod gets this death, Delirium must not hold it back
		bool YieldDeath(RE::Actor* a_victim, RE::Actor* a_killer)
		{
			if (Settings::enabled) {
				if (const char* reason = Rules::DeathReason(a_victim, a_killer)) {
					Rules::LogYield(a_victim, "killing blow", reason);
					Rules::NoteYieldedDeath(a_victim, reason);  // and Delirium may not pick up the corpse afterwards
					return true;
				}
			}
			return false;
		}

		bool HookOnKill(void* a_engine, RE::Actor* a_victim, RE::Actor* a_killer, float a_damage, bool a_b1, bool a_b2)
		{
			Capture(a_engine);
			if (YieldDeath(a_victim, a_killer)) {
				return false;  // the game's own death goes through: Carnage / the kill move get it
			}
			const bool held = g_onKill(a_engine, a_victim, a_killer, a_damage, a_b1, a_b2);
			if (held) {
				DeathCheck::NoteHeldDeath(a_victim, a_killer);  // watched: finished if Delirium leaves it hanging
			}
			return held;
		}

		// the same, on the core's exported onKill entry (Delirium 2.x)
		bool HookApiOnKill(RE::Actor* a_victim, RE::Actor* a_killer, float a_damage, bool a_sendEvent, bool a_ragdollInstant)
		{
			if (YieldDeath(a_victim, a_killer)) {
				return false;
			}
			const bool held = g_apiOnKill(a_victim, a_killer, a_damage, a_sendEvent, a_ragdollInstant);
			if (held) {
				DeathCheck::NoteHeldDeath(a_victim, a_killer);
			}
			return held;
		}

		void HookNoKillMoves(void* a_engine)
		{
			Capture(a_engine);
			if (Settings::enabled && Settings::protectKillMoves) {
				static std::atomic<bool> logged{ false };
				if (!logged.exchange(true)) {
					logger::info("Kept Delirium from switching kill moves / kill cams off ([KillMoves] bProtectKillMoves=1)");
				}
				return;
			}
			g_noKillMoves(a_engine);
		}

		// ---- finding the core ----
		std::uintptr_t FindCoreModule()
		{
			HMODULE modules[1024];
			DWORD   needed = 0;
			if (!K32EnumProcessModules(GetCurrentProcess(), modules, sizeof(modules), &needed)) {
				return 0;
			}
			const auto count = std::min<std::size_t>(needed / sizeof(HMODULE), std::size(modules));
			for (std::size_t i = 0; i < count; ++i) {
				if (GetProcAddress(modules[i], "DeliriumCore_Get")) {
					return reinterpret_cast<std::uintptr_t>(modules[i]);
				}
			}
			return 0;
		}

		std::wstring ModulePath(std::uintptr_t a_base)
		{
			wchar_t path[MAX_PATH]{};
			GetModuleFileNameW(reinterpret_cast<HMODULE>(a_base), path, MAX_PATH);
			return path;
		}

		std::string Narrow(const std::wstring& a_w)
		{
			std::string out;
			for (auto c : a_w) {
				out.push_back(c < 128 ? static_cast<char>(c) : '?');
			}
			return out;
		}

		const IMAGE_NT_HEADERS64* NtHeaders(std::uintptr_t a_base)
		{
			auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(a_base);
			return reinterpret_cast<const IMAGE_NT_HEADERS64*>(a_base + dos->e_lfanew);
		}

		// unique match of a byte pattern in the module's code; 0 if none or more than one
		std::uintptr_t ScanUnique(std::uintptr_t a_base, const std::vector<std::uint8_t>& a_pattern)
		{
			const auto* nt = NtHeaders(a_base);
			const auto* section = IMAGE_FIRST_SECTION(nt);
			std::uintptr_t found = 0;
			for (WORD s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section) {
				if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
					continue;
				}
				auto* begin = reinterpret_cast<const std::uint8_t*>(a_base + section->VirtualAddress);
				auto* end = begin + section->Misc.VirtualSize;
				auto* it = begin;
				while (true) {
					it = std::search(it, end, a_pattern.begin(), a_pattern.end());
					if (it == end) {
						break;
					}
					if (found) {
						return 0;  // not unique
					}
					found = reinterpret_cast<std::uintptr_t>(it);
					++it;
				}
			}
			return found;
		}

		struct HookDef
		{
			const char*               name;
			std::uint32_t             KnownBuild::*rva;
			std::vector<std::uint8_t> pattern;  // the function's first bytes in 1.4.4 (unique there)
			void*                     detour;
			void**                    original;
		};

		std::vector<HookDef> HookDefs()
		{
			return {
				{ "Engine::Eligible", &KnownBuild::eligible,
					{ 0x48, 0x89, 0x5C, 0x24, 0x10, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55, 0x56, 0x57, 0x48, 0x8D, 0x6C },
					reinterpret_cast<void*>(&HookEligible), reinterpret_cast<void**>(&g_eligible) },
				{ "Engine::Activate", &KnownBuild::activate,
					{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xA8, 0x68, 0xF9, 0xFF },
					reinterpret_cast<void*>(&HookActivate), reinterpret_cast<void**>(&g_activate) },
				{ "Engine::TryTakeOver", &KnownBuild::tryTakeOver,
					{ 0x48, 0x8B, 0xC4, 0x44, 0x88, 0x40, 0x18, 0x48, 0x89, 0x50, 0x10, 0x48, 0x89, 0x48, 0x08, 0x55 },
					reinterpret_cast<void*>(&HookTryTakeOver), reinterpret_cast<void**>(&g_tryTakeOver) },
				{ "Engine::OnKill", &KnownBuild::onKill,
					{ 0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0xF3, 0x0F, 0x11, 0x58, 0x20, 0x55, 0x56, 0x57, 0x41 },
					reinterpret_cast<void*>(&HookOnKill), reinterpret_cast<void**>(&g_onKill) },
				{ "Engine::NoKillMoves", &KnownBuild::noKillMoves,
					{ 0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89, 0x7C, 0x24, 0x18, 0x55, 0x48, 0x8D, 0x6C, 0x24, 0xA9, 0x48, 0x81, 0xEC },
					reinterpret_cast<void*>(&HookNoKillMoves), reinterpret_cast<void**>(&g_noKillMoves) },
			};
		}

		bool CreateAndEnable(const char* a_name, std::uintptr_t a_target, void* a_detour, void** a_original)
		{
			auto status = MH_CreateHook(reinterpret_cast<void*>(a_target), a_detour, a_original);
			if (status == MH_ERROR_ALREADY_CREATED) {
				// a reloaded core mapped at the same address as the old one: drop the stale entry, hook again
				MH_RemoveHook(reinterpret_cast<void*>(a_target));
				status = MH_CreateHook(reinterpret_cast<void*>(a_target), a_detour, a_original);
			}
			if (status != MH_OK) {
				logger::error("  {}: MH_CreateHook failed ({})", a_name, MH_StatusToString(status));
				return false;
			}
			status = MH_EnableHook(reinterpret_cast<void*>(a_target));
			if (status != MH_OK) {
				logger::error("  {}: MH_EnableHook failed ({})", a_name, MH_StatusToString(status));
				return false;
			}
			return true;
		}

		// Delirium 2.x: the death hook on the core's exported table (see the top of this file)
		bool InstallApiOnKill(std::uintptr_t a_base)
		{
			auto get = reinterpret_cast<GetCoreApi_t>(GetProcAddress(reinterpret_cast<HMODULE>(a_base), "DeliriumCore_Get"));
			auto* api = get ? static_cast<const std::byte*>(get()) : nullptr;
			if (!api) {
				logger::error("  OnKill (core API): DeliriumCore_Get gave nothing, not hooked");
				return false;
			}
			const auto  version = *reinterpret_cast<const std::uint32_t*>(api);
			std::size_t offset = 0;
			if (version >= 4 && version <= 7) {
				offset = 0x68;
			} else if (version == 8) {
				offset = 0x70;
			} else {
				logger::error("  OnKill (core API): core API version {} is not one DeliriumGate knows (4 to 8), not hooked", version);
				return false;
			}
			const auto target = *reinterpret_cast<const std::uintptr_t*>(api + offset);
			const auto* nt = NtHeaders(a_base);
			if (target < a_base || target >= a_base + nt->OptionalHeader.SizeOfImage) {
				logger::error("  OnKill (core API v{}): entry {:X} is outside the core, not hooked", version, target);
				return false;
			}
			if (!CreateAndEnable("OnKill (core API)", target, reinterpret_cast<void*>(&HookApiOnKill), reinterpret_cast<void**>(&g_apiOnKill))) {
				return false;
			}
			logger::info("  OnKill hooked through the core API (version {}) at core+{:X}", version, target - a_base);
			return true;
		}

		bool HookOne(std::uintptr_t a_base, const KnownBuild* a_known, const HookDef& a_def, std::size_t a_index)
		{
			std::uintptr_t target = 0;
			if (a_known) {
				const auto rva = a_known->*(a_def.rva);
				target = a_base + rva;
				const auto& head = a_known->head[a_index];
				const bool  ownHead = head[0] != 0;
				const void* expect = ownHead ? static_cast<const void*>(head.data()) : static_cast<const void*>(a_def.pattern.data());
				const auto  size = ownHead ? head.size() : a_def.pattern.size();
				if (std::memcmp(reinterpret_cast<const void*>(target), expect, size) != 0) {
					logger::error("  {}: bytes at RVA {:X} are not what {} has, not hooked", a_def.name, rva, a_known->name);
					return false;
				}
			} else {
				target = ScanUnique(a_base, a_def.pattern);
				if (!target) {
					logger::error("  {}: not found in this Delirium build, not hooked", a_def.name);
					return false;
				}
			}

			if (!CreateAndEnable(a_def.name, target, a_def.detour, a_def.original)) {
				return false;
			}
			logger::info("  {} hooked at core+{:X}", a_def.name, target - a_base);
			return true;
		}

		void* Engine()
		{
			if (auto* e = g_engine.load(std::memory_order_relaxed)) {
				return e;
			}
			if (g_get && Rules::IsMainThread()) {
				auto* e = g_get();
				g_engine.store(e);
				return e;
			}
			return nullptr;
		}
	}

	void Install(const char* a_when)
	{
		std::scoped_lock lock(g_installLock);

		const auto base = FindCoreModule();
		if (!base) {
			if (g_base.load()) {
				logger::warn("[{}] Delirium's core is no longer loaded; the gate waits for it", a_when);
				g_base = 0;
				g_hooked = false;
				g_canRelease = false;
				g_engine = nullptr;
			}
			return;
		}
		if (base == g_base.load()) {
			return;  // already done for this core
		}

		const bool reload = g_base.load() != 0;
		g_base = base;
		g_hooked = false;
		g_canRelease = false;
		g_engine = nullptr;
		g_count = nullptr;
		g_release = nullptr;
		g_layout = 0;
		g_findActive = nullptr;
		g_activate25 = nullptr;
		g_get = nullptr;

		const auto*       nt = NtHeaders(base);
		const KnownBuild* known = nullptr;
		for (const auto& build : kKnownBuilds) {
			if (nt->FileHeader.TimeDateStamp == build.stamp && nt->OptionalHeader.SizeOfImage == build.imageSize) {
				known = &build;
				break;
			}
		}
		logger::info("[{}] Delirium core {}found: {} at {:X} (time stamp {:08X}, size {:X}) - {}",
			a_when, reload ? "re" : "", Narrow(ModulePath(base)), base, nt->FileHeader.TimeDateStamp, nt->OptionalHeader.SizeOfImage,
			known ? std::string(known->name) + ", known build" : std::string("unknown build, searching by pattern"));

		{
			// how its deaths work: core API 8 (Delirium 2.4; source plugin/src/core/reactions/dying.cpp,
			// Engine::DieOnFeet) kills at once inside OnKill and returns true even when the game kept her alive
			// (essential, a brawl, a script); before, OnKill held her at 1 health until the death went through
			auto get = reinterpret_cast<GetCoreApi_t>(GetProcAddress(reinterpret_cast<HMODULE>(base), "DeliriumCore_Get"));
			const auto* api = get ? static_cast<const std::uint32_t*>(get()) : nullptr;
			const auto  apiVersion = api ? *api : 0u;
			g_killsAtOnce = apiVersion >= 8;
			logger::info("  core API version {}: {}", apiVersion,
				g_killsAtOnce ? "Delirium kills at once (NPCs it leaves alive were spared by the game: not finished)" :
								"Delirium holds a killed NPC at 1 health until the death goes through (stuck-dying finish watches it)");
		}

		if (!g_mhReady) {
			auto status = MH_Initialize();
			if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
				logger::critical("MH_Initialize failed ({}), the gate is OFF", MH_StatusToString(status));
				return;
			}
			g_mhReady = true;
		}

		int  hooked = 0;
		auto defs = HookDefs();
		if (known && known->layout == 1) {
			defs[1].detour = reinterpret_cast<void*>(&HookActivate25);
			defs[1].original = reinterpret_cast<void**>(&g_activate25);
		}
		for (std::size_t i = 0; i < defs.size(); ++i) {
			const auto& def = defs[i];
			const bool  isOnKill = std::string_view(def.name) == "Engine::OnKill";
			if (isOnKill && ((known && known->onKillViaApi) || (!known && !ScanUnique(base, def.pattern)))) {
				// Delirium 2.x: Engine::OnKill is inlined into (or changed behind) the core's exported table entry; the
				// death hook goes on that entry instead
				hooked += InstallApiOnKill(base) ? 1 : 0;
				continue;
			}
			hooked += HookOne(base, known, def, i) ? 1 : 0;
		}
		g_hooked = hooked > 0;
		logger::info("[{}] {} of {} gate hooks in place", a_when, hooked, defs.size());
		if (hooked < static_cast<int>(defs.size())) {
			logger::warn("Not every hook is in: Delirium may still act where the missing hook should stop it");
		}

		if (known) {
			if (auto* msvcp = GetModuleHandleW(L"msvcp140.dll")) {
				g_mtxLock = reinterpret_cast<Mtx_t>(GetProcAddress(msvcp, "_Mtx_lock"));
				g_mtxUnlock = reinterpret_cast<Mtx_t>(GetProcAddress(msvcp, "_Mtx_unlock"));
			}
			g_release = reinterpret_cast<Release_t>(base + known->release);
			g_layout = known->layout;
			g_findActive = known->findActive ? reinterpret_cast<FindActive_t>(base + known->findActive) : nullptr;
			g_get = reinterpret_cast<Get_t>(base + known->get);
			g_count = reinterpret_cast<std::atomic<int>*>(base + known->count);
			g_canRelease = g_mtxLock && g_mtxUnlock;
			if (g_canRelease) {
				logger::info("[{}] Release is available: NPCs Delirium already has are handed back when another mod takes them", a_when);
			} else {
				logger::error("[{}] _Mtx_lock/_Mtx_unlock not found in msvcp140.dll: Release off", a_when);
			}
		} else {
			logger::warn("[{}] Unknown Delirium build: only the start/death/ragdoll gates are on; handing NPCs back (Release) is off until DeliriumGate is updated for it", a_when);
		}
	}

	bool Hooked()
	{
		return g_hooked.load();
	}

	bool CanRelease()
	{
		return g_canRelease.load();
	}

	bool KillsAtOnce()
	{
		return g_killsAtOnce.load();
	}

	std::vector<std::uint32_t> ActiveHandles()
	{
		std::vector<std::uint32_t> handles;
		if (!CanRelease() || !g_count || g_count->load(std::memory_order_relaxed) <= 0) {
			return handles;
		}
		auto* engine = static_cast<std::byte*>(Engine());
		if (!engine) {
			return handles;
		}
		if (g_layout == 1) {
			auto* mapLock = reinterpret_cast<PSRWLOCK>(engine + kOffMapLock);
			AcquireSRWLockShared(mapLock);
			auto* head = *reinterpret_cast<std::byte**>(engine + kOffMapHead);
			for (auto* node = head ? *reinterpret_cast<std::byte**>(head) : nullptr; node && node != head;
				 node = *reinterpret_cast<std::byte**>(node)) {
				if (auto* act = *reinterpret_cast<std::byte**>(node + kOffNodeActive)) {
					handles.push_back(*reinterpret_cast<std::uint32_t*>(act + kOffActiveHandle));
				}
			}
			ReleaseSRWLockShared(mapLock);
			return handles;
		}
		g_mtxLock(engine + kOffLock);
		auto** begin = *reinterpret_cast<std::byte***>(engine + kOffActiveBegin);
		auto** end = *reinterpret_cast<std::byte***>(engine + kOffActiveEnd);
		for (auto** it = begin; it && it != end; ++it) {
			if (*it) {
				handles.push_back(*reinterpret_cast<std::uint32_t*>(*it));
			}
		}
		g_mtxUnlock(engine + kOffLock);
		return handles;
	}

	bool Release(std::uint32_t a_handle, const char* a_reason)
	{
		if (!CanRelease() || !g_release) {
			return false;
		}
		auto* engine = static_cast<std::byte*>(Engine());
		if (!engine) {
			return false;
		}
		bool found = false;
		if (g_layout == 1) {
			// as Delirium's own "reset" command: lock_, FindActive, the NPC's lock, ReleaseActive (it drops her from
			// activeById_ and sets g_count itself)
			if (!g_findActive) {
				return false;
			}
			const auto actor = RE::Actor::LookupByHandle(a_handle);
			if (!actor) {
				return false;
			}
			g_mtxLock(engine + kOffLock);
			void* ref[2]{ nullptr, nullptr };  // shared_ptr<Active>: Active*, control block
			g_findActive(engine, ref, actor.get());
			if (ref[0]) {
				g_mtxLock(ref[0]);
				reinterpret_cast<ReleaseActive_t>(g_release)(engine, ref[0], a_reason);
				g_mtxUnlock(ref[0]);
				found = true;
			}
			DropRef(ref[1]);
			g_mtxUnlock(engine + kOffLock);
			return found;
		}
		g_mtxLock(engine + kOffLock);
		auto** begin = *reinterpret_cast<std::byte***>(engine + kOffActiveBegin);
		auto** end = *reinterpret_cast<std::byte***>(engine + kOffActiveEnd);
		for (std::size_t i = 0; begin && begin + i != end; ++i) {
			if (begin[i] && *reinterpret_cast<std::uint32_t*>(begin[i]) == a_handle) {
				g_release(engine, i, a_reason);  // erases the entry itself, same as Delirium's "actor gone" path
				found = true;
				break;
			}
		}
		g_mtxUnlock(engine + kOffLock);
		return found;
	}

	void CheckKillMoveSettings(const char* a_when)
	{
		if (auto* global = RE::TESForm::LookupByID<RE::TESGlobal>(0x100F19)) {  // Skyrim.esm KillMove
			if (global->value == 0.0f) {
				if (Settings::enabled && Settings::restoreKillMoveGlobal) {
					global->value = 1.0f;
					logger::info("[{}] KillMove global was 0 (Delirium's bNoKillMoves leaves that in the save): set back to 1", a_when);
				} else {
					logger::info("[{}] KillMove global is 0: kill moves are off ([KillMoves] bRestoreKillMoveGlobal=0)", a_when);
				}
			}
		}
		if (auto* settings = RE::GameSettingCollection::GetSingleton()) {
			if (auto* odds = settings->GetSetting("fKillCamBaseOdds"); odds && odds->GetFloat() == 0.0f) {
				logger::warn("[{}] fKillCamBaseOdds is 0: kill cams are off. If Delirium did that before the gate was in, set bNoKillCams=0 in SkyrimDelirium.ini", a_when);
			}
		}
	}
}
