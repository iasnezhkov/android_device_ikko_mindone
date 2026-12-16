// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#![forbid(unsafe_code)]

pub mod drdi;
pub mod handler;
pub mod rpc_wire;
pub mod sysenv;

#[cfg(test)]
mod tests {
    use crate::drdi::{
        find_mkimg_section, read_mkimg_section, DrdiBackend, NoFeatureDrdi, ReadOnlyMemoryDrdi,
        AMMS_CMD_COPY, AMMS_CMD_INIT, AMMS_COPY_VERSION, AMMS_INIT_VERSION, AMMS_REQUEST_LEN,
        AMMS_STATUS_FAIL, AMMS_STATUS_OK, AMMS_STATUS_RANGE_ERR, MD1DRDI_SECTION_NAME,
        MKIMG_EXT_MAGIC, MKIMG_HEADER_SIZE, MKIMG_MAGIC,
    };
    use crate::handler::{
        DeviceIoError, EventSink, PropertyLookup, RpcDevice, RpcDispatcher, SysenvLookup,
        SAR_TABLE_SYSENV_KEY,
    };
    use crate::rpc_wire::{
        encode_request, encode_response, Header, Operation, Request, StreamReassembler, WireError,
        FS_NO_ERROR, FS_NO_FEATURE, FS_NO_OP, FS_PARAM_ERROR, MAX_RECORD_BYTES,
        OP_AMMS_DRDI_CONTROL, OP_QUERY_AP_SYS_PROPERTY, OP_SAR_TABLE_IDX_QUERY, OP_SAVE_MD_CAPID,
        RESPONSE_MASK, RX_CHANNEL, STREAM_CONT_BIT, TX_CHANNEL,
    };
    use crate::sysenv::{
        compute_sysenv_checksum, crc32_ieee, SysenvAreaKind, SysenvError, SysenvTable,
        SYSENV_AREA_SIZE, SYSENV_CHECKSUM_OFFSET, SYSENV_RO_OFFSET, SYSENV_RW_OFFSET,
        SYSENV_TAIL_MAGIC_OFFSET,
    };
    use std::collections::{BTreeMap, VecDeque};
    use std::fs::File;
    use std::io::Write;

    #[derive(Default)]
    struct MockProps(BTreeMap<String, String>);

    impl PropertyLookup for MockProps {
        fn get_property(&self, key: &str) -> Option<String> {
            self.0.get(key).cloned()
        }
    }

    #[derive(Default)]
    struct MockSysenv(BTreeMap<String, String>);

    impl SysenvLookup for MockSysenv {
        fn get_sysenv(&self, key: &str) -> Option<String> {
            self.0.get(key).cloned()
        }
    }

    #[derive(Default)]
    struct RecordingSink {
        capids: Vec<(u32, u32)>,
        unknown_ops: Vec<u32>,
        wire_errors: Vec<WireError>,
    }

    impl EventSink for RecordingSink {
        fn on_capid(&mut self, md_capid: u32, md_aac: u32) {
            self.capids.push((md_capid, md_aac));
        }

        fn on_unknown_op(&mut self, opcode: u32) {
            self.unknown_ops.push(opcode);
        }

        fn on_wire_error(&mut self, err: WireError) {
            self.wire_errors.push(err);
        }
    }

    enum ReadEvent {
        Data(Vec<u8>),
        Err(DeviceIoError),
    }

    struct MockRpcDevice {
        reads: VecDeque<ReadEvent>,
        writes: Vec<Vec<u8>>,
    }

    impl MockRpcDevice {
        fn new(reads: Vec<ReadEvent>) -> Self {
            Self {
                reads: reads.into(),
                writes: Vec::new(),
            }
        }
    }

    impl RpcDevice for MockRpcDevice {
        fn read_packet(&mut self, buf: &mut [u8]) -> Result<usize, DeviceIoError> {
            match self.reads.pop_front() {
                Some(ReadEvent::Data(pkt)) => {
                    let n = pkt.len().min(buf.len());
                    buf[..n].copy_from_slice(&pkt[..n]);
                    Ok(n)
                }
                Some(ReadEvent::Err(e)) => Err(e),
                None => Err(DeviceIoError::Eof),
            }
        }

        fn write_packet(&mut self, data: &[u8]) -> Result<usize, DeviceIoError> {
            self.writes.push(data.to_vec());
            Ok(data.len())
        }
    }

    fn sample_header(seq: u16, req_idx: u32) -> Header {
        Header {
            data0: 0,
            data1: 0,
            channel: RX_CHANNEL,
            sequence: seq,
            asserted: false,
            request_index: req_idx,
        }
    }

    fn parse_response_tlvs(raw: &[u8]) -> (u32, u16, u16, u32, Vec<Vec<u8>>) {
        let ch_word = u32::from_le_bytes([raw[8], raw[9], raw[10], raw[11]]);
        let ch = ch_word as u16;
        let seq = ((ch_word >> 16) & 0x7FFF) as u16;
        let req_idx = u32::from_le_bytes([raw[12], raw[13], raw[14], raw[15]]);
        let opcode = u32::from_le_bytes([raw[16], raw[17], raw[18], raw[19]]);
        let count = u32::from_le_bytes([raw[20], raw[21], raw[22], raw[23]]) as usize;
        let mut off = 24usize;
        let mut out = Vec::with_capacity(count);
        for _ in 0..count {
            let len =
                u32::from_le_bytes([raw[off], raw[off + 1], raw[off + 2], raw[off + 3]]) as usize;
            off += 4;
            out.push(raw[off..off + len].to_vec());
            off += (len + 3) & !3;
        }
        assert_eq!(off, raw.len());
        (opcode, ch, seq, req_idx, out)
    }

    #[test]
    fn wire_roundtrip_and_alignment() {
        let mut buf = [0u8; MAX_RECORD_BYTES];
        let hdr = Header {
            data0: 0x1234_5678,
            data1: 0,
            channel: RX_CHANNEL,
            sequence: 77,
            asserted: true,
            request_index: 2,
        };
        let n = encode_request(
            hdr,
            OP_QUERY_AP_SYS_PROPERTY,
            &[b"ro.vendor.test", b"x"],
            &mut buf,
        )
        .unwrap();
        let req = Request::parse(&buf[..n]).unwrap();
        assert_eq!(req.opcode(), OP_QUERY_AP_SYS_PROPERTY);
        assert_eq!(req.operation(), Operation::QueryApSystemProperty);
        assert_eq!(req.header().sequence, 77);
        assert!(req.header().asserted);
        assert_eq!(req.header().request_index, 2);
        assert_eq!(req.argument_count(), 2);
        assert_eq!(req.argument(0), Some(&b"ro.vendor.test"[..]));
        assert_eq!(req.argument(1), Some(&b"x"[..]));

        let mut resp = [0u8; MAX_RECORD_BYTES];
        let rn = encode_response(&req, &[&5i32.to_le_bytes(), b"hello\0"], &mut resp).unwrap();
        let (op, ch, seq, ridx, tlvs) = parse_response_tlvs(&resp[..rn]);
        assert_eq!(op, OP_QUERY_AP_SYS_PROPERTY | RESPONSE_MASK);
        assert_eq!(ch, TX_CHANNEL);
        assert_eq!(seq, 77);
        assert_eq!(ridx, 2);
        assert_eq!(tlvs[0], 5i32.to_le_bytes());
        assert_eq!(tlvs[1], b"hello\0");
    }

    #[test]
    fn wire_rejects_truncation_overflow_and_corrupt_fields() {
        assert_eq!(Request::parse(&[0u8; 23]).unwrap_err(), WireError::Truncated);
        assert_eq!(
            Request::parse(&vec![0u8; MAX_RECORD_BYTES + 1]).unwrap_err(),
            WireError::OversizedRecord
        );

        let mut buf = [0u8; 64];
        let n = encode_request(sample_header(1, 0), OP_SAR_TABLE_IDX_QUERY, &[b"abc"], &mut buf)
            .unwrap();

        let mut bad_ch = buf[..n].to_vec();
        bad_ch[8..10].copy_from_slice(&99u16.to_le_bytes());
        assert_eq!(Request::parse(&bad_ch).unwrap_err(), WireError::Channel);

        let mut bad_idx = buf[..n].to_vec();
        bad_idx[12..16].copy_from_slice(&9u32.to_le_bytes());
        assert_eq!(Request::parse(&bad_idx).unwrap_err(), WireError::RequestIndex);

        let mut bad_op = buf[..n].to_vec();
        bad_op[16..20].copy_from_slice(&(OP_SAR_TABLE_IDX_QUERY | RESPONSE_MASK).to_le_bytes());
        assert_eq!(
            Request::parse(&bad_op).unwrap_err(),
            WireError::ResponseOpcode
        );

        let mut bad_argc = buf[..n].to_vec();
        bad_argc[20..24].copy_from_slice(&7u32.to_le_bytes());
        assert_eq!(
            Request::parse(&bad_argc).unwrap_err(),
            WireError::TooManyArguments
        );

        let mut bad_arglen = buf[..n].to_vec();
        bad_arglen[24..28].copy_from_slice(&500u32.to_le_bytes());
        assert_eq!(
            Request::parse(&bad_arglen).unwrap_err(),
            WireError::ArgumentLength
        );

        let unpadded_final = Request::parse(&buf[..n - 1]).unwrap();
        assert_eq!(unpadded_final.argument(0), Some(&b"abc"[..]));

        let mut trailing = buf[..n].to_vec();
        trailing.extend_from_slice(&[0u8; 4]);
        let with_trailing = Request::parse(&trailing).unwrap();
        assert_eq!(with_trailing.argument(0), Some(&b"abc"[..]));

        let mut two_args = [0u8; 64];
        let n2 = encode_request(
            sample_header(1, 0),
            OP_SAR_TABLE_IDX_QUERY,
            &[b"abc", b"z"],
            &mut two_args,
        )
        .unwrap();
        assert_eq!(
            Request::parse(&two_args[..24 + 4 + 3]).unwrap_err(),
            WireError::MissingPadding
        );
        let unpadded_second = Request::parse(&two_args[..n2 - 3]).unwrap();
        assert_eq!(unpadded_second.argument(0), Some(&b"abc"[..]));
        assert_eq!(unpadded_second.argument(1), Some(&b"z"[..]));

        let req = Request::parse(&buf[..n]).unwrap();
        let mut tiny = [0u8; 16];
        assert_eq!(
            encode_response(&req, &[&0u32.to_le_bytes()], &mut tiny).unwrap_err(),
            WireError::OutputCapacity
        );
    }

    #[test]
    fn stream_reassembler_reconstructs_fragmented_rpc() {
        let mut full = [0u8; MAX_RECORD_BYTES];
        let payload = vec![0xABu8; 40];
        let n = encode_request(sample_header(9, 1), OP_SAVE_MD_CAPID, &[&payload], &mut full)
            .unwrap();
        let split = 36usize;
        let mut frag1 = full[..split].to_vec();
        let f1_len = frag1.len() as u32;
        frag1[0..4].copy_from_slice(&STREAM_CONT_BIT.to_le_bytes());
        frag1[4..8].copy_from_slice(&f1_len.to_le_bytes());

        let mut frag2 = Vec::new();
        frag2.extend_from_slice(&full[0..20]);
        frag2.extend_from_slice(&full[split..n]);
        frag2[0..4].copy_from_slice(&0u32.to_le_bytes());
        let f2_len = frag2.len() as u32;
        frag2[4..8].copy_from_slice(&f2_len.to_le_bytes());

        let mut re = StreamReassembler::new();
        assert_eq!(re.push_chunk(&frag1).unwrap(), None);
        let assembled = re.push_chunk(&frag2).unwrap().unwrap();
        let req = Request::parse(&assembled).unwrap();
        assert_eq!(req.opcode(), OP_SAVE_MD_CAPID);
        assert_eq!(req.argument(0), Some(payload.as_slice()));
    }

    #[test]
    fn sysenv_parse_and_read_only_file_load() {
        assert_eq!(crc32_ieee(b"123456789"), 0xCBF4_3926);

        let img = SysenvTable::encode_image(&[
            ("sar_table_id", "3"),
            ("MD_SBP", "105"),
            ("empty_val", ""),
        ])
        .unwrap();
        assert_eq!(img.len(), SYSENV_AREA_SIZE);

        let parsed = SysenvTable::parse(&img).unwrap();
        assert_eq!(parsed.get("sar_table_id"), Some("3"));
        assert_eq!(parsed.get("MD_SBP"), Some("105"));
        assert_eq!(parsed.get("empty_val"), Some(""));
        assert_eq!(parsed.get("missing"), None);
        assert_eq!(parsed.len(), 3);
        assert_eq!(
            parsed.checksum(),
            compute_sysenv_checksum(&img[8..SYSENV_TAIL_MAGIC_OFFSET])
        );

        let mut bad_hdr = img.clone();
        bad_hdr[0] = b'X';
        assert_eq!(
            SysenvTable::parse(&bad_hdr).unwrap_err(),
            SysenvError::InvalidHeaderMagic
        );

        let mut bad_tail = img.clone();
        bad_tail[SYSENV_TAIL_MAGIC_OFFSET] = b'Z';
        assert_eq!(
            SysenvTable::parse(&bad_tail).unwrap_err(),
            SysenvError::InvalidTailMagic
        );

        let mut bad_sum = img.clone();
        bad_sum[SYSENV_CHECKSUM_OFFSET] ^= 0xFF;
        assert!(matches!(
            SysenvTable::parse(&bad_sum).unwrap_err(),
            SysenvError::ChecksumMismatch { .. }
        ));

        let tmp_path = std::env::temp_dir().join(format!(
            "mindone_sysenv_test_{}.bin",
            std::process::id()
        ));
        let mut raw_para = vec![0u8; (SYSENV_RO_OFFSET as usize) + SYSENV_AREA_SIZE];
        raw_para[SYSENV_RW_OFFSET as usize..SYSENV_RW_OFFSET as usize + SYSENV_AREA_SIZE]
            .copy_from_slice(&img);
        let ro_img = SysenvTable::encode_image(&[("static_key", "42")]).unwrap();
        raw_para[SYSENV_RO_OFFSET as usize..SYSENV_RO_OFFSET as usize + SYSENV_AREA_SIZE]
            .copy_from_slice(&ro_img);
        {
            let mut f = File::create(&tmp_path).unwrap();
            f.write_all(&raw_para).unwrap();
        }
        let rw = SysenvTable::read_only_from_path(&tmp_path, SysenvAreaKind::Rw).unwrap();
        let ro = SysenvTable::read_only_from_path(&tmp_path, SysenvAreaKind::Ro).unwrap();
        let _ = std::fs::remove_file(&tmp_path);
        assert_eq!(rw.get("MD_SBP"), Some("105"));
        assert_eq!(ro.get("static_key"), Some("42"));
    }

    #[test]
    fn drdi_bounded_copy_and_bounds_rejection() {
        let mut drdi = ReadOnlyMemoryDrdi::new(vec![0x11, 0x22, 0x33, 0x44, 0x55, 0x66], 64);

        let mut init_req = [0u8; AMMS_REQUEST_LEN];
        init_req[0] = AMMS_CMD_INIT;
        init_req[1] = 7;
        init_req[4] = AMMS_INIT_VERSION;
        init_req[5] = 1;
        init_req[8..12].copy_from_slice(&2u32.to_le_bytes());
        init_req[12..16].copy_from_slice(&4u32.to_le_bytes());
        let (rc, resp) = drdi.handle(&init_req);
        assert_eq!(rc, FS_NO_ERROR);
        assert_eq!(resp.status, AMMS_STATUS_OK);
        assert_eq!(resp.seq_id, 7);

        let mut copy_req = [0u8; AMMS_REQUEST_LEN];
        copy_req[0] = AMMS_CMD_COPY;
        copy_req[1] = 8;
        copy_req[4] = AMMS_COPY_VERSION;
        copy_req[8..12].copy_from_slice(&2u32.to_le_bytes());
        copy_req[12..16].copy_from_slice(&16u32.to_le_bytes());
        copy_req[16..20].copy_from_slice(&4u32.to_le_bytes());
        let (rc, resp) = drdi.handle(&copy_req);
        assert_eq!(rc, FS_NO_ERROR);
        assert_eq!(resp.status, AMMS_STATUS_OK);
        assert_eq!(&drdi.smem()[16..20], &[0x33, 0x44, 0x55, 0x66]);

        let mut oob_init = [0u8; AMMS_REQUEST_LEN];
        oob_init[0] = AMMS_CMD_INIT;
        oob_init[4] = AMMS_INIT_VERSION;
        oob_init[5] = 1;
        oob_init[8..12].copy_from_slice(&100u32.to_le_bytes());
        oob_init[12..16].copy_from_slice(&4u32.to_le_bytes());
        let (rc, resp) = drdi.handle(&oob_init);
        assert_eq!(rc, FS_PARAM_ERROR);
        assert_eq!(resp.status, AMMS_STATUS_RANGE_ERR);
    }

    #[test]
    fn dispatcher_handles_all_four_opcodes_and_mock_chardev_loop() {
        let mut props = MockProps::default();
        props
            .0
            .insert("ro.vendor.md_prop".to_string(), "mindone_ok".to_string());
        let mut sysenv = MockSysenv::default();
        sysenv
            .0
            .insert(SAR_TABLE_SYSENV_KEY.to_string(), "5".to_string());
        let mut disp = RpcDispatcher::new(props, sysenv, NoFeatureDrdi, RecordingSink::default());

        let mut p1 = [0u8; 256];
        let n1 = encode_request(
            sample_header(1, 0),
            OP_QUERY_AP_SYS_PROPERTY,
            &[b"ro.vendor.md_prop\0"],
            &mut p1,
        )
        .unwrap();

        let mut p2 = [0u8; 256];
        let n2 = encode_request(sample_header(2, 1), OP_SAR_TABLE_IDX_QUERY, &[], &mut p2).unwrap();

        let mut p3 = [0u8; 512];
        let mut drdi_req = [0u8; AMMS_REQUEST_LEN];
        drdi_req[0] = AMMS_CMD_INIT;
        drdi_req[1] = 4;
        let n3 = encode_request(
            sample_header(3, 0),
            OP_AMMS_DRDI_CONTROL,
            &[&drdi_req],
            &mut p3,
        )
        .unwrap();

        let mut p4 = [0u8; 256];
        let mut capid = [0u8; 8];
        capid[0..4].copy_from_slice(&0x1234_5678u32.to_le_bytes());
        capid[4..8].copy_from_slice(&0xCAFE_BABEu32.to_le_bytes());
        let n4 = encode_request(sample_header(4, 2), OP_SAVE_MD_CAPID, &[&capid], &mut p4).unwrap();

        let mut p5 = [0u8; 256];
        let n5 = encode_request(sample_header(5, 0), 0x4999, &[], &mut p5).unwrap();

        let mut dev = MockRpcDevice::new(vec![
            ReadEvent::Err(DeviceIoError::Interrupted),
            ReadEvent::Data(p1[..n1].to_vec()),
            ReadEvent::Data(vec![0u8; 10]),
            ReadEvent::Err(DeviceIoError::WouldBlock),
            ReadEvent::Data(p2[..n2].to_vec()),
            ReadEvent::Data(p3[..n3].to_vec()),
            ReadEvent::Data(p4[..n4].to_vec()),
            ReadEvent::Data(p5[..n5].to_vec()),
        ]);

        let handled = disp.run_until(&mut dev, || false).unwrap();
        assert_eq!(handled, 5);
        assert_eq!(dev.writes.len(), 5);
        assert_eq!(disp.sink().capids, vec![(0x1234_5678, 0xCAFE_BABE)]);
        assert_eq!(disp.sink().unknown_ops, vec![0x4999]);
        assert_eq!(disp.sink().wire_errors, vec![WireError::Truncated]);

        let (op, ch, seq, _, tlvs) = parse_response_tlvs(&dev.writes[0]);
        assert_eq!(op, OP_QUERY_AP_SYS_PROPERTY | RESPONSE_MASK);
        assert_eq!(ch, TX_CHANNEL);
        assert_eq!(seq, 1);
        assert_eq!(tlvs[0], 10i32.to_le_bytes());
        assert_eq!(tlvs[1], b"mindone_ok\0");

        let (op, _, _, _, tlvs) = parse_response_tlvs(&dev.writes[1]);
        assert_eq!(op, OP_SAR_TABLE_IDX_QUERY | RESPONSE_MASK);
        assert_eq!(tlvs[0], 1i32.to_le_bytes());
        assert_eq!(tlvs[1], 5i32.to_le_bytes());

        let (op, _, _, _, tlvs) = parse_response_tlvs(&dev.writes[2]);
        assert_eq!(op, OP_AMMS_DRDI_CONTROL | RESPONSE_MASK);
        assert_eq!(tlvs[0], FS_NO_FEATURE.to_le_bytes());
        assert_eq!(tlvs[1].len(), 8);
        assert_eq!(tlvs[1][0], AMMS_STATUS_FAIL);
        assert_eq!(tlvs[1][1], 4);

        let (op, _, _, _, tlvs) = parse_response_tlvs(&dev.writes[3]);
        assert_eq!(op, OP_SAVE_MD_CAPID | RESPONSE_MASK);
        assert_eq!(tlvs[0], FS_NO_ERROR.to_le_bytes());
        assert_eq!(tlvs[1], FS_NO_ERROR.to_le_bytes());

        let (op, _, _, _, tlvs) = parse_response_tlvs(&dev.writes[4]);
        assert_eq!(op, 0x4999 | RESPONSE_MASK);
        assert_eq!(tlvs.len(), 1);
        assert_eq!(tlvs[0], FS_NO_OP.to_le_bytes());
    }

    #[test]
    fn dispatcher_replies_fs_param_error_when_request_parse_fails_with_valid_header() {
        let mut disp = RpcDispatcher::new(
            MockProps::default(),
            MockSysenv::default(),
            NoFeatureDrdi,
            RecordingSink::default(),
        );

        let mut bad_argc = [0u8; 64];
        let n = encode_request(
            sample_header(11, 3),
            OP_QUERY_AP_SYS_PROPERTY,
            &[b"ro.test"],
            &mut bad_argc,
        )
        .unwrap();
        bad_argc[20..24].copy_from_slice(&9u32.to_le_bytes());

        let mut trunc_arg = [0u8; 64];
        let n2 = encode_request(
            sample_header(12, 2),
            OP_SAVE_MD_CAPID,
            &[b"abcd"],
            &mut trunc_arg,
        )
        .unwrap();
        trunc_arg[24..28].copy_from_slice(&999u32.to_le_bytes());

        let mut dev = MockRpcDevice::new(vec![
            ReadEvent::Data(bad_argc[..n].to_vec()),
            ReadEvent::Data(trunc_arg[..n2].to_vec()),
        ]);

        let handled = disp.run_until(&mut dev, || false).unwrap();
        assert_eq!(handled, 0);
        assert_eq!(
            disp.sink().wire_errors,
            vec![WireError::TooManyArguments, WireError::ArgumentLength]
        );
        assert_eq!(dev.writes.len(), 2);

        let (op0, ch0, seq0, ridx0, tlvs0) = parse_response_tlvs(&dev.writes[0]);
        assert_eq!(op0, OP_QUERY_AP_SYS_PROPERTY | RESPONSE_MASK);
        assert_eq!(ch0, TX_CHANNEL);
        assert_eq!(seq0, 11);
        assert_eq!(ridx0, 3);
        assert_eq!(tlvs0, vec![FS_PARAM_ERROR.to_le_bytes().to_vec()]);

        let (op1, ch1, seq1, ridx1, tlvs1) = parse_response_tlvs(&dev.writes[1]);
        assert_eq!(op1, OP_SAVE_MD_CAPID | RESPONSE_MASK);
        assert_eq!(ch1, TX_CHANNEL);
        assert_eq!(seq1, 12);
        assert_eq!(ridx1, 2);
        assert_eq!(tlvs1, vec![FS_PARAM_ERROR.to_le_bytes().to_vec()]);
    }

    fn append_mkimg_section(
        out: &mut Vec<u8>,
        name: &str,
        payload: &[u8],
        align_size: u32,
        list_end: u32,
    ) {
        let mut hdr = [0u8; MKIMG_HEADER_SIZE];
        hdr[0..4].copy_from_slice(&MKIMG_MAGIC.to_le_bytes());
        hdr[4..8].copy_from_slice(&(payload.len() as u32).to_le_bytes());
        let name_bytes = name.as_bytes();
        hdr[8..8 + name_bytes.len()].copy_from_slice(name_bytes);
        hdr[48..52].copy_from_slice(&MKIMG_EXT_MAGIC.to_le_bytes());
        hdr[52..56].copy_from_slice(&(MKIMG_HEADER_SIZE as u32).to_le_bytes());
        hdr[64..68].copy_from_slice(&list_end.to_le_bytes());
        hdr[68..72].copy_from_slice(&align_size.to_le_bytes());
        out.extend_from_slice(&hdr);
        out.extend_from_slice(payload);
        let align = align_size.max(1) as usize;
        let rem = payload.len() % align;
        if rem != 0 {
            out.resize(out.len() + (align - rem), 0);
        }
    }

    #[test]
    fn mkimg_reader_locates_and_extracts_md1drdi_section() {
        let mut img = Vec::new();
        append_mkimg_section(&mut img, "md1rom", &[0xAA; 19], 16, 0);
        append_mkimg_section(&mut img, "md1dsp", &[0xBB; 32], 16, 0);
        let drdi_payload = vec![0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80];
        append_mkimg_section(&mut img, MD1DRDI_SECTION_NAME, &drdi_payload, 16, 1);

        let mut cursor = std::io::Cursor::new(&img);
        let sec = find_mkimg_section(&mut cursor, MD1DRDI_SECTION_NAME).unwrap();
        assert_eq!(sec.size, drdi_payload.len() as u64);
        let loaded = read_mkimg_section(&mut cursor, MD1DRDI_SECTION_NAME, 1024).unwrap();
        assert_eq!(loaded, drdi_payload);

        assert_eq!(find_mkimg_section(&mut cursor, "missing_section"), None);

        let mut no_drdi = Vec::new();
        append_mkimg_section(&mut no_drdi, "md1rom", &[0xCC; 16], 16, 1);
        let mut cursor_empty = std::io::Cursor::new(&no_drdi);
        assert_eq!(find_mkimg_section(&mut cursor_empty, MD1DRDI_SECTION_NAME), None);
    }
}
