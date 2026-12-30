/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * The part of the Amlogic decoder driver's user interface that mpv uses.
 *
 * Written from the driver's interface headers uapi/amlogic/amvdec_ioc.h and
 * uapi/amlogic/amvideo.h (GPL-2.0 WITH Linux-syscall-note), and from the
 * command numbers in linux/amlogic/media/utils/amstream.h (GPL-2.0+ OR MIT).
 * The numbers, sizes and offsets are the kernel's and must not be changed.
 */

#pragma once

#include <stdint.h>
#include <sys/ioctl.h>

// Codecs, for AML_SET_VFORMAT.
enum aml_vformat {
    AML_VFORMAT_MPEG12  = 0,
    AML_VFORMAT_MPEG4   = 1,
    AML_VFORMAT_H264    = 2,
    AML_VFORMAT_VC1     = 6,
    AML_VFORMAT_HEVC    = 11,
    AML_VFORMAT_VP9     = 14,
    AML_VFORMAT_AV1     = 16,
};

// Kinds of a codec, for struct aml_sysinfo.
enum aml_dec_format {
    AML_DEC_FORMAT_UNKNOWN  = 0,
    AML_DEC_FORMAT_WVC1     = 11,   // VC-1, advanced profile
};

// Where decoded pictures go, for AML_SET_FRAME_BASE_PATH.
enum aml_frame_path {
    AML_PATH_AMLVIDEO_AMVIDEO   = 1,    // through /dev/video10, deinterlaced
    AML_PATH_AMLVIDEO_FENCE     = 13,   // the same without the deinterlacer
};

// Commands for AML_IOC_SET.
enum aml_set_cmd {
    AML_SET_VFORMAT             = 0x105,    // enum aml_vformat
    AML_SET_TSTAMP_US64         = 0x10F,    // time of the next picture, in us
    AML_PORT_INIT               = 0x111,    // start decoding
    AML_SET_FRAME_BASE_PATH     = 0x174,    // enum aml_frame_path
    AML_SET_EOS                 = 0x175,    // no more data follows
};

// Commands for AML_IOC_GET_EX.
enum aml_get_ex_cmd {
    AML_GET_EX_VB_STATUS        = 0x900,    // struct aml_buf_status
    AML_GET_EX_VDECSTAT         = 0x902,    // struct aml_vdec_status
};

struct aml_parm {
    union {
        uint32_t data_32;
        uint64_t data_64;
        char data[8];
    };
    uint32_t cmd;
    char reserved[4];
};

// How full the input buffer is, in bytes.
struct aml_buf_status {
    int size;
    int data_len;
    int free_len;
    unsigned int read_pointer;
    unsigned int write_pointer;
};

struct aml_vdec_status {
    unsigned int width;
    unsigned int height;
    unsigned int fps;
    unsigned int error_count;
    unsigned int status;
    int aspect_ratio;
    int32_t sar_width, sar_height;
    int32_t dar_width, dar_height;
    uint64_t arg;
    unsigned int size;
    char reserved[60];
};

struct aml_parm_ex {
    union {
        struct aml_buf_status status;
        struct aml_vdec_status vstatus;
    };
    uint32_t cmd;
    char reserved[4];
};

// Size and rate of the video, for AML_IOC_SYSINFO.
struct aml_sysinfo {
    unsigned int format;        // enum aml_dec_format
    unsigned int width;
    unsigned int height;
    unsigned int rate;          // duration of a picture, in 1/96000 s
    unsigned int extra;
    unsigned int status;
    unsigned int ratio;
    void *param;
    unsigned long long ratio64;
};

#define AML_IOC_SYSINFO _IOW('S', 0x0a, int)    // takes a struct aml_sysinfo
#define AML_IOC_SET     _IOW('S', 0xc2, struct aml_parm)
#define AML_IOC_GET_EX  _IOWR('S', 0xc3, struct aml_parm_ex)

// For /dev/video10: how many pictures are out, taken and not given back.
#define AML_IOC_GET_VFQ _IOR('V', 0x01, int)
