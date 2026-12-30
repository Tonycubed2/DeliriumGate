#include "GetUpFix.h"
#include "Core.h"
#include "Settings.h"

namespace GetUpFix
{
	bool EndBody(RE::Actor* a_actor);

	namespace
	{
		using Clock = std::chrono::steady_clock;
		std::unordered_map<RE::FormID, Clock::time_point> g_since;       // stuck get-up: first seen (main thread only)
		std::unordered_map<RE::FormID, Clock::time_point> g_looseSince;  // loose ragdoll: first seen (main thread only)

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

		void Walk(RE::NiAVObject* a_obj, std::vector<RE::NiAVObject*>& a_out, int a_depth)
		{
			if (!a_obj || a_depth > 64 || a_out.size() > 512) {
				return;
			}
			if (a_obj->collisionObject) {
				a_out.push_back(a_obj);
			}
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					Walk(child.get(), a_out, a_depth + 1);
				}
			}
		}

		RE::hkpRigidBody* BodyOf(RE::NiAVObject* a_node)
		{
			auto* col = a_node ? a_node->collisionObject.get() : nullptr;
			auto* nicol = col ? col->AsBhkNiCollisionObject() : nullptr;
			auto* bhk = nicol ? nicol->body.get() : nullptr;
			auto* rigid = bhk ? skyrim_cast<RE::bhkRigidBody*>(bhk) : nullptr;
			return rigid ? static_cast<RE::hkpRigidBody*>(rigid->referencedObject.get()) : nullptr;
		}

		struct Bodies
		{
			int bodies = 0;   // on her skeleton
			int inWorld = 0;  // in a Havok world
			int moving = 0;   // in the world and neither keyframed nor fixed: they move by themselves
			int deadBip = 0;  // on the dead-biped layer (32)
		};

		Bodies Count(RE::Actor* a_actor)
		{
			Bodies                       b;
			std::vector<RE::NiAVObject*> nodes;
			Walk(a_actor->Get3D(), nodes, 0);
			for (auto* node : nodes) {
				auto* body = BodyOf(node);
				if (!body) {
					continue;
				}
				++b.bodies;
				if ((body->collidable.broadPhaseHandle.collisionFilterInfo.filter & 0x7F) == static_cast<std::uint32_t>(RE::COL_LAYER::kDeadBip)) {
					++b.deadBip;
				}
				if (!body->world) {
					continue;
				}
				++b.inWorld;
				const auto type = body->motion.type.get();
				if (type != RE::hkpMotion::MotionType::kKeyframed && type != RE::hkpMotion::MotionType::kFixed) {
					++b.moving;
				}
			}
			return b;
		}

		std::string Text(const Bodies& a_b)
		{
			return std::format("{} bodies, {} in the physics world, {} moving by themselves, {} on the dead-biped layer", a_b.bodies, a_b.inWorld, a_b.moving, a_b.deadBip);
		}

		// her drawn COM bone to where it belongs (her real position, 70 units up x her scale); -1 without one
		float ComDistance(RE::Actor* a_actor)
		{
			auto* root = a_actor->Get3D();
			auto* com = root ? root->GetObjectByName(RE::BSFixedString("NPC COM [COM ]")) : nullptr;
			if (!com) {
				return -1.0f;
			}
			const auto  pos = a_actor->GetPosition();
			const auto& t = com->world.translate;
			const float dx = t.x - pos.x, dy = t.y - pos.y, dz = t.z - (pos.z + 70.0f * a_actor->GetScale());
			return std::sqrt(dx * dx + dy * dy + dz * dz);
		}

		void CheckStuck(RE::Actor* a_actor, Clock::time_point a_now, std::unordered_map<RE::FormID, Clock::time_point>& a_next)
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
			const auto  before = Count(a_actor);
			const float comBefore = ComDistance(a_actor);
			const bool  removed = EndBody(a_actor);
			state->actorState1.knockState = RE::KNOCK_STATE_ENUM::kNormal;  // what Skyrim's own get-up end does last
			a_actor->EvaluatePackage();
			a_next.erase(id);
			g_looseSince.erase(id);
			logger::info("Stuck get-up: {:08X} {}: standing but still in Skyrim's get-up state after {:.1f} s (knock state 6, not ragdolled, "
			             "not held by Delirium): get-up ended the way Skyrim ends it: ragdoll {} (before: {}; drawn COM {:.0f} units from its place; "
			             "now: {}), knock state set back to normal, AI package picked again",
				id, Name(a_actor), stuck, removed ? "taken out of the physics world, body back to biped and keyframed" : "not in the world, constraints reset",
				Text(before), comBefore, Text(Count(a_actor)));
		}

		void CheckLoose(RE::Actor* a_actor, Clock::time_point a_now, std::unordered_map<RE::FormID, Clock::time_point>& a_next)
		{
			if (!a_actor || a_actor->IsDead() || !a_actor->Is3DLoaded()) {
				return;
			}
			auto* state = a_actor->AsActorState();
			if (state->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal || a_actor->IsInRagdollState() || a_actor->IsOnMount() ||
				state->GetSitSleepState() != RE::SIT_SLEEP_STATE::kNormal || HeldByDelirium(a_actor)) {
				return;
			}
			static const RE::BSFixedString kIsSynced{ "bIsSynced" };
			bool                           synced = false;
			if (a_actor->GetGraphVariableBool(kIsSynced, synced) && synced) {
				return;  // paired animation / kill move: the other mod's
			}
			const auto bodies = Count(a_actor);
			if (bodies.moving == 0) {
				return;
			}
			const float com = ComDistance(a_actor);
			if (com < Settings::looseRagdollDistance) {
				return;  // bodies moving, but her drawn body is still where it belongs (a short hit reaction)
			}
			const auto id = a_actor->GetFormID();
			auto       it = g_looseSince.find(id);
			const auto since = it != g_looseSince.end() ? it->second : a_now;
			a_next[id] = since;
			const double secs = std::chrono::duration<double>(a_now - since).count();
			if (secs < Settings::looseRagdollSeconds) {
				return;
			}
			const bool removed = EndBody(a_actor);
			a_next.erase(id);
			logger::info("Loose ragdoll: {:08X} {}: standing (knock state normal, not ragdolled, not held by Delirium) but her ragdoll bodies moved by "
			             "themselves for {:.1f} s and her drawn body was {:.0f} units from her real place ({}): ragdoll {}; now {}, drawn COM {:.0f} units from its place",
				id, Name(a_actor), secs, com, Text(bodies), removed ? "taken out of the physics world, body back to biped and keyframed (as Skyrim ends a get-up)" : "NOT in a world graph: constraints reset only",
				Text(Count(a_actor)), ComDistance(a_actor));
		}
	}

	// Skyrim's own end of a get-up for the body (SkyrimSE.exe 1.6.1170, Address Library 39897, see GetUpFix.h).
	// Every graph's RemoveRagdollFromWorld runs under the graph manager's update lock and the world's write lock,
	// with the graph's physicsWorld set to her cell's world when it is missing, as LoadGuard (15) does it.
	// Returns whether a ragdoll was taken out.
	bool EndBody(RE::Actor* a_actor)
	{
		auto* root = a_actor->Get3D();
		if (!root) {
			return false;
		}
		bool                                             removed = false;
		RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
		const bool                                       hasMgr = a_actor->GetAnimationGraphManager(mgr) && mgr;
		if (hasMgr) {
			auto*               cell = a_actor->GetParentCell();
			auto*               cellWorld = cell ? cell->GetbhkWorld() : nullptr;
			RE::BSSpinLockGuard l(mgr->GetRuntimeData().updateLock);
			for (auto& g : mgr->graphs) {
				if (!g) {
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
		}
		if (removed) {
			root->SetCollisionLayer(RE::COL_LAYER::kBiped);
			root->SetMotionType(RE::hkpMotion::MotionType::kKeyframed, true, false, true);
		} else {
			root->UpdateRigidConstraints(false, 1, 1);
			if (hasMgr) {
				RE::BSSpinLockGuard l(mgr->GetRuntimeData().updateLock);
				for (auto& g : mgr->graphs) {
					if (g) {
						g->SetRagdollConstraintsFromBhkConstraints();
					}
				}
			}
		}
		return removed;
	}

	std::string BodyText(RE::Actor* a_actor)
	{
		const auto pos = a_actor->GetPosition();
		auto*      controller = a_actor->GetCharController();
		return std::format("ragdoll: {}, fastest {:.1f} m/s; drawn COM {:.0f} units from its place; at {:.0f} {:.0f} {:.0f}, controller {}", Text(Count(a_actor)), FastestBody(a_actor),
			ComDistance(a_actor), pos.x, pos.y, pos.z,
			!controller ? "none" : controller->context.currentState == RE::hkpCharacterStateType::kOnGround ? "on the ground" : "not on the ground");
	}

	float FastestBody(RE::Actor* a_actor)
	{
		std::vector<RE::NiAVObject*> nodes;
		Walk(a_actor->Get3D(), nodes, 0);
		float best = 0.0f;
		for (auto* node : nodes) {
			auto* body = BodyOf(node);
			if (!body || !body->world) {
				continue;
			}
			const auto* v = reinterpret_cast<const float*>(&body->motion.linearVelocity);
			const float speed = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
			if (std::isfinite(speed) && speed > best) {
				best = speed;
			}
		}
		return best;
	}

	void Tick()
	{
		if (!Settings::fixStuckGetUp && !Settings::fixLooseRagdoll) {
			return;
		}
		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			return;
		}
		const auto                                        now = Clock::now();
		std::unordered_map<RE::FormID, Clock::time_point> next, nextLoose;
		std::vector<RE::NiPointer<RE::Actor>>             actors;
		for (auto& h : lists->highActorHandles) {
			if (auto actor = h.get()) {
				actors.push_back(actor);
			}
		}
		if (auto* player = RE::PlayerCharacter::GetSingleton()) {
			actors.emplace_back(player);
		}
		for (auto& actor : actors) {
			if (Settings::fixStuckGetUp) {
				CheckStuck(actor.get(), now, next);
			}
			if (Settings::fixLooseRagdoll) {
				CheckLoose(actor.get(), now, nextLoose);
			}
		}
		g_since = std::move(next);
		g_looseSince = std::move(nextLoose);
	}
}
