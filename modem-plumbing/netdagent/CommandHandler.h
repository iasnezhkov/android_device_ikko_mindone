// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mindone::netdagent {

inline constexpr const char* kIptablesWrapperPath = "/system/bin/iptables-wrapper-1.0";
inline constexpr const char* kIp6tablesWrapperPath = "/system/bin/ip6tables-wrapper-1.0";
inline constexpr const char* kOemOutChain = "oem_out";
inline constexpr const char* kOemDataChain = "oem_data";
inline constexpr std::size_t kMaxCommandLength = 256;
inline constexpr std::size_t kMaxInterfaceLength = 15;
inline constexpr std::size_t kMaxTokens = 16;

enum class FirewallAction {
    SetVolteNsiot,
    ClearVolteNsiot,
};

struct ParsedCommand {
    FirewallAction action;
    std::string interface_name;
};

class CommandRunner {
  public:
    virtual ~CommandRunner() = default;
    virtual int run(const std::string& executable, const std::vector<std::string>& args) = 0;
};

class PosixCommandRunner final : public CommandRunner {
  public:
    int run(const std::string& executable, const std::vector<std::string>& args) override;
};

bool isValidInterfaceName(std::string_view iface);
std::optional<ParsedCommand> parseNetdagentCommand(std::string_view raw_cmd);

class CommandHandler {
  public:
    explicit CommandHandler(std::shared_ptr<CommandRunner> runner);

    void initOemChains();
    bool dispatchCommand(std::string_view raw_cmd);
    bool isVolteNsiotActive() const;

  private:
    bool setVolteNsiotFirewall(const std::string& iface);
    bool clearVolteNsiotFirewall(const std::string& iface);
    bool runIptables(bool ipv4, bool ipv6, const std::vector<std::string>& args);

    std::shared_ptr<CommandRunner> runner_;
    mutable std::mutex mutex_;
    bool volte_nsiot_active_ = false;
    std::string active_iface_;
};

}
