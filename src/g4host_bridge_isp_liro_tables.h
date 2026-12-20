/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * ZV-E10 FW 2.03 stock ISP tables and 6500K dynamic chroma reference constants
 * adapted from nolan2628/ZVE10-Plugin (GPL-3.0).
 */
#ifndef G4HOST_BRIDGE_ISP_LIRO_TABLES_H
#define G4HOST_BRIDGE_ISP_LIRO_TABLES_H

/*
 * 自动生成文件 — 由 tools/extract_zve10_color_map.py 基于本机 av-cam.bin 净室提取。
 * 请勿手工编辑；固件更新后请重新运行提取脚本校验。
 */

#include <stdint.h>

#define ZVP_COLOR_FW_BASE           0x635C6000U
#define ZVP_COLOR_FW_SIZE           17289388U
#define ZVP_COLOR_FW_GOT_BASE       0x64638120U
#define ZVP_COLOR_FW_SHA256         "bc6cba98c1ce5ef9c7692b9701ed855c25958d285a646ef90dc3fdf398f5c4fa"

#define ZVP_COLOR_VTABLE_A_VA       0x645F0864U
#define ZVP_COLOR_VTABLE_B_VA       0x645F0884U
#define ZVP_COLOR_EC_DIR_VA         0x645F5C28U

#define ZVP_COLOR_CAP_ACTIVE_SLOTS  7U
#define ZVP_COLOR_LIVE_ACTIVE_SLOTS 17U
#define ZVP_COLOR_LIVE_UNIQUE_FNS   11U
#define ZVP_COLOR_EC_DIR_SLOTS      72U
#define ZVP_COLOR_EC_REC_WORDS      109U
#define ZVP_COLOR_LUT3D_ENTRIES     405U

/* VTable A (CC_Cap) 7 个活跃槽位 */
static const uint8_t g_zvp_stock_cap_slot_idx[ZVP_COLOR_CAP_ACTIVE_SLOTS] = {
    0, 1, 2, 3, 5, 6, 7,
};

static const uint32_t g_zvp_stock_cap_slot_vas[ZVP_COLOR_CAP_ACTIVE_SLOTS] = {
    0x645F0864U, 0x645F0868U, 0x645F086CU, 0x645F0870U,
    0x645F0878U, 0x645F087CU, 0x645F0880U,
};

static const uint32_t g_zvp_stock_cap_orig_fn[ZVP_COLOR_CAP_ACTIVE_SLOTS] = {
    0x63B2D70DU, 0x63DF093BU, 0x63DF09B9U, 0x63DF099BU,
    0x63DF08E9U, 0x63DF0871U, 0x63DF084FU,
};

/* VTable B (CC_MonLV) 17 个活跃槽位（映射到 11 个唯一原函数） */
static const uint8_t g_zvp_stock_live_slot_idx[ZVP_COLOR_LIVE_ACTIVE_SLOTS] = {
    1, 2, 3, 4, 5, 6, 7, 8,
    9, 10, 11, 16, 17, 18, 19, 21,
    22,
};

static const uint32_t g_zvp_stock_live_slot_vas[ZVP_COLOR_LIVE_ACTIVE_SLOTS] = {
    0x645F0888U, 0x645F088CU, 0x645F0890U, 0x645F0894U,
    0x645F0898U, 0x645F089CU, 0x645F08A0U, 0x645F08A4U,
    0x645F08A8U, 0x645F08ACU, 0x645F08B0U, 0x645F08C4U,
    0x645F08C8U, 0x645F08CCU, 0x645F08D0U, 0x645F08D8U,
    0x645F08DCU,
};

static const uint32_t g_zvp_stock_live_slot_orig_fn[ZVP_COLOR_LIVE_ACTIVE_SLOTS] = {
    0x63DF11B9U, 0x63DF1165U, 0x63DF1111U, 0x63DF10A9U,
    0x63DF10A9U, 0x63B2EB0DU, 0x63DF10A9U, 0x63B2EA81U,
    0x63B2EA81U, 0x63B2E9EDU, 0x63B2E94DU, 0x63DF1069U,
    0x63B2E895U, 0x63B2E9EDU, 0x63DF1111U, 0x63DF10A9U,
    0x63DF1033U,
};

static const uint8_t g_zvp_stock_live_slot_hook_idx[ZVP_COLOR_LIVE_ACTIVE_SLOTS] = {
    10, 0, 1, 2, 2, 3, 2, 4,
    4, 5, 6, 7, 8, 5, 1, 2,
    9,
};

static const uint32_t g_zvp_stock_live_unique_orig[ZVP_COLOR_LIVE_UNIQUE_FNS] = {
    0x63DF1165U, 0x63DF1111U, 0x63DF10A9U, 0x63B2EB0DU,
    0x63B2EA81U, 0x63B2E9EDU, 0x63B2E94DU, 0x63DF1069U,
    0x63B2E895U, 0x63DF1033U, 0x63DF11B9U,
};

/* CC 原厂 Q10 单位 3x3 色彩矩阵 (0x63ED59FA) */
static const int16_t g_zvp_stock_identity_mat3x3[9] = {
    1024, 0, 0, 0, 1024, 0, 0, 0, 1024,
};

/* CC 3D LUT 5x9x9=405 项硬件置换表 (0x63ED54FE) */
static const uint16_t g_zvp_stock_lut3d_perm[ZVP_COLOR_LUT3D_ENTRIES] = {
      0,  75,   1,  76,   2,  77,   3,  78,   4, 135, 195, 136,
    196, 137, 197, 138, 198, 139,   5,  79,   6,  80,   7,  81,
      8,  82,   9, 140, 199, 141, 200, 142, 201, 143, 202, 144,
     10,  83,  11,  84,  12,  85,  13,  86,  14, 145, 203, 146,
    204, 147, 205, 148, 206, 149,  15,  87,  16,  88,  17,  89,
     18,  90,  19, 150, 207, 151, 208, 152, 209, 153, 210, 154,
     20,  91,  21,  92,  22,  93,  23,  94,  24, 243, 293, 244,
    294, 245, 295, 246, 296, 247, 333, 373, 334, 374, 335, 375,
    336, 376, 337, 248, 297, 249, 298, 250, 299, 251, 300, 252,
    338, 377, 339, 378, 340, 379, 341, 380, 342, 253, 301, 254,
    302, 255, 303, 256, 304, 257, 343, 381, 344, 382, 345, 383,
    346, 384, 347, 258, 305, 259, 306, 260, 307, 261, 308, 262,
    348, 385, 349, 386, 350, 387, 351, 388, 352, 263, 309, 264,
    310, 265, 311, 266, 312, 267,  25,  95,  26,  96,  27,  97,
     28,  98,  29, 155, 211, 156, 212, 157, 213, 158, 214, 159,
     30,  99,  31, 100,  32, 101,  33, 102,  34, 160, 215, 161,
    216, 162, 217, 163, 218, 164,  35, 103,  36, 104,  37, 105,
     38, 106,  39, 165, 219, 166, 220, 167, 221, 168, 222, 169,
     40, 107,  41, 108,  42, 109,  43, 110,  44, 170, 223, 171,
    224, 172, 225, 173, 226, 174,  45, 111,  46, 112,  47, 113,
     48, 114,  49, 268, 313, 269, 314, 270, 315, 271, 316, 272,
    353, 389, 354, 390, 355, 391, 356, 392, 357, 273, 317, 274,
    318, 275, 319, 276, 320, 277, 358, 393, 359, 394, 360, 395,
    361, 396, 362, 278, 321, 279, 322, 280, 323, 281, 324, 282,
    363, 397, 364, 398, 365, 399, 366, 400, 367, 283, 325, 284,
    326, 285, 327, 286, 328, 287, 368, 401, 369, 402, 370, 403,
    371, 404, 372, 288, 329, 289, 330, 290, 331, 291, 332, 292,
     50, 115,  51, 116,  52, 117,  53, 118,  54, 175, 227, 176,
    228, 177, 229, 178, 230, 179,  55, 119,  56, 120,  57, 121,
     58, 122,  59, 180, 231, 181, 232, 182, 233, 183, 234, 184,
     60, 123,  61, 124,  62, 125,  63, 126,  64, 185, 235, 186,
    236, 187, 237, 188, 238, 189,  65, 127,  66, 128,  67, 129,
     68, 130,  69, 190, 239, 191, 240, 192, 241, 193, 242, 194,
     70, 131,  71, 132,  72, 133,  73, 134,  74,
};

/* CC 3D LUT Y 轴 (5 节点) 与 Cb/Cr 轴 (9 节点) */
static const int16_t g_zvp_stock_lut3d_y_axis[5] = {
    0, 64, 128, 192, 256,
};

static const int16_t g_zvp_stock_lut3d_c_axis[9] = {
    -128, -96, -64, -32, 0, 32, 64, 96, 128,
};

/* EC_Gamma 9 段起始节点表与段宽表 */
static const uint16_t g_zvp_stock_ec_seg_start[9] = {
    0, 32, 64, 128, 256, 512, 1024, 2048, 4096,
};

static const uint16_t g_zvp_stock_ec_seg_width[9] = {
    32, 32, 64, 128, 256, 512, 1024, 2048, 4096,
};

/* EC_Gamma 36x2=72 项目录表原厂指针 (0x645F5C28) */
static const uint32_t g_zvp_stock_ec_dir_orig[ZVP_COLOR_EC_DIR_SLOTS] = {
    0x63EAB400U, 0x63EAB24CU, 0x63EA8604U, 0x63EAA144U,
    0x00000000U, 0x00000000U, 0x63EA7D80U, 0x63EA829CU,
    0x63EAB5B4U, 0x63EA896CU, 0x63EA93A4U, 0x63EA7BCCU,
    0x63EAA2F8U, 0x63EA80E8U, 0x63EA91F0U, 0x63EA9A74U,
    0x63EAA9C8U, 0x63EAAD30U, 0x00000000U, 0x00000000U,
    0x00000000U, 0x63EA9C28U, 0x00000000U, 0x63EA8E88U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x63EAB098U,
    0x00000000U, 0x63EA8B20U, 0x00000000U, 0x63EA87B8U,
    0x00000000U, 0x63EA9F90U, 0x00000000U, 0x63EA9558U,
    0x00000000U, 0x63EA98C0U, 0x00000000U, 0x00000000U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x00000000U,
    0x00000000U, 0x63EAA814U, 0x00000000U, 0x00000000U,
    0x00000000U, 0x63EA7F34U, 0x00000000U, 0x63EA9DDCU,
    0x00000000U, 0x63EA8450U, 0x00000000U, 0x63EAA4ACU,
    0x00000000U, 0x63EA970CU, 0x00000000U, 0x63EAA660U,
    0x00000000U, 0x00000000U, 0x00000000U, 0x63EA7A18U,
    0x00000000U, 0x63EAAB7CU, 0x00000000U, 0x63EA8CD4U,
    0x00000000U, 0x63EAAEE4U, 0x00000000U, 0x63EA903CU,
};

/* Standard 默认 EC_Gamma 记录: sub=0 (0x63EAB400) */
static const uint32_t g_zvp_stock_ec_gamma_sub0[ZVP_COLOR_EC_REC_WORDS] = {
      483U,   969U,  1458U,  1950U,  2445U,  2942U,  3442U,  3942U,
     4444U,  4946U,  5449U,  5952U,  6455U,  6956U,  7457U,  7956U,
     8452U,  8946U,  9437U,  9924U, 10408U, 10887U, 11361U, 11831U,
    12294U, 12752U, 13204U, 13649U, 14088U, 14520U, 14945U, 15361U,
    16176U, 16967U, 17738U, 18488U, 19220U, 19934U, 20632U, 21314U,
    21982U, 22636U, 23277U, 23905U, 24522U, 25127U, 25721U, 26303U,
    27423U, 28478U, 29480U, 30436U, 31353U, 32236U, 33091U, 33920U,
    34725U, 35507U, 36264U, 36996U, 37701U, 38380U, 39035U, 39682U,
    40925U, 42093U, 43192U, 44225U, 45196U, 46105U, 46954U, 47741U,
    48470U, 49138U, 49766U, 50368U, 50947U, 51501U, 52028U, 52534U,
    54463U, 56128U, 57733U, 59322U, 60816U, 62381U, 63886U, 65500U,
    65500U, 65500U, 65500U, 65500U, 65500U, 65500U, 65500U, 65500U,
        2U,     2U,     3U,     4U,     4U,     4U,     4U,     3U,
        3U,    12U,     0U,     1U,     1U,
};

/* Standard 默认 EC_Gamma 记录: sub=1 (0x63EAB24C) */
static const uint32_t g_zvp_stock_ec_gamma_sub1[ZVP_COLOR_EC_REC_WORDS] = {
      933U,  1938U,  2988U,  4060U,  5137U,  6204U,  7251U,  8270U,
     9258U, 10212U, 11131U, 12017U, 12869U, 13693U, 14491U, 15266U,
    16023U, 16765U, 17494U, 18215U, 18930U, 19640U, 20346U, 21049U,
    21748U, 22443U, 23133U, 23815U, 24486U, 25145U, 25787U, 26403U,
    27577U, 28671U, 29690U, 30639U, 31529U, 32371U, 33176U, 33952U,
    34708U, 35450U, 36182U, 36906U, 37619U, 38321U, 39007U, 39675U,
    40935U, 42101U, 43193U, 44219U, 45183U, 46092U, 46946U, 47747U,
    48497U, 49198U, 49850U, 50457U, 51023U, 51555U, 52064U, 52565U,
    54394U, 56110U, 57471U, 58492U, 59427U, 60260U, 60973U, 61486U,
    62222U, 62817U, 63327U, 63774U, 64192U, 64603U, 65028U, 65500U,
    65500U, 65500U, 65500U, 65500U, 65500U, 65500U, 65500U, 65500U,
    65500U, 65500U, 65500U, 65500U, 65500U, 65500U, 65500U, 65500U,
        2U,     2U,     3U,     4U,     4U,     4U,     3U,     3U,
        4U,    12U,     0U,     0U,     1U,
};


/* ZV-E10 原厂 Standard 6500K 8-Coef 与 24-Coef 动态色度温漂基准 (nolan2628/ZVE10-Plugin src/zvp_lut.c) */
static const int16_t k_g4liro_stock_coef8_6500k[8] = {
    -30, -45, -107, 11, 95, 90, 141, 89,
};

static const int16_t k_g4liro_st_chroma_d1[8] = {
    -20, 21, -33, 26, 1, -22, -5, -3,
};

static const int16_t k_g4liro_st_chroma_d2[8] = {
    -34, 22, -11, -18, 20, -33, 6, -11,
};

static const int16_t k_g4liro_st_dyn_ref_6500k[8] = {
    -59, -5, -76, 2, 129, 99, 121, 124,
};

static const int16_t k_g4liro_st_corr_6500k[8] = {
    -32, -32, -32, -32, 128, 128, 128, 128,
};

#endif /* G4HOST_BRIDGE_ISP_LIRO_TABLES_H */
