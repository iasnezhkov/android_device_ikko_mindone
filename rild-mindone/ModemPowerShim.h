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
constexpr int kRequestModemPowerOn = 2003;
constexpr int kRequestModemPowerOff = 2004;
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
    using ScheduleTimeoutFn = std::function<void(uint64_t generation)>;

    enum class State {
        kOn,
        kPoweringOff,
        kOff,
        kPoweringOn,
    };

    ModemPowerShim(ForwardRequestFn forward_request, CompleteRequestFn complete_request,
                   AirplaneModeFn is_airplane_mode_on, MainSlotFn main_slot,
                   ScheduleTimeoutFn schedule_timeout, bool initial_modem_off)
        : forward_request_(std::move(forward_request)),
          complete_request_(std::move(complete_request)),
          is_airplane_mode_on_(std::move(is_airplane_mode_on)),
          main_slot_(std::move(main_slot)),
          schedule_timeout_(std::move(schedule_timeout)),
          state_(initial_modem_off ? State::kOff : State::kOn) {}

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
            pending_queue_.push_back(
                    PendingRadioPower{power_on != 0, copyPayload(data, datalen), token, slot_id});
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
                synthetic_tokens_.erase(syn);
                if (gen == active_generation_) {
                    active_generation_ = 0;
                    if (state_ == State::kPoweringOff) {
                        state_ = (error == kRilErrnoSuccess) ? State::kOff : State::kOn;
                    } else if (state_ == State::kPoweringOn) {
                        state_ = State::kOn;
                    }
                    if (!dispatching_) {
                        dispatching_ = true;
                        own_dispatch = true;
                        drainQueueLocked(&actions);
                    }
                } else if (active_generation_ == 0 && gen == next_generation_) {
                    if (req == kRequestModemPowerOff && error == kRilErrnoSuccess &&
                        pending_queue_.empty()) {
                        state_ = State::kOff;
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
                if (error == kRilErrnoSuccess) {
                    state_ = was_off_req ? State::kOff : State::kOn;
                }
            }

            if (pending_radio_off_tokens_.erase(token) > 0) {
                if (error != kRilErrnoSuccess) {
                    airplane_off_failed_ = true;
                }
                if (pending_radio_off_tokens_.empty()) {
                    const bool failed = airplane_off_failed_;
                    airplane_off_failed_ = false;
                    if (!failed && state_ == State::kOn && pending_queue_.empty() &&
                        is_airplane_mode_on_()) {
                        startSyntheticLocked(kRequestModemPowerOff, State::kPoweringOff, &actions);
                        if (!dispatching_) {
                            dispatching_ = true;
                            own_dispatch = true;
                        } else {
                            deferred_actions_.insert(deferred_actions_.end(),
                                                     std::make_move_iterator(actions.begin()),
                                                     std::make_move_iterator(actions.end()));
                            actions.clear();
                        }
                    }
                }
            }
        }

        complete_request_(token, error, response, length);
        if (own_dispatch) {
            runDispatchLoop(std::move(actions));
        }
    }

    void onTransitionTimeout(uint64_t generation) {
        std::vector<Action> actions;
        bool own_dispatch = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (generation == 0 || generation != active_generation_) {
                return;
            }
            active_generation_ = 0;
            if (state_ == State::kPoweringOff) {
                state_ = State::kOff;
            } else {
                state_ = State::kOn;
            }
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

private:
    struct SyntheticEntry {
        std::unique_ptr<SyntheticRilToken> token;
        uint64_t generation;
        int request;
    };

    struct PendingRadioPower {
        bool power_on;
        std::vector<uint8_t> payload;
        RilToken token;
        int slot_id;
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
        return request == kRequestModemPowerOn ? &kPowerOnInfo : &kPowerOffInfo;
    }

    void startSyntheticLocked(int request, State next_state, std::vector<Action>* actions) {
        auto tok = std::make_unique<SyntheticRilToken>();
        memset(tok.get(), 0, sizeof(SyntheticRilToken));
        const uint64_t gen = ++next_generation_;
        tok->serial = -static_cast<int32_t>(0x4d4f00u + (gen & 0xffffu));
        tok->command_info = commandInfoFor(request);
        RilToken raw = tok.get();
        synthetic_tokens_.emplace(raw, SyntheticEntry{std::move(tok), gen, request});
        active_generation_ = gen;
        state_ = next_state;

        Action arm;
        arm.kind = ActionKind::kArmTimeout;
        arm.generation = gen;
        actions->push_back(std::move(arm));

        Action fwd;
        fwd.kind = ActionKind::kForward;
        fwd.request = request;
        fwd.token = raw;
        fwd.slot_id = main_slot_();
        actions->push_back(std::move(fwd));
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
                if (state_ == State::kOff) {
                    Action done;
                    done.kind = ActionKind::kCompleteSuccess;
                    done.token = item.token;
                    actions->push_back(std::move(done));
                    continue;
                }
                if (is_airplane_mode_on_()) {
                    pending_radio_off_tokens_.insert(item.token);
                }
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
            airplane_off_failed_ = false;
            if (state_ == State::kOn) {
                Action act;
                act.kind = ActionKind::kForward;
                act.request = kRequestRadioPower;
                act.payload = std::move(item.payload);
                act.token = item.token;
                act.slot_id = item.slot_id;
                actions->push_back(std::move(act));
                continue;
            }

            pending_queue_.push_front(std::move(item));
            startSyntheticLocked(kRequestModemPowerOn, State::kPoweringOn, actions);
        }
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
                        schedule_timeout_(act.generation);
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
    uint64_t next_generation_ = 0;
    uint64_t active_generation_ = 0;
    std::deque<PendingRadioPower> pending_queue_;
    std::vector<Action> deferred_actions_;
    std::unordered_set<RilToken> pending_radio_off_tokens_;
    std::unordered_map<RilToken, bool> external_modem_power_tokens_;
    std::unordered_map<RilToken, SyntheticEntry> synthetic_tokens_;
};

}
