#include "MeshWatch.h"
#include "Core.h"
#include "Settings.h"

#include <Windows.h>

namespace MeshWatch
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		struct Bad
		{
			Clock::time_point since{};
			float             worst = 0.0f;
			bool              logged = false;
		};
		std::unordered_map<RE::FormID, Bad> g_bad;  // main thread only
		Clock::time_point                   g_last{};

		// a copy's memory may be gone: that is one of the things looked for
		bool ReadAt(const RE::NiTransform* a_t, float* a_out)
		{
			__try {
				a_out[0] = a_t->translate.x;
				a_out[1] = a_t->translate.y;
				a_out[2] = a_t->translate.z;
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return false;
			}
		}

		struct Found
		{
			float       by = 0.0f;
			std::string mesh, bone;
			bool        copy = false, unreadable = false;
			float       live = 0.0f;  // the bone itself, from COM
			int         count = 0;
		};

		void Walk(RE::NiAVObject* a_obj, const RE::NiPoint3& a_com, Found& a_f, int a_depth)
		{
			if (!a_obj || a_depth > 64) {
				return;
			}
			if (auto* geo = a_obj->AsGeometry()) {
				auto* skin = geo->GetGeometryRuntimeData().skinInstance.get();
				if (skin && skin->skinData && skin->bones && skin->boneWorldTransforms) {
					auto* lock = reinterpret_cast<CRITICAL_SECTION*>(reinterpret_cast<std::byte*>(skin) + 0x60);
					if (TryEnterCriticalSection(lock)) {
						for (std::uint32_t i = 0; i < skin->skinData->bones; ++i) {
							auto*       bone = skin->bones[i];
							const auto* t = skin->boneWorldTransforms[i];
							if (!bone || !t) {
								continue;
							}
							const bool copy = t != &bone->world;
							float      p[3]{};
							const bool ok = ReadAt(t, p);
							const auto d = ok ? (RE::NiPoint3(p[0], p[1], p[2]) - a_com).Length() : 1e9f;
							const float by = std::isfinite(d) ? d : 1e9f;
							if (by <= Settings::stretchedMeshDistance) {
								continue;
							}
							++a_f.count;
							if (by > a_f.by) {
								a_f.by = by;
								a_f.mesh = geo->name.c_str() ? geo->name.c_str() : "";
								a_f.bone = bone->name.c_str() ? bone->name.c_str() : "";
								a_f.copy = copy;
								a_f.unreadable = !ok;
								a_f.live = (bone->world.translate - a_com).Length();
							}
						}
						LeaveCriticalSection(lock);
					}
				}
			}
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					Walk(child.get(), a_com, a_f, a_depth + 1);
				}
			}
		}
	}

	void Tick()
	{
		if (!Settings::meshWatch) {
			return;
		}
		const auto now = Clock::now();
		if (now - g_last < std::chrono::milliseconds(500)) {
			return;
		}
		g_last = now;
		auto* lists = RE::ProcessLists::GetSingleton();
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!lists || !player) {
			return;
		}
		const auto held = Core::ActiveHandles();
		for (auto& h : lists->highActorHandles) {
			const auto actor = h.get();
			if (!actor || actor->IsDead() || actor->IsDisabled() || actor->GetPosition().GetDistance(player->GetPosition()) > 4000.0f) {
				continue;
			}
			auto* race = actor->GetRace();
			auto* root = actor->Get3D(false);
			auto* com = root && race && race->HasKeywordString("ActorTypeNPC") ? root->GetObjectByName(RE::BSFixedString("NPC COM [COM ]")) : nullptr;
			if (!com) {
				continue;
			}
			Found f;
			Walk(root, com->world.translate, f, 0);
			const auto id = actor->GetFormID();
			const auto it = g_bad.find(id);
			if (f.count == 0) {
				if (it != g_bad.end()) {
					if (it->second.logged) {
						logger::info("Stretched mesh: {:08X} {}: over after {:.1f} s (worst {:.0f} units)", id, actor->GetName(),
						std::chrono::duration<double>(now - it->second.since).count(), it->second.worst);
					}
					g_bad.erase(it);
				}
				continue;
			}
			// 21: only what is still there at the next look. A bow just taken in hand is hung on her before its own bones get their
			// first place in the world (they still are at the world's origin, 7000 units away here): gone within half a second.
			if (it == g_bad.end()) {
				g_bad[id] = { now, f.by, false };
				continue;
			}
			it->second.worst = std::max(it->second.worst, f.by);
			if (it->second.logged) {
				continue;
			}
			it->second.logged = true;
			const auto    handle = actor->GetHandle();
			std::uint32_t native = 0;
			std::memcpy(&native, &handle, sizeof(native));
			logger::info("Stretched mesh: {:08X} {}: mesh '{}' is drawn with bone '{}' {:.0f} units from her COM ({} bones too far); the mesh reads {}{}, the bone itself is "
			             "{:.0f} units away; her drawn COM is {:.0f} units from where she stands; held by Delirium {}, knock state {}, ragdolled {}",
				id, actor->GetName(), f.mesh, f.bone, f.by, f.count, f.copy ? "a copy of the bone" : "the bone itself", f.unreadable ? " (memory gone)" : "", f.live,
				(com->world.translate - (actor->GetPosition() + RE::NiPoint3(0.0f, 0.0f, 70.0f * actor->GetScale()))).Length(),
				std::ranges::find(held, native) != held.end(), static_cast<int>(actor->AsActorState()->GetKnockState()), actor->IsInRagdollState());
		}
		if (g_bad.size() > 256) {
			g_bad.clear();
		}
	}
}
