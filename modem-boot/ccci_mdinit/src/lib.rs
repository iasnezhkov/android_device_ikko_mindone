// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

pub mod boot;
pub mod fsd;
pub mod ioctl;
pub mod monitor;
pub mod sysenv_ro;
pub mod time_sync;

#[cfg(test)]
mod tests {
    use crate::boot::{
        boot_or_attach_modem, build_boot_data, execute_boot_sequence, md_starttime_prop_key,
        md_status_prop_key,
        start_and_wait_md_ready, BootConfig, BootError, BootPlatform, PROP_BUILD_TYPE,
        PROP_CTL_START, PROP_MIPC_SUPPORT, PROP_NVRAM_RESTORE, PROP_PRJ_SBP_CODE, PROP_RAT_CONFIG,
        PROP_SBP_SUB_ID, PROP_USP_SBP_CODE, SERVICE_GSM0710MUXD,
    };
    use crate::fsd::{
        encode_request_stream, encode_utf16le_nul, fragment_request_stream, parse_response_stream,
        run_fsd_loop, CmptReadWire, CmptWriteWire, FsCharDevice, FsDeviceError, FsHeader,
        FsReassembler, FsService, FsWireError, OtpBackend, PosixReadOnlyOtp, SandboxConfig, ValidatedPath,
        CMPT_OP_CLOSE, CMPT_OP_GET_SIZE, CMPT_OP_OPEN, CMPT_OP_READ, CMPT_OP_SEEK, CMPT_OP_WRITE,
        FS_ACCESS_DENIED, FS_ATTR_DIR, FS_ATTR_READ_ONLY, FS_CCCI_OP_BIN_REGION_ACCESS,
        FS_CCCI_OP_CLOSE, FS_CCCI_OP_CLOSE_ALL, FS_CCCI_OP_CMPT_READ, FS_CCCI_OP_CMPT_WRITE,
        FS_CCCI_OP_COUNT, FS_CCCI_OP_CREATE_DIR, FS_CCCI_OP_DELETE, FS_CCCI_OP_FIND_CLOSE,
        FS_CCCI_OP_FIND_FIRST, FS_CCCI_OP_FIND_NEXT, FS_CCCI_OP_GET_ATTRIBUTES,
        FS_CCCI_OP_GET_CLUSTER_SIZE, FS_CCCI_OP_GET_DISK_INFO, FS_CCCI_OP_GET_DRIVE,
        FS_CCCI_OP_GET_FILE_DETAIL, FS_CCCI_OP_GET_FILE_SIZE, FS_CCCI_OP_GET_FOLDER_SIZE,
        FS_CCCI_OP_MOVE, FS_CCCI_OP_OPEN, FS_CCCI_OP_OPEN_HINT, FS_CCCI_OP_OTP_LOCK,
        FS_CCCI_OP_OTP_QUERY_LENGTH, FS_CCCI_OP_OTP_READ, FS_CCCI_OP_OTP_WRITE, FS_CCCI_OP_READ,
        FS_CCCI_OP_REMOVE_DIR, FS_CCCI_OP_RENAME, FS_CCCI_OP_RESTORE, FS_CCCI_OP_SEEK,
        FS_CCCI_OP_SHUTDOWN, FS_CCCI_OP_WRITE, FS_CCCI_OP_XDELETE, FS_CONT_BIT, FS_DISK_INFO_BYTES,
        FS_DOS_DIR_ENTRY_BYTES, FS_FILE_DETAIL_BYTES, FS_FILE_NOT_FOUND, FS_FLAG_CREATE,
        FS_FLAG_CREATE_ALWAYS, FS_FLAG_READ_ONLY, FS_MAX_FRAG_BYTES, FS_NO_ERROR, FS_NO_FEATURE,
        FS_NO_MORE_FILES, FS_PARAM_ERROR, FS_RESP_OP_MASK, MINDONE_ENABLE_BINREGION_RESTORE,
    };
    use crate::ioctl::{
        CcbCtrlInfo, CcciCcbConfig, OtpCtl, CCCI_FS_RX_CH, CCCI_FS_TX_CH, CCCI_MDINIT_COMM,
        MD_BOOT_DATA_LEN, MD_CFG_DUMP_FLAG, MD_CFG_RAT_STR0, MD_CFG_SBP_CODE, MD_CFG_SBP_SUB_ID,
        MD_DBG_DUMP_INVALID, MD_IMG_EXIST_LEN, MD_STATE_BOOTING, MD_STATE_EXCEPTION,
        MD_STATE_READY,
    };
    use crate::monitor::{
        MonitorAction, MonitorDispatcher, MonitorEventKind, MonitorIoError, MonitorMessage,
        MonitorParseError, MonitorSink, MonitorSource, ResetBackoff, CCCI_MD_MSG_CFG_UPDATE,
        CCCI_MD_MSG_EXCEPTION, CCCI_MD_MSG_FLIGHT_START_REQUEST, CCCI_MD_MSG_FLIGHT_STOP_REQUEST,
        CCCI_MD_MSG_FORCE_START_REQUEST, CCCI_MD_MSG_FORCE_STOP_REQUEST, CCCI_MD_MSG_RANDOM_PATTERN,
        CCCI_MD_MSG_RESET_REQUEST, CCCI_MD_MSG_SEND_BATTERY_INFO,
        CCCI_MD_MSG_STORE_NVRAM_MD_TYPE, MONITOR_RECORD_BYTES,
    };
    use crate::sysenv_ro::{
        ReadOnlySysenv, SysenvAreaKind, SysenvError, SysenvTable, SYSENV_AREA_SIZE,
        SYSENV_RO_OFFSET, SYSENV_RW_OFFSET,
    };
    use crate::time_sync::{run_time_sync_loop, TimeSyncError, TimeSyncPort, TimezoneProvider};
    use std::collections::{BTreeMap, VecDeque};
    use std::fs;
    use std::io::Write;
    use std::os::unix::fs::symlink;
    use std::path::{Path, PathBuf};
    use std::sync::atomic::{AtomicU64, Ordering};
    use std::time::{Duration, Instant};

    static TEMP_SEQ: AtomicU64 = AtomicU64::new(0);

    struct TempDirGuard {
        path: PathBuf,
    }

    impl TempDirGuard {
        fn new(tag: &str) -> Self {
            let id = TEMP_SEQ.fetch_add(1, Ordering::Relaxed);
            let path = std::env::temp_dir().join(format!(
                "mindone_4b_{}_{}_{}",
                tag,
                std::process::id(),
                id
            ));
            let _ = fs::remove_dir_all(&path);
            fs::create_dir_all(&path).expect("create tempdir");
            Self { path }
        }

        fn path(&self) -> &Path {
            &self.path
        }
    }

    impl Drop for TempDirGuard {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.path);
        }
    }

    struct MockOtp {
        data: Vec<u8>,
    }

    impl OtpBackend for MockOtp {
        fn query_length(&self, _dev_type: u32) -> Result<u32, i32> {
            Ok(self.data.len() as u32)
        }

        fn read_bytes(&self, _dev_type: u32, offset: u32, out: &mut [u8]) -> Result<usize, i32> {
            let start = offset as usize;
            let end = start.checked_add(out.len()).ok_or(FS_PARAM_ERROR)?;
            if end > self.data.len() {
                return Err(FS_PARAM_ERROR);
            }
            out.copy_from_slice(&self.data[start..end]);
            Ok(out.len())
        }

        fn get_status(&self) -> Result<u32, i32> {
            Ok(0)
        }
    }

    fn send_and_decode<O: OtpBackend>(
        svc: &mut FsService<O>,
        slot: u32,
        op_id: u32,
        args: &[&[u8]],
    ) -> (u32, Vec<Vec<u8>>) {
        let stream = encode_request_stream(slot, op_id, args).expect("encode req");
        let frags = fragment_request_stream(&stream).expect("frag req");
        let mut resp_frags = None;
        for frag in frags {
            resp_frags = svc.handle_raw_packet(&frag).expect("handle frag");
        }
        let resp_frags = resp_frags.expect("response emitted");
        let mut full = Vec::new();
        for (idx, f) in resp_frags.iter().enumerate() {
            assert!(f.len() <= FS_MAX_FRAG_BYTES);
            if idx == 0 {
                full.extend_from_slice(f);
            } else {
                full.extend_from_slice(&f[20..]);
            }
        }
        let (hdr, resp_op, tlvs) = parse_response_stream(&full).expect("parse resp");
        assert_eq!(hdr.channel(), CCCI_FS_TX_CH);
        assert_eq!(hdr.slot_idx, slot);
        assert_eq!(resp_op, op_id | FS_RESP_OP_MASK);
        (resp_op, tlvs)
    }

    fn tlv_i32(tlvs: &[Vec<u8>], idx: usize) -> i32 {
        i32::from_le_bytes(tlvs[idx][0..4].try_into().unwrap())
    }

    fn tlv_u32(tlvs: &[Vec<u8>], idx: usize) -> u32 {
        u32::from_le_bytes(tlvs[idx][0..4].try_into().unwrap())
    }

    #[test]
    fn abi_struct_sizes_match_c11_checks() {
        assert_eq!(std::mem::size_of::<CcciCcbConfig>(), 24);
        assert_eq!(std::mem::size_of::<CcbCtrlInfo>(), 16);
        assert_eq!(std::mem::size_of::<OtpCtl>(), 32);
        const { assert!(!MINDONE_ENABLE_BINREGION_RESTORE) };
    }

    #[test]
    fn sysenv_ro_roundtrip_and_corruption_checks() {
        let img = SysenvTable::encode_image(&[("MD_SBP", "42"), ("sar_idx", "3")]).unwrap();
        let parsed = SysenvTable::parse(&img).unwrap();
        assert_eq!(parsed.get("MD_SBP"), Some("42"));
        assert_eq!(parsed.get("sar_idx"), Some("3"));
        assert_eq!(parsed.len(), 2);

        let mut bad_crc = img.clone();
        bad_crc[16] ^= 0x55;
        assert!(matches!(
            SysenvTable::parse(&bad_crc),
            Err(SysenvError::ChecksumMismatch { .. })
        ));

        let mut bad_magic = img.clone();
        bad_magic[0] = b'X';
        assert_eq!(
            SysenvTable::parse(&bad_magic),
            Err(SysenvError::InvalidHeaderMagic)
        );

        let dir = TempDirGuard::new("sysenv");
        let para_path = dir.path().join("para");
        let mut raw = vec![0u8; (SYSENV_RO_OFFSET as usize) + SYSENV_AREA_SIZE];
        let rw_img = SysenvTable::encode_image(&[("k1", "rw_val")]).unwrap();
        let ro_img = SysenvTable::encode_image(&[("k1", "ro_val"), ("k2", "only_ro")]).unwrap();
        assert_eq!(SysenvAreaKind::Rw.partition_offset(), SYSENV_RW_OFFSET);
        assert_eq!(SysenvAreaKind::Ro.partition_offset(), SYSENV_RO_OFFSET);
        raw[SYSENV_RW_OFFSET as usize..SYSENV_RW_OFFSET as usize + SYSENV_AREA_SIZE]
            .copy_from_slice(&rw_img);
        raw[SYSENV_RO_OFFSET as usize..SYSENV_RO_OFFSET as usize + SYSENV_AREA_SIZE]
            .copy_from_slice(&ro_img);
        fs::write(&para_path, &raw).unwrap();

        let sysenv = ReadOnlySysenv::load_read_only(&para_path);
        assert_eq!(sysenv.get("k1"), Some("rw_val"));
        assert_eq!(sysenv.get("k2"), Some("only_ro"));
        assert_eq!(sysenv.get("missing"), None);
    }

    #[test]
    fn monitor_parse_all_ten_events_and_reject_invalid() {
        let expected = [
            (CCCI_MD_MSG_FORCE_STOP_REQUEST, MonitorEventKind::ForceStopRequest),
            (CCCI_MD_MSG_FLIGHT_STOP_REQUEST, MonitorEventKind::FlightStopRequest),
            (CCCI_MD_MSG_FORCE_START_REQUEST, MonitorEventKind::ForceStartRequest),
            (CCCI_MD_MSG_FLIGHT_START_REQUEST, MonitorEventKind::FlightStartRequest),
            (CCCI_MD_MSG_RESET_REQUEST, MonitorEventKind::ResetRequest),
            (CCCI_MD_MSG_EXCEPTION, MonitorEventKind::Exception),
            (CCCI_MD_MSG_SEND_BATTERY_INFO, MonitorEventKind::SendBatteryInfo),
            (CCCI_MD_MSG_STORE_NVRAM_MD_TYPE, MonitorEventKind::StoreNvramMdType),
            (CCCI_MD_MSG_CFG_UPDATE, MonitorEventKind::CfgUpdate),
            (CCCI_MD_MSG_RANDOM_PATTERN, MonitorEventKind::RandomPattern),
        ];
        for (id, kind) in expected {
            let msg = MonitorMessage { id, reserved: 0x1234 };
            let encoded = msg.encode();
            let decoded = MonitorMessage::parse(&encoded).unwrap();
            assert_eq!(decoded, msg);
            assert_eq!(decoded.kind(), kind);
        }

        let mut bad_magic = MonitorMessage {
            id: CCCI_MD_MSG_RESET_REQUEST,
            reserved: 0,
        }
        .encode();
        bad_magic[0] = 0;
        assert!(matches!(
            MonitorMessage::parse(&bad_magic),
            Err(MonitorParseError::Magic(_))
        ));

        let mut bad_ch = MonitorMessage {
            id: CCCI_MD_MSG_RESET_REQUEST,
            reserved: 0,
        }
        .encode();
        bad_ch[11] = 0x10;
        assert!(matches!(
            MonitorMessage::parse(&bad_ch),
            Err(MonitorParseError::MonitorChannel(_))
        ));
        assert!(matches!(
            MonitorMessage::parse(&[0u8; 8]),
            Err(MonitorParseError::RecordLength(8))
        ));
    }

    #[test]
    fn monitor_reset_backoff_is_bounded_and_recovers() {
        let mut dispatcher = MonitorDispatcher::new(ResetBackoff::new(100, 500, 4));
        let reset = MonitorMessage {
            id: CCCI_MD_MSG_RESET_REQUEST,
            reserved: 0,
        };
        assert_eq!(
            dispatcher.classify(reset),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(100)
            }
        );
        assert_eq!(
            dispatcher.classify(reset),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(200)
            }
        );
        assert_eq!(
            dispatcher.classify(reset),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(400)
            }
        );
        assert_eq!(
            dispatcher.classify(reset),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(500)
            }
        );
        assert_eq!(
            dispatcher.classify(reset),
            MonitorAction::ResetStormHalted { consecutive: 4 }
        );

        let start = MonitorMessage {
            id: CCCI_MD_MSG_FORCE_START_REQUEST,
            reserved: 0,
        };
        assert_eq!(
            dispatcher.classify(start),
            MonitorAction::StartModem { flight_mode: false }
        );
        assert_eq!(
            dispatcher.classify(reset),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(100)
            }
        );
    }

    struct MockMonitorSource {
        records: VecDeque<Result<[u8; MONITOR_RECORD_BYTES], MonitorIoError>>,
    }

    impl MonitorSource for MockMonitorSource {
        fn read_record(
            &mut self,
            buf: &mut [u8; MONITOR_RECORD_BYTES],
        ) -> Result<usize, MonitorIoError> {
            match self.records.pop_front() {
                Some(Ok(rec)) => {
                    *buf = rec;
                    Ok(MONITOR_RECORD_BYTES)
                }
                Some(Err(err)) => Err(err),
                None => Err(MonitorIoError::Eof),
            }
        }
    }

    #[derive(Default)]
    struct MockMonitorSink {
        log: Vec<String>,
    }

    impl MonitorSink for MockMonitorSink {
        fn stop_modem(&mut self, flight_mode: bool) -> Result<(), i32> {
            self.log.push(format!("stop:{flight_mode}"));
            Ok(())
        }
        fn start_modem(&mut self, flight_mode: bool) -> Result<(), i32> {
            self.log.push(format!("start:{flight_mode}"));
            Ok(())
        }
        fn mark_exception(&mut self) {
            self.log.push("exception".to_string());
        }
        fn send_battery_info(&mut self) -> Result<(), i32> {
            self.log.push("battery".to_string());
            Ok(())
        }
        fn handle_store_md_type(&mut self, reserved: u32) {
            self.log.push(format!("store_md_type:{reserved}"));
        }
        fn handle_cfg_update(&mut self, need_reset: bool) -> Result<(), i32> {
            self.log.push(format!("cfg_update:{need_reset}"));
            Ok(())
        }
        fn send_random_pattern(&mut self, pattern: u32) -> Result<(), i32> {
            self.log.push(format!("random:{pattern}"));
            Ok(())
        }
        fn sleep_backoff(&mut self, duration: Duration) {
            self.log.push(format!("sleep:{}", duration.as_millis()));
        }
    }

    #[test]
    fn monitor_dispatcher_executes_all_event_types() {
        let mut src = MockMonitorSource {
            records: VecDeque::from([
                Err(MonitorIoError::Interrupted),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_FLIGHT_STOP_REQUEST,
                    reserved: 0,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_FLIGHT_START_REQUEST,
                    reserved: 0,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_SEND_BATTERY_INFO,
                    reserved: 0,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_STORE_NVRAM_MD_TYPE,
                    reserved: 5,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_CFG_UPDATE,
                    reserved: 1,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_RANDOM_PATTERN,
                    reserved: 0xAA,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_EXCEPTION,
                    reserved: 0,
                }
                .encode()),
                Ok(MonitorMessage {
                    id: CCCI_MD_MSG_RESET_REQUEST,
                    reserved: 0,
                }
                .encode()),
            ]),
        };
        let mut sink = MockMonitorSink::default();
        let mut disp = MonitorDispatcher::new(ResetBackoff::new(50, 200, 3));
        let handled = disp.run_until(&mut src, &mut sink, || false).unwrap();
        assert_eq!(handled, 8);
        assert_eq!(
            sink.log,
            vec![
                "stop:true",
                "start:true",
                "battery",
                "store_md_type:5",
                "cfg_update:true",
                "random:170",
                "exception",
                "stop:false",
                "sleep:50",
                "start:false",
            ]
        );
    }

    struct MockBootPlatform {
        props: BTreeMap<String, String>,
        files: BTreeMap<String, Vec<u8>>,
        events: Vec<String>,
        nvram_ready_after: usize,
        nvram_reads: usize,
        md_states: VecDeque<u32>,
        comm_name: Option<String>,
    }

    impl MockBootPlatform {
        fn new() -> Self {
            Self {
                props: BTreeMap::new(),
                files: BTreeMap::new(),
                events: Vec::new(),
                nvram_ready_after: 0,
                nvram_reads: 0,
                md_states: VecDeque::from([MD_STATE_BOOTING, MD_STATE_READY]),
                comm_name: None,
            }
        }
    }

    impl BootPlatform for MockBootPlatform {
        fn set_process_name(&mut self, name: &str) -> Result<(), i32> {
            self.comm_name = Some(name.to_string());
            self.events.push(format!("prctl:{name}"));
            Ok(())
        }
        fn get_property(&self, key: &str) -> Option<String> {
            if key == PROP_NVRAM_RESTORE && self.nvram_reads < self.nvram_ready_after {
                return None;
            }
            self.props.get(key).cloned()
        }
        fn set_property(&mut self, key: &str, value: &str) -> bool {
            self.props.insert(key.to_string(), value.to_string());
            self.events.push(format!("prop:{key}={value}"));
            true
        }
        fn file_exists(&self, path: &str) -> bool {
            self.files.contains_key(path)
        }
        fn read_file_ro(&self, path: &str) -> Option<Vec<u8>> {
            self.files.get(path).cloned()
        }
        fn boottime_secs(&self) -> u64 {
            123
        }
        fn sleep(&mut self, _duration: Duration) {
            self.nvram_reads += 1;
        }
        fn ccb_get_config_length(&mut self) -> Result<u32, i32> {
            self.events.push("ccb:len".to_string());
            Ok(2)
        }
        fn ccb_get_config(&mut self, index: u32) -> Result<CcciCcbConfig, i32> {
            self.events.push(format!("ccb:cfg:{index}"));
            Ok(CcciCcbConfig {
                user_id: index,
                core_id: 0,
                dl_page_size: 4096,
                ul_page_size: 4096,
                dl_buff_size: 16384,
                ul_buff_size: 16384,
            })
        }
        fn ccb_get_ctrl_info(&mut self, user_id: u32) -> Result<CcbCtrlInfo, i32> {
            self.events.push(format!("ccb:ctrl:{user_id}"));
            Ok(CcbCtrlInfo {
                user_id,
                ctrl_offset: 0,
                ctrl_addr: 0x1000,
                ctrl_length: 0x2000,
            })
        }
        fn ioctl_set_boot_data(&mut self, data: &[u32; MD_BOOT_DATA_LEN]) -> Result<(), i32> {
            self.events.push(format!(
                "ioctl:SET_BOOT_DATA:sbp={}:sub={}",
                data[MD_CFG_SBP_CODE], data[MD_CFG_SBP_SUB_ID]
            ));
            Ok(())
        }
        fn ioctl_set_md_img_exist(&mut self, exist: &[u32; MD_IMG_EXIST_LEN]) -> Result<(), i32> {
            self.events
                .push(format!("ioctl:SET_MD_IMG_EXIST:first={}", exist[0]));
            Ok(())
        }
        fn ioctl_ap_eng_build(&mut self, is_eng: u32) -> Result<(), i32> {
            self.events.push(format!("ioctl:AP_ENG_BUILD:{is_eng}"));
            Ok(())
        }
        fn ioctl_do_start_md(&mut self) -> Result<(), i32> {
            assert_eq!(self.comm_name.as_deref(), Some(CCCI_MDINIT_COMM));
            self.events.push("ioctl:DO_START_MD".to_string());
            Ok(())
        }
        fn ioctl_do_stop_md(&mut self, flight_mode: u32) -> Result<(), i32> {
            self.events.push(format!("ioctl:DO_STOP_MD:{flight_mode}"));
            Ok(())
        }
        fn ioctl_get_md_state(&mut self) -> Result<u32, i32> {
            let st = self.md_states.pop_front().unwrap_or(MD_STATE_READY);
            self.events.push(format!("ioctl:GET_MD_STATE:{st}"));
            Ok(st)
        }
        fn ioctl_send_battery_info(&mut self) -> Result<(), i32> {
            Ok(())
        }
        fn ioctl_sim_lock_random_pattern(&mut self, _pattern: u32) -> Result<(), i32> {
            Ok(())
        }
    }

    #[test]
    fn boot_sequence_enforces_comm_name_ioctl_order_and_never_starts_emdlogger() {
        let mut plat = MockBootPlatform::new();
        plat.nvram_ready_after = 2;
        plat.props
            .insert(PROP_NVRAM_RESTORE.to_string(), "Ready".to_string());
        plat.props
            .insert(PROP_USP_SBP_CODE.to_string(), "7".to_string());
        plat.props
            .insert(PROP_PRJ_SBP_CODE.to_string(), "99".to_string());
        plat.props
            .insert(PROP_SBP_SUB_ID.to_string(), "1".to_string());
        plat.props
            .insert(PROP_RAT_CONFIG.to_string(), "Lf/Lt/W/G".to_string());
        plat.props
            .insert(PROP_BUILD_TYPE.to_string(), "userdebug".to_string());
        plat.files
            .insert("/vendor/firmware/modem_1_lwg_n.img".to_string(), vec![]);

        let cfg = BootConfig {
            md_id: 0,
            nvram_wait_retries: 10,
            nvram_poll_interval: Duration::ZERO,
            ready_wait_retries: 10,
            ready_poll_interval: Duration::ZERO,
        };
        let report = execute_boot_sequence(&mut plat, &ReadOnlySysenv::default(), &cfg).unwrap();
        assert_eq!(report.nvram_ready_waited, 2);
        assert_eq!(report.sbp_code, 7);
        assert_eq!(report.sbp_sub_id, 1);
        assert_eq!(report.ccb_configs_found, 2);
        assert_eq!(report.ccb_users_probed, 2);
        assert_eq!(report.img_exist_count, 1);
        assert!(!report.eng_build);
        assert!(report.mux_started);
        assert_eq!(report.final_md_state, MD_STATE_READY);

        assert_eq!(plat.props.get(&md_status_prop_key(0)).map(String::as_str), Some("ready"));
        assert_eq!(plat.props.get(&md_starttime_prop_key(0)).map(String::as_str), Some("123"));
        assert_eq!(
            plat.props.get(PROP_CTL_START).map(String::as_str),
            Some(SERVICE_GSM0710MUXD)
        );
        assert!(!plat.events.iter().any(|e| e.contains("emdlogger")));

        let pos_comm = plat.events.iter().position(|e| e == "prctl:ccci_mdinit").unwrap();
        let pos_boot = plat.events.iter().position(|e| e.starts_with("ioctl:SET_BOOT_DATA")).unwrap();
        let pos_img = plat.events.iter().position(|e| e.starts_with("ioctl:SET_MD_IMG_EXIST")).unwrap();
        let pos_eng = plat.events.iter().position(|e| e.starts_with("ioctl:AP_ENG_BUILD")).unwrap();
        let pos_start = plat.events.iter().position(|e| e == "ioctl:DO_START_MD").unwrap();
        let pos_ready = plat.events.iter().position(|e| e == "prop:vendor.mtk.md1.status=ready").unwrap();
        let pos_mux = plat.events.iter().position(|e| e == "prop:ctl.start=vendor.gsm0710muxd").unwrap();
        assert!(pos_comm < pos_boot);
        assert!(pos_boot < pos_img);
        assert!(pos_img < pos_eng);
        assert!(pos_eng < pos_start);
        assert!(pos_start < pos_ready);
        assert!(pos_ready < pos_mux);

        let bd = build_boot_data(7, 1, MD_DBG_DUMP_INVALID, Some("Lf/Lt/W/G"));
        assert_eq!(bd[MD_CFG_DUMP_FLAG], MD_DBG_DUMP_INVALID);
        assert_eq!(&bd[MD_CFG_RAT_STR0].to_le_bytes(), b"Lf/L");
    }

    #[test]
    fn boot_or_attach_skips_restart_when_modem_already_ready() {
        let mut plat = MockBootPlatform::new();
        plat.md_states = VecDeque::from([MD_STATE_READY]);
        plat.props
            .insert(PROP_USP_SBP_CODE.to_string(), "42".to_string());
        let cfg = BootConfig {
            md_id: 0,
            nvram_wait_retries: 2,
            nvram_poll_interval: Duration::ZERO,
            ready_wait_retries: 2,
            ready_poll_interval: Duration::ZERO,
        };
        let report = boot_or_attach_modem(&mut plat, &ReadOnlySysenv::default(), &cfg).unwrap();
        assert_eq!(report.final_md_state, MD_STATE_READY);
        assert_eq!(report.sbp_code, 42);
        assert!(report.mux_started);
        assert_eq!(
            plat.props.get(&md_status_prop_key(0)).map(String::as_str),
            Some("ready")
        );
        assert!(!plat.events.iter().any(|e| e == "ioctl:DO_START_MD"));
        assert!(!plat
            .events
            .iter()
            .any(|e| e == "prop:vendor.mtk.md1.status=invalid"));

        let mut cold = MockBootPlatform::new();
        cold.md_states = VecDeque::from([0, MD_STATE_READY]);
        cold.props
            .insert(PROP_NVRAM_RESTORE.to_string(), "Ready".to_string());
        let cold_report =
            boot_or_attach_modem(&mut cold, &ReadOnlySysenv::default(), &cfg).unwrap();
        assert_eq!(cold_report.final_md_state, MD_STATE_READY);
        assert!(cold.events.iter().any(|e| e == "ioctl:DO_START_MD"));
    }

    #[test]
    fn boot_sequence_detects_modem_exception_and_respects_mipc_flag() {
        let mut plat = MockBootPlatform::new();
        plat.props
            .insert(PROP_NVRAM_RESTORE.to_string(), "Ready".to_string());
        plat.md_states = VecDeque::from([MD_STATE_EXCEPTION]);
        let cfg = BootConfig {
            nvram_wait_retries: 2,
            nvram_poll_interval: Duration::ZERO,
            ready_wait_retries: 4,
            ready_poll_interval: Duration::ZERO,
            ..BootConfig::default()
        };
        let err = execute_boot_sequence(&mut plat, &ReadOnlySysenv::default(), &cfg).unwrap_err();
        assert_eq!(err, BootError::ModemException);
        assert_eq!(
            plat.props.get(&md_status_prop_key(0)).map(String::as_str),
            Some("exception")
        );

        let mut plat2 = MockBootPlatform::new();
        plat2
            .props
            .insert(PROP_NVRAM_RESTORE.to_string(), "Ready".to_string());
        plat2
            .props
            .insert(PROP_MIPC_SUPPORT.to_string(), "1".to_string());
        let report2 = execute_boot_sequence(&mut plat2, &ReadOnlySysenv::default(), &cfg).unwrap();
        assert!(!report2.mux_started);
    }

    struct MockTimeSyncPort {
        events: VecDeque<Result<(), TimeSyncError>>,
        tz_calls: Vec<i32>,
        time_calls: Vec<i32>,
    }

    impl TimeSyncPort for MockTimeSyncPort {
        fn update_timezone(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
            self.tz_calls.push(tz_minutes_west);
            Ok(())
        }
        fn update_time(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
            self.time_calls.push(tz_minutes_west);
            Ok(())
        }
        fn wait_time_update(&mut self) -> Result<(), TimeSyncError> {
            self.events
                .pop_front()
                .unwrap_or(Err(TimeSyncError::Os(libc::ENODEV)))
        }
    }

    struct FixedTz(i32);
    impl TimezoneProvider for FixedTz {
        fn current_tz_minutes_west(&self) -> i32 {
            self.0
        }
    }

    #[test]
    fn time_sync_pushes_initial_tz_and_handles_wakeups_and_eintr() {
        let mut port = MockTimeSyncPort {
            events: VecDeque::from([
                Err(TimeSyncError::Interrupted),
                Ok(()),
                Ok(()),
                Err(TimeSyncError::Os(libc::EIO)),
                Err(TimeSyncError::Os(libc::EIO)),
            ]),
            tz_calls: Vec::new(),
            time_calls: Vec::new(),
        };
        let stats = run_time_sync_loop(&mut port, &FixedTz(-540), || false, 2);
        assert!(stats.initial_tz_sent);
        assert!(stats.initial_time_sent);
        assert_eq!(stats.updates_sent, 2);
        assert_eq!(stats.transient_errors, 2);
        assert_eq!(port.tz_calls, vec![-540, -540, -540]);
        assert_eq!(port.time_calls, vec![-540, -540, -540]);
        assert_eq!(stats.tz_updates_suppressed, 0);
    }

    #[test]
    fn time_sync_suppresses_redundant_timezone_ipcs_but_always_pushes_time() {
        struct TrackingPort {
            events: VecDeque<Result<(), TimeSyncError>>,
            tz_calls: Vec<i32>,
            time_calls: Vec<i32>,
            tracked_tz: Option<i32>,
        }

        impl TimeSyncPort for TrackingPort {
            fn update_timezone(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
                self.tz_calls.push(tz_minutes_west);
                self.tracked_tz = Some(tz_minutes_west);
                Ok(())
            }
            fn update_time(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
                self.time_calls.push(tz_minutes_west);
                self.tracked_tz = Some(tz_minutes_west);
                Ok(())
            }
            fn wait_time_update(&mut self) -> Result<(), TimeSyncError> {
                self.events
                    .pop_front()
                    .unwrap_or(Err(TimeSyncError::Os(libc::ENODEV)))
            }
            fn last_tz(&self) -> Option<i32> {
                self.tracked_tz
            }
        }

        struct CellTz<'a>(&'a std::cell::Cell<i32>);
        impl TimezoneProvider for CellTz<'_> {
            fn current_tz_minutes_west(&self) -> i32 {
                self.0.get()
            }
        }

        let mut port = TrackingPort {
            events: VecDeque::from([Ok(()), Ok(()), Ok(())]),
            tz_calls: Vec::new(),
            time_calls: Vec::new(),
            tracked_tz: None,
        };
        let tz = std::cell::Cell::new(-540i32);
        let mut calls = 0usize;
        let stats = run_time_sync_loop(
            &mut port,
            &CellTz(&tz),
            || {
                calls += 1;
                if calls == 5 {
                    tz.set(-480);
                }
                calls > 5
            },
            2,
        );

        assert!(stats.initial_tz_sent);
        assert!(stats.initial_time_sent);
        assert_eq!(stats.updates_sent, 3);
        assert_eq!(stats.transient_errors, 0);
        assert_eq!(stats.tz_updates_suppressed, 2);
        assert_eq!(port.tz_calls, vec![-540, -480]);
        assert_eq!(port.time_calls, vec![-540, -540, -540, -480]);
    }

    #[test]
    fn time_sync_retries_timezone_after_failed_push_even_when_time_succeeds() {
        struct PushTrackingPort {
            events: VecDeque<Result<(), TimeSyncError>>,
            tz_results: VecDeque<Result<(), TimeSyncError>>,
            tz_calls: Vec<i32>,
            time_calls: Vec<i32>,
            last_tz: i32,
            last_tz_pushed: Option<i32>,
        }

        impl TimeSyncPort for PushTrackingPort {
            fn update_timezone(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
                self.tz_calls.push(tz_minutes_west);
                match self.tz_results.pop_front().unwrap_or(Ok(())) {
                    Ok(()) => {
                        self.last_tz = tz_minutes_west;
                        self.last_tz_pushed = Some(tz_minutes_west);
                        Ok(())
                    }
                    Err(err) => Err(err),
                }
            }
            fn update_time(&mut self, tz_minutes_west: i32) -> Result<(), TimeSyncError> {
                self.time_calls.push(tz_minutes_west);
                self.last_tz = tz_minutes_west;
                Ok(())
            }
            fn wait_time_update(&mut self) -> Result<(), TimeSyncError> {
                self.events
                    .pop_front()
                    .unwrap_or(Err(TimeSyncError::Os(libc::ENODEV)))
            }
            fn last_tz(&self) -> Option<i32> {
                self.last_tz_pushed
            }
        }

        let mut port = PushTrackingPort {
            events: VecDeque::from([Ok(()), Ok(())]),
            tz_results: VecDeque::from([Err(TimeSyncError::Os(libc::EIO))]),
            tz_calls: Vec::new(),
            time_calls: Vec::new(),
            last_tz: -540,
            last_tz_pushed: None,
        };
        let mut calls = 0usize;
        let stats = run_time_sync_loop(
            &mut port,
            &FixedTz(-540),
            || {
                calls += 1;
                calls > 4
            },
            2,
        );

        assert!(!stats.initial_tz_sent);
        assert!(stats.initial_time_sent);
        assert_eq!(stats.updates_sent, 2);
        assert_eq!(stats.tz_updates_suppressed, 1);
        assert_eq!(port.tz_calls, vec![-540, -540]);
        assert_eq!(port.time_calls, vec![-540, -540, -540]);
        assert_eq!(port.last_tz, -540);
        assert_eq!(port.last_tz_pushed, Some(-540));
    }

    #[test]
    fn fsd_sandbox_rejects_traversal_symlinks_unknown_drives_and_ro_writes() {
        let dir = TempDirGuard::new("sandbox");
        let z_root = dir.path().join("z_nvdata_md");
        let w_root = dir.path().join("w_firmware_ro");
        let outside = dir.path().join("outside_secret");
        fs::create_dir_all(&z_root).unwrap();
        fs::create_dir_all(&w_root).unwrap();
        fs::create_dir_all(&outside).unwrap();
        fs::write(outside.join("secret.txt"), b"DO_NOT_TOUCH").unwrap();
        fs::write(w_root.join("modem.bin"), b"RO_DATA").unwrap();
        symlink(outside.join("secret.txt"), z_root.join("escape_file")).unwrap();
        symlink(&outside, z_root.join("escape_dir")).unwrap();

        let cfg = SandboxConfig::from_roots(&[
            ('Z', z_root.to_str().unwrap(), true),
            ('W', w_root.to_str().unwrap(), false),
        ]);
        let mut svc = FsService::new(cfg.clone(), MockOtp { data: vec![1, 2, 3, 4] });

        assert_eq!(
            ValidatedPath::parse(&cfg, "Z:\\..\\outside_secret\\secret.txt"),
            Err(FS_ACCESS_DENIED)
        );
        assert_eq!(
            ValidatedPath::parse(&cfg, "Z:\\sub\\..\\..\\outside_secret\\secret.txt"),
            Err(FS_ACCESS_DENIED)
        );
        assert_eq!(
            ValidatedPath::parse(&cfg, "/etc/passwd"),
            Err(crate::fsd::FS_DRIVE_NOT_FOUND)
        );
        assert_eq!(
            ValidatedPath::parse(&cfg, "C:\\windows\\system.ini"),
            Err(crate::fsd::FS_DRIVE_NOT_FOUND)
        );

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\escape_file"),
                &FS_FLAG_READ_ONLY.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_ACCESS_DENIED);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\escape_dir\\secret.txt"),
                &FS_FLAG_CREATE_ALWAYS.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_ACCESS_DENIED);
        assert_eq!(fs::read(outside.join("secret.txt")).unwrap(), b"DO_NOT_TOUCH");

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("W:\\modem.bin"),
                &FS_FLAG_CREATE_ALWAYS.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_ACCESS_DENIED);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_DELETE,
            &[&encode_utf16le_nul("W:\\modem.bin")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_ACCESS_DENIED);
        assert_eq!(fs::read(w_root.join("modem.bin")).unwrap(), b"RO_DATA");

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("W:\\modem.bin"),
                &FS_FLAG_READ_ONLY.to_le_bytes(),
            ],
        );
        let ro_handle = tlv_i32(&tlvs, 0);
        assert!(ro_handle > 0);
        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_READ,
            &[&ro_handle.to_le_bytes(), &16u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlvs[2], b"RO_DATA");
        let _ = send_and_decode(&mut svc, 0, FS_CCCI_OP_CLOSE, &[&ro_handle.to_le_bytes()]);
    }

    #[test]
    fn fsd_hard_refuses_bin_region_restore_and_otp_mutations() {
        let dir = TempDirGuard::new("refuse");
        let z_root = dir.path().join("z");
        fs::create_dir_all(&z_root).unwrap();
        let cfg = SandboxConfig::from_roots(&[('Z', z_root.to_str().unwrap(), true)]);
        let mut svc = FsService::new(
            cfg,
            MockOtp {
                data: vec![0xDE, 0xAD, 0xBE, 0xEF, 0x11, 0x22, 0x33, 0x44],
            },
        );

        let (_, tlvs) = send_and_decode(
            &mut svc,
            1,
            FS_CCCI_OP_BIN_REGION_ACCESS,
            &[&1u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_FEATURE);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            1,
            FS_CCCI_OP_RESTORE,
            &[&encode_utf16le_nul("Z:\\NVRAM\\NVD_IMEI\\MP0B_001")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_FEATURE);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            1,
            FS_CCCI_OP_OTP_WRITE,
            &[
                &0u32.to_le_bytes(),
                &0u32.to_le_bytes(),
                &[0xAA, 0xBB],
                &2u32.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_FEATURE);

        let (_, tlvs) = send_and_decode(&mut svc, 1, FS_CCCI_OP_OTP_LOCK, &[&0u32.to_le_bytes()]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_FEATURE);

        let (_, tlvs) =
            send_and_decode(&mut svc, 1, FS_CCCI_OP_OTP_QUERY_LENGTH, &[&0u32.to_le_bytes()]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlv_u32(&tlvs, 1), 8);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            1,
            FS_CCCI_OP_OTP_READ,
            &[&0u32.to_le_bytes(), &2u32.to_le_bytes(), &4u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlvs[1], vec![0xBE, 0xEF, 0x11, 0x22]);
    }

    #[test]
    fn fsd_full_file_dir_find_cmpt_and_multifrag_roundtrip() {
        let dir = TempDirGuard::new("fullops");
        let z_root = dir.path().join("z_md");
        let outside_sentinel = dir.path().join("sentinel.txt");
        fs::create_dir_all(&z_root).unwrap();
        fs::write(&outside_sentinel, b"UNTOUCHED").unwrap();

        let cfg = SandboxConfig::from_roots(&[('Z', z_root.to_str().unwrap(), true)]);
        let mut svc = FsService::new(cfg, MockOtp { data: vec![] });

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_CREATE_DIR,
            &[&encode_utf16le_nul("Z:\\NVRAM")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\created.bin"),
                &FS_FLAG_CREATE.to_le_bytes(),
            ],
        );
        let h_created = tlv_i32(&tlvs, 0);
        assert!(h_created > 0);
        let _ = send_and_decode(&mut svc, 0, FS_CCCI_OP_CLOSE, &[&h_created.to_le_bytes()]);
        let _ = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_DELETE,
            &[&encode_utf16le_nul("Z:\\NVRAM\\created.bin")],
        );

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\cal.bin"),
                &FS_FLAG_CREATE_ALWAYS.to_le_bytes(),
            ],
        );
        let h = tlv_i32(&tlvs, 0);
        assert!(h > 0);

        let payload: Vec<u8> = (0..7200).map(|i| (i % 251) as u8).collect();
        let (_, tlvs) = send_and_decode(
            &mut svc,
            2,
            FS_CCCI_OP_WRITE,
            &[
                &h.to_le_bytes(),
                &payload,
                &(payload.len() as u32).to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlv_u32(&tlvs, 1), payload.len() as u32);

        let (_, tlvs) = send_and_decode(&mut svc, 2, FS_CCCI_OP_GET_FILE_SIZE, &[&h.to_le_bytes()]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlv_u32(&tlvs, 1), payload.len() as u32);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            2,
            FS_CCCI_OP_SEEK,
            &[&h.to_le_bytes(), &0i32.to_le_bytes(), &0i32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), 0);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            3,
            FS_CCCI_OP_READ,
            &[&h.to_le_bytes(), &(payload.len() as u32).to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlv_u32(&tlvs, 1), payload.len() as u32);
        assert_eq!(tlvs[2], payload);

        let (_, tlvs) = send_and_decode(&mut svc, 3, FS_CCCI_OP_CLOSE, &[&h.to_le_bytes()]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(svc.open_file_count(), 0);

        let cmpt_w = CmptWriteWire {
            opid_map: CMPT_OP_OPEN | CMPT_OP_SEEK | CMPT_OP_WRITE | CMPT_OP_CLOSE,
            flag: FS_FLAG_CREATE_ALWAYS,
            offset: 0,
            whence: 0,
            length: 12,
            file_handle: -1,
            ..CmptWriteWire::default()
        };
        let (_, tlvs) = send_and_decode(
            &mut svc,
            4,
            FS_CCCI_OP_CMPT_WRITE,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\cmpt.dat"),
                &cmpt_w.encode(),
                b"HELLO_MODEM!",
            ],
        );
        assert_eq!(tlvs.len(), 3);
        assert_eq!(tlv_u32(&tlvs, 0), CMPT_OP_OPEN | CMPT_OP_SEEK | CMPT_OP_WRITE | CMPT_OP_CLOSE);
        assert_eq!(i32::from_le_bytes(tlvs[0][4..8].try_into().unwrap()), FS_NO_ERROR);
        assert!(tlv_i32(&tlvs, 1) > 0);
        assert_eq!(tlv_u32(&tlvs, 2), 12);
        assert_eq!(svc.open_file_count(), 0);

        let cmpt_r = CmptReadWire {
            opid_map: CMPT_OP_OPEN | CMPT_OP_GET_SIZE | CMPT_OP_SEEK | CMPT_OP_READ | CMPT_OP_CLOSE,
            flag: FS_FLAG_READ_ONLY,
            offset: 6,
            whence: 0,
            length: 6,
            ..CmptReadWire::default()
        };
        let (_, tlvs) = send_and_decode(
            &mut svc,
            4,
            FS_CCCI_OP_CMPT_READ,
            &[&encode_utf16le_nul("Z:\\NVRAM\\cmpt.dat"), &cmpt_r.encode()],
        );
        assert_eq!(tlvs.len(), 4);
        assert_eq!(
            tlv_u32(&tlvs, 0),
            CMPT_OP_OPEN | CMPT_OP_GET_SIZE | CMPT_OP_SEEK | CMPT_OP_READ | CMPT_OP_CLOSE
        );
        assert_eq!(i32::from_le_bytes(tlvs[0][4..8].try_into().unwrap()), FS_NO_ERROR);
        assert_eq!(tlv_u32(&tlvs, 1), 12);
        assert_eq!(tlv_u32(&tlvs, 2), 6);
        assert_eq!(tlvs[3], b"MODEM!");

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_GET_FILE_DETAIL,
            &[&encode_utf16le_nul("Z:\\NVRAM\\cmpt.dat")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlvs[1].len(), FS_FILE_DETAIL_BYTES);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_GET_FOLDER_SIZE,
            &[&encode_utf16le_nul("Z:\\NVRAM")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), (payload.len() + 12) as i32);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_COUNT,
            &[&encode_utf16le_nul("Z:\\NVRAM")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), 2);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_GET_ATTRIBUTES,
            &[&encode_utf16le_nul("Z:\\NVRAM")],
        );
        assert_eq!(tlv_i32(&tlvs, 0) & i32::from(FS_ATTR_DIR), i32::from(FS_ATTR_DIR));
        assert_eq!(tlv_i32(&tlvs, 0) & i32::from(FS_ATTR_READ_ONLY), 0);

        let (_, tlvs) = send_and_decode(&mut svc, 0, FS_CCCI_OP_GET_DISK_INFO, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlvs[1].len(), FS_DISK_INFO_BYTES);
        assert_eq!(u32::from_le_bytes(tlvs[1][0x30..0x34].try_into().unwrap()), 512);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_GET_DRIVE,
            &[&0x04u32.to_le_bytes(), &1u32.to_le_bytes(), &0u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), b'Z' as i32);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_GET_CLUSTER_SIZE,
            &[&(b'Z' as u32).to_le_bytes()],
        );
        assert!(tlv_i32(&tlvs, 0) > 0);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_FIND_FIRST,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\*"),
                &[0u8],
                &[0u8],
                &64u32.to_le_bytes(),
            ],
        );
        let sh = tlv_i32(&tlvs, 0);
        assert!(sh > 0);
        assert_eq!(tlvs[1].len(), FS_DOS_DIR_ENTRY_BYTES);
        assert_eq!(tlvs[2], encode_utf16le_nul("cal.bin"));

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_FIND_NEXT,
            &[&sh.to_le_bytes(), &64u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlvs[2], encode_utf16le_nul("cmpt.dat"));

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_FIND_NEXT,
            &[&sh.to_le_bytes(), &64u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_MORE_FILES);

        let (_, tlvs) = send_and_decode(&mut svc, 0, FS_CCCI_OP_FIND_CLOSE, &[&sh.to_le_bytes()]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(svc.open_search_count(), 0);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_RENAME,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\cmpt.dat"),
                &encode_utf16le_nul("Z:\\NVRAM\\cmpt2.dat"),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_MOVE,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\cmpt2.dat"),
                &encode_utf16le_nul("Z:\\NVRAM\\cmpt3.dat"),
                &0u32.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN_HINT,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\cmpt3.dat"),
                &FS_FLAG_READ_ONLY.to_le_bytes(),
                &[1, 2, 3, 4, 5, 6, 7, 8],
            ],
        );
        assert!(tlv_i32(&tlvs, 0) > 0);
        assert_eq!(tlvs[1], vec![1, 2, 3, 4, 5, 6, 7, 8]);

        let (_, tlvs) = send_and_decode(&mut svc, 0, FS_CCCI_OP_CLOSE_ALL, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(svc.open_file_count(), 0);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_DELETE,
            &[&encode_utf16le_nul("Z:\\NVRAM\\cmpt3.dat")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_XDELETE,
            &[&encode_utf16le_nul("Z:\\NVRAM")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_CREATE_DIR,
            &[&encode_utf16le_nul("Z:\\EMPTY")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_REMOVE_DIR,
            &[&encode_utf16le_nul("Z:\\EMPTY")],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\NVRAM\\cal.bin"),
                &FS_FLAG_READ_ONLY.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_FILE_NOT_FOUND);

        let (_, tlvs) = send_and_decode(&mut svc, 0, FS_CCCI_OP_SHUTDOWN, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);

        assert_eq!(fs::read(&outside_sentinel).unwrap(), b"UNTOUCHED");
    }

    struct MockFsCharDev {
        rx: VecDeque<Vec<u8>>,
        tx: Vec<Vec<u8>>,
    }

    impl FsCharDevice for MockFsCharDev {
        fn read_packet(&mut self, buf: &mut [u8]) -> Result<usize, FsDeviceError> {
            match self.rx.pop_front() {
                Some(pkt) => {
                    buf[..pkt.len()].copy_from_slice(&pkt);
                    Ok(pkt.len())
                }
                None => Ok(0),
            }
        }
        fn write_packet(&mut self, data: &[u8]) -> Result<usize, FsDeviceError> {
            self.tx.push(data.to_vec());
            Ok(data.len())
        }
    }

    #[test]
    fn fsd_loop_handles_device_roundtrip() {
        let dir = TempDirGuard::new("fsdloop");
        let z_root = dir.path().join("z");
        fs::create_dir_all(&z_root).unwrap();
        let mut f = fs::File::create(z_root.join("probe.txt")).unwrap();
        f.write_all(b"OK").unwrap();

        let cfg = SandboxConfig::from_roots(&[('Z', z_root.to_str().unwrap(), true)]);
        let mut svc = FsService::new(cfg, MockOtp { data: vec![] });

        let req = encode_request_stream(
            0,
            FS_CCCI_OP_GET_ATTRIBUTES,
            &[&encode_utf16le_nul("Z:\\probe.txt")],
        )
        .unwrap();
        let mut dev = MockFsCharDev {
            rx: VecDeque::from([req]),
            tx: Vec::new(),
        };
        let count = run_fsd_loop(&mut dev, &mut svc, || false).unwrap();
        assert_eq!(count, 1);
        assert_eq!(dev.tx.len(), 1);
        let (_, op, tlvs) = parse_response_stream(&dev.tx[0]).unwrap();
        assert_eq!(op, FS_CCCI_OP_GET_ATTRIBUTES | FS_RESP_OP_MASK);
        assert_eq!(tlv_i32(&tlvs, 0), 0);
    }

    #[test]
    fn fsd_interleaved_multislot_reassembly_and_handle_limit_and_cmpt_reuse() {
        let dir = TempDirGuard::new("interleaved");
        let z_root = dir.path().join("z");
        fs::create_dir_all(&z_root).unwrap();
        let otp_file = dir.path().join("otp_block.bin");
        fs::write(&otp_file, b"0123456789ABCDEF").unwrap();

        let cfg = SandboxConfig::from_roots(&[('Z', z_root.to_str().unwrap(), true)]);
        let otp = crate::fsd::PosixReadOnlyOtp::with_paths(
            dir.path().join("no_legacy_otp"),
            otp_file.clone(),
            0,
        );
        let mut svc = FsService::new(cfg, otp);

        let (_, tlvs) =
            send_and_decode(&mut svc, 0, FS_CCCI_OP_OTP_QUERY_LENGTH, &[&0u32.to_le_bytes()]);
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlv_u32(&tlvs, 1), 8);

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OTP_READ,
            &[&0u32.to_le_bytes(), &2u32.to_le_bytes(), &4u32.to_le_bytes()],
        );
        assert_eq!(tlv_i32(&tlvs, 0), FS_NO_ERROR);
        assert_eq!(tlvs[1], b"2345");

        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\a.bin"),
                &FS_FLAG_CREATE_ALWAYS.to_le_bytes(),
            ],
        );
        let h_a = tlv_i32(&tlvs, 0);
        let (_, tlvs) = send_and_decode(
            &mut svc,
            1,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\b.bin"),
                &FS_FLAG_CREATE_ALWAYS.to_le_bytes(),
            ],
        );
        let h_b = tlv_i32(&tlvs, 0);

        let data_a = vec![0x11u8; 4500];
        let data_b = vec![0x22u8; 4500];
        let stream_a = encode_request_stream(
            0,
            FS_CCCI_OP_WRITE,
            &[&h_a.to_le_bytes(), &data_a, &(data_a.len() as u32).to_le_bytes()],
        )
        .unwrap();
        let stream_b = encode_request_stream(
            1,
            FS_CCCI_OP_WRITE,
            &[&h_b.to_le_bytes(), &data_b, &(data_b.len() as u32).to_le_bytes()],
        )
        .unwrap();
        let frags_a = fragment_request_stream(&stream_a).unwrap();
        let frags_b = fragment_request_stream(&stream_b).unwrap();
        assert_eq!(frags_a.len(), 2);
        assert_eq!(frags_b.len(), 2);

        assert!(svc.handle_raw_packet(&frags_a[0]).unwrap().is_none());
        assert!(svc.handle_raw_packet(&frags_b[0]).unwrap().is_none());
        let resp_b = svc.handle_raw_packet(&frags_b[1]).unwrap().unwrap();
        let resp_a = svc.handle_raw_packet(&frags_a[1]).unwrap().unwrap();
        let (_, _, tlvs_b) = parse_response_stream(&resp_b[0]).unwrap();
        let (_, _, tlvs_a) = parse_response_stream(&resp_a[0]).unwrap();
        assert_eq!(tlv_u32(&tlvs_b, 1), 4500);
        assert_eq!(tlv_u32(&tlvs_a, 1), 4500);

        let cmpt_reuse = CmptWriteWire {
            opid_map: CMPT_OP_SEEK | CMPT_OP_WRITE | CMPT_OP_CLOSE,
            offset: 0,
            whence: 0,
            length: 4,
            file_handle: h_a,
            ..CmptWriteWire::default()
        };
        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_CMPT_WRITE,
            &[&encode_utf16le_nul("Z:\\ignored"), &cmpt_reuse.encode(), b"ZAP!"],
        );
        assert_eq!(tlv_u32(&tlvs, 0), CMPT_OP_SEEK | CMPT_OP_WRITE | CMPT_OP_CLOSE);
        assert_eq!(tlv_i32(&tlvs, 1), h_a);
        assert_eq!(tlv_u32(&tlvs, 2), 4);
        assert_eq!(&fs::read(z_root.join("a.bin")).unwrap()[..4], b"ZAP!");

        let _ = send_and_decode(&mut svc, 1, FS_CCCI_OP_CLOSE, &[&h_b.to_le_bytes()]);
        assert_eq!(svc.open_file_count(), 0);

        for _ in 0..crate::fsd::FS_MAX_FILE_HANDLES {
            let (_, tlvs) = send_and_decode(
                &mut svc,
                0,
                FS_CCCI_OP_OPEN,
                &[
                    &encode_utf16le_nul("Z:\\a.bin"),
                    &FS_FLAG_READ_ONLY.to_le_bytes(),
                ],
            );
            assert!(tlv_i32(&tlvs, 0) > 0);
        }
        let (_, tlvs) = send_and_decode(
            &mut svc,
            0,
            FS_CCCI_OP_OPEN,
            &[
                &encode_utf16le_nul("Z:\\a.bin"),
                &FS_FLAG_READ_ONLY.to_le_bytes(),
            ],
        );
        assert_eq!(tlv_i32(&tlvs, 0), crate::fsd::FS_TOO_MANY_FILES);
        let _ = send_and_decode(&mut svc, 0, FS_CCCI_OP_CLOSE_ALL, &[]);
        assert_eq!(svc.open_file_count(), 0);

        let (_, tlvs) = send_and_decode(&mut svc, 0, crate::fsd::FS_CCCI_OP_LOCK_FAT, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), 0);
        let (_, tlvs) = send_and_decode(&mut svc, 0, crate::fsd::FS_CCCI_OP_UNLOCK_ALL, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), 1);
        let (_, tlvs) = send_and_decode(&mut svc, 0, crate::fsd::FS_CCCI_OP_CLEAR_DISK_FLAG, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), 0);
        let (_, tlvs) = send_and_decode(&mut svc, 0, crate::fsd::FS_CCCI_OP_SET_DISK_FLAG, &[]);
        assert_eq!(tlv_i32(&tlvs, 0), 0);
    }

    #[test]
    fn start_and_wait_md_ready_polls_ready_handles_exception_and_timeout() {
        let mut plat = MockBootPlatform::new();
        plat.comm_name = Some(CCCI_MDINIT_COMM.to_string());
        plat.md_states = VecDeque::from([MD_STATE_BOOTING, MD_STATE_BOOTING, MD_STATE_READY]);
        let cfg = BootConfig {
            ready_wait_retries: 5,
            ready_poll_interval: Duration::ZERO,
            ..BootConfig::default()
        };
        assert_eq!(start_and_wait_md_ready(&mut plat, &cfg, || false), Ok(()));
        assert_eq!(
            plat.props.get(&md_status_prop_key(0)).map(String::as_str),
            Some("ready")
        );

        let mut plat_ex = MockBootPlatform::new();
        plat_ex.comm_name = Some(CCCI_MDINIT_COMM.to_string());
        plat_ex.md_states = VecDeque::from([MD_STATE_BOOTING, MD_STATE_EXCEPTION]);
        assert_eq!(
            start_and_wait_md_ready(&mut plat_ex, &cfg, || false),
            Err(libc::EIO)
        );
        assert_eq!(
            plat_ex.props.get(&md_status_prop_key(0)).map(String::as_str),
            Some("exception")
        );

        let mut plat_to = MockBootPlatform::new();
        plat_to.comm_name = Some(CCCI_MDINIT_COMM.to_string());
        plat_to.md_states = VecDeque::from([MD_STATE_BOOTING; 6]);
        assert_eq!(
            start_and_wait_md_ready(&mut plat_to, &cfg, || false),
            Err(libc::ETIMEDOUT)
        );
        assert!(!plat_to.props.contains_key(&md_status_prop_key(0)));
    }

    #[test]
    fn monitor_dispatcher_resets_trm_backoff_after_healthy_storm_window() {
        #[derive(Default)]
        struct FailToggleSink {
            fail_start: bool,
        }
        impl MonitorSink for FailToggleSink {
            fn stop_modem(&mut self, _flight_mode: bool) -> Result<(), i32> {
                Ok(())
            }
            fn start_modem(&mut self, _flight_mode: bool) -> Result<(), i32> {
                if self.fail_start {
                    Err(libc::EIO)
                } else {
                    Ok(())
                }
            }
            fn mark_exception(&mut self) {}
            fn send_battery_info(&mut self) -> Result<(), i32> {
                Ok(())
            }
            fn handle_store_md_type(&mut self, _reserved: u32) {}
            fn handle_cfg_update(&mut self, _need_reset: bool) -> Result<(), i32> {
                Ok(())
            }
            fn send_random_pattern(&mut self, _pattern: u32) -> Result<(), i32> {
                Ok(())
            }
            fn sleep_backoff(&mut self, _duration: Duration) {}
        }

        let t0 = Instant::now();
        let mut disp = MonitorDispatcher::with_storm_window(
            ResetBackoff::new(100, 1000, 3),
            Duration::from_secs(60),
        );
        disp.mark_modem_ready_at(t0);
        let reset = MonitorMessage {
            id: CCCI_MD_MSG_RESET_REQUEST,
            reserved: 0,
        };
        let mut sink = FailToggleSink::default();

        assert_eq!(
            disp.dispatch_message_at(reset, &mut sink, t0 + Duration::from_secs(5)),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(100)
            }
        );
        assert_eq!(
            disp.dispatch_message_at(reset, &mut sink, t0 + Duration::from_secs(15)),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(200)
            }
        );
        assert_eq!(disp.backoff().consecutive_resets(), 2);

        assert_eq!(
            disp.dispatch_message_at(reset, &mut sink, t0 + Duration::from_secs(80)),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(100)
            }
        );
        assert_eq!(disp.backoff().consecutive_resets(), 1);

        sink.fail_start = true;
        assert_eq!(
            disp.dispatch_message_at(reset, &mut sink, t0 + Duration::from_secs(85)),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(200)
            }
        );
        assert_eq!(
            disp.dispatch_message_at(reset, &mut sink, t0 + Duration::from_secs(200)),
            MonitorAction::RestartModem {
                delay: Duration::from_millis(400)
            }
        );
        assert_eq!(
            disp.dispatch_message_at(reset, &mut sink, t0 + Duration::from_secs(400)),
            MonitorAction::ResetStormHalted { consecutive: 3 }
        );
    }

    #[test]
    fn fsd_op_get_drive_validates_type_serial_and_alt_mask() {
        let dir = TempDirGuard::new("getdrive");
        let z_root = dir.path().join("z");
        fs::create_dir_all(&z_root).unwrap();
        let cfg = SandboxConfig::from_roots(&[('Z', z_root.to_str().unwrap(), true)]);
        let mut svc = FsService::new(cfg, MockOtp { data: vec![] });

        for &(dtype, serial, alt_mask, expected) in &[
            (0x04u32, 1u32, 0u32, b'Z' as i32),
            (0x0Cu32, 1u32, 1u32, b'Z' as i32),
            (0x1Cu32, 1u32, 2u32, b'Z' as i32),
            (0x08u32, 1u32, 0u32, FS_PARAM_ERROR),
            (0x10u32, 1u32, 0u32, FS_PARAM_ERROR),
            (0x00u32, 1u32, 0u32, FS_PARAM_ERROR),
            (0x01u32, 1u32, 0u32, FS_PARAM_ERROR),
            (0x24u32, 1u32, 0u32, FS_PARAM_ERROR),
            (0x04u32, 0u32, 0u32, FS_PARAM_ERROR),
            (0x04u32, 2u32, 0u32, FS_PARAM_ERROR),
            (0x04u32, 1u32, 3u32, FS_PARAM_ERROR),
        ] {
            let (_, tlvs) = send_and_decode(
                &mut svc,
                0,
                FS_CCCI_OP_GET_DRIVE,
                &[
                    &dtype.to_le_bytes(),
                    &serial.to_le_bytes(),
                    &alt_mask.to_le_bytes(),
                ],
            );
            assert_eq!(tlv_i32(&tlvs, 0), expected);
        }
    }

    #[test]
    fn fsd_reassembler_resets_slot_on_errors_and_guards_short_first_fragment() {
        let mut reasm = FsReassembler::default();

        let short_hdr = FsHeader {
            data0: FS_CONT_BIT,
            data1: 16,
            channel_word: u32::from(CCCI_FS_RX_CH),
            slot_idx: 0,
        };
        let short_first = short_hdr.encode();
        assert_eq!(
            reasm.push_packet(&short_first),
            Err(FsWireError::InvalidFragmentLength(16))
        );

        let mut first_frag = Vec::new();
        let hdr1 = FsHeader {
            data0: FS_CONT_BIT,
            data1: 28,
            channel_word: u32::from(CCCI_FS_RX_CH),
            slot_idx: 0,
        };
        first_frag.extend_from_slice(&hdr1.encode());
        first_frag.extend_from_slice(&FS_CCCI_OP_SHUTDOWN.to_le_bytes());
        first_frag.extend_from_slice(&0u32.to_le_bytes());
        first_frag.extend_from_slice(&0u32.to_le_bytes());
        assert_eq!(reasm.push_packet(&first_frag), Ok(None));

        let mut bad_cont = Vec::new();
        let hdr_bad = FsHeader {
            data0: FS_CONT_BIT,
            data1: 20,
            channel_word: u32::from(CCCI_FS_RX_CH),
            slot_idx: 0,
        };
        bad_cont.extend_from_slice(&hdr_bad.encode());
        bad_cont.extend_from_slice(&FS_CCCI_OP_SHUTDOWN.to_le_bytes());
        assert_eq!(
            reasm.push_packet(&bad_cont),
            Err(FsWireError::InvalidFragmentLength(20))
        );

        let valid = encode_request_stream(0, FS_CCCI_OP_SHUTDOWN, &[]).unwrap();
        let parsed = reasm
            .push_packet(&valid)
            .expect("slot recovered after continuation error")
            .expect("complete request");
        assert_eq!(parsed.op_id, FS_CCCI_OP_SHUTDOWN);
    }

    #[test]
    fn time_sync_waits_for_md_ready_before_initial_push() {
        struct ReadyTrackingPort {
            ready_attempts: usize,
            calls: Vec<&'static str>,
        }
        impl TimeSyncPort for ReadyTrackingPort {
            fn wait_md_ready(&mut self) -> Result<(), TimeSyncError> {
                self.ready_attempts += 1;
                self.calls.push("wait_md_ready");
                if self.ready_attempts == 1 {
                    Err(TimeSyncError::Interrupted)
                } else {
                    Ok(())
                }
            }
            fn update_timezone(&mut self, _tz: i32) -> Result<(), TimeSyncError> {
                self.calls.push("update_timezone");
                Ok(())
            }
            fn update_time(&mut self, _tz: i32) -> Result<(), TimeSyncError> {
                self.calls.push("update_time");
                Ok(())
            }
            fn wait_time_update(&mut self) -> Result<(), TimeSyncError> {
                Err(TimeSyncError::Os(libc::ENODEV))
            }
        }
        let mut port = ReadyTrackingPort {
            ready_attempts: 0,
            calls: Vec::new(),
        };
        let stats = run_time_sync_loop(&mut port, &FixedTz(0), || false, 1);
        assert!(stats.md_ready_waited);
        assert!(stats.initial_tz_sent);
        assert!(stats.initial_time_sent);
        assert_eq!(
            port.calls,
            vec!["wait_md_ready", "wait_md_ready", "update_timezone", "update_time"]
        );
    }

    #[test]
    fn posix_otp_rejects_overflow_and_cross_md_reads() {
        let dir = TempDirGuard::new("otp");
        let blk = dir.path().join("otp_blk");
        fs::write(&blk, [0x11u8, 0x22, 0x33, 0x44, 0xAA, 0xBB, 0xCC, 0xDD]).unwrap();
        let otp0 = PosixReadOnlyOtp::with_paths(dir.path().join("no_legacy"), blk.clone(), 0);
        assert_eq!(otp0.query_length(0), Ok(4));
        let mut buf = [0u8; 4];
        assert_eq!(otp0.read_bytes(0, 0, &mut buf), Ok(4));
        assert_eq!(buf, [0x11, 0x22, 0x33, 0x44]);
        let mut small = [0u8; 2];
        assert_eq!(otp0.read_bytes(0, 3, &mut small), Err(FS_PARAM_ERROR));
        assert_eq!(otp0.read_bytes(0, u32::MAX, &mut small), Err(FS_PARAM_ERROR));
        let otp1 = PosixReadOnlyOtp::with_paths(dir.path().join("no_legacy"), blk, 1);
        assert_eq!(otp1.read_bytes(0, 0, &mut buf), Ok(4));
        assert_eq!(buf, [0xAA, 0xBB, 0xCC, 0xDD]);
        assert_eq!(otp1.read_bytes(0, 4, &mut small), Err(FS_PARAM_ERROR));
    }
}
