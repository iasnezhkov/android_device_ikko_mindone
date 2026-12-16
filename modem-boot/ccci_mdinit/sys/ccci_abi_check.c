// SPDX-FileCopyrightText: 2026 The LineageOS Project
// SPDX-License-Identifier: Apache-2.0

#include <stddef.h>
#include <stdint.h>
#include <linux/ioctl.h>

struct ccci_header {
    uint32_t data[2];
    uint16_t channel;
    uint16_t seq_assert;
    uint32_t reserved;
};

struct ccci_ccb_config {
    uint32_t user_id;
    uint8_t core_id;
    uint32_t dl_page_size;
    uint32_t ul_page_size;
    uint32_t dl_buff_size;
    uint32_t ul_buff_size;
};

struct ccb_ctrl_info {
    uint32_t user_id;
    uint32_t ctrl_offset;
    uint32_t ctrl_addr;
    uint32_t ctrl_length;
};

struct otp_ctl {
    uint32_t q_length;
    uint32_t offset;
    uint32_t length;
    uint8_t *buffer_ptr;
    uint32_t status;
};

struct ccci_fs_cmpt_read_wire {
    uint32_t opid_map;
    uint32_t ret_bitmap;
    int32_t ret_errno;
    uint32_t flag;
    uint32_t file_size;
    int32_t offset;
    int32_t whence;
    uint32_t buf_ptr_32;
    uint32_t length;
    uint32_t act_read;
};

struct ccci_fs_cmpt_write_wire {
    uint32_t opid_map;
    uint32_t ret_bitmap;
    int32_t ret_errno;
    uint32_t flag;
    int32_t offset;
    int32_t whence;
    uint32_t buf_ptr_32;
    uint32_t length;
    int32_t file_handle;
};

struct ccci_fs_dos_dir_entry {
    uint8_t filename[8];
    uint8_t extension[3];
    uint8_t attributes;
    uint8_t nt_reserved;
    uint8_t create_time_tenth;
    uint16_t create_time;
    uint16_t create_date;
    uint16_t last_access_date;
    uint16_t first_cluster_hi;
    uint16_t modify_time;
    uint16_t modify_date;
    uint16_t first_cluster_lo;
    uint32_t file_size;
    uint8_t reserved[20];
};

struct ccci_fs_file_detail {
    int64_t st_mtime_sec;
    int64_t st_atime_sec;
    int64_t st_ctime_sec;
};

struct ccci_fs_disk_info {
    uint8_t raw[84];
};

_Static_assert(sizeof(struct ccci_header) == 16U, "ccci_header size");
_Static_assert(offsetof(struct ccci_header, data) == 0U, "ccci_header.data");
_Static_assert(offsetof(struct ccci_header, channel) == 8U, "ccci_header.channel");
_Static_assert(offsetof(struct ccci_header, reserved) == 12U, "ccci_header.reserved");

_Static_assert(sizeof(struct ccci_ccb_config) == 24U, "ccci_ccb_config size");
_Static_assert(offsetof(struct ccci_ccb_config, dl_page_size) == 8U, "ccci_ccb_config.dl_page_size");

_Static_assert(sizeof(struct ccb_ctrl_info) == 16U, "ccb_ctrl_info size");

_Static_assert(sizeof(struct otp_ctl) == 32U, "otp_ctl LP64 size");
_Static_assert(offsetof(struct otp_ctl, q_length) == 0U, "otp_ctl.q_length");
_Static_assert(offsetof(struct otp_ctl, offset) == 4U, "otp_ctl.offset");
_Static_assert(offsetof(struct otp_ctl, length) == 8U, "otp_ctl.length");
_Static_assert(offsetof(struct otp_ctl, buffer_ptr) == 16U, "otp_ctl.buffer_ptr");
_Static_assert(offsetof(struct otp_ctl, status) == 24U, "otp_ctl.status");

_Static_assert(sizeof(struct ccci_fs_cmpt_read_wire) == 40U, "cmpt_read_wire size");
_Static_assert(offsetof(struct ccci_fs_cmpt_read_wire, flag) == 12U, "cmpt_read_wire.flag");
_Static_assert(offsetof(struct ccci_fs_cmpt_read_wire, offset) == 20U, "cmpt_read_wire.offset");
_Static_assert(offsetof(struct ccci_fs_cmpt_read_wire, length) == 32U, "cmpt_read_wire.length");
_Static_assert(offsetof(struct ccci_fs_cmpt_read_wire, act_read) == 36U, "cmpt_read_wire.act_read");

_Static_assert(sizeof(struct ccci_fs_cmpt_write_wire) == 36U, "cmpt_write_wire size");
_Static_assert(offsetof(struct ccci_fs_cmpt_write_wire, flag) == 12U, "cmpt_write_wire.flag");
_Static_assert(offsetof(struct ccci_fs_cmpt_write_wire, offset) == 16U, "cmpt_write_wire.offset");
_Static_assert(offsetof(struct ccci_fs_cmpt_write_wire, length) == 28U, "cmpt_write_wire.length");
_Static_assert(offsetof(struct ccci_fs_cmpt_write_wire, file_handle) == 32U, "cmpt_write_wire.file_handle");

_Static_assert(sizeof(struct ccci_fs_dos_dir_entry) == 52U, "dos_dir_entry size");
_Static_assert(offsetof(struct ccci_fs_dos_dir_entry, attributes) == 11U, "dos_dir_entry.attributes");
_Static_assert(offsetof(struct ccci_fs_dos_dir_entry, file_size) == 28U, "dos_dir_entry.file_size");

_Static_assert(sizeof(struct ccci_fs_file_detail) == 24U, "file_detail size");
_Static_assert(sizeof(struct ccci_fs_disk_info) == 84U, "disk_info size");

_Static_assert((uint32_t)_IO('C', 0) == 0x00004300U, "CCCI_IOC_MD_RESET");
_Static_assert((uint32_t)_IOR('C', 1, unsigned int) == 0x80044301U, "CCCI_IOC_GET_MD_STATE");
_Static_assert((uint32_t)_IO('C', 4) == 0x00004304U, "CCCI_IOC_FORCE_MD_ASSERT");
_Static_assert((uint32_t)_IO('C', 6) == 0x00004306U, "CCCI_IOC_DO_MD_RST");
_Static_assert((uint32_t)_IO('C', 7) == 0x00004307U, "CCCI_IOC_SEND_RUNTIME_DATA");
_Static_assert((uint32_t)_IOR('C', 8, unsigned int) == 0x80044308U, "CCCI_IOC_GET_MD_INFO");
_Static_assert((uint32_t)_IOR('C', 9, unsigned int) == 0x80044309U, "CCCI_IOC_GET_MD_EX_TYPE");
_Static_assert((uint32_t)_IO('C', 10) == 0x0000430AU, "CCCI_IOC_SEND_STOP_MD_REQUEST");
_Static_assert((uint32_t)_IO('C', 11) == 0x0000430BU, "CCCI_IOC_SEND_START_MD_REQUEST");
_Static_assert((uint32_t)_IO('C', 12) == 0x0000430CU, "CCCI_IOC_DO_STOP_MD");
_Static_assert((uint32_t)_IO('C', 13) == 0x0000430DU, "CCCI_IOC_DO_START_MD");
_Static_assert((uint32_t)_IO('C', 14) == 0x0000430EU, "CCCI_IOC_ENTER_DEEP_FLIGHT");
_Static_assert((uint32_t)_IO('C', 15) == 0x0000430FU, "CCCI_IOC_LEAVE_DEEP_FLIGHT");
_Static_assert((uint32_t)_IO('C', 21) == 0x00004315U, "CCCI_IOC_SEND_BATTERY_INFO");
_Static_assert((uint32_t)_IO('C', 25) == 0x00004319U, "CCCI_IOC_RELOAD_MD_TYPE");
_Static_assert((uint32_t)_IOW('C', 29, unsigned int) == 0x4004431DU, "CCCI_IOC_SET_MD_IMG_EXIST");
_Static_assert((uint32_t)_IOR('C', 30, unsigned int) == 0x8004431EU, "CCCI_IOC_GET_MD_IMG_EXIST");
_Static_assert((uint32_t)_IOR('C', 31, unsigned int) == 0x8004431FU, "CCCI_IOC_GET_MD_TYPE");
_Static_assert((uint32_t)_IOW('C', 32, unsigned int) == 0x40044320U, "CCCI_IOC_STORE_MD_TYPE");
_Static_assert((uint32_t)_IOR('C', 33, unsigned int) == 0x80044321U, "CCCI_IOC_GET_MD_TYPE_SAVING");
_Static_assert((uint32_t)_IOR('C', 34, unsigned int) == 0x80044322U, "CCCI_IOC_GET_EXT_MD_POST_FIX");
_Static_assert((uint32_t)_IOW('C', 36, unsigned int) == 0x40044324U, "CCCI_IOC_AP_ENG_BUILD");
_Static_assert((uint32_t)_IOW('C', 39, unsigned int) == 0x40044327U, "CCCI_IOC_GET_CFG_SETTING");
_Static_assert((uint32_t)_IO('C', 45) == 0x0000432DU, "CCCI_IOC_RESET_MD1_MD3_PCCIF");
_Static_assert((uint32_t)_IOW('C', 46, unsigned int) == 0x4004432EU, "CCCI_IOC_SIM_LOCK_RANDOM_PATTERN");
_Static_assert((uint32_t)_IOW('C', 47, unsigned int[16]) == 0x4040432FU, "CCCI_IOC_SET_BOOT_DATA");
_Static_assert((uint32_t)_IOR('C', 59, unsigned int) == 0x8004433BU, "CCCI_IOC_GET_MD_BOOT_MODE");
_Static_assert((uint32_t)_IOR('C', 61, unsigned int) == 0x8004433DU, "CCCI_IOC_CCB_CTRL_BASE");
_Static_assert((uint32_t)_IOR('C', 62, unsigned int) == 0x8004433EU, "CCCI_IOC_CCB_CTRL_LEN");
_Static_assert((uint32_t)_IOR('C', 63, unsigned int) == 0x8004433FU, "CCCI_IOC_GET_CCB_CONFIG_LENGTH");
_Static_assert((uint32_t)_IOWR('C', 64, struct ccci_ccb_config) == 0xC0184340U, "CCCI_IOC_GET_CCB_CONFIG");
_Static_assert((uint32_t)_IOR('C', 65, unsigned int) == 0x80044341U, "CCCI_IOC_CCB_CTRL_OFFSET");
_Static_assert((uint32_t)_IOWR('C', 71, struct ccb_ctrl_info) == 0xC0104347U, "CCCI_IOC_CCB_CTRL_INFO");

_Static_assert((uint32_t)_IO('P', 0) == 0x00005000U, "CCCI_IPC_RESET_RECV");
_Static_assert((uint32_t)_IO('P', 1) == 0x00005001U, "CCCI_IPC_RESET_SEND");
_Static_assert((uint32_t)_IO('P', 2) == 0x00005002U, "CCCI_IPC_WAIT_MD_READY");
_Static_assert((uint32_t)_IO('P', 4) == 0x00005004U, "CCCI_IPC_UPDATE_TIME");
_Static_assert((uint32_t)_IO('P', 5) == 0x00005005U, "CCCI_IPC_WAIT_TIME_UPDATE");
_Static_assert((uint32_t)_IO('P', 6) == 0x00005006U, "CCCI_IPC_UPDATE_TIMEZONE");

_Static_assert((uint32_t)_IOW('k', 1, unsigned int) == 0x40046B01U, "OTP_GET_LENGTH");
_Static_assert((uint32_t)_IOW('k', 2, unsigned int) == 0x40046B02U, "OTP_READ");
_Static_assert((uint32_t)_IOW('k', 5, unsigned int) == 0x40046B05U, "OTP_GET_STATUS");

uint32_t mindone_ccci_abi_sentinel(void) {
    return 0x43434349U;
}
