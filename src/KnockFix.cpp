#include "KnockFix.h"
#include "Core.h"
#include "GameCalls.h"
#include "GetUpFix.h"
#include "Rules.h"
#include "Settings.h"

#include <MinHook.h>

namespace KnockFix
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		using Knock = RE::KNOCK_STATE_ENUM;

		double Secs(Clock::time_point a_from, Clock::time_point a_to) { return std::chrono::duration<double>(a_to - a_from).count(); }

		const char* Name(RE::Actor* a_actor)
		{
			const char* n = a_actor ? a_actor->GetName() : nullptr;
			return n && *n ? n : "(no name)";
		}

		// ---------------------------------------------------------------- the behavior's top state
		constexpr int kNone = -1;
		constexpr int kAnimateToRagdoll = 22;
		constexpr int kFullyRagdoll = 23;
		constexpr int kGetUpFromRagdoll = 24;

		struct Master
		{
			bool known = false;     // a human behavior with a running "Master_Behavior"
			int  state = kNone;
			int  previous = kNone;
			bool Ragdoll() const { return state == kAnimateToRagdoll || state == kFullyRagdoll || state == kGetUpFromRagdoll; }
		};

		RE::hkbStateMachine* MasterMachine(RE::hkReferencedObject* a_obj)
		{
			// the vtable first: a creature's behavior may start with another kind of node
			static const REL::Relocation<std::uintptr_t> vtbl{ RE::VTABLE_hkbStateMachine[0] };
			if (!a_obj || *reinterpret_cast<const std::uintptr_t*>(a_obj) != vtbl.address()) {
				return nullptr;
			}
			auto*       machine = reinterpret_cast<RE::hkbStateMachine*>(a_obj);
			const char* name = machine->name.c_str();
			return machine->isActive && name && std::strcmp(name, "Master_Behavior") == 0 ? machine : nullptr;
		}

		Master Read(RE::Actor* a_actor)
		{
			Master                                           out;
			RE::BSTSmartPointer<RE::BSAnimationGraphManager> mgr;
			if (!a_actor->GetAnimationGraphManager(mgr) || !mgr) {
				return out;
			}
			RE::BSSpinLockGuard l(mgr->GetRuntimeData().updateLock);
			for (auto& g : mgr->graphs) {
				if (!g || !g->behaviorGraph) {
					continue;
				}
				const char* project = g->projectName.c_str();
				if (project && _strnicmp(project, "FirstPerson", 11) == 0) {
					continue;  // the player's first-person arms have the same behavior, but never ragdoll
				}
				auto* machine = MasterMachine(g->behaviorGraph->rootGeneratorClone.get());
				if (!machine) {
					machine = MasterMachine(g->behaviorGraph->rootGenerator.get());
				}
				if (machine) {
					out.known = true;
					out.state = machine->currentStateID;
					out.previous = machine->previousStateID;
					return out;
				}
			}
			return out;
		}

		std::string Text(const Master& a_m)
		{
			if (!a_m.known) {
				return "unknown";
			}
			const char* n = a_m.state == 0 ? " on the feet" : a_m.state == 22 ? " AnimateToRagdoll" : a_m.state == 23 ? " FullyRagdoll" : a_m.state == 24 ? " GetUpFromRagdoll" : "";
			return std::format("{}{} (before that {})", a_m.state, n, a_m.previous);
		}

		// ---------------------------------------------------------------- who knocked whom down (log only)
		struct Origin
		{
			RE::FormID        id = 0;
			Clock::time_point at{};
			int               knockBefore = 0;
			float             force = 0.0f;
			std::string       from;
		};
		struct Hit
		{
			Clock::time_point at{};
			std::string       text;
		};
		std::mutex          g_lock;     // g_origins, g_hits
		std::vector<Origin> g_origins;  // newest last
		std::vector<Hit>    g_hits;     // the player's, newest last

		std::string Callers()
		{
			std::array<void*, 16> frames{};
			const auto            n = RtlCaptureStackBackTrace(0, static_cast<ULONG>(frames.size()), frames.data(), nullptr);
			static const HMODULE  self = [] {
				HMODULE h = nullptr;
				GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&Callers), &h);
				return h;
			}();
			std::string out;
			int         listed = 0;
			for (int i = 0; i < n && listed < 9; ++i) {
				HMODULE module = nullptr;
				if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
						static_cast<LPCWSTR>(frames[i]), &module) || !module || module == self) {
					continue;
				}
				wchar_t path[MAX_PATH]{};
				GetModuleFileNameW(module, path, MAX_PATH);
				const std::wstring_view full(path);
				const auto              cut = full.find_last_of(L"\\/");
				std::string             file;
				for (const wchar_t c : cut == full.npos ? full : full.substr(cut + 1)) {
					file += c < 128 ? static_cast<char>(c) : '?';
				}
				++listed;
				out += std::format("{}{}+{:X}", out.empty() ? "" : " < ", file, reinterpret_cast<std::uintptr_t>(frames[i]) - reinterpret_cast<std::uintptr_t>(module));
			}
			return out;
		}

		using Knock_t = void (*)(void*, RE::Actor*, const RE::NiPoint3*, float);
		Knock_t g_knock = nullptr;

		void HookKnock(void* a_process, RE::Actor* a_actor, const RE::NiPoint3* a_from, float a_force)
		{
			if (a_actor) {
				Origin o;
				o.id = a_actor->GetFormID();
				o.at = Clock::now();
				o.knockBefore = static_cast<int>(a_actor->AsActorState()->GetKnockState());
				o.force = a_force;
				o.from = Callers();
				std::scoped_lock l(g_lock);
				if (g_origins.size() >= 64) {
					g_origins.erase(g_origins.begin(), g_origins.begin() + 32);
				}
				g_origins.push_back(std::move(o));
			}
			g_knock(a_process, a_actor, a_from, a_force);
		}

		std::string FormText(RE::FormID a_id)
		{
			auto* form = a_id ? RE::TESForm::LookupByID(a_id) : nullptr;
			if (!form) {
				return std::format("{:08X}", a_id);
			}
			const char* n = form->GetName();
			return std::format("{:08X} {}", a_id, n && *n ? n : "(no name)");
		}

		class HitSink final : public RE::BSTEventSink<RE::TESHitEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESHitEvent* a_event, RE::BSTEventSource<RE::TESHitEvent>*) override
			{
				if (!a_event || !a_event->target || !a_event->target->IsPlayerRef()) {
					return RE::BSEventNotifyControl::kContinue;
				}
				Hit h;
				h.at = Clock::now();
				h.text = std::format("by {} with {}{}", a_event->cause ? FormText(a_event->cause->GetFormID()) : "nobody", FormText(a_event->source),
					a_event->projectile ? ", projectile " + FormText(a_event->projectile) : "");
				std::scoped_lock l(g_lock);
				if (g_hits.size() >= 16) {
					g_hits.erase(g_hits.begin(), g_hits.begin() + 8);
				}
				g_hits.push_back(std::move(h));
				return RE::BSEventNotifyControl::kContinue;
			}
		} g_sink;

		// what knocked this actor down in the last a_secs seconds
		std::string History(RE::Actor* a_actor, Clock::time_point a_now, double a_secs)
		{
			std::string      out;
			const auto       id = a_actor->GetFormID();
			std::scoped_lock l(g_lock);
			int              n = 0;
			for (auto it = g_origins.rbegin(); it != g_origins.rend() && n < 4; ++it) {
				if (it->id == id && Secs(it->at, a_now) <= a_secs) {
					out += std::format("; knocked down {:.2f} s ago (knock state was {}, force {:.1f}) by {}", Secs(it->at, a_now), it->knockBefore, it->force, it->from);
					++n;
				}
			}
			if (n == 0) {
				out += "; no call of Skyrim's knock-down seen";
			}
			if (a_actor->IsPlayerRef()) {
				n = 0;
				for (auto it = g_hits.rbegin(); it != g_hits.rend() && n < 4; ++it) {
					if (Secs(it->at, a_now) <= a_secs) {
						out += std::format("; hit {:.2f} s ago {}", Secs(it->at, a_now), it->text);
						++n;
					}
				}
			}
			return out;
		}

		// ---------------------------------------------------------------- the repair
		struct Case
		{
			Clock::time_point down{};       // first seen knocked down
			Clock::time_point same{};       // knock state and behavior state unchanged since
			Clock::time_point missed{};     // knocked down, behavior in no ragdoll state, since
			Clock::time_point sent{};       // the last thing done
			Knock             knock = Knock::kNormal;
			int               state = kNone;
			int               ragdollSent = 0;
			int               getUpSent = 0;  // 1 GetUpBegin, 2 GetUpStart
			int               ends = 0;
			int               missedTicks = 0;
			bool              askAgain = false;  // set the knock state back to 1 once the behavior is in FullyRagdoll
			bool              touched = false;
			bool              sawRagdoll = false;  // the behavior was in FullyRagdoll while she was down
			std::uint32_t     seen = 0;
		};
		std::unordered_map<RE::FormID, Case> g_cases;  // main thread only
		std::uint32_t                        g_tick = 0;
		int                                  g_normalLogged = 0;  // NPCs' normal knock-downs in the log, to show the reading works

		constexpr double kMissedSeconds = 0.3;    // the behavior takes "Ragdoll" within a frame or two
		constexpr double kGetUpAgain = 1.5;       // "GetUpStart" comes 0.5 s after "GetUpBegin"
		constexpr double kGetUpForce = 1.5;       // and this long after that try
		constexpr double kFeetSeconds = 1.5;      // state 6, but the behavior's get-up is over
		constexpr double kEndAgain = 3.0;
		constexpr float  kRestSpeed = 1.5f;       // m/s, the fastest body: slower is lying still

		bool HeldByDelirium(RE::Actor* a_actor, const std::vector<std::uint32_t>& a_held)
		{
			const auto    handle = a_actor->GetHandle();
			std::uint32_t native = 0;
			static_assert(sizeof(handle) == sizeof(native));
			std::memcpy(&native, &handle, sizeof(native));
			return std::ranges::find(a_held, native) != a_held.end();
		}

		bool Bytes(std::uintptr_t a_at, std::initializer_list<std::uint8_t> a_bytes)
		{
			return std::memcmp(reinterpret_cast<const void*>(a_at), a_bytes.begin(), a_bytes.size()) == 0;
		}

		// Skyrim's own end of a knock-down (AE 39897): ragdoll out of the world, biped layer, keyframed, knock state normal,
		// the player's camera and flags. Without it (1.5.97, other bytes): GetUpFix's copy of the part that matters.
		void End(RE::Actor* a_actor)
		{
			auto* process = a_actor->GetActorRuntimeData().currentProcess;
			if (REL::Module::IsAE() && process && process->middleHigh) {
				static const auto at = REL::Relocation<std::uintptr_t>{ RELOCATION_ID(0, 39897) }.address();
				static const bool ok = Bytes(at, { 0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50 });
				if (ok) {
					reinterpret_cast<void (*)(RE::AIProcess*, RE::Actor*)>(at)(process, a_actor);
				}
			}
			if (a_actor->AsActorState()->GetKnockState() != Knock::kNormal) {
				GetUpFix::EndBody(a_actor);
				a_actor->AsActorState()->actorState1.knockState = Knock::kNormal;
			}
			if (!a_actor->IsPlayerRef()) {
				a_actor->EvaluatePackage();
			}
		}

		void Look(RE::Actor* a_actor, Clock::time_point a_now, const std::vector<std::uint32_t>& a_held)
		{
			if (!a_actor || !a_actor->Is3DLoaded() || a_actor->IsDisabled()) {
				return;
			}
			auto*      state = a_actor->AsActorState();
			const auto knock = state->GetKnockState();
			const auto id = a_actor->GetFormID();
			auto       it = g_cases.find(id);
			if (knock < Knock::kExplode || knock > Knock::kGetUp) {
				if (it != g_cases.end()) {
					if (it->second.touched) {
						logger::info("Knock-down: {:08X} {}: over after {:.1f} s: knock state {}, behavior {}, {}", id, Name(a_actor), Secs(it->second.down, a_now),
							static_cast<int>(knock), Text(Read(a_actor)), GetUpFix::BodyText(a_actor));
					} else if (a_actor->IsPlayerRef() || g_normalLogged < 3) {
						g_normalLogged += a_actor->IsPlayerRef() ? 0 : 1;
						logger::info("Knock-down: {:08X} {}: normal, over after {:.1f} s (behavior was in FullyRagdoll: {}, now {}){}", id, Name(a_actor), Secs(it->second.down, a_now),
							it->second.sawRagdoll, Text(Read(a_actor)), History(a_actor, a_now, Secs(it->second.down, a_now) + 2.0));
					}
					g_cases.erase(it);
				}
				return;
			}
			const auto life = state->GetLifeState();
			if (GameCalls::IsDead(a_actor) || life != RE::ACTOR_LIFE_STATE::kAlive || a_actor->GetActorRuntimeData().boolBits.any(RE::Actor::BOOL_BITS::kParalyzed) ||
				HeldByDelirium(a_actor, a_held) || Rules::StartReason(a_actor)) {
				if (it != g_cases.end()) {
					g_cases.erase(it);  // dying, bleeding out, paralyzed, a kill move, another mod's, Delirium's: they end it
				}
				return;
			}
			const auto m = Read(a_actor);
			if (it == g_cases.end()) {
				it = g_cases.emplace(id, Case{}).first;
				it->second.down = it->second.same = a_now;
				it->second.knock = knock;
				it->second.state = m.state;
			}
			auto& c = it->second;
			c.seen = g_tick;
			c.sawRagdoll = c.sawRagdoll || m.state == kFullyRagdoll;
			if (c.knock != knock || c.state != m.state) {
				c.knock = knock;
				c.state = m.state;
				c.same = a_now;
				if (m.state != kFullyRagdoll) {
					c.getUpSent = 0;
				}
			}
			const bool   player = a_actor->IsPlayerRef();
			const double same = Secs(c.same, a_now);

			// 1. knocked down, but the behavior never took it (or left it): give it the event it missed
			if (m.known && !m.Ragdoll() && knock != Knock::kGetUp) {
				if (c.missedTicks++ == 0) {
					c.missed = a_now;
				}
				if (Secs(c.missed, a_now) >= kMissedSeconds && c.missedTicks >= 5 && c.ragdollSent < 3 && (c.ragdollSent == 0 || Secs(c.sent, a_now) >= 1.0)) {
					static const RE::BSFixedString kRagdollInstant{ "RagdollInstant" };
					std::int32_t                   first = -1;
					static const RE::BSFixedString kFirst{ "i1stPerson" };
					a_actor->GetGraphVariableInt(kFirst, first);
					const auto before = GetUpFix::BodyText(a_actor);
					const bool took = a_actor->NotifyAnimationGraph(kRagdollInstant);
					++c.ragdollSent;
					c.sent = a_now;
					c.askAgain = true;
					c.touched = true;
					logger::info("Knock-down: {:08X} {}: knocked down (knock state {}) for {:.2f} s, but the behavior is in state {} and not in its ragdoll state for {:.2f} s: "
					             "Skyrim would wait for its get-up forever. RagdollInstant sent (try {}, taken {}), then Skyrim's own get-up. i1stPerson {}; {}{}",
						id, Name(a_actor), static_cast<int>(knock), Secs(c.down, a_now), Text(m), Secs(c.missed, a_now), c.ragdollSent, took, first, before, History(a_actor, a_now, 15.0));
					return;
				}
			} else {
				c.missedTicks = 0;
			}

			// 2. it is in its ragdoll state now: Skyrim asks for the get-up again
			if (c.askAgain && m.state == kFullyRagdoll) {
				c.askAgain = false;
				if (knock == Knock::kQueued) {
					state->actorState1.knockState = Knock::kExplode;
					logger::info("Knock-down: {:08X} {}: behavior is in FullyRagdoll now: knock state 5 set back to 1, Skyrim asks for the get-up again", id, Name(a_actor));
				}
				c.same = a_now;
				return;
			}

			// 3. asked to get up, in the ragdoll state, but "GetUpStart" never came
			if (knock == Knock::kQueued && m.state == kFullyRagdoll) {
				const char* event = nullptr;
				if (c.getUpSent == 0 && same >= kGetUpAgain) {
					event = "GetUpBegin";
				} else if (c.getUpSent == 1 && same >= kGetUpAgain + kGetUpForce) {
					event = "GetUpStart";
				}
				if (event) {
					const bool took = a_actor->NotifyAnimationGraph(RE::BSFixedString(event));
					++c.getUpSent;
					c.sent = a_now;
					c.touched = true;
					logger::info("Knock-down: {:08X} {}: waiting {:.1f} s for her get-up to start (knock state 5, behavior {}): {} sent (taken {}); {}{}", id, Name(a_actor), same,
						Text(m), event, took, GetUpFix::BodyText(a_actor), History(a_actor, a_now, 15.0));
					return;
				}
			}

			// 4. nothing of this helped, or the get-up is over in the behavior and Skyrim did not hear it: end it
			const bool   feet = knock == Knock::kGetUp && m.known && !m.Ragdoll();
			const bool   waiting = knock == Knock::kQueued || knock == Knock::kGetUp;
			const double limit = feet ? kFeetSeconds : (player ? Settings::stuckKnockPlayerSeconds : Settings::stuckKnockSeconds) + (m.known ? 2.0f : 0.0f);
			if (!waiting || same < limit || (c.ends > 0 && Secs(c.sent, a_now) < kEndAgain)) {
				return;
			}
			if (feet) {
				if (auto* controller = a_actor->GetCharController(); controller && controller->context.currentState != RE::hkpCharacterStateType::kOnGround) {
					return;  // in the air
				}
			} else if (GetUpFix::FastestBody(a_actor) > kRestSpeed && same < limit * 3.0) {
				return;  // still tumbling
			}
			const auto before = GetUpFix::BodyText(a_actor);
			End(a_actor);
			if (m.state == kFullyRagdoll) {
				a_actor->NotifyAnimationGraph(RE::BSFixedString("GetUpStart"));  // the behavior stands up and goes back to its normal states
			}
			++c.ends;
			c.sent = a_now;
			c.touched = true;
			logger::info("Knock-down: {:08X} {}: nothing changed for {:.1f} s (knock state {}, behavior {}): ended the way Skyrim ends a get-up, knock state now {}; before: {}; now: {}{}", id,
				Name(a_actor), same, static_cast<int>(knock), Text(m), static_cast<int>(state->GetKnockState()), before, GetUpFix::BodyText(a_actor), History(a_actor, a_now, 30.0));
		}
	}

	void Install()
	{
		static bool done = false;
		if (done || !Settings::fixKnockDown) {
			return;
		}
		done = true;
		if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
			holder->AddEventSink<RE::TESHitEvent>(&g_sink);
		}
		if (!REL::Module::IsAE()) {
			logger::info("Knock-down watch: on (Skyrim 1.5.97: who knocks an actor down is not logged)");
			return;
		}
		const auto target = REL::Relocation<std::uintptr_t>{ RELOCATION_ID(0, 39895) }.address();
		if (!Bytes(target, { 0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57, 0x48, 0x8B, 0xEC, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00 })) {
			logger::warn("Knock-down watch: on, but Skyrim's knock-down has other bytes (another hook?): who knocks an actor down is not logged");
			return;
		}
		auto status = MH_Initialize();
		if (status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED) {
			status = MH_CreateHook(reinterpret_cast<void*>(target), reinterpret_cast<void*>(&HookKnock), reinterpret_cast<void**>(&g_knock));
			if (status == MH_OK) {
				status = MH_EnableHook(reinterpret_cast<void*>(target));
			}
		}
		logger::info("Knock-down watch: on; knock-downs logged with who caused them: {}", status == MH_OK ? "yes" : MH_StatusToString(status));
	}

	void Tick()
	{
		if (!Settings::fixKnockDown) {
			return;
		}
		if (auto* ui = RE::UI::GetSingleton(); !ui || ui->GameIsPaused()) {
			g_cases.clear();  // no time passes: every wait starts over
			return;
		}
		++g_tick;
		const auto now = Clock::now();
		const auto held = Core::ActiveHandles();
		if (auto* lists = RE::ProcessLists::GetSingleton()) {
			for (auto& h : lists->highActorHandles) {
				if (const auto actor = h.get(); actor && !actor->IsPlayerRef()) {
					Look(actor.get(), now, held);
				}
			}
		}
		Look(RE::PlayerCharacter::GetSingleton(), now, held);
		std::erase_if(g_cases, [](const auto& a_kv) { return a_kv.second.seen != g_tick; });
	}

	void Clear()
	{
		// from the loading menu's event, which may not be on the main thread: Tick() drops every case while the game is paused
		std::scoped_lock l(g_lock);
		g_origins.clear();
		g_hits.clear();
	}
}
