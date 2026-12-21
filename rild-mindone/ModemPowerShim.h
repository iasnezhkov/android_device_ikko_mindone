/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mindone {

using RilToken = void*;

constexpr int kRequestRadioPower = 23;
constexpr int kRequestOemHookStrings = 60;
constexpr int kRequestSetUnsolResponseFilter = 139;
constexpr int kRequestModemPowerOn = 2003;
constexpr int kRequestModemPowerOff = 2004;
constexpr int32_t kUnsolFilterFullNetworkState = 0x02;
constexpr int kRilErrnoSuccess = 0;
constexpr int kRadioStateOff = 0;

struct FakeCommandInfo {
    int request_number;
    void* dispatch_fn;
    void* response_fn;
};

struct alignas(8) SyntheticRilToken {
    int32_t serial;
    uint32_t pad;
    const FakeCommandInfo* command_info;
    uint8_t zero_tail[48];
};

static_assert(sizeof(SyntheticRilToken) == 64);
static_assert(offsetof(SyntheticRilToken, serial) == 0);
static_assert(offsetof(SyntheticRilToken, command_info) == 8);
static_assert(offsetof(SyntheticRilToken, zero_tail) == 16);

class ModemPowerShim {
public:
    using ForwardRequestFn =
            std::function<void(int request, void* data, size_t datalen, RilToken token, int slot)>;
    using CompleteRequestFn =
            std::function<void(RilToken token, int error, void* response, size_t length)>;
    using AirplaneModeFn = std::function<bool()>;
    using MainSlotFn = std::function<int()>;
    using ScheduleTimeoutFn = std::function<void(uint64_t generation, int request)>;

    enum class State {
        kOn,
        kPoweringOff,
        kOff,
        kPoweringOn,
        kUnknown,
    };

    ModemPowerShim(ForwardRequestFn forward_request, CompleteRequestFn complete_request,
                   AirplaneModeFn is_airplane_mode_on, MainSlotFn main_slot,
                   ScheduleTimeoutFn schedule_timeout, bool initial_modem_off)
        : forward_request_(std::move(forward_request)),
          complete_request_(std::move(complete_request)),
          is_airplane_mode_on_(std::move(is_airplane_mode_on)),
          main_slot_(std::move(main_slot)),
          schedule_timeout_(std::move(schedule_timeout)),
          state_(initial_modem_off ? State::kOff : State::kUnknown) {}

    bool isSyntheticToken(RilToken token) const {
        std::lock_guard<std::mutex> lock(mutex_);
        return synthetic_tokens_.find(token) != synthetic_tokens_.end();
    }

    bool shouldReportRadioOff() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_ == State::kPoweringOff || state_ == State::kOff;
    }

    State state() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return state_;
    }

    void onRequest(int request, void* data, size_t datalen, RilToken token, int slot_id) {
        if (request == kRequestModemPowerOff || request == kRequestModemPowerOn) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                external_modem_power_tokens_[token] = (request == kRequestModemPowerOff);
            }
            forward_request_(request, data, datalen, token, slot_id);
            return;
        }
        if (request == kRequestSetUnsolResponseFilter) {
            if (data == nullptr || datalen < sizeof(int32_t)) {
                forward_request_(request, data, datalen, token, slot_id);
                return;
            }
            int32_t filter = 0;
            memcpy(&filter, data, sizeof(filter));
            const bool want_muted = (filter & kUnsolFilterFullNetworkState) == 0;
            std::vector<Action> actions;
            bool own_dispatch = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                Action fwd;
                fwd.kind = ActionKind::kForward;
                fwd.request = request;
                fwd.payload = copyPayload(data, datalen);
                fwd.token = token;
                fwd.slot_id = slot_id;
                deferred_actions_.push_back(std::move(fwd));

                SlotEimsessState& slot_state = slot_eimsess_[slot_id];
                slot_state.has_desired = true;
                slot_state.desired_muted = want_muted;
                slot_state.suppress_retry = false;

                if (!dispatching_) {
                    dispatching_ = true;
                    own_dispatch = true;
                    drainQueueLocked(&actions);
                }
            }
            if (own_dispatch) {
                runDispatchLoop(std::move(actions));
            }
            return;
        }
        if (request != kRequestRadioPower || data == nullptr || datalen < sizeof(int)) {
            forward_request_(request, data, datalen, token, slot_id);
            return;
        }

        int power_on = 0;
        memcpy(&power_on, data, sizeof(power_on));

        std::vector<Action> actions;
        bool own_dispatch = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_queue_.push_back(PendingRadioPower{power_on != 0,
                                                       copyPayload(data, datalen), token, slot_id,
                                                       false});
            if (!dispatching_) {
                dispatching_ = true;
                own_dispatch = true;
                drainQueueLocked(&actions);
            }
        }
        if (own_dispatch) {
            runDispatchLoop(std::move(actions));
        }
    }

    void onRequestComplete(RilToken token, int error, void* response, size_t length) {
        std::vector<Action> actions;
        bool own_dispatch = false;
        bool is_synthetic = false;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto syn = synthetic_tokens_.find(token);
            if (syn != synthetic_tokens_.end()) {
                is_synthetic = true;
                const uint64_t gen = syn->second.generation;
                const int req = syn->second.request;
                const bool is_power = syn->second.is_power_transition;
                const int syn_slot = syn->second.slot_id;
                const bool target_muted = syn->second.eimsess_target_muted;
                synthetic_tokens_.erase(syn);
                if (!is_power) {
                    if (req == kRequestOemHookStrings) {
                        auto it = slot_eimsess_.find(syn_slot);
                        if (it != slot_eimsess_.end() && it->second.in_flight &&
                            it->second.in_flight_generation == gen) {
                            it->second.in_flight = false;
                            it->second.in_flight_generation = 0;
                            if (error == kRilErrnoSuccess) {
                                it->second.applied_muted = target_muted;
                                it->second.suppress_retry = false;
                            } else if (it->second.has_desired &&
                                       it->second.desired_muted == target_muted) {
                                it->second.suppress_retry = true;
                            }
                            if (!dispatching_) {
                                dispatching_ = true;
                                own_dispatch = true;
                                drainQueueLocked(&actions);
                            }
                        }
                    }
                } else if (gen == active_generation_) {
                    active_generation_ = 0;
                    if (state_ == State::kPoweringOff) {
                        state_ = (error == kRilErrnoSuccess) ? State::kOff : State::kUnknown;
                        if (state_ == State::kOff) {
                            resetEimsessOnPowerOffLocked();
                        } else {
                            clearEimsessRetrySuppressionLocked();
                        }
                    } else if (state_ == State::kPoweringOn) {
                        state_ = (error == kRilErrnoSuccess) ? State::kOn : State::kUnknown;
                        clearEimsessRetrySuppressionLocked();
                    }
                    if (!dispatching_) {
                        dispatching_ = true;
                        own_dispatch = true;
                        drainQueueLocked(&actions);
                    }
                } else if (active_generation_ == 0 && gen == last_synthetic_generation_ &&
                           error == kRilErrnoSuccess && pending_queue_.empty()) {
                    if (req == kRequestModemPowerOff) {
                        state_ = State::kOff;
                        resetEimsessOnPowerOffLocked();
                    } else if (req == kRequestModemPowerOn) {
                        state_ = State::kOn;
                        clearEimsessRetrySuppressionLocked();
                        if (!dispatching_) {
                            dispatching_ = true;
                            own_dispatch = true;
                            drainQueueLocked(&actions);
                        }
                    }
                }
            }
        }

        if (is_synthetic) {
            if (own_dispatch) {
                runDispatchLoop(std::move(actions));
            }
            return;
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto ext = external_modem_power_tokens_.find(token);
            if (ext != external_modem_power_tokens_.end()) {
                const bool was_off_req = ext->second;
                external_modem_power_tokens_.erase(ext);
                if (state_ != State::kPoweringOff && state_ != State::kPoweringOn) {
                    state_ = error == kRilErrnoSuccess ? (was_off_req ? State::kOff : State::kOn)
                                                       : State::kUnknown;
                    if (state_ == State::kOff) {
                        resetEimsessOnPowerOffLocked();
                    } else {
                        clearEimsessRetrySuppressionLocked();
                        if (!dispatching_) {
                            dispatching_ = true;
                            own_dispatch = true;
                            drainQueueLocked(&actions);
                        }
                    }
                    airplane_powered_off_ = false;
                }
            }

            if (pending_radio_off_tokens_.erase(token) > 0) {
                if (error != kRilErrnoSuccess) {
                    airplane_off_failed_ = true;
                }
                if (pending_radio_off_tokens_.empty()) {
                    const bool failed = airplane_off_failed_;
                    airplane_off_failed_ = false;
                    pending_off_generation_ = 0;
                    if (!failed && (state_ == State::kOn || state_ == State::kUnknown) &&
                        pending_queue_.empty() && is_airplane_mode_on_()) {
                        predicate_dirty_ = false;
                        startSyntheticLocked(kRequestModemPowerOff, State::kPoweringOff, &actions);
                        if (!dispatching_) {
                            dispatching_ = true;
                            own_dispatch = true;
                        } else {
                            deferActionsLocked(&actions);
                        }
                    } else if (!dispatching_) {
                        dispatching_ = true;
                        own_dispatch = true;
                        drainQueueLocked(&actions);
                    }
                }
            }
        }

        complete_request_(token, error, response, length);
        if (own_dispatch) {
            runDispatchLoop(std::move(actions));
        }
    }

    void onPredicateChanged() {
        std::vector<Action> actions;
        bool own_dispatch = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (active_generation_ != 0 || !pending_queue_.empty() ||
                !pending_radio_off_tokens_.empty()) {
                predicate_dirty_ = true;
                return;
            }
            predicate_dirty_ = false;
            if (is_airplane_mode_on_()) {
                if (!radio_off_requested_ ||
                    (state_ != State::kOn && state_ != State::kUnknown)) {
                    return;
                }
                startSyntheticLocked(kRequestModemPowerOff, State::kPoweringOff, &actions);
            } else {
                if (state_ != State::kOff || !airplane_powered_off_) {
                    return;
                }
                startSyntheticLocked(kRequestModemPowerOn, State::kPoweringOn, &actions);
            }
            if (!dispatching_) {
                dispatching_ = true;
                own_dispatch = true;
            } else {
                deferActionsLocked(&actions);
            }
        }
        if (own_dispatch) {
            runDispatchLoop(std::move(actions));
        }
    }

    void onTransitionTimeout(uint64_t generation) {
        std::vector<Action> actions;
        bool own_dispatch = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (generation == 0) {
                return;
            }
            if (generation == pending_off_generation_) {
                pending_off_generation_ = 0;
                pending_radio_off_tokens_.clear();
                airplane_off_failed_ = false;
                if (!dispatching_) {
                    dispatching_ = true;
                    own_dispatch = true;
                    drainQueueLocked(&actions);
                }
            } else if (generation != active_generation_) {
                return;
            } else {
                active_generation_ = 0;
                if (state_ == State::kPoweringOff) {
                    state_ = State::kOff;
                    resetEimsessOnPowerOffLocked();
                } else if (state_ == State::kPoweringOn) {
                    state_ = State::kUnknown;
                    clearEimsessRetrySuppressionLocked();
                }
                if (!dispatching_) {
                    dispatching_ = true;
                    own_dispatch = true;
                    drainQueueLocked(&actions);
                }
            }
        }
        if (own_dispatch) {
            runDispatchLoop(std::move(actions));
        }
    }

private:
    struct SyntheticEntry {
        std::unique_ptr<SyntheticRilToken> token;
        uint64_t generation;
        int request;
        bool is_power_transition;
        int slot_id;
        bool eimsess_target_muted;
    };

    struct SlotEimsessState {
        bool has_desired = false;
        bool desired_muted = false;
        bool applied_muted = false;
        bool in_flight = false;
        bool suppress_retry = false;
        uint64_t in_flight_generation = 0;
    };

    struct PendingRadioPower {
        bool power_on;
        std::vector<uint8_t> payload;
        RilToken token;
        int slot_id;
        bool power_on_handshake_tried;
    };

    enum class ActionKind {
        kForward,
        kCompleteSuccess,
        kArmTimeout,
    };

    struct Action {
        ActionKind kind = ActionKind::kForward;
        int request = 0;
        std::vector<uint8_t> payload;
        RilToken token = nullptr;
        int slot_id = 0;
        uint64_t generation = 0;
    };

    static std::vector<uint8_t> copyPayload(const void* data, size_t datalen) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        return std::vector<uint8_t>(bytes, bytes + datalen);
    }

    static const FakeCommandInfo* commandInfoFor(int request) {
        static const FakeCommandInfo kPowerOnInfo = {kRequestModemPowerOn, nullptr, nullptr};
        static const FakeCommandInfo kPowerOffInfo = {kRequestModemPowerOff, nullptr, nullptr};
        static const FakeCommandInfo kOemHookStringsInfo = {kRequestOemHookStrings, nullptr,
                                                            nullptr};
        if (request == kRequestOemHookStrings) {
            return &kOemHookStringsInfo;
        }
        return request == kRequestModemPowerOn ? &kPowerOnInfo : &kPowerOffInfo;
    }

    void resetEimsessOnPowerOffLocked() {
        for (auto& entry : slot_eimsess_) {
            entry.second.applied_muted = false;
            entry.second.in_flight = false;
            entry.second.in_flight_generation = 0;
            entry.second.suppress_retry = false;
        }
    }

    void clearEimsessRetrySuppressionLocked() {
        for (auto& entry : slot_eimsess_) {
            entry.second.suppress_retry = false;
        }
    }

    void reconcileEimsessLocked(std::vector<Action>* actions) {
        if (state_ != State::kOn && state_ != State::kUnknown) {
            return;
        }
        if (!pending_queue_.empty() || !pending_radio_off_tokens_.empty()) {
            return;
        }
        for (auto& entry : slot_eimsess_) {
            const int slot_id = entry.first;
            SlotEimsessState& st = entry.second;
            if (!st.has_desired || st.in_flight || st.suppress_retry ||
                st.desired_muted == st.applied_muted) {
                continue;
            }
            auto tok = std::make_unique<SyntheticRilToken>();
            memset(tok.get(), 0, sizeof(SyntheticRilToken));
            const uint64_t gen = ++next_generation_;
            tok->serial = -static_cast<int32_t>(0x4d4f00u + (gen & 0xffffu));
            tok->command_info = commandInfoFor(kRequestOemHookStrings);
            RilToken raw = tok.get();
            const bool target = st.desired_muted;
            st.in_flight = true;
            st.in_flight_generation = gen;
            synthetic_tokens_.emplace(
                    raw, SyntheticEntry{std::move(tok), gen, kRequestOemHookStrings, false, slot_id,
                                        target});
            static const char* const kEimsessOff[2] = {"AT+EIMSESS=0", ""};
            static const char* const kEimsessOn[2] = {"AT+EIMSESS=1", ""};
            const char* const* argv = target ? kEimsessOff : kEimsessOn;
            Action fwd;
            fwd.kind = ActionKind::kForward;
            fwd.request = kRequestOemHookStrings;
            fwd.payload = copyPayload(argv, sizeof(kEimsessOff));
            fwd.token = raw;
            fwd.slot_id = slot_id;
            actions->push_back(std::move(fwd));
        }
    }

    void deferActionsLocked(std::vector<Action>* actions) {
        deferred_actions_.insert(deferred_actions_.end(),
                                 std::make_move_iterator(actions->begin()),
                                 std::make_move_iterator(actions->end()));
        actions->clear();
    }

    void startSyntheticLocked(int request, State next_state, std::vector<Action>* actions) {
        auto tok = std::make_unique<SyntheticRilToken>();
        memset(tok.get(), 0, sizeof(SyntheticRilToken));
        const uint64_t gen = ++next_generation_;
        tok->serial = -static_cast<int32_t>(0x4d4f00u + (gen & 0xffffu));
        tok->command_info = commandInfoFor(request);
        RilToken raw = tok.get();
        synthetic_tokens_.emplace(
                raw, SyntheticEntry{std::move(tok), gen, request, true, main_slot_(), false});
        active_generation_ = gen;
        last_synthetic_generation_ = gen;
        state_ = next_state;
        airplane_powered_off_ = (request == kRequestModemPowerOff);

        Action arm;
        arm.kind = ActionKind::kArmTimeout;
        arm.request = request;
        arm.generation = gen;
        actions->push_back(std::move(arm));

        Action fwd;
        fwd.kind = ActionKind::kForward;
        fwd.request = request;
        fwd.token = raw;
        fwd.slot_id = main_slot_();
        actions->push_back(std::move(fwd));
    }

    void reconcilePredicateLocked(std::vector<Action>* actions) {
        if (!predicate_dirty_ || active_generation_ != 0 || !pending_queue_.empty() ||
            !pending_radio_off_tokens_.empty() || state_ == State::kPoweringOff ||
            state_ == State::kPoweringOn) {
            return;
        }
        predicate_dirty_ = false;
        if (is_airplane_mode_on_()) {
            if (radio_off_requested_ && (state_ == State::kOn || state_ == State::kUnknown)) {
                startSyntheticLocked(kRequestModemPowerOff, State::kPoweringOff, actions);
            }
        } else if (state_ == State::kOff && airplane_powered_off_) {
            startSyntheticLocked(kRequestModemPowerOn, State::kPoweringOn, actions);
        }
    }

    void drainQueueLocked(std::vector<Action>* actions) {
        if (!deferred_actions_.empty()) {
            actions->insert(actions->end(), std::make_move_iterator(deferred_actions_.begin()),
                            std::make_move_iterator(deferred_actions_.end()));
            deferred_actions_.clear();
        }
        while (!pending_queue_.empty() && state_ != State::kPoweringOff &&
               state_ != State::kPoweringOn) {
            PendingRadioPower item = std::move(pending_queue_.front());
            pending_queue_.pop_front();
            if (!item.power_on) {
                radio_off_requested_ = true;
                if (state_ == State::kOff) {
                    Action done;
                    done.kind = ActionKind::kCompleteSuccess;
                    done.token = item.token;
                    actions->push_back(std::move(done));
                    continue;
                }
                if (pending_radio_off_tokens_.empty()) {
                    pending_off_generation_ = ++next_generation_;
                    Action arm;
                    arm.kind = ActionKind::kArmTimeout;
                    arm.request = kRequestRadioPower;
                    arm.generation = pending_off_generation_;
                    actions->push_back(std::move(arm));
                }
                pending_radio_off_tokens_.insert(item.token);
                Action act;
                act.kind = ActionKind::kForward;
                act.request = kRequestRadioPower;
                act.payload = std::move(item.payload);
                act.token = item.token;
                act.slot_id = item.slot_id;
                actions->push_back(std::move(act));
                continue;
            }

            pending_radio_off_tokens_.clear();
            pending_off_generation_ = 0;
            airplane_off_failed_ = false;
            radio_off_requested_ = false;
            if (state_ == State::kOn || item.power_on_handshake_tried) {
                Action act;
                act.kind = ActionKind::kForward;
                act.request = kRequestRadioPower;
                act.payload = std::move(item.payload);
                act.token = item.token;
                act.slot_id = item.slot_id;
                actions->push_back(std::move(act));
                continue;
            }

            item.power_on_handshake_tried = true;
            pending_queue_.push_front(std::move(item));
            startSyntheticLocked(kRequestModemPowerOn, State::kPoweringOn, actions);
        }
        reconcilePredicateLocked(actions);
        reconcileEimsessLocked(actions);
    }

    void runDispatchLoop(std::vector<Action> actions) {
        for (;;) {
            for (auto& act : actions) {
                if (act.kind == ActionKind::kForward) {
                    void* ptr = act.payload.empty() ? nullptr : act.payload.data();
                    forward_request_(act.request, ptr, act.payload.size(), act.token, act.slot_id);
                } else if (act.kind == ActionKind::kCompleteSuccess) {
                    complete_request_(act.token, kRilErrnoSuccess, nullptr, 0);
                } else if (act.kind == ActionKind::kArmTimeout) {
                    if (schedule_timeout_) {
                        schedule_timeout_(act.generation, act.request);
                    }
                }
            }
            actions.clear();
            std::lock_guard<std::mutex> lock(mutex_);
            drainQueueLocked(&actions);
            if (actions.empty()) {
                dispatching_ = false;
                return;
            }
        }
    }

    ForwardRequestFn forward_request_;
    CompleteRequestFn complete_request_;
    AirplaneModeFn is_airplane_mode_on_;
    MainSlotFn main_slot_;
    ScheduleTimeoutFn schedule_timeout_;
    mutable std::mutex mutex_;
    State state_;
    bool dispatching_ = false;
    bool airplane_off_failed_ = false;
    bool radio_off_requested_ = false;
    bool airplane_powered_off_ = false;
    bool predicate_dirty_ = false;
    uint64_t next_generation_ = 0;
    uint64_t active_generation_ = 0;
    uint64_t last_synthetic_generation_ = 0;
    uint64_t pending_off_generation_ = 0;
    std::deque<PendingRadioPower> pending_queue_;
    std::vector<Action> deferred_actions_;
    std::unordered_set<RilToken> pending_radio_off_tokens_;
    std::unordered_map<RilToken, bool> external_modem_power_tokens_;
    std::unordered_map<RilToken, SyntheticEntry> synthetic_tokens_;
    std::unordered_map<int, SlotEimsessState> slot_eimsess_;
};

}
