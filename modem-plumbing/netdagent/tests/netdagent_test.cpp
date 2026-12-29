// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include "../CommandHandler.h"

#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

struct RecordedCall {
    std::string executable;
    std::vector<std::string> args;
};

class MockRunner final : public mindone::netdagent::CommandRunner {
  public:
    int fail_on_call = -1;
    bool fail_check_calls = false;
    int call_count = 0;
    std::vector<RecordedCall> calls;

    int run(const std::string& executable, const std::vector<std::string>& args) override {
        const int idx = call_count++;
        calls.push_back(RecordedCall{executable, args});
        if (fail_check_calls && args.size() >= 4 && args[3] == "-C") {
            return 1;
        }
        if (fail_on_call == idx) {
            return 1;
        }
        return 0;
    }
};

int g_failures = 0;
int g_tests = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL line " << line << ": " << expr << "\n";
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testInterfaceValidation() {
    ++g_tests;
    using mindone::netdagent::isValidInterfaceName;
    CHECK(isValidInterfaceName("ccmni0"));
    CHECK(isValidInterfaceName("rmnet_data0"));
    CHECK(isValidInterfaceName("wlan0.1"));
    CHECK(isValidInterfaceName("eth0-1"));
    CHECK(isValidInterfaceName("a"));
    CHECK(isValidInterfaceName("0123456789abcde"));

    CHECK(!isValidInterfaceName(""));
    CHECK(!isValidInterfaceName("0123456789abcdef"));
    CHECK(!isValidInterfaceName("-ccmni0"));
    CHECK(!isValidInterfaceName(".ccmni0"));
    CHECK(!isValidInterfaceName(".."));
    CHECK(!isValidInterfaceName("_ccmni0"));
    CHECK(!isValidInterfaceName("ccmni0;id"));
    CHECK(!isValidInterfaceName("ccmni0$(id)"));
    CHECK(!isValidInterfaceName("ccmni0`id`"));
    CHECK(!isValidInterfaceName("ccmni0|cat"));
    CHECK(!isValidInterfaceName("ccmni0/etc"));
    CHECK(!isValidInterfaceName("ccmni0 test"));
    CHECK(!isValidInterfaceName(std::string_view("ccmni0\0x", 8)));
}

void testCommandParsingAllowlist() {
    ++g_tests;
    using mindone::netdagent::FirewallAction;
    using mindone::netdagent::parseNetdagentCommand;

    auto set_cmd = parseNetdagentCommand("netdagent firewall set_volte_nsiot_firewall ccmni0");
    CHECK(set_cmd.has_value());
    CHECK(set_cmd->action == FirewallAction::SetVolteNsiot);
    CHECK(set_cmd->interface_name == "ccmni0");

    auto clear_cmd =
        parseNetdagentCommand("  netdagent   firewall   clear_volte_nsiot_firewall   ccmni12  ");
    CHECK(clear_cmd.has_value());
    CHECK(clear_cmd->action == FirewallAction::ClearVolteNsiot);
    CHECK(clear_cmd->interface_name == "ccmni12");

    CHECK(!parseNetdagentCommand("").has_value());
    CHECK(!parseNetdagentCommand("netdagent firewall set_volte_nsiot_firewall").has_value());
    CHECK(!parseNetdagentCommand("netdagent firewall set_volte_nsiot_firewall ccmni0 extra")
               .has_value());
    CHECK(!parseNetdagentCommand("other firewall set_volte_nsiot_firewall ccmni0").has_value());
    CHECK(!parseNetdagentCommand("netdagent throttle cat ccmni0 rx").has_value());
    CHECK(!parseNetdagentCommand("netdagent firewall priority_set_uid 1000").has_value());
    CHECK(!parseNetdagentCommand("netdagent firewall set_udp_forwarding a b 1.2.3.4").has_value());
    CHECK(!parseNetdagentCommand("netdagent firewall set_volte_nsiot_firewall ccmni0;reboot")
               .has_value());
    CHECK(!parseNetdagentCommand("netdagent firewall set_volte_nsiot_firewall ccmni0\n").has_value());
    CHECK(!parseNetdagentCommand(std::string(300, 'a')).has_value());
}

void testSetAndClearFirewallExactRules() {
    ++g_tests;
    auto runner = std::make_shared<MockRunner>();
    mindone::netdagent::CommandHandler handler(runner);

    CHECK(!handler.isVolteNsiotActive());
    CHECK(handler.dispatchCommand("netdagent firewall set_volte_nsiot_firewall ccmni0"));
    CHECK(handler.isVolteNsiotActive());
    CHECK(runner->calls.size() == 6);

    const std::vector<std::string> expected_xcap_insert = {
        "-w", "-t", "filter", "-I", "oem_data", "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "xcap", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> expected_bsf_insert = {
        "-w", "-t", "filter", "-I", "oem_data", "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "bsf", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> expected_iface_insert = {
        "-w", "-t", "filter", "-I", "oem_data", "-o", "ccmni0", "-j", "ACCEPT",
    };

    CHECK(runner->calls[0].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[0].args == expected_xcap_insert);
    CHECK(runner->calls[1].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[1].args == expected_xcap_insert);
    CHECK(runner->calls[2].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[2].args == expected_bsf_insert);
    CHECK(runner->calls[3].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[3].args == expected_bsf_insert);
    CHECK(runner->calls[4].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[4].args == expected_iface_insert);
    CHECK(runner->calls[5].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[5].args == expected_iface_insert);

    CHECK(handler.dispatchCommand("netdagent firewall set_volte_nsiot_firewall ccmni0"));
    CHECK(runner->calls.size() == 6);

    CHECK(handler.dispatchCommand("netdagent firewall clear_volte_nsiot_firewall ccmni0"));
    CHECK(!handler.isVolteNsiotActive());
    CHECK(runner->calls.size() == 12);

    const std::vector<std::string> expected_iface_delete = {
        "-w", "-t", "filter", "-D", "oem_data", "-o", "ccmni0", "-j", "ACCEPT",
    };
    const std::vector<std::string> expected_xcap_delete = {
        "-w", "-t", "filter", "-D", "oem_data", "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "xcap", "--algo", "bm", "-j", "ACCEPT",
    };
    const std::vector<std::string> expected_bsf_delete = {
        "-w", "-t", "filter", "-D", "oem_data", "-p", "udp", "--dport", "53",
        "-m", "string", "--string", "bsf", "--algo", "bm", "-j", "ACCEPT",
    };

    CHECK(runner->calls[6].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[6].args == expected_iface_delete);
    CHECK(runner->calls[7].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[7].args == expected_iface_delete);
    CHECK(runner->calls[8].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[8].args == expected_xcap_delete);
    CHECK(runner->calls[9].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[9].args == expected_xcap_delete);
    CHECK(runner->calls[10].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[10].args == expected_bsf_delete);
    CHECK(runner->calls[11].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[11].args == expected_bsf_delete);

    CHECK(handler.dispatchCommand("netdagent firewall clear_volte_nsiot_firewall ccmni0"));
    CHECK(runner->calls.size() == 12);
}

void testUnsupportedAndFailurePaths() {
    ++g_tests;
    auto runner = std::make_shared<MockRunner>();
    mindone::netdagent::CommandHandler handler(runner);

    CHECK(!handler.dispatchCommand("netdagent firewall set_nsiot_firewall ccmni0"));
    CHECK(!handler.dispatchCommand("netdagent firewall get_usb_client rndis0"));
    CHECK(!handler.dispatchCommand("netdagent firewall set_volte_nsiot_firewall -j"));
    CHECK(runner->calls.empty());

    runner->fail_on_call = 2;
    CHECK(!handler.dispatchCommand("netdagent firewall set_volte_nsiot_firewall ccmni0"));
    CHECK(!handler.isVolteNsiotActive());
    CHECK(runner->calls.size() == 5);
    CHECK(runner->calls[0].args[3] == "-I");
    CHECK(runner->calls[1].args[3] == "-I");
    CHECK(runner->calls[2].args[3] == "-I");
    CHECK(runner->calls[3].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[3].args[3] == "-D");
    CHECK(runner->calls[4].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[4].args[3] == "-D");

    runner->calls.clear();
    runner->call_count = 0;
    runner->fail_on_call = -1;
    CHECK(handler.dispatchCommand("netdagent firewall set_volte_nsiot_firewall ccmni0"));
    CHECK(handler.isVolteNsiotActive());

    runner->calls.clear();
    runner->call_count = 0;
    runner->fail_on_call = 1;
    CHECK(!handler.dispatchCommand("netdagent firewall clear_volte_nsiot_firewall ccmni9"));
    CHECK(handler.isVolteNsiotActive());
    CHECK(runner->calls[0].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-D", "oem_data", "-o", "ccmni0",
                                    "-j", "ACCEPT"}));

    runner->calls.clear();
    runner->call_count = 0;
    runner->fail_on_call = -1;
    CHECK(handler.dispatchCommand("netdagent firewall clear_volte_nsiot_firewall ccmni9"));
    CHECK(!handler.isVolteNsiotActive());
    CHECK(runner->calls[0].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-D", "oem_data", "-o", "ccmni0",
                                    "-j", "ACCEPT"}));
}

void testInitOemChains() {
    ++g_tests;
    auto runner = std::make_shared<MockRunner>();
    runner->fail_check_calls = true;
    mindone::netdagent::CommandHandler handler(runner);
    handler.initOemChains();
    CHECK(runner->calls.size() == 8);
    CHECK(runner->calls[0].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-N", "oem_data"}));
    CHECK(runner->calls[1].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[2].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-F", "oem_data"}));
    CHECK(runner->calls[3].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[4].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[4].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-C", "oem_out", "-j", "oem_data"}));
    CHECK(runner->calls[5].executable == mindone::netdagent::kIptablesWrapperPath);
    CHECK(runner->calls[5].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-A", "oem_out", "-j", "oem_data"}));
    CHECK(runner->calls[6].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[6].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-C", "oem_out", "-j", "oem_data"}));
    CHECK(runner->calls[7].executable == mindone::netdagent::kIp6tablesWrapperPath);
    CHECK(runner->calls[7].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-A", "oem_out", "-j", "oem_data"}));

    runner->calls.clear();
    runner->fail_check_calls = false;
    handler.initOemChains();
    CHECK(runner->calls.size() == 6);
    CHECK(runner->calls[4].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-C", "oem_out", "-j", "oem_data"}));
    CHECK(runner->calls[5].args ==
          (std::vector<std::string>{"-w", "-t", "filter", "-C", "oem_out", "-j", "oem_data"}));
}

void testPosixCommandRunnerSmoke() {
    ++g_tests;
    mindone::netdagent::PosixCommandRunner runner;
    CHECK(runner.run("/usr/bin/true", {}) == 0);
    CHECK(runner.run("/usr/bin/false", {}) == 1);
    CHECK(runner.run("relative/path", {}) < 0);
    CHECK(runner.run("/nonexistent/binary/netdagent_test", {}) != 0);
}

}

int main() {
    testInterfaceValidation();
    testCommandParsingAllowlist();
    testSetAndClearFirewallExactRules();
    testUnsupportedAndFailurePaths();
    testInitOemChains();
    testPosixCommandRunnerSmoke();
    if (g_failures != 0) {
        std::cerr << g_failures << " assertion(s) failed across " << g_tests << " test groups\n";
        return EXIT_FAILURE;
    }
    std::cout << "PASS: " << g_tests << " netdagent test groups\n";
    return EXIT_SUCCESS;
}
