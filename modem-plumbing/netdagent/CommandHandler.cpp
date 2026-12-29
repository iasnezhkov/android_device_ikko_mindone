// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "CommandHandler.h"

#include <cerrno>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>

namespace mindone::netdagent {

namespace {

bool isAsciiAlphaNum(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
}

bool isValidIfaceChar(char ch) {
    return isAsciiAlphaNum(ch) || ch == '.' || ch == '_' || ch == '-';
}

bool isSafeCommandByte(unsigned char ch) {
    return ch >= 0x20 && ch <= 0x7E;
}

std::optional<std::vector<std::string>> tokenize(std::string_view input) {
    if (input.empty() || input.size() > kMaxCommandLength) {
        return std::nullopt;
    }
    for (char ch : input) {
        if (!isSafeCommandByte(static_cast<unsigned char>(ch))) {
            return std::nullopt;
        }
    }

    std::vector<std::string> tokens;
    std::size_t pos = 0;
    while (pos < input.size()) {
        while (pos < input.size() && input[pos] == ' ') {
            ++pos;
        }
        if (pos >= input.size()) {
            break;
        }
        std::size_t end = pos;
        while (end < input.size() && input[end] != ' ') {
            ++end;
        }
        if (tokens.size() >= kMaxTokens) {
            return std::nullopt;
        }
        tokens.emplace_back(input.substr(pos, end - pos));
        pos = end;
    }
    return tokens;
}

}

int PosixCommandRunner::run(const std::string& executable, const std::vector<std::string>& args) {
    if (executable.empty() || executable.front() != '/') {
        return -EINVAL;
    }

    std::vector<std::string> owned_argv;
    owned_argv.reserve(args.size() + 1);
    owned_argv.push_back(executable);
    for (const auto& arg : args) {
        owned_argv.push_back(arg);
    }

    std::vector<char*> argv;
    argv.reserve(owned_argv.size() + 1);
    for (auto& item : owned_argv) {
        argv.push_back(item.data());
    }
    argv.push_back(nullptr);

    std::string path_env = "PATH=/system/bin:/vendor/bin";
    char* envp[] = {path_env.data(), nullptr};

    pid_t pid = -1;
    int spawn_err = posix_spawn(&pid, executable.c_str(), nullptr, nullptr, argv.data(), envp);
    if (spawn_err != 0) {
        return -spawn_err;
    }

    int status = 0;
    pid_t waited = -1;
    do {
        waited = waitpid(pid, &status, 0);
    } while (waited < 0 && errno == EINTR);

    if (waited < 0) {
        return -errno;
    }
    if (!WIFEXITED(status)) {
        return -ECHILD;
    }
    return WEXITSTATUS(status);
}

bool isValidInterfaceName(std::string_view iface) {
    if (iface.empty() || iface.size() > kMaxInterfaceLength) {
        return false;
    }
    if (!isAsciiAlphaNum(iface.front())) {
        return false;
    }
    for (char ch : iface) {
        if (!isValidIfaceChar(ch)) {
            return false;
        }
    }
    return true;
}

std::optional<ParsedCommand> parseNetdagentCommand(std::string_view raw_cmd) {
    auto tokens = tokenize(raw_cmd);
    if (!tokens.has_value() || tokens->size() != 4) {
        return std::nullopt;
    }
    if ((*tokens)[0] != "netdagent" || (*tokens)[1] != "firewall") {
        return std::nullopt;
    }
    const std::string& verb = (*tokens)[2];
    const std::string& iface = (*tokens)[3];
    if (!isValidInterfaceName(iface)) {
        return std::nullopt;
    }
    if (verb == "set_volte_nsiot_firewall") {
        return ParsedCommand{FirewallAction::SetVolteNsiot, iface};
    }
    if (verb == "clear_volte_nsiot_firewall") {
        return ParsedCommand{FirewallAction::ClearVolteNsiot, iface};
    }
    return std::nullopt;
}

CommandHandler::CommandHandler(std::shared_ptr<CommandRunner> runner)
    : runner_(std::move(runner)) {}

void CommandHandler::initOemChains() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!runner_) {
        return;
    }
    const std::vector<std::string> create_args = {"-w", "-t", "filter", "-N", kOemDataChain};
    const std::vector<std::string> flush_args = {"-w", "-t", "filter", "-F", kOemDataChain};
    const std::vector<std::string> check_link = {
        "-w", "-t", "filter", "-C", kOemOutChain, "-j", kOemDataChain,
    };
    const std::vector<std::string> append_link = {
        "-w", "-t", "filter", "-A", kOemOutChain, "-j", kOemDataChain,
    };
    (void)runner_->run(kIptablesWrapperPath, create_args);
    (void)runner_->run(kIp6tablesWrapperPath, create_args);
    (void)runner_->run(kIptablesWrapperPath, flush_args);
    (void)runner_->run(kIp6tablesWrapperPath, flush_args);
    if (runner_->run(kIptablesWrapperPath, check_link) != 0) {
        (void)runner_->run(kIptablesWrapperPath, append_link);
    }
    if (runner_->run(kIp6tablesWrapperPath, check_link) != 0) {
        (void)runner_->run(kIp6tablesWrapperPath, append_link);
    }
}

bool CommandHandler::dispatchCommand(std::string_view raw_cmd) {
    auto parsed = parseNetdagentCommand(raw_cmd);
    if (!parsed.has_value()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    switch (parsed->action) {
        case FirewallAction::SetVolteNsiot:
            return setVolteNsiotFirewall(parsed->interface_name);
        case FirewallAction::ClearVolteNsiot:
            return clearVolteNsiotFirewall(parsed->interface_name);
    }
    return false;
}

bool CommandHandler::isVolteNsiotActive() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return volte_nsiot_active_;
}

bool CommandHandler::runIptables(bool ipv4, bool ipv6, const std::vector<std::string>& args) {
    if (!runner_) {
        return false;
    }
    bool ok = true;
    if (ipv4) {
        ok = (runner_->run(kIptablesWrapperPath, args) == 0) && ok;
    }
    if (ipv6) {
        ok = (runner_->run(kIp6tablesWrapperPath, args) == 0) && ok;
    }
    return ok;
}

bool CommandHandler::setVolteNsiotFirewall(const std::string& iface) {
    if (volte_nsiot_active_) {
        return true;
    }
    if (!runner_) {
        return false;
    }
    const std::vector<std::string> xcap_insert = {
        "-w", "-t", "filter", "-I", kOemDataChain, "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "xcap", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> xcap_delete = {
        "-w", "-t", "filter", "-D", kOemDataChain, "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "xcap", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> bsf_insert = {
        "-w", "-t", "filter", "-I", kOemDataChain, "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "bsf", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> bsf_delete = {
        "-w", "-t", "filter", "-D", kOemDataChain, "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "bsf", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> iface_insert = {
        "-w", "-t", "filter", "-I", kOemDataChain, "-o", iface, "-j", "ACCEPT",
    };
    const std::vector<std::string> iface_delete = {
        "-w", "-t", "filter", "-D", kOemDataChain, "-o", iface, "-j", "ACCEPT",
    };

    struct RuleStep {
        const char* binary;
        const std::vector<std::string>* insert_args;
        const std::vector<std::string>* delete_args;
    };
    const RuleStep steps[] = {
        {kIptablesWrapperPath, &xcap_insert, &xcap_delete},
        {kIp6tablesWrapperPath, &xcap_insert, &xcap_delete},
        {kIptablesWrapperPath, &bsf_insert, &bsf_delete},
        {kIp6tablesWrapperPath, &bsf_insert, &bsf_delete},
        {kIptablesWrapperPath, &iface_insert, &iface_delete},
        {kIp6tablesWrapperPath, &iface_insert, &iface_delete},
    };

    std::size_t applied = 0;
    for (const auto& step : steps) {
        if (runner_->run(step.binary, *step.insert_args) != 0) {
            while (applied > 0) {
                --applied;
                (void)runner_->run(steps[applied].binary, *steps[applied].delete_args);
            }
            return false;
        }
        ++applied;
    }

    volte_nsiot_active_ = true;
    active_iface_ = iface;
    return true;
}

bool CommandHandler::clearVolteNsiotFirewall(const std::string& iface) {
    if (!volte_nsiot_active_) {
        return true;
    }
    const std::string target_iface = active_iface_.empty() ? iface : active_iface_;
    const std::vector<std::string> iface_rule = {
        "-w", "-t", "filter", "-D", kOemDataChain, "-o", target_iface, "-j", "ACCEPT",
    };
    const std::vector<std::string> xcap_rule = {
        "-w", "-t", "filter", "-D", kOemDataChain, "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "xcap", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> bsf_rule = {
        "-w", "-t", "filter", "-D", kOemDataChain, "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "bsf", "--algo", "bm", "-j", "ACCEPT",
    };
    bool ok = runIptables(true, true, iface_rule);
    ok = runIptables(true, true, xcap_rule) && ok;
    ok = runIptables(true, true, bsf_rule) && ok;
    if (ok) {
        volte_nsiot_active_ = false;
        active_iface_.clear();
    }
    return ok;
}

}
