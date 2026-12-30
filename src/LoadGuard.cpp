#include "LoadGuard.h"
#include "KnockFix.h"
#include "StandBodies.h"

namespace LoadGuard
{
	namespace
	{
		// her ragdoll bodies (every behavior graph's ragdoll): how many are in a Havok world
		int BodiesInWorld(RE::Actor* a_actor)
		{
			int                                              in = 0;
			RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
			if (!a_actor->GetAnimationGraphManager(mgr) || !mgr) {
				return 0;
			}
			RE::BSSpinLockGuard l(mgr->GetRuntimeData().updateLock);
			for (auto& g : mgr->graphs) {
				if (!g || !g->characterInstance.ragdollDriver || !g->characterInstance.ragdollDriver->ragdoll) {
					continue;
				}
				for (auto* b : g->characterInstance.ragdollDriver->ragdoll->rigidBodies) {
					in += b && b->world ? 1 : 0;
				}
			}
			return in;
		}

		// The game's own way out, as Delirium's world::Remove does it (3.1, plugin/src/core/body/world.cpp): the graph's
		// RemoveRagdollFromWorld under the world's write lock, with the graph's physicsWorld set to her cell's world
		// when it is missing (seen there: null again while the bodies were still in the cell's world)
		bool TakeOut(RE::Actor* a_actor)
		{
			bool                                             removed = false;
			RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
			if (!a_actor->GetAnimationGraphManager(mgr) || !mgr) {
				return false;
			}
			auto*               cell = a_actor->GetParentCell();
			auto*               cellWorld = cell ? cell->GetbhkWorld() : nullptr;
			RE::BSSpinLockGuard l(mgr->GetRuntimeData().updateLock);
			for (auto& g : mgr->graphs) {
				if (!g || !g->characterInstance.ragdollDriver || !g->characterInstance.ragdollDriver->ragdoll) {
					continue;
				}
				auto* world = g->physicsWorld ? g->physicsWorld : cellWorld;
				if (!world) {
					continue;
				}
				if (!g->physicsWorld) {
					g->physicsWorld = world;
				}
				RE::BSWriteLockGuard wl(world->worldLock);
				removed = g->RemoveRagdollFromWorld() || removed;
			}
			return removed;
		}

		void Sweep()
		{
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			int checked = 0, taken = 0;
			for (auto& h : lists->highActorHandles) {
				auto a = h.get();
				auto* actor = a.get();
				if (!actor || actor->IsPlayerRef() || actor->IsDead() || actor->IsInRagdollState() || !actor->Get3D()) {
					continue;  // (Skyrim's own ragdoll and corpses keep their bodies: the game runs them itself)
				}
				++checked;
				const int in = BodiesInWorld(actor);
				if (in == 0) {
					continue;
				}
				const bool ok = TakeOut(actor);
				const int  left = BodiesInWorld(actor);
				++taken;
				logger::info("Loading screen guard: {:08X} '{}' was standing with {} ragdoll bodies in the physics world: {} ({} left in)",
					actor->GetFormID(), actor->GetName(), in, ok ? "taken out" : "NOT taken out", left);
			}
			if (taken) {
				logger::info("Loading screen guard: {} of {} standing NPCs had ragdoll bodies in the world", taken, checked);
			}
		}

		struct Sink : RE::BSTEventSink<RE::MenuOpenCloseEvent>
		{
			RE::BSEventNotifyControl ProcessEvent(const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*) override
			{
				if (a_event && a_event->opening && a_event->menuName == RE::LoadingMenu::MENU_NAME) {
					StandBodies::Clear();
					KnockFix::Clear();
					Sweep();
				}
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sink;
	}

	void Register()
	{
		static bool done = false;
		if (done) {
			return;
		}
		if (auto* ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(&g_sink);
			done = true;
			logger::info("Loading screen guard on: standing NPCs' ragdoll bodies left in the physics world are taken out when a loading screen opens");
		}
	}
}
