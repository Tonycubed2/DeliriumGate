#include "StandBodies.h"
#include "Core.h"
#include "GameCalls.h"
#include "Settings.h"

#include <MinHook.h>

namespace StandBodies
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		// ---- small math (row-major NiMatrix3, world = R * local; havok quaternions x y z w)
		struct V3
		{
			float x = 0.0f, y = 0.0f, z = 0.0f;
		};
		struct Q
		{
			float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
		};
		V3    Add(const V3& a, const V3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		V3    Sub(const V3& a, const V3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		V3    Scl(const V3& a, float s) { return { a.x * s, a.y * s, a.z * s }; }
		float Len(const V3& a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
		bool  Finite(const V3& a) { return std::isfinite(a.x + a.y + a.z); }
		Q     Conj(const Q& q) { return { -q.x, -q.y, -q.z, q.w }; }
		Q     Mul(const Q& a, const Q& b)
		{
			return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
				a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
		}
		V3 Rot(const Q& q, const V3& v)
		{
			const V3 t{ 2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x) };
			return { v.x + q.w * t.x + (q.y * t.z - q.z * t.y), v.y + q.w * t.y + (q.z * t.x - q.x * t.z), v.z + q.w * t.z + (q.x * t.y - q.y * t.x) };
		}
		Q FromMat(const RE::NiMatrix3& m)
		{
			const float r00 = m.entry[0][0], r11 = m.entry[1][1], r22 = m.entry[2][2];
			const float tr = r00 + r11 + r22;
			Q           q;
			if (tr > 0) {
				const float s = std::sqrt(tr + 1.0f) * 2;
				q = { (m.entry[2][1] - m.entry[1][2]) / s, (m.entry[0][2] - m.entry[2][0]) / s, (m.entry[1][0] - m.entry[0][1]) / s, 0.25f * s };
			} else if (r00 > r11 && r00 > r22) {
				const float s = std::sqrt(1.0f + r00 - r11 - r22) * 2;
				q = { 0.25f * s, (m.entry[0][1] + m.entry[1][0]) / s, (m.entry[0][2] + m.entry[2][0]) / s, (m.entry[2][1] - m.entry[1][2]) / s };
			} else if (r11 > r22) {
				const float s = std::sqrt(1.0f + r11 - r00 - r22) * 2;
				q = { (m.entry[0][1] + m.entry[1][0]) / s, 0.25f * s, (m.entry[1][2] + m.entry[2][1]) / s, (m.entry[0][2] - m.entry[2][0]) / s };
			} else {
				const float s = std::sqrt(1.0f + r22 - r00 - r11) * 2;
				q = { (m.entry[0][2] + m.entry[2][0]) / s, (m.entry[1][2] + m.entry[2][1]) / s, 0.25f * s, (m.entry[1][0] - m.entry[0][1]) / s };
			}
			const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
			return { q.x / n, q.y / n, q.z / n, q.w / n };
		}
		template <class T>
		V3 Get3(const T& a_v)
		{
			const auto* f = reinterpret_cast<const float*>(&a_v);
			return { f[0], f[1], f[2] };
		}
		template <class T>
		Q Get4(const T& a_v)
		{
			const auto* f = reinterpret_cast<const float*>(&a_v);
			return { f[0], f[1], f[2], f[3] };
		}
		template <class T>
		void Put3(T& a_v, const V3& a)
		{
			auto* f = reinterpret_cast<float*>(&a_v);
			f[0] = a.x;
			f[1] = a.y;
			f[2] = a.z;
			f[3] = 0.0f;
		}

		V3 BodyPos(const RE::hkpRigidBody* a_b) { return Get3(a_b->motion.motionState.transform.translation); }
		Q  BodyRot(const RE::hkpRigidBody* a_b) { return Get4(a_b->motion.motionState.sweptTransform.rotation1); }

		// ---- one body and the bone it hangs on
		struct Link
		{
			RE::hkpRigidBody*            body = nullptr;
			RE::NiPointer<RE::NiAVObject> node;
		};
		// what the hook met since the last Tick: a standing NPC's driver, and whether Skyrim's "draw her from her ragdoll"
		// flag had been left on by an earlier reaction
		struct Met
		{
			int  steps = 0;
			int  staleFlag = 0;
		};
		std::mutex                                     g_lock;  // g_met, g_held: main thread and the animation jobs
		std::unordered_map<RE::hkbRagdollDriver*, Met> g_met;
		std::vector<std::uint32_t>                     g_held;  // handles of the NPCs Delirium has
		std::atomic<bool>                              g_hooked{ false };

		struct Seen
		{
			Clock::time_point tornSince{};
			bool              torn = false;
			Clock::time_point lastPutLog{}, lastTornLog{}, lastSetLog{};
			int               puts = 0;  // since the last line
		};
		std::unordered_map<RE::FormID, Seen> g_seen;  // main thread only

		const char* Name(RE::Actor* a_actor)
		{
			const char* n = a_actor ? a_actor->GetName() : nullptr;
			return n && *n ? n : "(no name)";
		}

		void Walk(RE::NiAVObject* a_obj, std::unordered_map<const void*, RE::NiAVObject*>& a_out, int a_depth)
		{
			if (!a_obj || a_depth > 64 || a_out.size() > 512) {
				return;
			}
			if (auto* col = a_obj->collisionObject.get()) {
				auto* nicol = col->AsBhkNiCollisionObject();
				auto* bhk = nicol ? nicol->body.get() : nullptr;
				auto* rigid = bhk ? skyrim_cast<RE::bhkRigidBody*>(bhk) : nullptr;
				if (rigid && rigid->referencedObject.get()) {
					a_out.emplace(static_cast<RE::hkpRigidBody*>(rigid->referencedObject.get()), a_obj);
				}
			}
			if (auto* node = a_obj->AsNode()) {
				for (auto& child : node->GetChildren()) {
					Walk(child.get(), a_out, a_depth + 1);
				}
			}
		}

		// what hkpRigidBody::setPositionAndRotation does (1.6.1170, Address Library 60898): the motion's own
		// setPositionAndRotation, then hkpEntity::updateMovedBodyInfo. World write lock held by the caller.
		void PutBody(RE::hkpRigidBody* a_body, const V3& a_pos, const Q& a_rot, const V3& a_vel)
		{
			using Moved_t = void (*)(RE::hkpEntity*);
			static REL::Relocation<Moved_t> moved{ RELOCATION_ID(60162, 60918) };

			alignas(16) RE::hkVector4    p;
			alignas(16) RE::hkQuaternion r;
			alignas(16) RE::hkVector4    v, zero;
			Put3(p, a_pos);
			auto* rf = reinterpret_cast<float*>(&r);
			rf[0] = a_rot.x;
			rf[1] = a_rot.y;
			rf[2] = a_rot.z;
			rf[3] = a_rot.w;
			Put3(v, a_vel);
			Put3(zero, {});
			a_body->motion.SetPositionAndRotation(p, r);
			moved(a_body);
			a_body->SetLinearVelocity(v);
			a_body->SetAngularVelocity(zero);
		}

		std::uint32_t Native(RE::Actor* a_actor)
		{
			const auto    handle = a_actor->GetHandle();
			std::uint32_t native = 0;
			static_assert(sizeof(handle) == sizeof(native));
			std::memcpy(&native, &handle, sizeof(native));
			return native;
		}

		// on her feet in Skyrim's eyes, and Skyrim itself does not run her ragdoll
		bool Stands(RE::Actor* a_actor)
		{
			auto* state = a_actor->AsActorState();
			if (a_actor->IsPlayerRef() || GameCalls::IsDead(a_actor) || a_actor->IsInRagdollState() ||
				state->GetKnockState() != RE::KNOCK_STATE_ENUM::kNormal) {
				return false;
			}
			// dragons, ice wraiths...: Skyrim itself keeps these ragdolls in the world
			auto* race = a_actor->GetRace();
			return !(race && race->data.flags.any(RE::RACE_DATA::Flag::kAllowRagdollCollision));
		}

		// ---- the passive driver update (58292), see StandBodies.h. hkbRagdollDriver by offset:
		constexpr std::size_t kBlendOutTime = 0x10;     // float ragdollBlendOutTime
		constexpr std::size_t kBlendOutElapsed = 0xC0;  // float ragdollBlendOutTimeElapsed
		constexpr std::size_t kPowered = 0xC7;          // bool isPoweredControllerEnabled

		template <class T>
		T& At(RE::hkbRagdollDriver* a_driver, std::size_t a_off)
		{
			return *reinterpret_cast<T*>(reinterpret_cast<std::byte*>(a_driver) + a_off);
		}

		using Passive_t = void (*)(RE::hkbRagdollDriver*, float, const void*, void*);
		Passive_t g_passive = nullptr;

		// 21, for the log: which of Skyrim's two ragdoll updates ran last for a driver. A standing NPC with controls in her
		// behavior's output (Precision adds them after a hit) goes through the other one (58291), and 19's way does not apply.
		struct Drive
		{
			Clock::time_point passive{}, driven{};
			bool              powered = false, rigid = false, bystander = false;
		};
		std::unordered_map<RE::hkbRagdollDriver*, Drive> g_drive;  // g_lock

		using Driven_t = void (*)(RE::hkbRagdollDriver*, float, const void*, void*);
		Driven_t g_drivenUpdate = nullptr;

		void HookDriven(RE::hkbRagdollDriver* a_driver, float a_dt, const void* a_context, void* a_output)
		{
			g_drivenUpdate(a_driver, a_dt, a_context, a_output);
			if (a_driver && a_dt > 0.0f) {
				std::scoped_lock l(g_lock);
				auto&            d = g_drive[a_driver];
				d.driven = Clock::now();
				d.powered = At<bool>(a_driver, kPowered);
				d.rigid = At<bool>(a_driver, kPowered + 1);
			}
		}

		// a standing NPC nobody drives: not one Delirium has, not one knocked down (a tumble stays Skyrim's)
		bool Bystander(RE::hkbRagdollDriver* a_driver)
		{
			auto* ragdoll = a_driver->ragdoll;
			auto* behavior = a_driver->character ? a_driver->character->behaviorGraph.get() : nullptr;
			auto* graph = behavior ? reinterpret_cast<RE::BShkbAnimationGraph*>(behavior->userData) : nullptr;
			auto* actor = graph ? graph->holder : nullptr;
			if (!actor || !ragdoll || ragdoll->rigidBodies.size() == 0 || !ragdoll->rigidBodies[0] || !actor->Is(RE::FormType::ActorCharacter)) {
				return false;
			}
			if ((ragdoll->rigidBodies[0]->collidable.broadPhaseHandle.collisionFilterInfo.filter & 0x7F) == static_cast<std::uint32_t>(RE::COL_LAYER::kDeadBip)) {
				return false;
			}
			if (!Stands(actor)) {
				return false;
			}
			const auto       native = Native(actor);
			std::scoped_lock l(g_lock);
			return std::ranges::find(g_held, native) == g_held.end();
		}

		void HookPassive(RE::hkbRagdollDriver* a_driver, float a_dt, const void* a_context, void* a_output)
		{
			const bool bystander = a_driver && a_output && a_dt > 0.0f && Bystander(a_driver);
			if (a_driver && a_dt > 0.0f) {
				std::scoped_lock l(g_lock);
				auto&            d = g_drive[a_driver];
				d.passive = Clock::now();
				d.bystander = bystander;
			}
			if (!bystander) {
				g_passive(a_driver, a_dt, a_context, a_output);
				return;
			}
			const bool powered = At<bool>(a_driver, kPowered);
			// Skyrim's own "no time passes" branch: it sets both controller flags from the behavior's output (off here) and
			// leaves every body's motion type alone
			g_passive(a_driver, 0.0f, a_context, a_output);
			// no blend out of an old ragdoll pose either: only the step with time in it would move that on
			At<float>(a_driver, kBlendOutElapsed) = At<float>(a_driver, kBlendOutTime);
			std::scoped_lock l(g_lock);
			auto&            met = g_met[a_driver];
			++met.steps;
			met.staleFlag += powered && !At<bool>(a_driver, kPowered) ? 1 : 0;
			At<bool>(a_driver, kPowered) = false;  // also with controls of no force in the output: she is drawn from her animation
		}

		// ---- joints
		struct Joint
		{
			RE::hkpRigidBody* child = nullptr;
			RE::hkpRigidBody* parent = nullptr;
			V3                inChild, inParent;
		};
		std::vector<Joint> Joints(RE::hkaRagdollInstance* a_ragdoll)
		{
			std::vector<Joint> out;
			for (auto* c : a_ragdoll->constraints) {
				auto* d = c ? c->data : nullptr;
				if (!d || !c->entities[0] || !c->entities[1]) {
					continue;
				}
				Joint j;
				j.child = static_cast<RE::hkpRigidBody*>(c->entities[0]);
				j.parent = static_cast<RE::hkpRigidBody*>(c->entities[1]);
				if (d->GetType() == RE::hkpConstraintData::ConstraintType::kRagdoll) {
					const auto& t = static_cast<RE::hkpRagdollConstraintData*>(d)->atoms.transforms;
					j.inChild = Get3(t.transformA.translation);
					j.inParent = Get3(t.transformB.translation);
				} else if (d->GetType() == RE::hkpConstraintData::ConstraintType::kLimitedHinge) {
					const auto& t = static_cast<RE::hkpLimitedHingeConstraintData*>(d)->atoms.transforms;
					j.inChild = Get3(t.transformA.translation);
					j.inParent = Get3(t.transformB.translation);
				} else {
					continue;
				}
				out.push_back(j);
			}
			return out;
		}
		float Gap(const Joint& a_j)
		{
			return Len(Sub(Add(BodyPos(a_j.child), Rot(BodyRot(a_j.child), a_j.inChild)), Add(BodyPos(a_j.parent), Rot(BodyRot(a_j.parent), a_j.inParent))));
		}

		// from the ragdoll's first body (NPC COM) outward: every body moved to its joint, turned as it was, with its
		// parent's speed. World write lock held. Returns how many bodies were moved more than a centimetre.
		int CloseJoints(RE::hkaRagdollInstance* a_ragdoll, const std::vector<Joint>& a_joints)
		{
			auto* first = a_ragdoll->rigidBodies.size() > 0 ? a_ragdoll->rigidBodies[0] : nullptr;
			if (!first) {
				return 0;
			}
			std::unordered_map<RE::hkpRigidBody*, V3> at{ { first, BodyPos(first) } };
			const V3                                  vel = Get3(first->motion.linearVelocity);
			int                                       moved = 0;
			for (std::size_t pass = 0; pass < a_joints.size() && at.size() <= a_joints.size(); ++pass) {
				bool any = false;
				for (const auto& j : a_joints) {
					const auto p = at.find(j.parent);
					if (p == at.end() || at.contains(j.child)) {
						continue;
					}
					const V3 pivot = Add(p->second, Rot(BodyRot(j.parent), j.inParent));
					const V3 to = Sub(pivot, Rot(BodyRot(j.child), j.inChild));
					if (Finite(to) && Len(Sub(to, BodyPos(j.child))) > 0.01f) {
						PutBody(j.child, to, BodyRot(j.child), vel);
						++moved;
					}
					at.emplace(j.child, to);
					any = true;
				}
				if (!any) {
					break;
				}
			}
			return moved;
		}

		struct Worst
		{
			float       by = 0.0f;  // game units
			std::string what;
		};

		std::string NodeName(const std::vector<Link>& a_links, const RE::hkpRigidBody* a_body)
		{
			for (const auto& l : a_links) {
				if (l.body == a_body) {
					return l.node->name.c_str() ? l.node->name.c_str() : "";
				}
			}
			return "?";
		}

		// her body handed back to her animation (blendStrength 1 on every bhkBlendCollisionObject, +0x28)
		bool BlendOff(RE::NiAVObject* a_node)
		{
			auto*       col = a_node ? a_node->collisionObject.get() : nullptr;
			const auto* rtti = col ? col->GetRTTI() : nullptr;
			return rtti && rtti->name && std::strcmp(rtti->name, "bhkBlendCollisionObject") == 0 &&
			       *reinterpret_cast<const float*>(reinterpret_cast<const std::byte*>(col) + 0x28) < 1.0f;
		}

		void Look(RE::Actor* a_actor, bool a_held, Clock::time_point a_now, const std::unordered_map<RE::hkbRagdollDriver*, Met>& a_met)
		{
			auto* root = a_actor->Get3D(false);
			if (!root || a_actor->IsInKillMove()) {
				return;
			}
			static const RE::BSFixedString kIsSynced{ "bIsSynced" };
			if (bool synced = false; a_actor->GetGraphVariableBool(kIsSynced, synced) && synced) {
				return;  // paired animation / kill move: the other mod's
			}
			auto* cell = a_actor->GetParentCell();
			auto* world = cell ? cell->GetbhkWorld() : nullptr;
			if (!world) {
				return;
			}
			RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
			if (!a_actor->GetAnimationGraphManager(mgr) || !mgr) {
				return;
			}
			const float         unit = RE::bhkWorld::GetWorldScaleInverse();
			auto*               race = a_actor->GetRace();
			const bool          person = race && race->HasKeywordString("ActorTypeNPC");
			const bool          free = !a_held && Stands(a_actor);
			bool                giveBack = false;
			int                 loose = 0, blend = 0, stale = 0;
			mgr->GetRuntimeData().updateLock.Lock();
			for (auto& g : mgr->graphs) {
				auto* driver = g ? g->characterInstance.ragdollDriver.get() : nullptr;
				auto* ragdoll = driver ? driver->ragdoll : nullptr;
				if (!ragdoll || ragdoll->rigidBodies.size() == 0 || !ragdoll->rigidBodies[0] || !ragdoll->rigidBodies[0]->world) {
					continue;
				}
				std::unordered_map<const void*, RE::NiAVObject*> owner;
				Walk(root, owner, 0);
				std::vector<Link> links;
				for (auto* b : ragdoll->rigidBodies) {
					if (const auto it = b ? owner.find(b) : owner.end(); it != owner.end()) {
						Link l;
						l.body = b;
						l.node.reset(it->second);
						links.push_back(std::move(l));
					}
				}
				auto& seen = g_seen[a_actor->GetFormID()];

				const auto met = a_met.find(driver);
				if (free && met != a_met.end()) {
					// a bystander: her bodies follow her animation, as Skyrim has them on every standing NPC
					stale += met->second.staleFlag;
					int dynamic = 0, off = 0;
					for (const auto& l : links) {
						const auto type = l.body->motion.type.get();
						dynamic += type != RE::hkpMotion::MotionType::kKeyframed && type != RE::hkpMotion::MotionType::kFixed ? 1 : 0;
						off += BlendOff(l.node.get()) ? 1 : 0;
					}
					if (dynamic + off > 0) {
						giveBack = true;  // below, without the graph lock; her bones are right from the next frame on
						loose += dynamic;
						blend += off;
						continue;
					}
					Worst behind;
					for (const auto& l : links) {
						const auto& n = l.node->world.translate;
						const float d = Len(Sub(Scl(BodyPos(l.body), unit), { n.x, n.y, n.z }));
						if (std::isfinite(d) && d > behind.by) {
							behind = { d, l.node->name.c_str() ? l.node->name.c_str() : "" };
						}
					}
					if (behind.by > Settings::leftBehindDistance) {
						// just handed back, or moved a long way at once: not swept across the room at that speed
						{
							RE::BSWriteLockGuard wl(world->worldLock);
							for (const auto& l : links) {
								const auto& w = l.node->world;
								const V3    to = Scl({ w.translate.x, w.translate.y, w.translate.z }, 1.0f / unit);
								const Q     q = FromMat(w.rotate);
								if (l.body->world && Finite(to) && std::isfinite(q.x + q.y + q.z + q.w)) {
									PutBody(l.body, to, q, {});
								}
							}
						}
						++seen.puts;
						if (a_now - seen.lastPutLog > std::chrono::seconds(3)) {
							logger::info("Left-behind bodies: {:08X} {}: farthest {:.0f} units from its animated bone ({}); all {} put there ({} time(s) since the last line)",
								a_actor->GetFormID(), Name(a_actor), behind.by, behind.what, links.size(), seen.puts);
							seen.lastPutLog = a_now;
							seen.puts = 0;
						}
					}
					continue;  // no joints to close: the animation places every body
				}

				if (!Settings::closeTornJoints || !person) {
					continue;
				}
				const auto joints = Joints(ragdoll);
				Worst      torn;
				int        count = 0;
				for (const auto& j : joints) {
					const float d = Gap(j) * unit;
					if (std::isfinite(d) && d > Settings::tornJointDistance) {
						++count;
						if (d > torn.by) {
							torn = { d, NodeName(links, j.child) + " from " + NodeName(links, j.parent) };
						}
					}
				}
				if (count == 0) {
					seen.torn = false;
					continue;
				}
				if (!seen.torn) {
					seen.torn = true;
					seen.tornSince = a_now;
				}
				const double secs = std::chrono::duration<double>(a_now - seen.tornSince).count();
				if (secs < Settings::tornJointSeconds) {
					continue;
				}
				int moved = 0;
				{
					RE::BSWriteLockGuard wl(world->worldLock);
					moved = CloseJoints(ragdoll, joints);
				}
				float left = 0.0f;
				for (const auto& j : joints) {
					left = std::max(left, Gap(j) * unit);
				}
				seen.torn = false;
				if (a_now - seen.lastTornLog > std::chrono::seconds(1)) {
					seen.lastTornLog = a_now;
					logger::info("Torn joints: {:08X} {}: {} ragdoll joint(s) pulled apart for {:.2f} s, worst {:.0f} units ({}); knock state {}, ragdolled {}, "
					             "held by Delirium {}: closed, {} bodies moved, worst now {:.1f} units",
						a_actor->GetFormID(), Name(a_actor), count, secs, torn.by, torn.what, static_cast<int>(a_actor->AsActorState()->GetKnockState()),
						a_actor->IsInRagdollState(), a_held, moved, left);
				}
			}
			mgr->GetRuntimeData().updateLock.Unlock();

			if (!giveBack) {
				return;
			}
			// what Skyrim's own end of a get-up does last for the body (39897): keyframed, and every bone leads its body again
			root->SetMotionType(RE::hkpMotion::MotionType::kKeyframed, true, false, true);
			if (auto& seen = g_seen[a_actor->GetFormID()]; a_now - seen.lastSetLog > std::chrono::seconds(3)) {
				seen.lastSetLog = a_now;
				const auto  pos = a_actor->GetPosition();
				auto*       com = root->GetObjectByName(RE::BSFixedString("NPC COM [COM ]"));
				const float off = com ? (com->world.translate - RE::NiPoint3(pos.x, pos.y, pos.z + 70.0f * a_actor->GetScale())).Length() : -1.0f;
				logger::info("Bystander: {:08X} {}: standing, not held by Delirium, her ragdoll in the physics world: {} bodies were limp, {} bones were led by their body, "
				             "Skyrim's draw-from-ragdoll flag was left on: {}; drawn COM {:.0f} units from its place; bodies follow her animation now",
					a_actor->GetFormID(), Name(a_actor), loose, blend, stale > 0, off);
			}
		}

	}

	void Install()
	{
		if (g_hooked || !Settings::keepBodiesOnHer) {
			return;
		}
		// hkbRagdollDriver's passive update (SE 57724, AE 58292); same first bytes check as everywhere else here
		if (!REL::Module::IsAE()) {
			logger::warn("Bodies on her animation: OFF on Skyrim 1.5.97, its ragdoll code was not checked: bystanders' bodies stay as Skyrim and Delirium leave them");
			return;
		}
		const auto target = REL::Relocation<std::uintptr_t>{ RELOCATION_ID(57724, 58292) }.address();
		{
			constexpr std::array<std::uint8_t, 17> kHead{ 0x40, 0x56, 0x41, 0x54, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x70, 0x48, 0x8B, 0x81, 0x88, 0x00, 0x00, 0x00 };
			// comiss xmm7, xmm6 / ja: "no time passes" is the branch not taken
			constexpr std::array<std::uint8_t, 4> kNoTime{ 0x0F, 0x2F, 0xFE, 0x77 };
			if (std::memcmp(reinterpret_cast<const void*>(target), kHead.data(), kHead.size()) != 0 ||
				std::memcmp(reinterpret_cast<const void*>(target + 0x40), kNoTime.data(), kNoTime.size()) != 0) {
				logger::error("Bodies on her animation: the passive ragdoll update has other bytes in this game version, not hooked: bystanders' bodies stay limp");
				return;
			}
		}
		auto status = MH_Initialize();
		if (status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED) {
			status = MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&HookPassive), reinterpret_cast<void**>(&g_passive));
			if (status == MH_OK) {
				status = MH_EnableHook(reinterpret_cast<void*>(target));
			}
		}
		if (status != MH_OK) {
			logger::error("Bodies on her animation: hook failed ({}): bystanders' bodies stay limp", MH_StatusToString(status));
			return;
		}
		g_hooked = true;
		{
			// log only: the other ragdoll update (AE 58291)
			const auto driven = REL::Relocation<std::uintptr_t>{ RELOCATION_ID(0, 58291) }.address();
			constexpr std::array<std::uint8_t, 13> kHead{ 0x4C, 0x89, 0x4C, 0x24, 0x20, 0x4C, 0x89, 0x44, 0x24, 0x18, 0x55, 0x56, 0x41 };
			if (std::memcmp(reinterpret_cast<const void*>(driven), kHead.data(), kHead.size()) == 0 &&
				MH_CreateHook(reinterpret_cast<void*>(driven), reinterpret_cast<void*>(&HookDriven), reinterpret_cast<void**>(&g_drivenUpdate)) == MH_OK) {
				MH_EnableHook(reinterpret_cast<void*>(driven));
			}
		}
		logger::info("Bodies on her animation: on (Skyrim's passive ragdoll update hooked at +{:X})", target - REL::Module::get().base());
	}

	// her ragdoll's bodies moved by a_by (game units), each turned as it was, at rest
	bool MoveBodies(RE::Actor* a_actor, const RE::NiPoint3& a_by)
	{
		auto*                                            cell = a_actor->GetParentCell();
		auto*                                            world = cell ? cell->GetbhkWorld() : nullptr;
		RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
		if (!world || !a_actor->GetAnimationGraphManager(mgr) || !mgr) {
			return false;
		}
		const V3 by = Scl({ a_by.x, a_by.y, a_by.z }, 1.0f / RE::bhkWorld::GetWorldScaleInverse());
		if (!Finite(by)) {
			return false;
		}
		bool                moved = false;
		RE::BSSpinLockGuard gl(mgr->GetRuntimeData().updateLock);
		for (auto& g : mgr->graphs) {
			auto* driver = g ? g->characterInstance.ragdollDriver.get() : nullptr;
			auto* ragdoll = driver ? driver->ragdoll : nullptr;
			if (!ragdoll) {
				continue;
			}
			RE::BSWriteLockGuard wl(world->worldLock);
			for (auto* b : ragdoll->rigidBodies) {
				if (b && b->world) {
					const V3 to = Add(BodyPos(b), by);
					if (Finite(to)) {
						PutBody(b, to, BodyRot(b), {});
						moved = true;
					}
				}
			}
		}
		return moved;
	}

	std::string Driven(RE::Actor* a_actor)
	{
		RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
		if (!g_hooked || !a_actor->GetAnimationGraphManager(mgr) || !mgr) {
			return "ragdoll updates not watched";
		}
		std::string      out;
		const auto       now = Clock::now();
		const auto       ago = [&](Clock::time_point a_at) { return a_at == Clock::time_point{} ? std::string("never") : std::format("{:.2f} s ago", std::chrono::duration<double>(now - a_at).count()); };
		RE::BSSpinLockGuard gl(mgr->GetRuntimeData().updateLock);
		std::scoped_lock l(g_lock);
		for (auto& g : mgr->graphs) {
			auto* driver = g ? g->characterInstance.ragdollDriver.get() : nullptr;
			if (const auto it = driver ? g_drive.find(driver) : g_drive.end(); it != g_drive.end()) {
				out += std::format("{}passive ragdoll update {} (taken as a bystander {}), driven one {} (powered {}, rigid {})", out.empty() ? "" : "; ", ago(it->second.passive), it->second.bystander,
					ago(it->second.driven), it->second.powered, it->second.rigid);
			}
		}
		return out.empty() ? "no ragdoll update seen" : out;
	}

	void Tick()
	{
		if (!Settings::keepBodiesOnHer && !Settings::closeTornJoints) {
			return;
		}
		auto* lists = RE::ProcessLists::GetSingleton();
		if (!lists) {
			return;
		}
		const auto now = Clock::now();
		const auto heldList = Core::ActiveHandles();
		std::unordered_map<RE::hkbRagdollDriver*, Met> met;
		{
			std::scoped_lock l(g_lock);
			g_held = heldList;
			met.swap(g_met);
			std::erase_if(g_drive, [&](const auto& a_kv) { return now - std::max(a_kv.second.passive, a_kv.second.driven) > std::chrono::seconds(30); });
		}
		for (auto& h : lists->highActorHandles) {
			const auto actor = h.get();
			if (!actor || GameCalls::IsDead(actor.get()) || actor->IsDisabled()) {
				continue;
			}
			Look(actor.get(), std::ranges::find(heldList, Native(actor.get())) != heldList.end(), now, met);
		}
		if (g_seen.size() > 512) {
			g_seen.clear();
		}
	}

	void Taken(RE::Actor* a_actor)
	{
		if (!a_actor || !g_hooked) {
			return;
		}
		const auto       native = Native(a_actor);
		std::scoped_lock l(g_lock);
		if (std::ranges::find(g_held, native) == g_held.end()) {
			g_held.push_back(native);
		}
	}

	void Clear()
	{
		{
			std::scoped_lock l(g_lock);
			g_met.clear();
			g_drive.clear();
		}
		g_seen.clear();
	}
}
