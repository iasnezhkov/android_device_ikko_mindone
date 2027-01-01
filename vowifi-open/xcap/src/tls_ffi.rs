// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#[cfg(target_os = "android")]
use std::ffi::CString;

#[cfg(target_os = "android")]
use crate::http::{
    build_http_request, parse_http_response, truncate_headers_for_wire, HttpError,
    HttpExchangeOutput, HttpScheme, ParsedUrl, PlainTcpHttpClient, TlsHttpClient,
    DEFAULT_TIMEOUT_MS, MAX_RAW_HTTP_RESPONSE_BYTES,
};
#[cfg(target_os = "android")]
use crate::wire::{
    TlsSessionMeta, XcapHttpRequest, XcapHttpType, XCAP_BUF_HTTP_BODY_SIZE,
    XCAP_BUF_HTTP_HDR_SIZE,
};

#[repr(C)]
pub struct MindoneTlsRequest {
    pub host: *const libc::c_char,
    pub port: u16,
    pub netid: u32,
    pub timeout_ms: u32,
    pub ip_select: u8,
    pub always_trust: u8,
    pub is_gba: u8,
    pub request_buf: *const u8,
    pub request_len: usize,
}

#[repr(C)]
pub struct MindoneTlsResponse {
    pub response_buf: *mut u8,
    pub response_cap: usize,
    pub response_len: usize,
    pub error_code: u32,
    pub tls_cipher_id: u32,
    pub master_key_len: u32,
    pub master_key: [u8; 48],
    pub session_id_len: u32,
    pub session_id: [u8; 32],
    pub client_random_len: u32,
    pub client_random: [u8; 32],
}

#[cfg(target_os = "android")]
extern "C" {
    fn mindone_xcap_tls_exchange(
        req: *const MindoneTlsRequest,
        resp: *mut MindoneTlsResponse,
    ) -> libc::c_int;
}

#[cfg(target_os = "android")]
#[derive(Debug, Clone)]
pub struct BoringSslHttpClient {
    plain: PlainTcpHttpClient,
    max_body_len: usize,
}

#[cfg(target_os = "android")]
impl Default for BoringSslHttpClient {
    fn default() -> Self {
        Self {
            plain: PlainTcpHttpClient::default(),
            max_body_len: XCAP_BUF_HTTP_BODY_SIZE,
        }
    }
}

#[cfg(target_os = "android")]
impl TlsHttpClient for BoringSslHttpClient {
    fn execute(&mut self, req: &XcapHttpRequest) -> Result<HttpExchangeOutput, HttpError> {
        let url = ParsedUrl::parse(&req.url)?;
        if url.scheme == HttpScheme::Http {
            return self.plain.execute_plain_http(&url, req);
        }

        let req_bytes =
            build_http_request(&url, req.method, &req.headers, &req.body, req.enable_gzip)?;
        let c_host =
            CString::new(url.host.as_str()).map_err(|_| HttpError::InvalidUrl("nul in host"))?;
        let mut raw_resp = vec![0u8; MAX_RAW_HTTP_RESPONSE_BYTES];

        let ffi_req = MindoneTlsRequest {
            host: c_host.as_ptr(),
            port: url.port,
            netid: req.netinfo.netid,
            timeout_ms: if req.timeout_ms == 0 {
                DEFAULT_TIMEOUT_MS
            } else {
                req.timeout_ms
            },
            ip_select: req.connection_ipv4v6_select,
            always_trust: u8::from(req.always_trust),
            is_gba: u8::from(req.http_type == XcapHttpType::GbaBsf),
            request_buf: req_bytes.as_ptr(),
            request_len: req_bytes.len(),
        };

        let mut ffi_resp = MindoneTlsResponse {
            response_buf: raw_resp.as_mut_ptr(),
            response_cap: raw_resp.len(),
            response_len: 0,
            error_code: 0,
            tls_cipher_id: 0,
            master_key_len: 0,
            master_key: [0u8; 48],
            session_id_len: 0,
            session_id: [0u8; 32],
            client_random_len: 0,
            client_random: [0u8; 32],
        };

        let rc = unsafe { mindone_xcap_tls_exchange(&raw const ffi_req, &raw mut ffi_resp) };
        if rc != 0 || ffi_resp.error_code != 0 {
            for b in &mut ffi_resp.master_key {
                unsafe {
                    std::ptr::write_volatile(b, 0);
                }
            }
            let code = if ffi_resp.error_code != 0 {
                ffi_resp.error_code
            } else {
                rc as u32
            };
            return Err(HttpError::TlsFailed(code));
        }

        let resp_slice = &raw_resp[..ffi_resp.response_len.min(raw_resp.len())];
        let parsed = match parse_http_response(resp_slice, self.max_body_len) {
            Ok(p) => p,
            Err(e) => {
                for b in &mut ffi_resp.master_key {
                    unsafe {
                        std::ptr::write_volatile(b, 0);
                    }
                }
                return Err(e);
            }
        };
        let headers = truncate_headers_for_wire(parsed.headers, XCAP_BUF_HTTP_HDR_SIZE - 1);

        let mk_len = (ffi_resp.master_key_len as usize).min(ffi_resp.master_key.len());
        let sid_len = (ffi_resp.session_id_len as usize).min(ffi_resp.session_id.len());
        let cr_len = (ffi_resp.client_random_len as usize).min(ffi_resp.client_random.len());
        let master_key = ffi_resp.master_key[..mk_len].to_vec();
        for b in &mut ffi_resp.master_key {
            unsafe {
                std::ptr::write_volatile(b, 0);
            }
        }

        Ok(HttpExchangeOutput {
            status_code: parsed.status_code,
            content_type: parsed.content_type,
            headers,
            body: parsed.body,
            tls: TlsSessionMeta {
                tls_cipher_id: ffi_resp.tls_cipher_id,
                master_key,
                session_id: ffi_resp.session_id[..sid_len].to_vec(),
                client_random: ffi_resp.client_random[..cr_len].to_vec(),
            },
        })
    }
}
