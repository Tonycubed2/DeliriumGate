#include "TwitchWatch.h"
#include "DeathCheck.h"
#include "Core.h"
#include "GameCalls.h"
#include "Settings.h"

#include <Windows.h>

#include <optional>
#include <unordered_map>

namespace TwitchWatch
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		constexpr float kSampleSeconds = 0.5f;   // bones sampled this often
		constexpr float kRange = 3000.0f;        // corpses this close to the player (about 43 m)
		constexpr float kDeadSeconds = 6.0f;     // a normal ragdoll has settled by then
		constexpr float kMoveUnits = 3.0f;       // summed bone movement per sample that counts as moving
		constexpr int   kMovingSamples = 6;      // 3 s in a row moving: twitching
		constexpr int   kQuietSamples = 6;       // 3 s in a row still: stopped
		constexpr float kRepeatSeconds = 20.0f;  // "still twitching" line

		constexpr std::array<std::string_view, 6> kBones{
			"NPC Pelvis [Pelv]", "NPC Head [Head]", "NPC L Hand [LHnd]",
			"NPC R Hand [RHnd]", "NPC L Foot [Lft ]", "NPC R Foot [Rft ]"
		};

		struct Corpse
		{
			bool                         settling = false;
			Clock::time_point            deadSince{};
			Clock::time_point            twitchSince{};
			Clock::time_point            lastLine{};
			std::array<RE::NiPoint3, 6>  last{};
			std::array<bool, 6>          have{};
			int                          moving = 0;
			int                          quiet = 0;
			bool                         twitching = false;
			bool                         reported = false;
			bool                         outOfWorldTried = false;
			std::uint32_t                seenTick = 0;
		};

		std::unordered_map<RE::FormID, Corpse> g_corpses;
		Clock::time_point                      g_lastSample{};
		std::uint32_t                          g_tick = 0;
		std::string                            g_povBlock;
		bool                                   g_povKnown = false;
		bool                                   g_referenceLogged = false;  // 1.0.15
		int                                    g_weaponState = -1;

		double Seconds(Clock::duration a_d)
		{
			return std::chrono::duration<double>(a_d).count();
		}

		const char* Name(RE::TESObjectREFR* a_ref)
		{
			const char* n = a_ref ? a_ref->GetName() : nullptr;
			return n && *n ? n : "(no name)";
		}

		// "SomeMod.dll+1234" for a code / vtable address, so we can tell whose object it is
		std::string ModuleOf(const void* a_addr)
		{
			if (!a_addr) {
				return "null";
			}
			HMODULE module = nullptr;
			if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
					static_cast<LPCWSTR>(a_addr), &module) ||
				!module) {
				return std::format("{:X}", reinterpret_cast<std::uintptr_t>(a_addr));
			}
			wchar_t path[MAX_PATH]{};
			GetModuleFileNameW(module, path, MAX_PATH);
			const auto file = std::filesystem::path(path).filename().string();
			return std::format("{}+{:X}", file, reinterpret_cast<std::uintptr_t>(a_addr) - reinterpret_cast<std::uintptr_t>(module));
		}

		std::string VtableModule(const void* a_obj)
		{
			if (!a_obj) {
				return "null";
			}
			return ModuleOf(*reinterpret_cast<void* const*>(a_obj));
		}

		// 1.0.14: where a body's node hangs in the corpse's 3D (its parents up to the actor's root), so a second set
		// of bodies (seen: "NPC COMX", "NPC L ThighX" ... on every twitching corpse) shows which subtree, and so
		// which mod, carries it
		std::string ParentPath(RE::NiAVObject* a_node, RE::NiAVObject* a_root)
		{
			std::string out;
			int         n = 0;
			for (auto* p = a_node ? a_node->parent : nullptr; p && n < 12; p = p->parent, ++n) {
				const char* name = p->name.c_str();
				out += std::format("{}'{}'", out.empty() ? "" : " < ", name && *name ? name : "(no name)");
				if (p == a_root) {
					break;
				}
			}
			return out;
		}

		const char* RttiName(RE::NiObject* a_obj)
		{
			const auto* rtti = a_obj ? a_obj->GetRTTI() : nullptr;
			return rtti && rtti->GetName() ? rtti->GetName() : "?";
		}

		// the body's reference (TESHavokUtilities::FindCollidableRef); false if reading it faulted
		bool BodyOwner(RE::hkpRigidBody* a_body, RE::TESObjectREFR*& a_out)
		{
			__try {
				a_out = RE::TESHavokUtilities::FindCollidableRef(a_body->collidable);
				return true;
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				a_out = nullptr;
				return false;
			}
		}

		// MSVC RTTI class name of a polymorphic object (Havok classes have no Ni RTTI), "?" if none
		const char* CxxTypeName(const void* a_obj)
		{
			if (!a_obj) {
				return "?";
			}
			__try {
				const auto  vtable = *reinterpret_cast<const std::uintptr_t* const*>(a_obj);
				const auto* col = reinterpret_cast<const std::uint32_t*>(vtable[-1]);  // RTTICompleteObjectLocator
				if (!col || col[0] != 1) {
					return "?";
				}
				const auto base = reinterpret_cast<std::uintptr_t>(col) - col[5];  // pSelf: image-relative offset of the locator
				const auto* type = reinterpret_cast<const char*>(base + col[3]);   // TypeDescriptor
				return type + 0x10;                                                // decorated name, ".?AV...@@"
			} __except (EXCEPTION_EXECUTE_HANDLER) {
				return "?";
			}
		}

		bool GraphBool(RE::Actor* a_actor, std::string_view a_name, bool& a_out)
		{
			const RE::BSFixedString name{ a_name };
			return a_actor->GetGraphVariableBool(name, a_out);
		}

		std::string GraphBools(RE::Actor* a_actor)
		{
			std::string out;
			for (const auto name : { "bIsSynced"sv, "bAnimationDriven"sv, "IsAttacking"sv, "bInJumpState"sv, "IsStaggering"sv }) {
				bool v = false;
				if (GraphBool(a_actor, name, v)) {
					out += std::format(" {}={}", name, v ? 1 : 0);
				}
			}
			return out.empty() ? " (no graph)" : out;
		}

		const char* CameraName(std::uint32_t a_id)
		{
			static constexpr std::array<const char*, 13> kNames{
				"first person", "auto vanity", "VATS / kill cam", "free", "iron sights", "furniture",
				"PC transition", "tween menu", "animated", "third person", "mount", "bleedout", "dragon"
			};
			return a_id < kNames.size() ? kNames[a_id] : "?";
		}

		int CameraId()
		{
			auto* camera = RE::PlayerCamera::GetSingleton();
			if (!camera || !camera->currentState) {
				return -1;
			}
			return static_cast<int>(camera->currentState->id);
		}

		// The checks ThirdPersonState's button handler (SkyrimSE.exe 1.6.1170 +8E7FA0) makes before it
		// switches to first person: POV switch control on (ControlMap), PlayerControls data
		// povScriptMode / povBeastMode off, the player's knock state (actorState1 bits 25-27) normal,
		// and not on a mount that blocks it.
		std::string PovBlockers(RE::PlayerCharacter* a_player)
		{
			std::string out;
			auto add = [&](std::string_view a_text) {
				if (!out.empty()) {
					out += ", ";
				}
				out += a_text;
			};
			if (auto* controls = RE::ControlMap::GetSingleton(); controls && !controls->IsPOVSwitchControlsEnabled()) {
				add("POV switch control is off (ControlMap)");
			}
			if (auto* pc = RE::PlayerControls::GetSingleton()) {
				if (pc->data.povScriptMode) {
					add("POV locked by a script (povScriptMode)");
				}
				if (pc->data.povBeastMode) {
					add("POV locked in beast form (povBeastMode)");
				}
			}
			if (const auto knock = a_player->AsActorState()->GetKnockState(); knock != RE::KNOCK_STATE_ENUM::kNormal) {
				add(std::format("player knock state {} (not normal)", static_cast<int>(knock)));
			}
			if (a_player->IsOnMount()) {
				add("player on a mount");
			}
			return out;
		}

		std::string PlayerState(RE::PlayerCharacter* a_player)
		{
			auto*      state = a_player->AsActorState();
			auto*      controls = RE::ControlMap::GetSingleton();
			const int  cam = CameraId();
			const auto blockers = PovBlockers(a_player);
			return std::format(
				"player: camera {} ({}), weapon state {}, knock state {}, kill move {}, ragdoll {}, controls fighting {} POV {} movement {}{}; first person {}",
				cam, cam >= 0 ? CameraName(static_cast<std::uint32_t>(cam)) : "-",
				static_cast<int>(state->GetWeaponState()), static_cast<int>(state->GetKnockState()),
				a_player->IsInKillMove() ? 1 : 0, a_player->IsInRagdollState() ? 1 : 0,
				controls ? controls->IsFightingControlsEnabled() : true, controls ? controls->IsPOVSwitchControlsEnabled() : true,
				controls ? controls->IsMovementControlsEnabled() : true,
				GraphBools(a_player),
				blockers.empty() ? "allowed" : "blocked: " + blockers);
		}

		bool HeldByDelirium(RE::Actor* a_actor)
		{
			const auto handle = a_actor->GetHandle().native_handle();
			for (const auto h : Core::ActiveHandles()) {
				if (h == handle) {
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

		float Len3(const RE::hkVector4& a_v)
		{
			alignas(16) float f[4];
			_mm_store_ps(f, a_v.quad);
			return std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
		}

		// hkSmallArray's members are private in CommonLibSSE-NG: read its layout directly
		// (T* data at 00, std::uint16_t size at 08; static_assert(sizeof == 0x10) in the header)
		template <class T>
		std::uint16_t SmallSize(const RE::hkSmallArray<T>& a_arr)
		{
			return *reinterpret_cast<const std::uint16_t*>(reinterpret_cast<const std::byte*>(&a_arr) + 0x8);
		}

		template <class T>
		T SmallAt(const RE::hkSmallArray<T>& a_arr, std::uint16_t a_i)
		{
			return (*reinterpret_cast<T* const*>(&a_arr))[a_i];
		}

		// every Havok body in the corpse's 3D, one line each
		void LogBodies(RE::Actor* a_actor)
		{
			std::vector<RE::NiAVObject*> nodes;
			Walk(a_actor->Get3D(), nodes, 0);
			if (nodes.empty()) {
				logger::info("    no Havok bodies in her 3D");
				return;
			}

			RE::bhkWorld* world = nullptr;
			if (auto* cell = a_actor->GetParentCell()) {
				world = cell->GetbhkWorld();
			}
			std::optional<RE::BSReadLockGuard> lock;
			if (world) {
				lock.emplace(world->worldLock);
			}

			// 1.0.15: Havok body -> its node name, to name the other side of each joint
			std::unordered_map<const RE::hkpEntity*, std::string> bodyNames;
			for (auto* node : nodes) {
				auto* col = node->collisionObject.get();
				auto* nicol = col ? col->AsBhkNiCollisionObject() : nullptr;
				auto* bhk = nicol ? nicol->body.get() : nullptr;
				auto* rigid = bhk ? skyrim_cast<RE::bhkRigidBody*>(bhk) : nullptr;
				if (auto* b = rigid ? static_cast<RE::hkpRigidBody*>(rigid->referencedObject.get()) : nullptr) {
					bodyNames.emplace(b, node->name.c_str());
				}
			}

			int count = 0;
			for (auto* node : nodes) {
				auto* col = node->collisionObject.get();
				auto* nicol = col ? col->AsBhkNiCollisionObject() : nullptr;
				auto* bhk = nicol ? nicol->body.get() : nullptr;
				if (!bhk) {
					continue;
				}
				auto* rigid = skyrim_cast<RE::bhkRigidBody*>(bhk);
				if (!rigid) {
					logger::info("    {}: {} (not a rigid body)", node->name.c_str(), VtableModule(bhk));
					continue;
				}
				auto* body = static_cast<RE::hkpRigidBody*>(rigid->referencedObject.get());
				if (!body) {
					logger::info("    {}: bhkRigidBody without a Havok body", node->name.c_str());
					continue;
				}
				++count;
				const auto  filter = body->collidable.broadPhaseHandle.collisionFilterInfo.filter;
				const auto* island = body->simulationIsland;
				const bool  awake = island && island->activeMark;

				std::string actions;
				for (std::uint16_t i = 0; i < SmallSize(body->actions) && i < 8; ++i) {
					actions += " " + VtableModule(SmallAt(body->actions, i));
				}
				std::string listeners;
				for (std::uint16_t i = 0; i < SmallSize(body->contactListeners) && i < 8; ++i) {
					listeners += " " + VtableModule(SmallAt(body->contactListeners, i));
				}
				logger::info(
					"    {}: motion {} filter {:08X} (layer {} group {:04X} bone {} ragdoll bit {}{}) speed {:.2f} m/s spin {:.2f} rad/s {} in world {} constraints {}+{} actions {}{} listeners {}{} bhk {}",
					node->name.c_str(), static_cast<int>(body->motion.type.get()), filter,
					filter & 0x7F, filter >> 16, (filter >> 8) & 0x1F, (filter >> 15) & 1, (filter & (1u << 14)) ? " NO COLLISION" : "",
					Len3(body->motion.linearVelocity), Len3(body->motion.angularVelocity),
					awake ? "awake" : "asleep", body->world ? 1 : 0,
					SmallSize(body->constraintsMaster), body->constraintsSlave.size(),
					SmallSize(body->actions), actions, SmallSize(body->contactListeners), listeners,
					VtableModule(bhk));
				// 1.0.14: the collision object's type and owner, the node's type and owner, and where the node hangs
				logger::info("      collision {} ({}) on {} ({}) flags {:X}; under {}", RttiName(col), VtableModule(col), RttiName(node),
					VtableModule(node), static_cast<std::uint32_t>(nicol ? nicol->flags.underlying() : 0), ParentPath(node, a_actor->Get3D()));
				// 1.0.15: every joint on this body: whose code owns it (instance, data, owner), its type and the other body
				auto other = [&](RE::hkpEntity* a_e) -> std::string {
					if (!a_e) {
						return "world";
					}
					if (const auto f = bodyNames.find(a_e); f != bodyNames.end()) {
						return f->second;
					}
					// 4: whose body it is, its layer and motion: what the corpse is touching
					auto*       rb = static_cast<RE::hkpRigidBody*>(a_e);
					std::string        owner = "no owner";
					RE::TESObjectREFR* ref = nullptr;
					if (!BodyOwner(rb, ref)) {
						owner = "owner unreadable";
					} else if (ref) {
						const char* n = ref->GetName();
						auto*       base = ref->GetBaseObject();
						owner = std::format("{:08X} '{}' base {:08X} type {}", ref->GetFormID(), n ? n : "", base ? base->GetFormID() : 0,
							base ? static_cast<int>(base->GetFormType()) : -1);
					}
					const auto f = rb->collidable.broadPhaseHandle.collisionFilterInfo.filter;
					return std::format("not hers ({}; {}; layer {} motion {} speed {:.2f} m/s)", VtableModule(a_e), owner, f & 0x7F,
						static_cast<int>(rb->motion.type.get()), Len3(rb->motion.linearVelocity));
				};
				auto joint = [&](const char* a_side, RE::hkpConstraintInstance* a_c) {
					if (!a_c) {
						return;
					}
					auto*       data = a_c->data;
					const char* cname = a_c->name.data();
					logger::info("        joint {}: type {} ({}) instance {} data {} owner {} name '{}' userData {:X} bodies {} / {}", a_side,
						data ? data->GetType() : -1, CxxTypeName(data), VtableModule(a_c), VtableModule(data), VtableModule(a_c->owner), cname ? cname : "",
						a_c->userData, other(a_c->entities[0]), other(a_c->entities[1]));
				};
				for (std::uint16_t i = 0; i < SmallSize(body->constraintsMaster) && i < 12; ++i) {
					joint("master", SmallAt(body->constraintsMaster, i).constraint);
				}
				for (std::int32_t i = 0; i < static_cast<std::int32_t>(body->constraintsSlave.size()) && i < 12; ++i) {
					joint("slave", body->constraintsSlave[i]);
				}
			}
			logger::info("    {} rigid bodies", count);
		}


		// 5: stop a corpse that keeps twitching: every dynamic Havok body of hers gets speed 0, sample after
		// sample, until she lies still and Havok puts her to sleep. Her pose and position stay as they are.
		// 6: speed 0 every half second was not enough (68 corpses settled in a 40-NPC fight, only 24 stopped):
		// a Maximum Carnage corpse carries two ragdolls (the game's and Carnage's "X" copy, 31 bodies) whose
		// parts keep pushing each other, so the whole body slid on at about 1 m/s. Her bodies now also get
		// strong damping (fSettleDamping), which brakes them on every physics step, not only when we look.
		int Settle(RE::Actor* a_actor)
		{
			std::vector<RE::NiAVObject*> nodes;
			Walk(a_actor->Get3D(), nodes, 0);
			RE::bhkWorld* world = nullptr;
			if (auto* cell = a_actor->GetParentCell()) {
				world = cell->GetbhkWorld();
			}
			if (!world || nodes.empty()) {
				return 0;
			}
			RE::BSWriteLockGuard lock{ world->worldLock };
			int count = 0;
			for (auto* node : nodes) {
				auto* col = node->collisionObject.get();
				auto* nicol = col ? col->AsBhkNiCollisionObject() : nullptr;
				auto* bhk = nicol ? nicol->body.get() : nullptr;
				auto* rigid = bhk ? skyrim_cast<RE::bhkRigidBody*>(bhk) : nullptr;
				auto* body = rigid ? static_cast<RE::hkpRigidBody*>(rigid->referencedObject.get()) : nullptr;
				if (!body || !body->world) {
					continue;
				}
				const auto type = body->motion.type.get();
				if (type == RE::hkpMotion::MotionType::kFixed || type == RE::hkpMotion::MotionType::kKeyframed) {
					continue;
				}
				body->motion.linearVelocity = RE::hkVector4(0.0f, 0.0f, 0.0f, 0.0f);
				body->motion.angularVelocity = RE::hkVector4(0.0f, 0.0f, 0.0f, 0.0f);
				if (Settings::settleDamping > 0.0f) {
					body->motion.motionState.linearDamping = Settings::settleDamping;
					body->motion.motionState.angularDamping = Settings::settleDamping;
				}
				++count;
			}
			return count;
		}

		void Report(RE::Actor* a_actor, Corpse& a_c, RE::PlayerCharacter* a_player, float a_dist, const Clock::time_point& a_now)
		{
			auto* state = a_actor->AsActorState();
			logger::info("Twitch watch: {:08X} {} dead {:.1f} s and still moving for {:.1f} s, {:.0f} units from the player",
				a_actor->GetFormID(), Name(a_actor), Seconds(a_now - a_c.deadSince), Seconds(a_now - a_c.twitchSince), a_dist);
			logger::info("    her: knock state {}, life state {}, kill move {}, ragdoll {}, Delirium has her {}, 3D {}{}",
				static_cast<int>(state->GetKnockState()), static_cast<int>(state->GetLifeState()),
				a_actor->IsInKillMove() ? 1 : 0, a_actor->IsInRagdollState() ? 1 : 0,
				HeldByDelirium(a_actor) ? 1 : 0, a_actor->Is3DLoaded() ? 1 : 0, GraphBools(a_actor));
			logger::info("    {}", PlayerState(a_player));
			LogBodies(a_actor);
		}

		void SampleCorpses(RE::PlayerCharacter* a_player, const Clock::time_point& a_now)
		{
			auto* lists = RE::ProcessLists::GetSingleton();
			if (!lists) {
				return;
			}
			const auto playerPos = a_player->GetPosition();

			for (auto& handle : lists->highActorHandles) {
				auto ptr = handle.get();
				auto* actor = ptr.get();
				if (!actor || actor == a_player || !GameCalls::IsDead(actor) || !actor->Is3DLoaded()) {
					continue;
				}
				const float dist = actor->GetPosition().GetDistance(playerPos);
				if (dist > kRange) {
					continue;
				}
				auto* root = actor->Get3D();
				if (!root) {
					continue;
				}

				auto [it, isNew] = g_corpses.try_emplace(actor->GetFormID());
				auto& c = it->second;
				if (isNew) {
					c.deadSince = a_now;
				}
				c.seenTick = g_tick;

				float moved = 0.0f;
				int   bones = 0;
				for (std::size_t i = 0; i < kBones.size(); ++i) {
					auto* bone = root->GetObjectByName(RE::BSFixedString{ kBones[i] });
					if (!bone) {
						c.have[i] = false;
						continue;
					}
					const auto p = bone->world.translate;
					if (c.have[i]) {
						moved += p.GetDistance(c.last[i]);
						++bones;
					}
					c.last[i] = p;
					c.have[i] = true;
				}
				if (bones == 0 || Seconds(a_now - c.deadSince) < kDeadSeconds) {
					continue;
				}

				// 1.0.15: a corpse that died and lies still is logged once a session, as the normal state to compare with
				if (!g_referenceLogged && moved < kMoveUnits && !c.twitching && !c.reported && Seconds(a_now - c.deadSince) >= 20.0) {
					g_referenceLogged = true;
					logger::info("Twitch watch: REFERENCE (still corpse, for comparison): {:08X} {} dead {:.0f} s, {:.0f} units from the player",
						actor->GetFormID(), Name(actor), Seconds(a_now - c.deadSince), dist);
					LogBodies(actor);
				}
				if (moved >= kMoveUnits) {
					c.quiet = 0;
					if (c.twitching && Settings::enabled && Settings::settleCorpses && Seconds(a_now - c.deadSince) >= Settings::settleAfterSeconds &&
						!actor->IsInKillMove() && !HeldByDelirium(actor)) {
						const int n = Settle(actor);
						if (n == 0 && !c.outOfWorldTried && actor->IsInRagdollState()) {
							// no body of hers in the physics world: nothing to slow down, her animation moves her
							c.outOfWorldTried = true;
							DeathCheck::FixOutOfWorld(actor, "Twitch watch");
						}
						if (!c.settling && n > 0) {
							c.settling = true;
							logger::info("Twitch watch: {:08X} {} settled: speed of her {} bodies set to 0 and damping {:.1f} (repeated until she lies still)",
								actor->GetFormID(), Name(actor), n, Settings::settleDamping);
						}
					}
					if (++c.moving == 1 && !c.twitching) {
						c.twitchSince = a_now;
					}
					if (!c.twitching && c.moving >= kMovingSamples) {
						c.twitching = true;
						c.lastLine = a_now;
						if (!c.reported) {
							c.reported = true;
							Report(actor, c, a_player, dist, a_now);
						} else {
							logger::info("Twitch watch: {:08X} {} moving again ({:.1f} units in {} s); {}",
								actor->GetFormID(), Name(actor), moved, kSampleSeconds, PlayerState(a_player));
						}
					} else if (c.twitching && Seconds(a_now - c.lastLine) >= kRepeatSeconds) {
						c.lastLine = a_now;
						logger::info("Twitch watch: {:08X} {} still moving after {:.0f} s ({:.1f} units in {} s, {:.0f} units away); {}",
							actor->GetFormID(), Name(actor), Seconds(a_now - c.twitchSince), moved, kSampleSeconds, dist, PlayerState(a_player));
					}
				} else {
					c.moving = 0;
					if (c.twitching && ++c.quiet >= kQuietSamples) {
						c.twitching = false;
						logger::info("Twitch watch: {:08X} {} stopped after {:.0f} s; {}",
							actor->GetFormID(), Name(actor), Seconds(a_now - c.twitchSince), PlayerState(a_player));
					}
				}
			}

			// forget corpses no longer near / loaded
			for (auto it = g_corpses.begin(); it != g_corpses.end();) {
				if (it->second.seenTick != g_tick) {
					if (it->second.twitching) {
						logger::info("Twitch watch: {:08X} out of range / unloaded while still moving", it->first);
					}
					it = g_corpses.erase(it);
				} else {
					++it;
				}
			}
		}

		bool AnyTwitching()
		{
			for (const auto& [id, c] : g_corpses) {
				if (c.twitching) {
					return true;
				}
			}
			return false;
		}
	}

	void Tick()
	{
		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || !player->Get3D()) {
			return;
		}
		if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) {
			return;
		}
		const auto now = Clock::now();

		// first person checks: logged when they change (only while the camera is in third person,
		// the only place the POV key switches to first person)
		if (CameraId() == static_cast<int>(RE::CameraStates::kThirdPerson)) {
			const auto block = PovBlockers(player);
			if (!g_povKnown || block != g_povBlock) {
				if (g_povKnown || !block.empty()) {
					if (block.empty()) {
						logger::info("POV watch: switching to first person allowed again; {}", PlayerState(player));
					} else {
						logger::info("POV watch: switching to first person blocked: {}; {}", block, PlayerState(player));
					}
				}
				g_povBlock = block;
				g_povKnown = true;
			}
		}

		const int weapon = static_cast<int>(player->AsActorState()->GetWeaponState());
		if (weapon != g_weaponState) {
			if (g_weaponState >= 0 && AnyTwitching()) {
				logger::info("Twitch watch: player weapon state {} -> {} while a corpse is twitching; {}", g_weaponState, weapon, PlayerState(player));
			}
			g_weaponState = weapon;
		}

		if (Seconds(now - g_lastSample) < kSampleSeconds) {
			return;
		}
		g_lastSample = now;
		++g_tick;
		SampleCorpses(player, now);
	}
}
