// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub mod backoff;
pub mod engine;
pub mod vici;
pub mod wire;
pub mod xfrm_netlink;

#[cfg(test)]
mod tests {
    use std::net::IpAddr;
    use std::os::unix::net::UnixListener;
    use std::thread;

    use crate::backoff::{BackoffConfig, BackoffDecision, FailureKind, ResetReason, RetryBackoffController};
    use crate::engine::{
        EpdgWodEngine, SessionState, DEFAULT_ATTACH_TIMEOUT_SECS, EPDG_ERR_BACKOFF_ACTIVE,
        EPDG_ERR_XFRM_FAILED, SUSTAINED_HEALTHY_SECS, VICI_INITIATE_ASYNC_TIMEOUT_MS,
        XFRM_ROUTE_TABLE_BASE, XFRM_RULE_PRIORITY_BASE,
    };
    use crate::vici::{
        parse_sa_event, EpdgConnConfig, ViciClient, ViciError, ViciPacket, ViciSaEvent,
        ViciSection, VICI_PKT_EVENT_CONFIRM,
    };
    use crate::wire::{
        route_message, ChannelTarget, CommandSplitter, WireError, WoaCommand, WoaFrame,
        WoaIndication, WoaResponse,
    };
    use crate::xfrm_netlink::{
        build_addr_msg, build_link_set_up_mtu, build_route_msg, build_rule_msg,
        build_xfrm_dellink, build_xfrm_newlink, parse_netlink_ack, parse_netlink_ack_matching,
        NetlinkError, PolicyRuleSpec, RouteSpec, XfrmNetdevOps, AF_INET6_U8, AF_INET_U8,
        IFLA_IFNAME, IFLA_INFO_DATA, IFLA_INFO_KIND, IFLA_LINKINFO, IFLA_XFRM_IF_ID,
        IFLA_XFRM_LINK, NLA_F_NESTED, NLMSG_ERROR, RTM_DELLINK, RTM_NEWADDR, RTM_NEWLINK,
        RTM_NEWROUTE, RTM_NEWRULE,
    };

    #[derive(Default)]
    struct MockXfrm {
        created: Vec<(String, u32)>,
        deleted: Vec<String>,
        addrs: Vec<(u32, IpAddr, u8)>,
        routes: Vec<(u32, u32, u8)>,
        rules: Vec<PolicyRuleSpec>,
        deleted_rules: Vec<PolicyRuleSpec>,
        fail_create: bool,
        fail_set_up: bool,
        fail_add_addr: bool,
        fail_add_route: bool,
        fail_add_rule_after: Option<usize>,
    }

    impl XfrmNetdevOps for MockXfrm {
        fn create_xfrm_link(
            &mut self,
            ifname: &str,
            if_id: u32,
            _phys_ifname: Option<&str>,
        ) -> Result<u32, NetlinkError> {
            if self.fail_create {
                return Err(NetlinkError::KernelErrno(libc::EPERM));
            }
            self.created.push((ifname.to_string(), if_id));
            Ok(42)
        }

        fn delete_xfrm_link(&mut self, ifname: &str) -> Result<(), NetlinkError> {
            self.deleted.push(ifname.to_string());
            Ok(())
        }

        fn set_link_up_mtu(&mut self, _ifindex: u32, _mtu: u32) -> Result<(), NetlinkError> {
            if self.fail_set_up {
                return Err(NetlinkError::KernelErrno(libc::EPERM));
            }
            Ok(())
        }

        fn add_address(
            &mut self,
            ifindex: u32,
            addr: IpAddr,
            prefix_len: u8,
        ) -> Result<(), NetlinkError> {
            if self.fail_add_addr {
                return Err(NetlinkError::KernelErrno(libc::EACCES));
            }
            self.addrs.push((ifindex, addr, prefix_len));
            Ok(())
        }

        fn add_default_route(
            &mut self,
            ifindex: u32,
            table: u32,
            family: u8,
        ) -> Result<(), NetlinkError> {
            if self.fail_add_route {
                return Err(NetlinkError::KernelErrno(libc::EACCES));
            }
            self.routes.push((ifindex, table, family));
            Ok(())
        }

        fn add_policy_rule(&mut self, spec: &PolicyRuleSpec) -> Result<(), NetlinkError> {
            if let Some(limit) = self.fail_add_rule_after {
                if self.rules.len() >= limit {
                    return Err(NetlinkError::KernelErrno(libc::EACCES));
                }
            }
            self.rules.push(spec.clone());
            Ok(())
        }

        fn delete_policy_rule(&mut self, spec: &PolicyRuleSpec) -> Result<(), NetlinkError> {
            self.deleted_rules.push(spec.clone());
            Ok(())
        }
    }

    #[test]
    fn ccci_woa_splitter_and_wire_codec_roundtrip() {
        let mut splitter = CommandSplitter::new();
        let attach_frame = WoaFrame::Command(WoaCommand::WoAttach {
            sim_id: 0,
            apn: "ims".to_string(),
            cid: 1,
            ifname: "epdg1".to_string(),
            ip_type: 3,
            pdn_type: 0,
            emergency: 0,
            seq_num: 9,
        });
        let ind_frame = WoaFrame::Indication(WoaIndication::WoAttachOk {
            sim_id: 0,
            apn: "ims".to_string(),
            cid: 1,
            ipv4: "10.10.0.5".to_string(),
            ipv6: "2001:db8::5".to_string(),
            ifname: "epdg1".to_string(),
            mtu: 1280,
            epdg_rat: 18,
            sub_err: 0,
        });
        let eauth_frame = WoaFrame::Command(WoaCommand::IpsecEauth {
            imsi: "440201234567890".to_string(),
            rand: "01020304".to_string(),
            autn: "aabbccdd".to_string(),
        });

        let mut stream = Vec::new();
        stream.extend_from_slice(&attach_frame.encode_nul());
        stream.extend_from_slice(&ind_frame.encode_nul());
        stream.extend_from_slice(&eauth_frame.encode_nul());

        let part1 = splitter.push(&stream[..10]).unwrap();
        assert!(part1.is_empty());
        let part2 = splitter.push(&stream[10..]).unwrap();
        assert_eq!(part2.len(), 3);

        assert_eq!(WoaFrame::parse(&part2[0]).unwrap(), attach_frame);
        assert_eq!(WoaFrame::parse(&part2[1]).unwrap(), ind_frame);
        assert_eq!(WoaFrame::parse(&part2[2]).unwrap(), eauth_frame);

        assert_eq!(route_message(&part2[0]), ChannelTarget::CcciWoa);
        assert_eq!(route_message(&part2[1]), ChannelTarget::CcciWoa);
        assert_eq!(route_message(&part2[2]), ChannelTarget::IpsecSocket);
    }

    #[test]
    fn vici_binary_packet_encode_decode_all_types() {
        let msg = ViciSection::new()
            .kv_str("version", "2")
            .list_str("local_addrs", &["192.168.1.50", "2001:db8::50"])
            .section(
                "local",
                ViciSection::new()
                    .kv_str("auth", "eap-aka")
                    .kv_str("id", "0440201234567890@nai.epc.mnc020.mcc440.3gppnetwork.org"),
            );

        let packets = vec![
            ViciPacket::CmdRequest {
                name: "load-conn".to_string(),
                msg: msg.clone(),
            },
            ViciPacket::CmdResponse {
                msg: ViciSection::new().kv_str("success", "yes"),
            },
            ViciPacket::CmdUnknown,
            ViciPacket::EventRegister {
                name: "ike-updown".to_string(),
            },
            ViciPacket::EventUnregister {
                name: "ike-updown".to_string(),
            },
            ViciPacket::EventConfirm,
            ViciPacket::EventUnknown,
            ViciPacket::Event {
                name: "ike-updown".to_string(),
                msg,
            },
        ];

        for pkt in packets {
            let framed = pkt.encode_framed().unwrap();
            let mut cursor = std::io::Cursor::new(framed);
            let decoded = ViciPacket::read_from(&mut cursor).unwrap();
            assert_eq!(decoded, pkt);
        }
    }

    #[test]
    fn live_unix_socket_vici_daemon_roundtrip_and_engine_lifecycle() {
        let sock_path = std::env::temp_dir().join(format!(
            "mindone-vici-test-{}.sock",
            std::process::id()
        ));
        let _ = std::fs::remove_file(&sock_path);
        let listener = UnixListener::bind(&sock_path).unwrap();

        let server = thread::spawn(move || {
            let (mut sock, _) = listener.accept().unwrap();

            for expected_ev in ["ike-updown", "child-updown", "ike-rekey"] {
                let pkt = ViciPacket::read_from(&mut sock).unwrap();
                assert_eq!(
                    pkt,
                    ViciPacket::EventRegister {
                        name: expected_ev.to_string()
                    }
                );
                ViciPacket::EventConfirm.write_to(&mut sock).unwrap();
            }

            let load_pkt = ViciPacket::read_from(&mut sock).unwrap();
            let conn_name = match load_pkt {
                ViciPacket::CmdRequest { name, msg } => {
                    assert_eq!(name, "load-conn");
                    let (cname, csec) = msg.sections().next().unwrap();
                    assert_eq!(csec.get_str("version"), Some("2"));
                    assert_eq!(csec.get_str("if_id_in"), Some("257"));
                    cname.to_string()
                }
                other => panic!("unexpected load-conn packet: {other:?}"),
            };
            ViciPacket::CmdResponse {
                msg: ViciSection::new().kv_str("success", "yes"),
            }
            .write_to(&mut sock)
            .unwrap();

            let init_pkt = ViciPacket::read_from(&mut sock).unwrap();
            match init_pkt {
                ViciPacket::CmdRequest { name, msg } => {
                    assert_eq!(name, "initiate");
                    assert_eq!(msg.get_str("ike"), Some(conn_name.as_str()));
                    assert_eq!(msg.get_str("timeout"), Some("-1"));
                }
                other => panic!("unexpected initiate packet: {other:?}"),
            }

            let up_event = ViciPacket::Event {
                name: "ike-updown".to_string(),
                msg: ViciSection::new().kv_str("up", "yes").section(
                    conn_name.clone(),
                    ViciSection::new()
                        .kv_str("local-host", "192.168.1.25")
                        .kv_str("remote-host", "203.0.113.10")
                        .list_str("local-vips", &["10.42.0.7", "2001:db8:42::7"])
                        .list_str("pcscf-v4", &["10.42.0.1"])
                        .list_str("dns-v4", &["10.42.0.2"]),
                ),
            };
            up_event.write_to(&mut sock).unwrap();

            ViciPacket::CmdResponse {
                msg: ViciSection::new().kv_str("success", "yes"),
            }
            .write_to(&mut sock)
            .unwrap();

            let reg_list_sa = ViciPacket::read_from(&mut sock).unwrap();
            assert_eq!(
                reg_list_sa,
                ViciPacket::EventRegister {
                    name: "list-sa".to_string()
                }
            );
            ViciPacket::EventConfirm.write_to(&mut sock).unwrap();

            let list_sas_req = ViciPacket::read_from(&mut sock).unwrap();
            match list_sas_req {
                ViciPacket::CmdRequest { name, msg } => {
                    assert_eq!(name, "list-sas");
                    assert_eq!(msg.get_str("ike"), Some(conn_name.as_str()));
                }
                other => panic!("unexpected list-sas packet: {other:?}"),
            }
            ViciPacket::Event {
                name: "ike-rekey".to_string(),
                msg: ViciSection::new().section(
                    conn_name.clone(),
                    ViciSection::new()
                        .section("old", ViciSection::new().kv_str("uniqueid", "1"))
                        .section("new", ViciSection::new().kv_str("uniqueid", "2")),
                ),
            }
            .write_to(&mut sock)
            .unwrap();
            ViciPacket::Event {
                name: "list-sa".to_string(),
                msg: ViciSection::new().section(
                    conn_name.clone(),
                    ViciSection::new().kv_str("state", "ESTABLISHED"),
                ),
            }
            .write_to(&mut sock)
            .unwrap();
            ViciPacket::CmdResponse {
                msg: ViciSection::new(),
            }
            .write_to(&mut sock)
            .unwrap();

            let unreg_list_sa = ViciPacket::read_from(&mut sock).unwrap();
            assert_eq!(
                unreg_list_sa,
                ViciPacket::EventUnregister {
                    name: "list-sa".to_string()
                }
            );
            ViciPacket::EventConfirm.write_to(&mut sock).unwrap();

            let reg_list_sa2 = ViciPacket::read_from(&mut sock).unwrap();
            assert_eq!(
                reg_list_sa2,
                ViciPacket::EventRegister {
                    name: "list-sa".to_string()
                }
            );
            ViciPacket::EventConfirm.write_to(&mut sock).unwrap();
            let list_sas_req2 = ViciPacket::read_from(&mut sock).unwrap();
            assert!(matches!(list_sas_req2, ViciPacket::CmdRequest { ref name, .. } if name == "list-sas"));
            ViciPacket::CmdResponse {
                msg: ViciSection::new(),
            }
            .write_to(&mut sock)
            .unwrap();
            let unreg_list_sa2 = ViciPacket::read_from(&mut sock).unwrap();
            assert_eq!(
                unreg_list_sa2,
                ViciPacket::EventUnregister {
                    name: "list-sa".to_string()
                }
            );
            ViciPacket::EventConfirm.write_to(&mut sock).unwrap();

            let unload_pkt = ViciPacket::read_from(&mut sock).unwrap();
            match unload_pkt {
                ViciPacket::CmdRequest { name, msg } => {
                    assert_eq!(name, "unload-conn");
                    assert_eq!(msg.get_str("name"), Some(conn_name.as_str()));
                }
                other => panic!("unexpected unload-conn packet: {other:?}"),
            }
            ViciPacket::CmdResponse {
                msg: ViciSection::new().kv_str("success", "yes"),
            }
            .write_to(&mut sock)
            .unwrap();
        });

        let client = ViciClient::connect(&sock_path).unwrap();
        let mut engine = EpdgWodEngine::new(client, MockXfrm::default(), BackoffConfig::default());
        engine.init_vici_events().unwrap();

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoSim {
                sim_id: 0,
                imsi: "440201234567890".to_string(),
                imei: "351234567890123".to_string(),
                impi: "440201234567890@ims.mnc020.mcc440.3gppnetwork.org".to_string(),
                plmn: "44020".to_string(),
                sim_type: 2,
            }),
            100,
        );
        assert_eq!(
            engine.derive_epdg_fqdn(0),
            "epdg.epc.mnc020.mcc440.pub.3gppnetwork.org"
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoWifi {
                sim_id: 0,
                ifname: "wlan0".to_string(),
                ap_mac: "00:11:22:33:44:55".to_string(),
                ssid: "HomeWiFi".to_string(),
                ipv4: "192.168.1.25".to_string(),
                ipv6: String::new(),
            }),
            100,
        );

        let attach_out = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 3,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            100,
        );

        assert!(attach_out.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachOk {
                ipv4,
                ipv6,
                ifname,
                ..
            }) if ipv4 == "10.42.0.7" && ipv6 == "2001:db8:42::7" && ifname == "epdg1"
        )));
        assert!(attach_out.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoPcscf { v4, .. }) if v4 == &vec!["10.42.0.1".to_string()]
        )));
        assert!(attach_out.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoDns { v4, .. }) if v4 == &vec!["10.42.0.2".to_string()]
        )));
        assert_eq!(engine.xfrm_mut().created, vec![("epdg1".to_string(), 257)]);
        assert_eq!(engine.xfrm_mut().addrs.len(), 2);

        let eauth_req = engine.handle_frame(
            ChannelTarget::IpsecSocket,
            WoaFrame::Command(WoaCommand::IpsecEauth {
                imsi: "440201234567890".to_string(),
                rand: "1122".to_string(),
                autn: "3344".to_string(),
            }),
            101,
        );
        assert_eq!(eauth_req.len(), 1);
        assert_eq!(eauth_req[0].target, ChannelTarget::CcciWoa);
        assert_eq!(
            eauth_req[0].frame,
            WoaFrame::Command(WoaCommand::WoSimEauth {
                sim_id: 0,
                rand: "1122".to_string(),
                autn: "3344".to_string(),
            })
        );

        let eauth_rsp = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Response(WoaResponse::WoSimEauth {
                sim_id: 0,
                status: 0,
                len: 16,
                resp_hex: "deadbeef".to_string(),
            }),
            101,
        );
        assert_eq!(eauth_rsp.len(), 1);
        assert_eq!(eauth_rsp[0].target, ChannelTarget::IpsecSocket);
        assert_eq!(
            eauth_rsp[0].frame,
            WoaFrame::Response(WoaResponse::IpsecEauth {
                status: 0,
                len: 16,
                resp_hex: "deadbeef".to_string(),
            })
        );

        let dpd_ok = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoDpd { sim_id: 0, cid: 1 }),
            102,
        );
        assert!(dpd_ok.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Response(WoaResponse::WoDpd {
                sim_id: 0,
                cid: 1,
                status: 0
            })
        )));
        let _ = engine.drain_vici_events(102);
        assert_eq!(engine.session(0, 1).unwrap().ike_unique_id, "2");

        let dpd_dead = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoDpd { sim_id: 0, cid: 1 }),
            165,
        );
        assert!(dpd_dead.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Response(WoaResponse::WoDpd {
                sim_id: 0,
                cid: 1,
                status: -1
            })
        )));
        assert!(dpd_dead.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoDisconnect { cid: 1, .. })
        )));
        assert_eq!(engine.xfrm_mut().deleted, vec!["epdg1".to_string()]);
        assert_eq!(engine.xfrm_mut().deleted_rules.len(), 2);

        server.join().unwrap();
        let _ = std::fs::remove_file(&sock_path);
    }

    #[test]
    fn xfrm_netlink_message_builders_and_ack_parser() {
        let newlink = build_xfrm_newlink(1, "epdg1", 0x101, Some(9)).unwrap();
        let msg_len = u32::from_ne_bytes([newlink[0], newlink[1], newlink[2], newlink[3]]) as usize;
        let msg_type = u16::from_ne_bytes([newlink[4], newlink[5]]);
        assert_eq!(msg_len, newlink.len());
        assert_eq!(msg_type, RTM_NEWLINK);

        let ifname_attr_type = u16::from_ne_bytes([newlink[34], newlink[35]]);
        assert_eq!(ifname_attr_type, IFLA_IFNAME);
        assert!(newlink.windows(5).any(|w| w == b"xfrm\0"));

        let linkinfo_marker = (IFLA_LINKINFO | NLA_F_NESTED).to_ne_bytes();
        assert!(newlink.windows(2).any(|w| w == linkinfo_marker));
        let kind_marker = IFLA_INFO_KIND.to_ne_bytes();
        assert!(newlink.windows(2).any(|w| w == kind_marker));
        let data_marker = (IFLA_INFO_DATA | NLA_F_NESTED).to_ne_bytes();
        assert!(newlink.windows(2).any(|w| w == data_marker));
        let ifid_marker = IFLA_XFRM_IF_ID.to_ne_bytes();
        assert!(newlink.windows(2).any(|w| w == ifid_marker));
        let link_marker = IFLA_XFRM_LINK.to_ne_bytes();
        assert!(newlink.windows(2).any(|w| w == link_marker));

        let dellink = build_xfrm_dellink(2, "epdg1").unwrap();
        assert_eq!(u16::from_ne_bytes([dellink[4], dellink[5]]), RTM_DELLINK);

        let up_mtu = build_link_set_up_mtu(3, 42, 1280);
        assert_eq!(u16::from_ne_bytes([up_mtu[4], up_mtu[5]]), RTM_NEWLINK);

        let addr4 = build_addr_msg(4, true, 42, "10.0.0.5".parse().unwrap(), 32).unwrap();
        assert_eq!(u16::from_ne_bytes([addr4[4], addr4[5]]), RTM_NEWADDR);

        let addr6 = build_addr_msg(5, true, 42, "2001:db8::5".parse().unwrap(), 128).unwrap();
        assert_eq!(u16::from_ne_bytes([addr6[4], addr6[5]]), RTM_NEWADDR);

        let route = build_route_msg(
            6,
            &RouteSpec {
                add: true,
                family: AF_INET_U8,
                table: 1001,
                oif_index: 42,
                dst: None,
                gateway: None,
            },
        )
        .unwrap();
        assert_eq!(u16::from_ne_bytes([route[4], route[5]]), RTM_NEWROUTE);

        let rule = build_rule_msg(
            7,
            &PolicyRuleSpec {
                add: true,
                family: AF_INET6_U8,
                priority: 11001,
                table: 1001,
                fwmark: Some((0x101, 0xffff_ffff)),
                iifname: None,
            },
        )
        .unwrap();
        assert_eq!(u16::from_ne_bytes([rule[4], rule[5]]), RTM_NEWRULE);

        let bad_route = build_route_msg(
            8,
            &RouteSpec {
                add: true,
                family: AF_INET_U8,
                table: 1001,
                oif_index: 42,
                dst: Some(("10.0.0.0".parse().unwrap(), 33)),
                gateway: None,
            },
        );
        assert_eq!(bad_route, Err(NetlinkError::InvalidPrefixLen));

        let mut ok_ack = vec![0u8; 20];
        ok_ack[0..4].copy_from_slice(&20u32.to_ne_bytes());
        ok_ack[4..6].copy_from_slice(&NLMSG_ERROR.to_ne_bytes());
        ok_ack[8..12].copy_from_slice(&7u32.to_ne_bytes());
        assert_eq!(parse_netlink_ack(&ok_ack), Ok(()));
        assert_eq!(parse_netlink_ack_matching(&ok_ack, 7), Ok(Some(())));
        assert_eq!(parse_netlink_ack_matching(&ok_ack, 99), Ok(None));

        let mut non_err = vec![0u8; 16];
        non_err[0..4].copy_from_slice(&16u32.to_ne_bytes());
        non_err[4..6].copy_from_slice(&RTM_NEWLINK.to_ne_bytes());
        non_err[8..12].copy_from_slice(&7u32.to_ne_bytes());

        let mut stale_ack = vec![0u8; 20];
        stale_ack[0..4].copy_from_slice(&20u32.to_ne_bytes());
        stale_ack[4..6].copy_from_slice(&NLMSG_ERROR.to_ne_bytes());
        stale_ack[8..12].copy_from_slice(&6u32.to_ne_bytes());
        stale_ack[16..20].copy_from_slice(&(-17i32).to_ne_bytes());

        let mut combined = Vec::new();
        combined.extend_from_slice(&non_err);
        combined.extend_from_slice(&stale_ack);
        combined.extend_from_slice(&ok_ack);
        assert_eq!(parse_netlink_ack_matching(&combined, 7), Ok(Some(())));

        let mut err_ack = ok_ack.clone();
        err_ack[16..20].copy_from_slice(&(-17i32).to_ne_bytes());
        assert_eq!(parse_netlink_ack(&err_ack), Err(NetlinkError::KernelErrno(17)));
        assert_eq!(
            parse_netlink_ack_matching(&err_ack, 7),
            Err(NetlinkError::KernelErrno(17))
        );
    }

    #[test]
    fn retry_backoff_prevents_softbank_44020_retry_storm() {
        let mut ctrl = RetryBackoffController::new(BackoffConfig {
            base_secs: 5,
            max_backoff_secs: 600,
            max_consecutive_failures: 6,
            suppressed_cooldown_secs: 3600,
        });

        let expected = [5, 10, 20, 40, 80, 3600];
        let mut now = 1000u64;
        for (idx, &exp_delay) in expected.iter().enumerate() {
            assert_eq!(ctrl.check_allowed(0, "ims", now), BackoffDecision::Allowed);
            let delay = ctrl.record_failure(0, "ims", "44020", FailureKind::DnsUnreachable, now);
            assert_eq!(delay, exp_delay);
            assert_eq!(
                ctrl.check_allowed(0, "ims", now + 1),
                BackoffDecision::Delayed {
                    remaining_secs: exp_delay - 1,
                    consecutive_failures: (idx + 1) as u32,
                    suppressed: idx + 1 >= 6,
                }
            );
            now += u64::from(exp_delay);
        }

        assert!(ctrl.is_suppressed(0, "ims"));
        assert!(matches!(
            ctrl.check_allowed(0, "ims", now - 30),
            BackoffDecision::Delayed { suppressed: true, .. }
        ));

        let cleared = ctrl.reset_for_sim(0, ResetReason::WifiSsidChanged);
        assert_eq!(cleared, vec!["ims".to_string()]);
        assert_eq!(ctrl.check_allowed(0, "ims", now - 30), BackoffDecision::Allowed);
    }

    #[test]
    fn engine_enforces_backoff_without_hammering_vici() {
        struct FailingVici {
            initiate_calls: usize,
            unloaded: Vec<String>,
        }
        impl crate::engine::ViciBackend for FailingVici {
            fn register_events(&mut self) -> Result<(), crate::vici::ViciError> {
                Ok(())
            }
            fn load_conn(&mut self, _cfg: &EpdgConnConfig) -> Result<(), crate::vici::ViciError> {
                Ok(())
            }
            fn unload_conn(&mut self, name: &str) -> Result<(), crate::vici::ViciError> {
                self.unloaded.push(name.to_string());
                Ok(())
            }
            fn initiate(
                &mut self,
                _ike: &str,
                _child: &str,
                timeout_ms: i32,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                assert_eq!(timeout_ms, VICI_INITIATE_ASYNC_TIMEOUT_MS);
                self.initiate_calls += 1;
                Err(crate::vici::ViciError::CommandFailed("dns failed".to_string()))
            }
            fn terminate(
                &mut self,
                _ike: Option<&str>,
                _child: Option<&str>,
                _force: bool,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                Ok(ViciSection::new())
            }
            fn list_sas(
                &mut self,
                _ike: Option<&str>,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                Ok(ViciSection::new())
            }
            fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, crate::vici::ViciError> {
                Ok(None)
            }
        }

        let mut engine = EpdgWodEngine::new(
            FailingVici {
                initiate_calls: 0,
                unloaded: Vec::new(),
            },
            MockXfrm::default(),
            BackoffConfig::default(),
        );

        let first = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            500,
        );
        assert_eq!(engine.vici_mut().initiate_calls, 1);
        assert_eq!(engine.vici_mut().unloaded, vec!["epdg_sim0_cid1".to_string()]);
        assert!(first.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail { backoff_sec: 5, .. })
        )));

        let second = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 2,
            }),
            502,
        );
        assert_eq!(engine.vici_mut().initiate_calls, 1);
        assert!(second.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err,
                backoff_sec: 3,
                ..
            }) if *err == EPDG_ERR_BACKOFF_ACTIVE
        )));

        let ev_msg = ViciSection::new().section(
            "epdg_sim0_cid1",
            ViciSection::new()
                .section("old", ViciSection::new().kv_str("uniqueid", "1"))
                .section("new", ViciSection::new().kv_str("uniqueid", "2")),
        );
        assert_eq!(
            parse_sa_event("ike-rekey", &ev_msg),
            Some(ViciSaEvent::IkeRekey {
                conn_name: "epdg_sim0_cid1".to_string(),
                old_unique_id: "1".to_string(),
                new_unique_id: "2".to_string(),
            })
        );
    }

    #[test]
    fn handover_dpd_handshake_em_overrides_and_sim_socket_routing() {
        struct StatefulMockVici {
            sa_alive: bool,
            last_vips: Vec<String>,
            events: Vec<ViciSaEvent>,
        }

        impl crate::engine::ViciBackend for StatefulMockVici {
            fn register_events(&mut self) -> Result<(), crate::vici::ViciError> {
                Ok(())
            }
            fn load_conn(&mut self, cfg: &EpdgConnConfig) -> Result<(), crate::vici::ViciError> {
                self.last_vips = cfg.vips.clone();
                Ok(())
            }
            fn unload_conn(&mut self, _name: &str) -> Result<(), crate::vici::ViciError> {
                Ok(())
            }
            fn initiate(
                &mut self,
                ike: &str,
                _child: &str,
                timeout_ms: i32,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                assert_eq!(timeout_ms, VICI_INITIATE_ASYNC_TIMEOUT_MS);
                self.sa_alive = true;
                self.events.push(ViciSaEvent::IkeUpDown {
                    conn_name: ike.to_string(),
                    up: true,
                    local_host: "192.168.1.9".to_string(),
                    remote_host: "198.51.100.2".to_string(),
                    local_vips: self.last_vips.clone(),
                    pcscf_v4: vec!["10.99.0.1".to_string()],
                    pcscf_v6: Vec::new(),
                    dns_v4: vec!["10.99.0.2".to_string()],
                    dns_v6: Vec::new(),
                });
                Ok(ViciSection::new().kv_str("success", "yes"))
            }
            fn terminate(
                &mut self,
                _ike: Option<&str>,
                _child: Option<&str>,
                _force: bool,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                self.sa_alive = false;
                Ok(ViciSection::new().kv_str("success", "yes"))
            }
            fn list_sas(
                &mut self,
                ike: Option<&str>,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                if self.sa_alive {
                    if let Some(name) = ike {
                        return Ok(ViciSection::new().section(name, ViciSection::new()));
                    }
                }
                Ok(ViciSection::new())
            }
            fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, crate::vici::ViciError> {
                if self.events.is_empty() {
                    Ok(None)
                } else {
                    Ok(Some(self.events.remove(0)))
                }
            }
        }

        let mut engine = EpdgWodEngine::new(
            StatefulMockVici {
                sa_alive: false,
                last_vips: Vec::new(),
                events: Vec::new(),
            },
            MockXfrm::default(),
            BackoffConfig::default(),
        );

        let hs = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoStatusGet { flag: 0 }),
            10,
        );
        assert!(engine.is_md_synced());
        assert_eq!(
            hs[0].frame,
            WoaFrame::Response(WoaResponse::WoStatusGet {
                sim_id: 0,
                ready: 1
            })
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoEmSet {
                sim_id: 0,
                key: "epdg_fqdn".to_string(),
                value: "epdg.custom.example".to_string(),
            }),
            11,
        );
        assert_eq!(engine.derive_epdg_fqdn(0), "epdg.custom.example");

        let ho = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoHol {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 2,
                ifname: "epdg2".to_string(),
                ip_type: 3,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
                ho_v4: "10.99.0.55".to_string(),
                ho_v6: "2001:db8:99::55".to_string(),
            }),
            12,
        );
        assert!(ho.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoHolOk { ipv4, ipv6, .. })
                if ipv4 == "10.99.0.55" && ipv6 == "2001:db8:99::55"
        )));

        let dpd_ok = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoDpd { sim_id: 0, cid: 2 }),
            13,
        );
        assert!(dpd_ok.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Response(WoaResponse::WoDpd {
                sim_id: 0,
                cid: 2,
                status: 0
            })
        )));

        engine.vici_mut().sa_alive = false;
        let dpd_dead = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoDpd { sim_id: 0, cid: 2 }),
            14,
        );
        assert!(dpd_dead.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoDisconnect { cid: 2, .. })
        )));
        assert_eq!(engine.xfrm_mut().deleted, vec!["epdg2".to_string()]);

        let sim_req = engine.handle_frame(
            ChannelTarget::SimSocket,
            WoaFrame::Command(WoaCommand::IpsecEauth {
                imsi: "440201234567890".to_string(),
                rand: "aa".to_string(),
                autn: "bb".to_string(),
            }),
            15,
        );
        assert_eq!(sim_req[0].target, ChannelTarget::CcciWoa);

        let sim_rsp = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Response(WoaResponse::WoSimEauth {
                sim_id: 0,
                status: 0,
                len: 8,
                resp_hex: "01234567".to_string(),
            }),
            15,
        );
        assert_eq!(sim_rsp[0].target, ChannelTarget::SimSocket);
    }

    #[test]
    fn vici_async_unsolicited_event_and_unknown_errors() {
        let sock_path = std::env::temp_dir().join(format!(
            "mindone-vici-async-{}.sock",
            std::process::id()
        ));
        let _ = std::fs::remove_file(&sock_path);
        let listener = UnixListener::bind(&sock_path).unwrap();

        let server = thread::spawn(move || {
            let (mut sock, _) = listener.accept().unwrap();

            let p1 = ViciPacket::read_from(&mut sock).unwrap();
            assert_eq!(
                p1,
                ViciPacket::EventRegister {
                    name: "bogus-event".to_string()
                }
            );
            ViciPacket::EventUnknown.write_to(&mut sock).unwrap();

            let p2 = ViciPacket::read_from(&mut sock).unwrap();
            assert!(matches!(p2, ViciPacket::CmdRequest { ref name, .. } if name == "bogus-cmd"));
            ViciPacket::CmdUnknown.write_to(&mut sock).unwrap();

            let async_ev = ViciPacket::Event {
                name: "child-updown".to_string(),
                msg: ViciSection::new().kv_str("up", "no").section(
                    "epdg_sim0_cid1",
                    ViciSection::new().section(
                        "child-sas",
                        ViciSection::new().section(
                            "child_sim0_cid1",
                            ViciSection::new()
                                .kv_str("if-id-in", "00000101")
                                .kv_str("if-id-out", "00000101"),
                        ),
                    ),
                ),
            };
            async_ev.write_to(&mut sock).unwrap();
        });

        let mut client = ViciClient::connect(&sock_path).unwrap();
        assert!(matches!(
            client.register_event("bogus-event"),
            Err(crate::vici::ViciError::UnknownEvent(_))
        ));
        assert!(matches!(
            client.request("bogus-cmd", ViciSection::new()),
            Err(crate::vici::ViciError::UnknownCommand(_))
        ));

        let (ev_name, ev_msg) = client.next_event().unwrap();
        assert_eq!(ev_name, "child-updown");
        assert_eq!(
            parse_sa_event(&ev_name, &ev_msg),
            Some(ViciSaEvent::ChildUpDown {
                ike_name: "epdg_sim0_cid1".to_string(),
                child_name: "child_sim0_cid1".to_string(),
                up: false,
                if_id_in: Some(257),
                if_id_out: Some(257),
            })
        );

        server.join().unwrap();
        let _ = std::fs::remove_file(&sock_path);
    }

    #[derive(Default)]
    struct AsyncMockVici {
        loaded: Vec<String>,
        unloaded: Vec<String>,
        terminated: Vec<String>,
        last_timeout: Option<i32>,
        pending_events: Vec<ViciSaEvent>,
    }

    impl crate::engine::ViciBackend for AsyncMockVici {
        fn register_events(&mut self) -> Result<(), ViciError> {
            Ok(())
        }
        fn load_conn(&mut self, cfg: &EpdgConnConfig) -> Result<(), ViciError> {
            self.loaded.push(cfg.conn_name.clone());
            Ok(())
        }
        fn unload_conn(&mut self, name: &str) -> Result<(), ViciError> {
            self.unloaded.push(name.to_string());
            Ok(())
        }
        fn initiate(
            &mut self,
            _ike: &str,
            _child: &str,
            timeout_ms: i32,
        ) -> Result<ViciSection, ViciError> {
            self.last_timeout = Some(timeout_ms);
            Ok(ViciSection::new().kv_str("success", "yes"))
        }
        fn terminate(
            &mut self,
            ike: Option<&str>,
            _child: Option<&str>,
            _force: bool,
        ) -> Result<ViciSection, ViciError> {
            if let Some(name) = ike {
                self.terminated.push(name.to_string());
            }
            Ok(ViciSection::new().kv_str("success", "yes"))
        }
        fn list_sas(&mut self, _ike: Option<&str>) -> Result<ViciSection, ViciError> {
            Ok(ViciSection::new())
        }
        fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, ViciError> {
            if self.pending_events.is_empty() {
                Ok(None)
            } else {
                Ok(Some(self.pending_events.remove(0)))
            }
        }
    }

    #[test]
    fn async_attach_allows_eauth_relay_and_enforces_tick_timeout() {
        let mut engine = EpdgWodEngine::new(
            AsyncMockVici::default(),
            MockXfrm::default(),
            BackoffConfig::default(),
        );
        engine.set_attach_timeout_secs(20);

        let attach_out = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            100,
        );
        assert_eq!(engine.vici_mut().last_timeout, Some(-1));
        assert_eq!(engine.session(0, 1).unwrap().state, SessionState::Attaching);
        assert_eq!(attach_out.len(), 1);

        let eauth_fwd = engine.handle_frame(
            ChannelTarget::IpsecSocket,
            WoaFrame::Command(WoaCommand::IpsecEauth {
                imsi: "440201234567890".to_string(),
                rand: "aaaa".to_string(),
                autn: "bbbb".to_string(),
            }),
            105,
        );
        assert_eq!(eauth_fwd.len(), 1);
        assert_eq!(eauth_fwd[0].target, ChannelTarget::CcciWoa);

        assert!(engine.tick(115).is_empty());
        let timeout_out = engine.tick(120);
        assert!(engine.session(0, 1).is_none());
        assert_eq!(engine.vici_mut().terminated, vec!["epdg_sim0_cid1"]);
        assert_eq!(engine.vici_mut().unloaded, vec!["epdg_sim0_cid1"]);
        assert!(timeout_out.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail { backoff_sec: 5, .. })
        )));
    }

    #[test]
    fn xfrm_partial_failure_rolls_back_and_records_backoff() {
        let xfrm = MockXfrm {
            fail_add_rule_after: Some(1),
            ..Default::default()
        };
        let mut engine = EpdgWodEngine::new(
            AsyncMockVici::default(),
            xfrm,
            BackoffConfig::default(),
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 3,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            200,
        );

        let up_out = engine.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: true,
                local_host: "192.168.1.5".to_string(),
                remote_host: "203.0.113.5".to_string(),
                local_vips: vec!["10.1.0.2".to_string(), "2001:db8::2".to_string()],
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            201,
        );
        assert!(engine.session(0, 1).is_none());
        assert_eq!(engine.xfrm_mut().deleted_rules.len(), 1);
        assert_eq!(engine.xfrm_mut().deleted, vec!["epdg1"]);
        assert_eq!(engine.vici_mut().terminated, vec!["epdg_sim0_cid1"]);
        assert_eq!(engine.vici_mut().unloaded, vec!["epdg_sim0_cid1"]);
        assert!(up_out.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err,
                backoff_sec: 5,
                ..
            }) if *err == EPDG_ERR_XFRM_FAILED
        )));
        assert_eq!(engine.backoff().failure_count(0, "ims"), 1);

        let xfrm2 = MockXfrm {
            fail_create: true,
            ..Default::default()
        };
        let mut engine2 = EpdgWodEngine::new(
            AsyncMockVici::default(),
            xfrm2,
            BackoffConfig::default(),
        );
        let _ = engine2.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            300,
        );
        let up2 = engine2.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: true,
                local_host: "192.168.1.5".to_string(),
                remote_host: "203.0.113.5".to_string(),
                local_vips: vec!["10.1.0.2".to_string()],
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            301,
        );
        assert_eq!(engine2.backoff().failure_count(0, "ims"), 1);
        assert!(up2.iter().any(|o| matches!(
            &o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err,
                backoff_sec: 5,
                ..
            }) if *err == EPDG_ERR_XFRM_FAILED
        )));
    }

    #[test]
    fn next_deadline_secs_is_the_minimum_pending_attach_or_healthy_deadline() {
        let mut engine = EpdgWodEngine::new(
            AsyncMockVici::default(),
            MockXfrm::default(),
            BackoffConfig::default(),
        );
        assert_eq!(engine.next_deadline_secs(), None);

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoWifi {
                sim_id: 0,
                ifname: "wlan0".to_string(),
                ap_mac: "aa:bb:cc:dd:ee:ff".to_string(),
                ssid: "HomeWiFi".to_string(),
                ipv4: "192.168.1.10".to_string(),
                ipv6: String::new(),
            }),
            10,
        );
        assert_eq!(engine.next_deadline_secs(), None);

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            100,
        );
        assert_eq!(
            engine.next_deadline_secs(),
            Some(100 + DEFAULT_ATTACH_TIMEOUT_SECS)
        );

        let _ = engine.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: true,
                local_host: "192.168.1.10".to_string(),
                remote_host: "203.0.113.10".to_string(),
                local_vips: vec!["10.0.0.1".to_string()],
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            110,
        );
        assert_eq!(
            engine.next_deadline_secs(),
            Some(110 + SUSTAINED_HEALTHY_SECS)
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 1,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1_s1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            150,
        );
        assert_eq!(
            engine.next_deadline_secs(),
            Some(110 + SUSTAINED_HEALTHY_SECS)
        );

        let _ = engine.tick(110 + SUSTAINED_HEALTHY_SECS);
        assert_eq!(
            engine.next_deadline_secs(),
            Some(150 + DEFAULT_ATTACH_TIMEOUT_SECS)
        );

        let _ = engine.tick(150 + DEFAULT_ATTACH_TIMEOUT_SECS);
        assert_eq!(engine.next_deadline_secs(), None);
    }

    #[test]
    fn dual_sim_routing_tables_reattach_teardown_and_backoff_hardening() {
        let mut engine = EpdgWodEngine::new(
            AsyncMockVici::default(),
            MockXfrm::default(),
            BackoffConfig::default(),
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoWifi {
                sim_id: 0,
                ifname: "wlan0".to_string(),
                ap_mac: "aa:bb:cc:dd:ee:ff".to_string(),
                ssid: "HomeWiFi".to_string(),
                ipv4: "192.168.1.10".to_string(),
                ipv6: String::new(),
            }),
            10,
        );

        for (sim_id, ifname, vip) in [(0u32, "epdg1", "10.0.0.1"), (1u32, "epdg1_s1", "10.0.1.1")] {
            let _ = engine.handle_frame(
                ChannelTarget::CcciWoa,
                WoaFrame::Command(WoaCommand::WoAttach {
                    sim_id,
                    apn: "ims".to_string(),
                    cid: 1,
                    ifname: ifname.to_string(),
                    ip_type: 1,
                    pdn_type: 0,
                    emergency: 0,
                    seq_num: 1,
                }),
                100,
            );
            let _ = engine.handle_vici_event(
                ViciSaEvent::IkeUpDown {
                    conn_name: format!("epdg_sim{sim_id}_cid1"),
                    up: true,
                    local_host: "192.168.1.10".to_string(),
                    remote_host: "203.0.113.10".to_string(),
                    local_vips: vec![vip.to_string()],
                    pcscf_v4: Vec::new(),
                    pcscf_v6: Vec::new(),
                    dns_v4: Vec::new(),
                    dns_v6: Vec::new(),
                },
                100,
            );
        }

        assert_eq!(engine.xfrm_mut().rules.len(), 2);
        assert_eq!(engine.xfrm_mut().rules[0].table, XFRM_ROUTE_TABLE_BASE + 1);
        assert_eq!(
            engine.xfrm_mut().rules[0].priority,
            XFRM_RULE_PRIORITY_BASE + 1
        );
        assert_eq!(
            engine.xfrm_mut().rules[1].table,
            XFRM_ROUTE_TABLE_BASE + 16 + 1
        );
        assert_eq!(
            engine.xfrm_mut().rules[1].priority,
            XFRM_RULE_PRIORITY_BASE + 16 + 1
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 2,
            }),
            105,
        );
        assert_eq!(engine.xfrm_mut().deleted, vec!["epdg1"]);
        assert_eq!(engine.xfrm_mut().deleted_rules.len(), 1);

        let _ = engine.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: true,
                local_host: "192.168.1.10".to_string(),
                remote_host: "203.0.113.10".to_string(),
                local_vips: vec!["10.0.0.1".to_string()],
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            106,
        );
        let _ = engine.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: false,
                local_host: String::new(),
                remote_host: String::new(),
                local_vips: Vec::new(),
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            120,
        );
        assert_eq!(engine.backoff().failure_count(0, "ims"), 1);

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoWifi {
                sim_id: 0,
                ifname: "wlan0".to_string(),
                ap_mac: String::new(),
                ssid: String::new(),
                ipv4: String::new(),
                ipv6: String::new(),
            }),
            121,
        );
        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoWifi {
                sim_id: 0,
                ifname: "wlan0".to_string(),
                ap_mac: "aa:bb:cc:dd:ee:ff".to_string(),
                ssid: "HomeWiFi".to_string(),
                ipv4: "192.168.1.10".to_string(),
                ipv6: String::new(),
            }),
            122,
        );
        assert_eq!(engine.backoff().failure_count(0, "ims"), 1);

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 3,
            }),
            130,
        );
        let _ = engine.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: true,
                local_host: "192.168.1.10".to_string(),
                remote_host: "203.0.113.10".to_string(),
                local_vips: vec!["10.0.0.1".to_string()],
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            130,
        );
        assert_eq!(engine.backoff().failure_count(0, "ims"), 1);
        let _ = engine.tick(130 + SUSTAINED_HEALTHY_SECS - 1);
        assert_eq!(engine.backoff().failure_count(0, "ims"), 1);
        let _ = engine.tick(130 + SUSTAINED_HEALTHY_SECS);
        assert_eq!(engine.backoff().failure_count(0, "ims"), 0);
    }

    #[test]
    fn splitter_utf8_recovery_vici_eof_poll_and_wire_checked_add() {
        let mut splitter = CommandSplitter::new();
        assert_eq!(splitter.push(&[0xff, 0xfe, 0x00]), Err(WireError::InvalidUtf8));
        assert_eq!(splitter.pending_len(), 0);
        let ok = splitter.push(b"woreset=\0").unwrap();
        assert_eq!(ok, vec!["woreset=".to_string()]);

        splitter.push(b"partial").unwrap();
        assert_eq!(splitter.pending_len(), 7);
        splitter.clear();
        assert_eq!(splitter.pending_len(), 0);

        let overflow_res = WoaFrame::parse("+wopcscf:0,\"ims\",1,4294967295,10");
        assert!(overflow_res.is_err());

        assert!(matches!(
            ViciPacket::decode_body(&[VICI_PKT_EVENT_CONFIRM, 0x42]),
            Err(ViciError::TrailingBytes(1))
        ));

        let (a, b) = std::os::unix::net::UnixStream::pair().unwrap();
        let mut client = ViciClient::new(a);
        drop(b);
        let poll_res = client.try_poll_event();
        assert!(matches!(
            poll_res,
            Err(ViciError::Io(ref e)) if e.kind() == std::io::ErrorKind::UnexpectedEof
        ));
    }

    #[test]
    fn vici_hex_if_id_load_cert_and_pcscf_dns_parsing() {
        let child_msg = ViciSection::new().kv_str("up", "yes").section(
            "epdg_sim0_cid10",
            ViciSection::new().section(
                "child-sas",
                ViciSection::new().section(
                    "child_sim0_cid10",
                    ViciSection::new()
                        .kv_str("if-id-in", "0000010a")
                        .kv_str("if-id-out", "0x10b"),
                ),
            ),
        );
        assert_eq!(
            parse_sa_event("child-updown", &child_msg),
            Some(ViciSaEvent::ChildUpDown {
                ike_name: "epdg_sim0_cid10".to_string(),
                child_name: "child_sim0_cid10".to_string(),
                up: true,
                if_id_in: Some(0x10a),
                if_id_out: Some(0x10b),
            })
        );

        let ike_msg = ViciSection::new().kv_str("up", "yes").section(
            "epdg_sim0_cid1",
            ViciSection::new()
                .kv_str("local-host", "192.168.1.50")
                .kv_str("remote-host", "203.0.113.10")
                .list_str("local-vips", &["10.0.0.2", "2001:db8::2"])
                .list_str("pcscf-v4", &["10.20.30.40"])
                .list_str("pcscf-v6", &["2001:db8::10"])
                .list_str("dns-v4", &["8.8.8.8"])
                .list_str("dns-v6", &["2001:4860:4860::8888"]),
        );
        assert_eq!(
            parse_sa_event("ike-updown", &ike_msg),
            Some(ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid1".to_string(),
                up: true,
                local_host: "192.168.1.50".to_string(),
                remote_host: "203.0.113.10".to_string(),
                local_vips: vec!["10.0.0.2".to_string(), "2001:db8::2".to_string()],
                pcscf_v4: vec!["10.20.30.40".to_string()],
                pcscf_v6: vec!["2001:db8::10".to_string()],
                dns_v4: vec!["8.8.8.8".to_string()],
                dns_v6: vec!["2001:4860:4860::8888".to_string()],
            })
        );

        let (a, mut b) = std::os::unix::net::UnixStream::pair().unwrap();
        let cert_bytes = b"-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n".to_vec();
        let expected_bytes = cert_bytes.clone();
        let srv = std::thread::spawn(move || {
            let pkt = ViciPacket::read_from(&mut b).unwrap();
            match pkt {
                ViciPacket::CmdRequest { name, msg } => {
                    assert_eq!(name, "load-cert");
                    assert_eq!(msg.get_str("type"), Some("X509"));
                    assert_eq!(msg.get_str("flag"), Some("CA"));
                    assert_eq!(msg.get_bytes("data"), Some(expected_bytes.as_slice()));
                }
                other => panic!("unexpected packet: {other:?}"),
            }
            ViciPacket::CmdResponse {
                msg: ViciSection::new().kv_str("success", "yes"),
            }
            .write_to(&mut b)
            .unwrap();
        });
        let mut client = ViciClient::new(a);
        client.load_cert(&cert_bytes).unwrap();
        srv.join().unwrap();
    }

    #[test]
    fn sim_peer_eauth_routes_by_peer_id_out_of_order_and_cancels_on_ccci_error() {
        struct StubVici;
        impl crate::engine::ViciBackend for StubVici {
            fn register_events(&mut self) -> Result<(), ViciError> {
                Ok(())
            }
            fn load_conn(&mut self, _cfg: &EpdgConnConfig) -> Result<(), ViciError> {
                Ok(())
            }
            fn unload_conn(&mut self, _name: &str) -> Result<(), ViciError> {
                Ok(())
            }
            fn initiate(&mut self, _i: &str, _c: &str, _t: i32) -> Result<ViciSection, ViciError> {
                Ok(ViciSection::new())
            }
            fn terminate(
                &mut self,
                _i: Option<&str>,
                _c: Option<&str>,
                _f: bool,
            ) -> Result<ViciSection, ViciError> {
                Ok(ViciSection::new())
            }
            fn list_sas(&mut self, _i: Option<&str>) -> Result<ViciSection, ViciError> {
                Ok(ViciSection::new())
            }
            fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, ViciError> {
                Ok(None)
            }
        }

        let mut engine = EpdgWodEngine::new(StubVici, MockXfrm::default(), BackoffConfig::default());
        for (sim_id, imsi) in [(0u32, "440201111111111"), (1u32, "440202222222222")] {
            let _ = engine.handle_frame(
                ChannelTarget::CcciWoa,
                WoaFrame::Command(WoaCommand::WoSim {
                    sim_id,
                    imsi: imsi.to_string(),
                    imei: "351234567890123".to_string(),
                    impi: format!("{imsi}@ims.mnc020.mcc440.3gppnetwork.org"),
                    plmn: "44020".to_string(),
                    sim_type: 2,
                }),
                10,
            );
        }

        let req1 = engine.handle_frame_from_peer(
            ChannelTarget::SimSocket,
            Some(101),
            WoaFrame::Command(WoaCommand::IpsecEauth {
                imsi: "440201111111111".to_string(),
                rand: "aa".to_string(),
                autn: "bb".to_string(),
            }),
            11,
        );
        assert_eq!(req1[0].sim_peer_id, Some(101));

        let req2 = engine.handle_frame_from_peer(
            ChannelTarget::SimSocket,
            Some(202),
            WoaFrame::Command(WoaCommand::IpsecEauth {
                imsi: "440202222222222".to_string(),
                rand: "cc".to_string(),
                autn: "dd".to_string(),
            }),
            11,
        );
        assert_eq!(req2[0].sim_peer_id, Some(202));

        let req3 = engine.handle_frame_from_peer(
            ChannelTarget::SimSocket,
            Some(303),
            WoaFrame::Command(WoaCommand::IpsecEauth {
                imsi: "440201111111111".to_string(),
                rand: "ee".to_string(),
                autn: "ff".to_string(),
            }),
            11,
        );
        assert_eq!(req3[0].sim_peer_id, Some(303));
        assert!(engine.cancel_pending_eauth(0, Some(303)));
        assert!(!engine.cancel_pending_eauth(0, Some(303)));

        let rsp_sim1 = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Response(WoaResponse::WoSimEauth {
                sim_id: 1,
                status: 0,
                len: 4,
                resp_hex: "22222222".to_string(),
            }),
            12,
        );
        assert_eq!(rsp_sim1.len(), 1);
        assert_eq!(rsp_sim1[0].target, ChannelTarget::SimSocket);
        assert_eq!(rsp_sim1[0].sim_peer_id, Some(202));

        let rsp_sim0 = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Response(WoaResponse::WoSimEauth {
                sim_id: 0,
                status: 0,
                len: 4,
                resp_hex: "11111111".to_string(),
            }),
            12,
        );
        assert_eq!(rsp_sim0.len(), 1);
        assert_eq!(rsp_sim0[0].target, ChannelTarget::SimSocket);
        assert_eq!(rsp_sim0[0].sim_peer_id, Some(101));

        let stray = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Response(WoaResponse::WoSimEauth {
                sim_id: 0,
                status: 0,
                len: 4,
                resp_hex: "99999999".to_string(),
            }),
            12,
        );
        assert!(stray.is_empty());
    }

    #[test]
    fn security_hardening_rejects_bad_ifname_priv_escalation_overflow_utf8_and_bad_vips() {
        assert_eq!(
            build_xfrm_newlink(1, "tun0", 0x101, None),
            Err(NetlinkError::InvalidInterfaceName)
        );
        assert_eq!(
            build_xfrm_dellink(2, "tun0"),
            Err(NetlinkError::InvalidInterfaceName)
        );
        assert!(build_xfrm_newlink(3, "epdg1", 0x101, None).is_ok());
        assert!(build_xfrm_newlink(4, "epdg1_s1", 0x111, None).is_ok());

        struct StubVici {
            loaded: usize,
        }
        impl crate::engine::ViciBackend for StubVici {
            fn register_events(&mut self) -> Result<(), crate::vici::ViciError> {
                Ok(())
            }
            fn load_conn(&mut self, _cfg: &EpdgConnConfig) -> Result<(), crate::vici::ViciError> {
                self.loaded += 1;
                Ok(())
            }
            fn unload_conn(&mut self, _name: &str) -> Result<(), crate::vici::ViciError> {
                Ok(())
            }
            fn initiate(
                &mut self,
                _ike: &str,
                _child: &str,
                _timeout_ms: i32,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                Ok(ViciSection::new())
            }
            fn terminate(
                &mut self,
                _ike: Option<&str>,
                _child: Option<&str>,
                _force: bool,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                Ok(ViciSection::new())
            }
            fn list_sas(
                &mut self,
                _ike: Option<&str>,
            ) -> Result<ViciSection, crate::vici::ViciError> {
                Ok(ViciSection::new())
            }
            fn poll_event(&mut self) -> Result<Option<ViciSaEvent>, crate::vici::ViciError> {
                Ok(None)
            }
        }

        let mut engine = EpdgWodEngine::new(
            StubVici { loaded: 0 },
            MockXfrm::default(),
            BackoffConfig::default(),
        );

        let escal = engine.handle_frame_from_peer(
            ChannelTarget::SimSocket,
            Some(1),
            WoaFrame::Command(WoaCommand::WoEmSet {
                sim_id: 0,
                key: "epdg_fqdn".to_string(),
                value: "evil.example".to_string(),
            }),
            10,
        );
        assert!(escal.is_empty());
        assert_ne!(engine.derive_epdg_fqdn(0), "evil.example");

        let bad_if = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 0,
                ifname: "tun0".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 1,
            }),
            10,
        );
        assert!(bad_if.iter().any(|o| matches!(
            o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err: EPDG_ERR_XFRM_FAILED,
                ..
            })
        )));
        assert_eq!(engine.vici_mut().loaded, 0);
        assert!(engine.xfrm_mut().deleted.is_empty());

        let bad_apn = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "%any".to_string(),
                cid: 0,
                ifname: "epdg0".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 2,
            }),
            11,
        );
        assert!(bad_apn.iter().any(|o| matches!(
            o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err: EPDG_ERR_XFRM_FAILED,
                ..
            })
        )));

        let bad_cid = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 16,
                ifname: "epdg0".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 3,
            }),
            12,
        );
        assert!(bad_cid.iter().any(|o| matches!(
            o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err: EPDG_ERR_XFRM_FAILED,
                ..
            })
        )));

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoSim {
                sim_id: 0,
                imsi: "\u{00E9}\u{00E9}\u{00E9}\u{00E9}\u{00E9}\u{00E9}\u{00E9}\u{00E9}".to_string(),
                imei: "123".to_string(),
                impi: String::new(),
                plmn: "\u{00E9}\u{00E9}\u{00E9}\u{00E9}\u{00E9}".to_string(),
                sim_type: 2,
            }),
            13,
        );
        assert_eq!(
            engine.derive_epdg_fqdn(0),
            "epdg.epc.mnc000.mcc000.pub.3gppnetwork.org"
        );

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                ifname: "epdg1".to_string(),
                ip_type: 1,
                pdn_type: 0,
                emergency: 0,
                seq_num: 4,
            }),
            14,
        );
        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoDetach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 1,
                reason: 0,
            }),
            15,
        );
        assert!(engine.xfrm_mut().deleted.is_empty());

        let _ = engine.handle_frame(
            ChannelTarget::CcciWoa,
            WoaFrame::Command(WoaCommand::WoAttach {
                sim_id: 0,
                apn: "ims".to_string(),
                cid: 2,
                ifname: "epdg2".to_string(),
                ip_type: 3,
                pdn_type: 0,
                emergency: 0,
                seq_num: 6,
            }),
            16,
        );
        let bad_vip = engine.handle_vici_event(
            ViciSaEvent::IkeUpDown {
                conn_name: "epdg_sim0_cid2".to_string(),
                up: true,
                local_host: "192.168.1.2".to_string(),
                remote_host: "203.0.113.1".to_string(),
                local_vips: vec!["127.0.0.1".to_string(), "169.254.1.1".to_string()],
                pcscf_v4: Vec::new(),
                pcscf_v6: Vec::new(),
                dns_v4: Vec::new(),
                dns_v6: Vec::new(),
            },
            17,
        );
        assert!(bad_vip.iter().any(|o| matches!(
            o.frame,
            WoaFrame::Indication(WoaIndication::WoAttachFail {
                err: EPDG_ERR_XFRM_FAILED,
                ..
            })
        )));
        assert!(engine.xfrm_mut().addrs.is_empty());
    }
}
