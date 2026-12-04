/*
 *  SPDX-License-Identifier: GPL-3.0-or-later
 *  Copyright (c) 2026 Kris SP2KMO
 *  Part of OpenX6100 (github.com/OpenX6100)
 *
 *  Xiegu X6100 LVGL GUI - FST4W: the (240,74) LDPC code and its CRC
 *
 *  Ported from WSJT-X lib/fst4 (get_crc24.f90, encode240_74.f90,
 *  decode240_74.f90, fastosd240_74.f90, ../platanh.f90; Copyright (C)
 *  2001-2024 Joseph H Taylor, Jr, K1JT, and the WSJT Development Group,
 *  GPL-3.0). Same algorithms, step for step; indices here are 0-based
 *  where WSJT-X counts from 1.
 */

#include "fst4w_ldpc.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define N FST4W_LDPC_N
#define K FST4W_LDPC_K
#define M (N - K)

/* LDPC (240,74) of FST4W: tables from WSJT-X lib/fst4/ldpc_240_74_parity.f90
 * and ldpc_240_74_generator.f90, unchanged. Indices are 1-based as there;
 * 0 pads a check with four bits. */

static const uint8_t Mn[240][3] = {
    { 84, 101, 144},
    { 10,  14, 138},
    { 87, 148, 166},
    {  1,  50,  67},
    {  2,  53,  74},
    {  3,  83, 113},
    {  4,  90, 121},
    {  5,  63, 128},
    {  6, 124, 138},
    {  8,  22, 108},
    { 11,  28, 159},
    { 12,  18, 142},
    { 13,  24, 145},
    { 15, 131, 149},
    { 16,  44,  93},
    { 17,  41,  47},
    { 19,  37, 129},
    { 20,  33,  94},
    { 21, 100, 154},
    { 23,  71, 141},
    { 25,  89,  95},
    { 26, 105, 153},
    { 27,  36,  58},
    { 29,  59, 166},
    { 30,  52, 126},
    { 31,  61,  77},
    { 32,  84, 111},
    { 34,  97, 155},
    { 38,  98, 127},
    { 39,  76, 143},
    { 40,  55,  92},
    { 42, 147, 158},
    { 43,  82, 148},
    { 45,  49, 109},
    { 46,  70,  86},
    { 48,  78, 139},
    { 51, 101, 104},
    { 54,  63,  96},
    { 56,  81, 125},
    { 57, 117, 164},
    { 60,  75, 107},
    { 39,  62, 132},
    { 64, 110, 118},
    { 24,  65, 146},
    { 66,  80, 134},
    { 68,  91, 114},
    { 69, 123, 162},
    { 72,  88, 152},
    { 79,  99, 130},
    { 85, 112, 124},
    { 99, 103, 157},
    {106, 115, 133},
    {116, 120, 140},
    {119, 161, 165},
    { 64, 122, 137},
    { 34,  89, 135},
    {136, 138, 163},
    { 93, 144, 159},
    { 35, 130, 150},
    { 62, 151, 164},
    {104, 153, 160},
    {  1, 106, 166},
    {  2, 132, 152},
    {  3,  11, 105},
    {  4,  18, 160},
    {  5,  53,  91},
    {  6, 109, 141},
    {  7, 111, 113},
    {  8,  54, 136},
    {  9,  61,  92},
    { 10,  40, 101},
    { 12,  30, 146},
    { 13,  37,  82},
    { 14,  29,  95},
    {  1,  47, 131},
    {  2,   8, 139},
    {  3,  58, 130},
    {  4,  96, 115},
    {  5, 119, 129},
    {  6,  60, 148},
    {  7,  95, 163},
    {  2,  35,  56},
    {  9,  67,  79},
    { 10,  75, 122},
    { 11,  17, 121},
    { 12, 137, 145},
    { 13,  36, 152},
    { 14,  15, 155},
    { 15, 134, 143},
    { 16, 106, 125},
    { 11, 106, 157},
    { 18,  99, 118},
    { 19,  50,  94},
    { 20, 126, 158},
    { 21,  41, 135},
    { 22,  24,  71},
    { 23,  42, 136},
    { 22, 109, 161},
    { 25,  39,  46},
    { 26,  45,  55},
    { 27,  77,  82},
    { 28,  73, 166},
    { 29,  69,  76},
    { 30, 108, 150},
    { 31,  91, 146},
    { 14,  32, 147},
    { 33,  35, 107},
    { 34, 103, 111},
    {  8,  94, 122},
    { 13,  70, 151},
    { 32,  37, 142},
    {  3,  38,  87},
    { 25,  51,  92},
    { 40,  57,  72},
    { 21, 108, 153},
    { 23,  26, 142},
    { 43,  44,  48},
    { 30,  43,  62},
    {  7,  45, 154},
    { 16,  46, 149},
    {  1,  53,  75},
    { 33,  44, 160},
    { 49,  86, 157},
    { 19,  80, 159},
    { 51, 116, 138},
    { 52,  92,  98},
    {  6,  12,  47},
    { 54,  83, 101},
    { 24,  55, 102},
    { 56,  63, 120},
    { 17,  57,  82},
    { 38, 154, 162},
    { 59,  74, 151},
    { 53, 144, 164},
    { 61,  85, 117},
    { 62,  66,  90},
    { 48, 113, 145},
    { 64,  65, 128},
    { 27,  29,  65},
    { 58,  63, 134},
    {  9,  74,  83},
    { 68, 109, 113},
    { 41,  61,  69},
    { 36,  60, 155},
    { 42,  64, 144},
    { 40,  90, 130},
    { 28, 110, 135},
    { 20,  59, 112},
    { 70, 110, 124},
    { 54,  76, 105},
    {  4,  77, 111},
    { 78, 104, 143},
    { 66,  67,  91},
    { 80,  81,  88},
    { 50, 101, 132},
    { 71,  97, 120},
    { 72, 131, 158},
    { 84, 133, 141},
    {  5,  85,  99},
    { 49,  89, 133},
    { 87, 132, 140},
    { 34,  88, 104},
    { 89, 105, 147},
    {  6,  76, 102},
    { 18,  31, 163},
    { 52,  96, 140},
    { 93, 102, 165},
    { 79, 104, 165},
    { 81, 100, 126},
    { 95, 121, 152},
    { 97, 123, 153},
    { 37,  98, 114},
    {  8,  91, 155},
    {100, 114, 160},
    {  2,  26,  28},
    { 93, 116, 150},
    { 68, 103, 166},
    { 78, 117, 125},
    { 86, 107, 127},
    {  4,  59, 136},
    {  9,  37,  97},
    {  7,  30,  75},
    { 80, 148, 153},
    { 73, 138, 164},
    { 10,  39, 103},
    { 39, 146, 156},
    { 48, 129, 136},
    {  5,  17,  51},
    {112, 149, 161},
    { 11,  24, 126},
    {  1,  70,  78},
    { 14, 113, 118},
    { 10, 119, 141},
    { 13,  33, 105},
    { 19,  57,  89},
    { 12,  25,  56},
    { 16,  18,  54},
    { 84, 124, 162},
    { 20,  41, 134},
    { 15,  45,  82},
    {115, 118, 123},
    {128, 139, 149},
    {127, 156, 159},
    { 21, 141, 152},
    { 23, 130, 156},
    {  3, 160, 164},
    { 22,  90, 110},
    { 35,  61, 109},
    { 31,  87, 158},
    { 42,  60, 106},
    {137, 140, 157},
    { 27, 114, 124},
    { 32,  62, 125},
    { 34,  38, 128},
    { 40, 123, 139},
    { 29,  66,  86},
    { 36,  52, 161},
    { 43,  63, 133},
    { 46,  73, 108},
    { 44, 135, 146},
    { 47, 115, 127},
    { 49,  74, 116},
    { 58, 102, 122},
    { 55,  85, 132},
    { 50,  65, 150},
    { 67, 145, 162},
    { 53,  71,  77},
    { 69,  88, 142},
    { 68,  72,  93},
    {  9,  64,  95},
    { 92,  94, 111},
    { 81,  83, 119},
    { 98, 143, 163},
    { 73,  79,  96},
    { 35, 129, 131},
    { 99, 100, 151},
    {  7, 112, 159},
    {117, 137, 156},
    {120, 147, 154},
    {107, 121, 165},
};

static const uint8_t Nm[166][5] = {
    {  4,  62,  75, 121, 191},
    {  5,  63,  76,  82, 175},
    {  6,  64,  77, 112, 206},
    {  7,  65,  78, 151, 180},
    {  8,  66,  79, 159, 188},
    {  9,  67,  80, 127, 164},
    { 68,  81, 119, 182, 237},
    { 10,  69,  76, 109, 173},
    { 70,  83, 141, 181, 230},
    {  2,  71,  84, 185, 193},
    { 11,  64,  85,  91, 190},
    { 12,  72,  86, 127, 196},
    { 13,  73,  87, 110, 194},
    {  2,  74,  88, 106, 192},
    { 14,  88,  89, 200,   0},
    { 15,  90, 120, 197,   0},
    { 16,  85, 131, 188,   0},
    { 12,  65,  92, 165, 197},
    { 17,  93, 124, 195,   0},
    { 18,  94, 148, 199,   0},
    { 19,  95, 115, 204,   0},
    { 10,  96,  98, 207,   0},
    { 20,  97, 116, 205,   0},
    { 13,  44,  96, 129, 190},
    { 21,  99, 113, 196,   0},
    { 22, 100, 116, 175,   0},
    { 23, 101, 139, 212,   0},
    { 11, 102, 147, 175,   0},
    { 24,  74, 103, 139, 216},
    { 25,  72, 104, 118, 182},
    { 26, 105, 165, 209,   0},
    { 27, 106, 111, 213,   0},
    { 18, 107, 122, 194,   0},
    { 28,  56, 108, 162, 214},
    { 59,  82, 107, 208, 235},
    { 23,  87, 144, 217,   0},
    { 17,  73, 111, 172, 181},
    { 29, 112, 132, 214,   0},
    { 30,  42,  99, 185, 186},
    { 31,  71, 114, 146, 215},
    { 16,  95, 143, 199,   0},
    { 32,  97, 145, 210,   0},
    { 33, 117, 118, 218,   0},
    { 15, 117, 122, 220,   0},
    { 34, 100, 119, 200,   0},
    { 35,  99, 120, 219,   0},
    { 16,  75, 127, 221,   0},
    { 36, 117, 137, 187,   0},
    { 34, 123, 160, 222,   0},
    {  4,  93, 155, 225,   0},
    { 37, 113, 125, 188,   0},
    { 25, 126, 166, 217,   0},
    {  5,  66, 121, 134, 227},
    { 38,  69, 128, 150, 197},
    { 31, 100, 129, 224,   0},
    { 39,  82, 130, 196,   0},
    { 40, 114, 131, 195,   0},
    { 23,  77, 140, 223,   0},
    { 24, 133, 148, 180,   0},
    { 41,  80, 144, 210,   0},
    { 26,  70, 135, 143, 208},
    { 42,  60, 118, 136, 213},
    {  8,  38, 130, 140, 218},
    { 43,  55, 138, 145, 230},
    { 44, 138, 139, 225,   0},
    { 45, 136, 153, 216,   0},
    {  4,  83, 153, 226,   0},
    { 46, 142, 177, 229,   0},
    { 47, 103, 143, 228,   0},
    { 35, 110, 149, 191,   0},
    { 20,  96, 156, 227,   0},
    { 48, 114, 157, 229,   0},
    {102, 184, 219, 234,   0},
    {  5, 133, 141, 222,   0},
    { 41,  84, 121, 182,   0},
    { 30, 103, 150, 164,   0},
    { 26, 101, 151, 227,   0},
    { 36, 152, 178, 191,   0},
    { 49,  83, 168, 234,   0},
    { 45, 124, 154, 183,   0},
    { 39, 154, 169, 232,   0},
    { 33,  73, 101, 131, 200},
    {  6, 128, 141, 232,   0},
    {  1,  27, 158, 198,   0},
    { 50, 135, 159, 224,   0},
    { 35, 123, 179, 216,   0},
    {  3, 112, 161, 209,   0},
    { 48, 154, 162, 228,   0},
    { 21,  56, 160, 163, 195},
    {  7, 136, 146, 207,   0},
    { 46,  66, 105, 153, 173},
    { 31,  70, 113, 126, 231},
    { 15,  58, 167, 176, 229},
    { 18,  93, 109, 231,   0},
    { 21,  74,  81, 170, 230},
    { 38,  78, 166, 234,   0},
    { 28, 156, 171, 181,   0},
    { 29, 126, 172, 233,   0},
    { 49,  51,  92, 159, 236},
    { 19, 169, 174, 236,   0},
    {  1,  37,  71, 128, 155},
    {129, 164, 167, 223,   0},
    { 51, 108, 177, 185,   0},
    { 37,  61, 152, 162, 168},
    { 22,  64, 150, 163, 194},
    { 52,  62,  90,  91, 210},
    { 41, 107, 179, 240,   0},
    { 10, 104, 115, 219,   0},
    { 34,  67,  98, 142, 208},
    { 43, 147, 149, 207,   0},
    { 27,  68, 108, 151, 231},
    { 50, 148, 189, 237,   0},
    {  6,  68, 137, 142, 192},
    { 46, 172, 174, 212,   0},
    { 52,  78, 201, 221,   0},
    { 53, 125, 176, 222,   0},
    { 40, 135, 178, 238,   0},
    { 43,  92, 192, 201,   0},
    { 54,  79, 193, 232,   0},
    { 53, 130, 156, 239,   0},
    {  7,  85, 170, 240,   0},
    { 55,  84, 109, 223,   0},
    { 47, 171, 201, 215,   0},
    {  9,  50, 149, 198, 212},
    { 39,  90, 178, 213,   0},
    { 25,  94, 169, 190,   0},
    { 29, 179, 203, 221,   0},
    {  8, 138, 202, 214,   0},
    { 17,  79, 187, 235,   0},
    { 49,  59,  77, 146, 205},
    { 14,  75, 157, 235,   0},
    { 42,  63, 155, 161, 224},
    { 52, 158, 160, 218,   0},
    { 45,  89, 140, 199,   0},
    { 56,  95, 147, 220,   0},
    { 57,  69,  97, 180, 187},
    { 55,  86, 211, 238,   0},
    {  2,   9,  57, 125, 184},
    { 36,  76, 202, 215,   0},
    { 53, 161, 166, 211,   0},
    { 20,  67, 158, 193, 204},
    { 12, 111, 116, 228,   0},
    { 30,  89, 152, 233,   0},
    {  1,  58, 134, 145,   0},
    { 13,  86, 137, 226,   0},
    { 44,  72, 105, 186, 220},
    { 32, 106, 163, 239,   0},
    {  3,  33,  80, 183,   0},
    { 14, 120, 189, 202,   0},
    { 59, 104, 176, 225,   0},
    { 60, 110, 133, 236,   0},
    { 48,  63,  87, 170, 204},
    { 22,  61, 115, 171, 183},
    { 19, 119, 132, 239,   0},
    { 28,  88, 144, 173,   0},
    {186, 203, 205, 238,   0},
    { 51,  91, 123, 211,   0},
    { 32,  94, 157, 209,   0},
    { 11,  58, 124, 203, 237},
    { 61,  65, 122, 174, 206},
    { 54,  98, 189, 217,   0},
    { 47, 132, 198, 226,   0},
    { 57,  81, 165, 233,   0},
    { 40,  60, 134, 184, 206},
    { 54, 167, 168, 240,   0},
    {  3,  24,  62, 102, 177},
};

static const uint8_t nrw[166] = {
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 4, 4, 4, 5, 4, 4,
    4, 4, 4, 5, 4, 4, 4, 4, 5, 5, 4, 4, 4, 5, 5, 4, 5, 4, 5, 5,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5, 5, 4, 4, 4, 4, 4, 4,
    5, 5, 5, 5, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 5, 4, 4, 4, 4, 4, 4, 5, 4, 5, 5, 5, 4, 5, 4, 4, 4, 5, 4,
    5, 4, 4, 5, 5, 5, 4, 4, 5, 4, 5, 4, 5, 4, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 5, 4, 4, 4, 4, 4, 5, 4, 5, 4, 4, 4, 5, 4, 5, 4, 4,
    5, 4, 4, 4, 4, 5, 4, 4, 4, 4, 4, 5, 5, 4, 4, 4, 4, 4, 5, 5,
    4, 4, 4, 5, 4, 5,
};

/* Generator: row i holds the 166 parity bits' dependence on the 74
 * message bits, 19 hex digits a row, the last one 2 bits. */
static const char *const gen_hex[166] = {
    "de8b3201e3c59f55a14", "2e06d352ebc5b74c4fc", "2e16d6cf5a725c3244c",
    "84f5587edca6d777de4", "e152b1e2b5965093ecc", "244b4828a2ccf2b5f58",
    "5fbbaade810e123c730", "6b7e92a99a918df3d44", "bbcec6a63ab757a7278",
    "f5f3f0b89a21ceccdb0", "a248c5f1ec2bc816290", "c84bbad839a5fe76d0c",
    "ad724129bbf4c7f4570", "91adb56e7623a2575cc", "cbe995bdf156df2c9e4",
    "92ff6ea492c08c150e0", "c4ddbe5a02f6a933384", "d2e9befc131dc483858",
    "68567543d1eebcb080c", "21fa61d559f9baf6abc", "911c4fbbafc72e3db28",
    "7c0b534af4b7d583d50", "12ce371b90ee9dfe72c", "15a604148872e251ec4",
    "3a3c9f3eb0e0f96edc0", "705919ffb636f96b390", "43daaaa8163d6bc2bd4",
    "96e11ea798b74b10e98", "811150609c9dee8230c", "be713f85ab34380f4b0",
    "5a02c4abaaccb8f24c4", "67bdebb8863d04768cc", "5a449cd90c3dbdfe844",
    "9c7a54d1c4ef7418b84", "cd82fefaaf9cd28cd8c", "ca47e847fabb0054a38",
    "f0b30cef6aab9e37f98", "d948d912fbcc1708710", "cce1a7b355053d98270",
    "4cf227c225a9063dd48", "2db92612e9ba1418e24", "3d215c04c762c3d6a28",
    "77de65500b5624ceb0c", "fd1a1df99ded2fb9d88", "2a19392c71438410fb8",
    "a9b486a9d26ed579754", "b698d244ac78d97a498", "3d7975b74d727a5e704",
    "38094225a2bce0e1940", "3d3e58fae40fac342b0", "7732e839a066e337714",
    "69356c082b7753a47b0", "3e868a55dc403a802ac", "a0157a14a6bf7fdbbcc",
    "1ab628e11a7ab4a7c44", "9da3a2247d7449052f4", "199a8a7b114816b97f4",
    "b1c5cde2542061704cc", "432fa8d3a153eafbdc8", "c4ece7e400d8a89c448",
    "316ecf74e4b983f007c", "6a14fa8e713bb5e8adc", "da4b957ded8374e3640",
    "0a804dba7c7e4533300", "52c342ed033f86580e0", "1667da8d6fcf4272470",
    "da2f7038d550fa88d8c", "685bcbab1d9dd2c2a44", "4c93008b3156b3636bc",
    "726998d6327ac797c3c", "44ece7e400d8a8dc448", "01f9add00dfe823a948",
    "dbb95f5ce9e371ad720", "fc746ee5c76827a8728", "b25408029506467f4b4",
    "9b5c9219e21126b7cf8", "39ae9f48ba9d1a24f04", "7de2699623eb507f938",
    "b9c6e903ee91dd32934", "397510d2c6cb5e81de8", "20157a14aebf7fdbbec",
    "067f76ea5817a465980", "9248f3cea0869feb994", "23cde2678004ebe5f80",
    "5b81fe6848f58e3cfa8", "a9099ace96bff092904", "4afa4b0802b33215438",
    "f4f740396b030360858", "fc613f77a35ee1163b8", "1a4dc27d7e8cc835ff4",
    "e9b056f153b39def7ec", "b62eb777a2f953c7efc", "388ae4de514b62d238c",
    "891529af40e85317160", "474f1afeb724dbd2ba8", "11d70880fd88fdd307c",
    "29f26a3acb76e6a517c", "df3e902ff9cadcf776c", "e3c42da8445965c09f0",
    "ce277a6aeccc316dc58", "4d7841fb71543abd9b8", "e63230d2d465fb44750",
    "b6e11fa798b74b14e98", "05f189d37c5616547b4", "ebdb51a81d1e883baa8",
    "bf5bc736663bcd53ae0", "2f8d1cc0936142c08fc", "436b22fc36d917b6928",
    "044b482822ccf2b5f58", "37b2e839a066e3b7714", "2a9b4b765c581f0c51c",
    "10a7d44cecf8e6628dc", "ad95f02df6d5502dd4c", "bbd34f8afd63deaf564",
    "cabddfeb01fce632788", "66b57babeedd6124114", "7813e0454fbd462be8c",
    "b6105ed6f01ea621d04", "9f68bbcec679d1c088c", "673da96e414fc7a0f40",
    "5568adb935e11084abc", "f6dd308de5e5c4f6fb0", "3b49e80d40ae596c7b4",
    "a3cde2478004ebe5f80", "dd8e4f309e919d5ed94", "5a4020d387757d7bc28",
    "64f9e02ae32362a255c", "630d5942d392334b0dc", "0bd7e9f4229b2dee210",
    "bca549a9467d3a2550c", "2fef7b1f578c5e28d04", "f35e0fdda1be4b3b35c",
    "69ed575e7cc537d2394", "7dfdcfbfd5ef3093680", "b3b2921af97f251d328",
    "5622d0fe90363522364", "fcd4fc7fa04a69d2ac4", "1119ea451502ed9ab34",
    "970ee777ec969a41754", "688d14f8afec76783dc", "4d0b8a1028578407420",
    "d3d2138d9fa268da3e8", "df1bdbff898e006394c", "8ac478a916bb0b77684",
    "93881997428e2c17a94", "4aa510e746245e90c08", "e00cb8543f85a5d58b8",
    "9100d8eb74031073044", "38710e4235bd1e4003c", "6aef311cac4c4dccfd4",
    "58430f577f51c36b3e0", "12082fa5d4268a95b4c", "7a7435a0aca071e64d0",
    "cd8250ebadc95de15b0", "debad40c852e99d64dc", "4e6caa5e7c86efef748",
    "a5d4cbb97e726e3c580", "7e3a0a2c73ef8553640", "b60bfc2fd2bd8f530dc",
    "32dbef097a5f84b0318", "4cc7c1cf434300be380", "896840945be8eabf7f0",
    "36c9b10ec694819a0a0", "349f46a799ef95a47c8", "9bdcd4ce2563e560b74",
    "b19fcd7111a335c52ec",
};

/* ---- CRC-24 ---------------------------------------------------------------- */

uint32_t fst4w_crc24(const uint8_t *mc, int len)
{
    static const uint8_t p[25] = {1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                  0, 1, 1, 0, 0, 1, 0, 1, 1, 0, 1, 1};
    uint8_t  r[25];
    uint32_t crc = 0;

    memcpy(r, mc, 25);
    for (int i = 0; i <= len - 25; i++) {
        uint8_t first;

        r[24] = mc[i + 24];
        if (r[0]) {
            for (int j = 0; j < 25; j++) r[j] ^= p[j];
        }
        first = r[0];               /* cshift(r,1) */
        memmove(r, r + 1, 24);
        r[24] = first;
    }
    for (int i = 0; i < 24; i++) crc = (crc << 1) | r[i];
    return crc;
}

void fst4w_add_crc(const uint8_t msg50[FST4W_MSG_BITS], uint8_t msg74[K])
{
    uint32_t crc;

    memset(msg74, 0, K);
    memcpy(msg74, msg50, FST4W_MSG_BITS);
    crc = fst4w_crc24(msg74, K);
    for (int i = 0; i < 24; i++) msg74[FST4W_MSG_BITS + i] = (crc >> (23 - i)) & 1;
}

/* ---- encoder --------------------------------------------------------------- */

static uint8_t gen_bits[M][K];          /* parity check i depends on message bit j */
static bool    gen_ready;

static void gen_init(void)
{
    if (gen_ready) return;
    for (int i = 0; i < M; i++) {
        for (int j = 0; j < 19; j++) {
            char c   = gen_hex[i][j];
            int  v   = c <= '9' ? c - '0' : c - 'a' + 10;
            int  max = j == 18 ? 2 : 4;

            for (int jj = 0; jj < max; jj++) gen_bits[i][j * 4 + jj] = (v >> (3 - jj)) & 1;
        }
    }
    gen_ready = true;
}

void fst4w_encode(const uint8_t msg74[K], uint8_t cw[N])
{
    gen_init();
    memcpy(cw, msg74, K);
    for (int i = 0; i < M; i++) {
        int sum = 0;

        for (int j = 0; j < K; j++) sum += msg74[j] & gen_bits[i][j];
        cw[K + i] = sum & 1;
    }
}

/* ---- ordered-statistics decoding (fastosd240_74) ----------------------------- */

static float osd_sort_key[N];

static int cmp_abs(const void *a, const void *b)
{
    int   ia = *(const int *)a, ib = *(const int *)b;
    float x = osd_sort_key[ia], y = osd_sort_key[ib];

    if (x < y) return -1;
    if (x > y) return 1;
    return ia - ib;
}

/* nextpat74: the next error pattern of the same order, iflag its lowest
 * set position, or -1 when there is none. */
static void nextpat(uint8_t *mi, int k, int iorder, int *iflag)
{
    int     ind = -1;
    uint8_t ms[K];

    for (int i = 0; i < k - 1; i++) {
        if (mi[i] == 0 && mi[i + 1] == 1) ind = i;
    }
    if (ind < 0) {
        *iflag = -1;
        return;
    }
    memset(ms, 0, (size_t)k);
    memcpy(ms, mi, (size_t)ind);
    ms[ind]     = 1;
    ms[ind + 1] = 0;
    if (ind + 2 < k) {              /* Fortran: ind+1 < k, 1-based */
        int nz = iorder;

        for (int i = 0; i < k; i++) nz -= ms[i];
        for (int i = k - nz; i < k; i++) ms[i] = 1;
    }
    memcpy(mi, ms, (size_t)k);
    for (int i = 0; i < k; i++) {
        if (mi[i]) {
            *iflag = i;
            break;
        }
    }
}

typedef struct {
    uint8_t gen[K][N];      /* generator rows for this keff */
    int     keff;
    uint8_t genmrb[K][N];
    uint8_t g2[N][K];
} osd_t;

static osd_t osd;

static void osd_gen(int k)
{
    if (osd.keff == k) return;
    for (int i = 0; i < k; i++) {
        uint8_t m74[K] = {0};

        m74[i] = 1;
        if (i < FST4W_MSG_BITS) {
            uint32_t crc = fst4w_crc24(m74, K);

            for (int j = 0; j < 24; j++) m74[FST4W_MSG_BITS + j] = (crc >> (23 - j)) & 1;
            for (int j = FST4W_MSG_BITS; j < k; j++) m74[j] = 0;
        }
        fst4w_encode(m74, osd.gen[i]);
    }
    osd.keff = k;
}

/* Returns the hard errors (> 0) with a good CRC, or <= 0. */
static int fastosd(const float llr[N], int k, int ndeep, uint8_t msg74[K], uint8_t cw[N])
{
    const int nswap = 20, np = 32;
    int       nhardmin = 0;

    osd_gen(k);

    for (int ibasis = 1; ibasis <= 2; ibasis++) {
        int     indx[N], indices[N], indices2[N], nskipped = 0, icol = 0;
        uint8_t hdec[N], hd2[N], m0[K], mi[K], tmp[N];
        float   absrx[N], ab2[N], dmin, rhodmin;
        int     nord = 0, nsyndmax = 0;
        float   xlambda = 0.0f;

        for (int i = 0; i < N; i++) {
            hdec[i]         = llr[i] >= 0.0f;
            osd_sort_key[i] = fabsf(llr[i]);
            indx[i]         = i;
        }
        qsort(indx, N, sizeof(int), cmp_abs);   /* ascending, indexx */

        for (int i = 0; i < N; i++) {
            int c = indx[N - 1 - i];

            for (int r = 0; r < k; r++) osd.genmrb[r][i] = osd.gen[r][c];
            indices[i] = c;
        }

        if (ibasis == 2) {
            for (int i = k - nswap; i < k; i++) {
                for (int r = 0; r < k; r++) {
                    uint8_t t                = osd.genmrb[r][i];
                    osd.genmrb[r][i]         = osd.genmrb[r][i + nswap];
                    osd.genmrb[r][i + nswap] = t;
                }
                int t              = indices[i];
                indices[i]         = indices[i + nswap];
                indices[i + nswap] = t;
            }
        }

        memset(indices2, 0, sizeof(indices2));
        for (int id = 0; id < k; id++) {
            bool found = false;

            while (!found) {
                if (osd.genmrb[id][icol] != 1) {
                    for (int j = id + 1; j < k; j++) {
                        if (osd.genmrb[j][icol] == 1) {
                            memcpy(tmp, osd.genmrb[id], N);
                            memcpy(osd.genmrb[id], osd.genmrb[j], N);
                            memcpy(osd.genmrb[j], tmp, N);
                            found = true;
                        }
                    }
                    if (!found) {
                        nskipped++;
                        indices2[k + nskipped - 1] = icol;
                        icol++;
                    }
                } else {
                    found = true;
                }
            }
            indices2[id] = icol;
            for (int j = 0; j < k; j++) {
                if (id != j && osd.genmrb[j][icol] == 1) {
                    for (int c = 0; c < N; c++) osd.genmrb[j][c] ^= osd.genmrb[id][c];
                }
            }
            icol++;
        }
        for (int i = k + nskipped; i < N; i++) indices2[i] = i;

        {
            int idx2[N];

            for (int i = 0; i < N; i++) idx2[i] = indices[indices2[i]];
            memcpy(indices, idx2, sizeof(indices));
        }
        for (int r = 0; r < k; r++) {
            uint8_t row[N];

            for (int i = 0; i < N; i++) row[i] = osd.genmrb[r][indices2[i]];
            for (int i = 0; i < N; i++) osd.g2[i][r] = row[i];
        }

        for (int i = 0; i < N; i++) {
            hd2[i] = hdec[indices[i]];
            ab2[i] = fabsf(llr[indices[i]]);
        }
        memcpy(hdec, hd2, N);
        memcpy(absrx, ab2, sizeof(absrx));
        memcpy(m0, hdec, (size_t)k);

        /* The search below works on bit sets: columns of g2 as 240-bit
         * words, and the 32 partial-syndrome rows as one word, so a
         * pattern of order 3 costs a few XORs instead of re-encoding
         * (the same patterns, order and tests as WSJT-X). */
        uint64_t colw[K][4], cw0[4] = {0}, hdw[4] = {0}, best[4];
        uint32_t colsyn[K], hdsyn = 0, sp0 = 0;

        for (int i = 0; i < k; i++) {
            memset(colw[i], 0, sizeof(colw[i]));
            colsyn[i] = 0;
            for (int r = 0; r < N; r++) {
                if (osd.g2[r][i]) colw[i][r >> 6] |= 1ULL << (r & 63);
            }
            for (int r = 0; r < np; r++) colsyn[i] |= (uint32_t)osd.g2[k - 1 + r][i] << r;
        }
        for (int r = 0; r < N; r++) {
            if (hdec[r]) hdw[r >> 6] |= 1ULL << (r & 63);
        }
        for (int r = 0; r < np; r++) hdsyn |= (uint32_t)hdec[k - 1 + r] << r;
        for (int i = 0; i < k; i++) {
            if (!m0[i]) continue;
            for (int w = 0; w < 4; w++) cw0[w] ^= colw[i][w];
            sp0 ^= colsyn[i];
        }

        nhardmin = 0;
        dmin     = 0.0f;
        for (int r = 0; r < N; r++) {
            if (((cw0[r >> 6] ^ hdw[r >> 6]) >> (r & 63)) & 1) {
                nhardmin++;
                dmin += absrx[r];
            }
        }
        memcpy(best, cw0, sizeof(best));

        if (ndeep > 0) {
            if (ndeep > 4) ndeep = 4;
            if (ndeep == 1) {
                nord = 1; xlambda = 0.0f; nsyndmax = np;
            } else if (ndeep == 2) {
                nord = 2; xlambda = 0.0f; nsyndmax = np;
            } else if (ndeep == 3) {
                nord = 3; xlambda = 4.0f; nsyndmax = 11;
            } else {
                nord = 4; xlambda = 3.4f; nsyndmax = 12;
            }

            float s1 = 0.0f, s2 = 0.0f;

            for (int i = 0; i < k; i++) s1 += absrx[i];
            for (int i = k; i < N; i++) s2 += absrx[i];
            float rho = s1 / (s1 + xlambda * s2);
            rhodmin   = rho * dmin;

            for (int iorder = 1; iorder <= nord; iorder++) {
                int iflag;

                memset(mi, 0, (size_t)k);
                for (int i = k - iorder; i < k; i++) mi[i] = 1;
                iflag = k - iorder;
                while (iflag >= 0) {
                    float    d1 = 0.0f;
                    uint32_t sp = sp0;
                    int      pos[4], np_ = 0;

                    for (int i = iflag; i < k && np_ < iorder; i++) {
                        if (mi[i]) {
                            pos[np_++] = i;
                            d1 += absrx[i];
                            sp ^= colsyn[i];
                        }
                    }
                    if (d1 > rhodmin) break;

                    if (__builtin_popcount(sp ^ hdsyn) <= nsyndmax) {
                        uint64_t ce[4];
                        float    dd = 0.0f;
                        int      nh = 0;

                        memcpy(ce, cw0, sizeof(ce));
                        for (int j = 0; j < np_; j++)
                            for (int w = 0; w < 4; w++) ce[w] ^= colw[pos[j]][w];
                        for (int w = 0; w < 4; w++) {
                            uint64_t x = ce[w] ^ hdw[w];

                            while (x) {
                                int r = w * 64 + __builtin_ctzll(x);

                                dd += absrx[r];
                                nh++;
                                x &= x - 1;
                            }
                        }
                        if (dd < dmin) {
                            dmin    = dd;
                            rhodmin = rho * dmin;
                            memcpy(best, ce, sizeof(best));
                            nhardmin = nh;
                        }
                    }
                    nextpat(mi, k, iorder, &iflag);
                }
            }
        }
        for (int r = 0; r < N; r++) cw[r] = (best[r >> 6] >> (r & 63)) & 1;

        {
            uint8_t out[N];

            for (int i = 0; i < N; i++) out[indices[i]] = cw[i];
            memcpy(cw, out, N);
        }
        memcpy(msg74, cw, K);
        if (fst4w_crc24(msg74, K) == 0) return nhardmin;
        nhardmin = -nhardmin;
    }
    return nhardmin;
}

/* ---- belief propagation (decode240_74) --------------------------------------- */

static float platanh(float x)
{
    float z    = fabsf(x);
    float sign = x < 0.0f ? -1.0f : 1.0f;

    if (z <= 0.664f) return x / 0.83f;
    if (z <= 0.9217f) return sign * (z - 0.4064f) / 0.322f;
    if (z <= 0.9951f) return sign * (z - 0.8378f) / 0.0524f;
    if (z <= 0.9998f) return sign * (z - 0.9914f) / 0.0012f;
    return sign * 7.0f;
}

static int hard_errors(const float llr[N], const uint8_t cw[N])
{
    int n = 0;

    for (int i = 0; i < N; i++) n += (llr[i] >= 0.0f) != cw[i];
    return n;
}

int fst4w_ldpc_decode(const float llr[N], int keff, int maxosd, int norder,
                      uint8_t msg74[K], uint8_t cw[N])
{
    static float toc[M][5], tov[N][3], tanhtoc[M][5];
    float        zn[N], zsum[N], zsave[3][N];
    int          maxiterations = keff == 50 ? 1 : 30;
    int          ncnt = 0, nclast = 0, nosd;

    if (maxosd > 3) maxosd = 3;
    nosd = maxosd > 0 ? maxosd : 0;

    memset(tov, 0, sizeof(tov));
    memset(toc, 0, sizeof(toc));
    memset(tanhtoc, 0, sizeof(tanhtoc));
    memset(zsum, 0, sizeof(zsum));
    memset(zsave, 0, sizeof(zsave));
    for (int j = 0; j < M; j++) {
        for (int i = 0; i < nrw[j]; i++) toc[j][i] = llr[Nm[j][i] - 1];
    }

    for (int iter = 0; iter <= maxiterations; iter++) {
        int ncheck = 0;

        for (int i = 0; i < N; i++) {
            zn[i] = llr[i] + tov[i][0] + tov[i][1] + tov[i][2];
            zsum[i] += zn[i];
        }
        if (iter > 0 && iter <= maxosd) memcpy(zsave[iter - 1], zsum, sizeof(zsum));

        for (int i = 0; i < N; i++) cw[i] = zn[i] > 0.0f;
        for (int j = 0; j < M; j++) {
            int s = 0;

            for (int i = 0; i < nrw[j]; i++) s += cw[Nm[j][i] - 1];
            if (s & 1) ncheck++;
        }
        if (ncheck == 0) {
            memcpy(msg74, cw, K);
            if (fst4w_crc24(msg74, K) == 0) return hard_errors(llr, cw);
        }

        if (iter > 0) {
            if (ncheck - nclast < 0)
                ncnt = 0;
            else
                ncnt++;
            if (ncnt >= 5 && iter >= 10 && ncheck > 15) break;
        }
        nclast = ncheck;

        for (int j = 0; j < M; j++) {
            for (int i = 0; i < nrw[j]; i++) {
                int ibj = Nm[j][i] - 1;

                toc[j][i] = zn[ibj];
                for (int kk = 0; kk < 3; kk++) {
                    if (Mn[ibj][kk] - 1 == j) toc[j][i] -= tov[ibj][kk];
                }
            }
        }
        for (int j = 0; j < M; j++) {
            for (int i = 0; i < 5; i++) tanhtoc[j][i] = tanhf(-toc[j][i] / 2.0f);
        }
        for (int j = 0; j < N; j++) {
            for (int i = 0; i < 3; i++) {
                int   ichk = Mn[j][i] - 1;
                float tmn  = 1.0f;

                for (int k = 0; k < nrw[ichk]; k++) {
                    if (Nm[ichk][k] - 1 != j) tmn *= tanhtoc[ichk][k];
                }
                tov[j][i] = 2.0f * platanh(-tmn);
            }
        }
    }

    for (int i = 0; i < nosd; i++) {
        int nh = fastosd(zsave[i], keff, norder, msg74, cw);

        if (nh > 0) return hard_errors(llr, cw);
    }
    return -1;
}
