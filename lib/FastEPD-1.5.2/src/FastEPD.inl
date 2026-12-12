// Modified by Terminator Reader for local display, refresh and power handling.

//
// C core functions for bb_epdiy
// Written by Larry Bank (bitbank@pobox.com)
// Copyright (C) 2024 BitBank Software, Inc.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//    http://www.apache.org/licenses/LICENSE-2.0
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
//===========================================================================
//
#include "FastEPD.h"
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#if PSRAM != enabled && !defined(CONFIG_ESP32_SPIRAM_SUPPORT) && !defined(CONFIG_ESP32S3_SPIRAM_SUPPORT)
#error "Please enable PSRAM support"
#endif

#ifndef __BB_EP__
#define __BB_EP__
#pragma GCC optimize("O2")

// For measuring the performance of each stage of updates
//#define SHOW_TIME
// 8 columns by 16 rows. From white (15) to each gray (0-black to 15-white) at 20C
const uint8_t u8GrayMatrix[] = {
/* 0 */  2, 2, 1, 1, 1, 1, 1, 1, 
/* 1 */  2, 2, 2, 2, 1, 1, 2, 1,
/* 2 */  2, 2, 2, 1, 1, 1, 1, 2, 
/* 3 */  2, 2, 2, 1, 1, 1, 1, 2,
/* 4 */  2, 2, 2, 2, 1, 1, 1, 2,
/* 5 */  2, 2, 2, 2, 1, 2, 2, 1,
/* 6 */  2, 2, 1, 1, 1, 2, 1, 2,
/* 7 */  2, 2, 2, 1, 1, 2, 1, 2, 
/* 8 */  1, 1, 1, 1, 1, 1, 2, 2, 
/* 9 */  2, 1, 1, 1, 1, 1, 2, 2, 
/* 10 */  2, 2, 1, 1, 1, 1, 2, 2, 
/* 11 */  2, 2, 2, 1, 1, 1, 2, 2, 
/* 12 */  2, 1, 1, 2, 1, 1, 2, 2, 
/* 13 */  2, 2, 2, 2, 1, 1, 2, 2, 
/* 14 */  2, 2, 2, 2, 2, 1, 2, 2, 
/* 15 */  2, 2, 2, 2, 2, 2, 2, 2};
// For 5.2" 1280x720 display
const uint8_t u8FivePointTwoMatrix[] = {
/* 0 */  0, 1, 1, 1, 1, 1, 1, 1, 1, 0,
/* 1 */  0, 0, 0, 1, 1, 2, 1, 1, 1, 0,
/* 2 */  0, 0, 0, 1, 1, 1, 1, 2, 1, 0,
/* 3 */  0, 0, 0, 0, 0, 1, 2, 1, 1, 0,
/* 4 */  0, 1, 1, 1, 2, 2, 2, 1, 1, 0,
/* 5 */  0, 0, 0, 1, 1, 1, 1, 1, 2, 0,
/* 6 */  0, 0, 0, 0, 1, 1, 1, 1, 2, 0,
/* 7 */  0, 0, 0, 1, 1, 1, 2, 2, 1, 0,
/* 8 */  0, 1, 1, 1, 1, 1, 2, 1, 2, 0,
/* 9 */  0, 0, 0, 1, 1, 1, 2, 1, 2, 0,
/* 10 */  0, 0, 0, 0, 1, 1, 2, 1, 2, 0,
/* 11 */  0, 0, 1, 1, 1, 1, 1, 2, 2, 0,
/* 12 */  0, 0, 0, 0, 0, 1, 2, 1, 2, 0,
/* 13 */  0, 0, 1, 1, 1, 2, 1, 2, 2, 0,
/* 14 */  0, 0, 0, 0, 1, 1, 2, 2, 2, 0,
/* 15 */  2, 2, 2, 2, 2, 2, 2, 2, 2, 0
};
// ED115OC1/Pearl 8-pass matrix promoted from the dedicated LUT debugger.
// It keeps one leading neutral pass, six tuned drive passes, and one trailing
// neutral pass. Detailed calibration history remains on the
// codex/simple-lut-debugger branch.
// 2026-08-27 scanner-guided calibration exported as
// ED115OC1_LUT_20260827_203228.json. Levels 8 and 9 were retuned after the
// previous ramp measured 7=23.5, 8=64, 9=63 and 10=74 on an 8-bit scan.
// The exported 16x8 table is kept verbatim so image and built-in gray tests
// use the same timing.
const uint8_t u8ED115OC1Matrix[] = {
/* 0 */  0, 1, 1, 1, 1, 1, 0, 0,
/* 1 */  0, 0, 1, 1, 2, 1, 0, 0,
/* 2 */  0, 0, 0, 1, 2, 1, 0, 0,
/* 3 */  0, 0, 2, 1, 2, 1, 0, 0,
/* 4 */  0, 2, 2, 1, 2, 1, 0, 0,
/* 5 */  0, 2, 1, 2, 2, 1, 0, 0,
/* 6 */  0, 1, 2, 2, 2, 1, 0, 0,
/* 7 */  0, 0, 2, 2, 2, 1, 0, 0,
/* 8 */  0, 1, 2, 1, 1, 1, 2, 0,
/* 9 */  0, 2, 1, 0, 1, 1, 2, 0,
/* 10 */  0, 1, 1, 2, 1, 1, 2, 0,
/* 11 */  0, 0, 0, 2, 1, 1, 2, 0,
/* 12 */  0, 0, 1, 1, 2, 1, 2, 0,
/* 13 */  0, 0, 0, 1, 1, 2, 2, 0,
/* 14 */  0, 1, 0, 0, 2, 2, 2, 0,
/* 15 */  0, 0, 0, 0, 0, 2, 2, 0
};
// For (Inkplate 5V2) 5.2" 1280x720 display
const uint8_t u8Ink5V2Matrix[] = {
/* 0 */  0, 1, 1, 1, 1, 1, 1, 1, 1, 0,
/* 1 */  0, 0, 0, 1, 1, 2, 1, 1, 1, 0,
/* 2 */  0, 0, 0, 1, 1, 1, 1, 2, 1, 0,
/* 3 */  0, 0, 0, 0, 0, 1, 2, 1, 1, 0,
/* 4 */  0, 1, 1, 1, 2, 2, 2, 1, 1, 0,
/* 5 */  0, 0, 0, 1, 1, 1, 1, 1, 2, 0,
/* 6 */  0, 0, 0, 0, 1, 1, 1, 1, 2, 0,
/* 7 */  0, 0, 0, 1, 1, 1, 2, 2, 1, 0,
/* 8 */  0, 1, 1, 1, 1, 1, 2, 1, 2, 0,
/* 9 */  0, 0, 0, 1, 1, 1, 2, 1, 2, 0,
/* 10 */  0, 0, 0, 0, 1, 1, 2, 1, 2, 0,
/* 11 */  0, 0, 1, 1, 1, 1, 1, 2, 2, 0,
/* 12 */  0, 0, 0, 0, 0, 1, 2, 1, 2, 0,
/* 13 */  0, 0, 1, 1, 1, 2, 1, 2, 2, 0,
/* 14 */  0, 0, 0, 0, 1, 1, 2, 2, 2, 0,
/* 15 */  2, 2, 2, 2, 2, 2, 2, 2, 2, 0
};
// For 10.3" 1872x1404 display
const uint8_t u8TenPointThreeMatrix[] = {
/* 0 */  0, 1, 1, 1, 1, 1, 1, 1, 1, 0,
/* 1 */  0, 0, 0, 0, 0, 2, 1, 1, 1, 0,
/* 2 */  1, 1, 1, 0, 1, 1, 1, 2, 1, 0,
/* 3 */  0, 0, 0, 0, 1, 1, 1, 2, 1, 0,
/* 4 */  0, 0, 0, 0, 0, 1, 1, 2, 1, 0,
/* 5 */  0, 0, 1, 1, 1, 1, 2, 2, 1, 0,
/* 6 */  0, 0, 0, 0, 1, 1, 2, 2, 1, 0,
/* 7 */  0, 0, 0, 1, 1, 1, 1, 1, 2, 0,
/* 8 */  1, 1, 1, 1, 1, 2, 1, 1, 2, 0,
/* 9 */  0, 0, 0, 1, 1, 2, 1, 1, 2, 0,
/* 10 */  0, 0, 1, 1, 1, 1, 2, 1, 2, 0,
/* 11 */  0, 0, 0, 0, 1, 1, 2, 1, 2, 0,
/* 12 */  0, 0, 0, 0, 0, 0, 2, 1, 2, 0,
/* 13 */  0, 0, 0, 2, 2, 2, 1, 2, 2, 0,
/* 14 */  0, 0, 0, 1, 2, 1, 2, 2, 2, 0,
/* 15 */  0, 0, 0, 0, 0, 0, 0, 0, 2, 0
};

// For 9.7" 1200x825 panels
const uint8_t u8NineInchMatrix[] = {
/* 0 */  0, 1, 1, 1, 1, 1, 1, 1, 1, 0,
/* 1 */  0, 0, 0, 0, 1, 2, 1, 1, 1, 0,
/* 2 */  0, 0, 0, 1, 1, 1, 1, 2, 1, 0,
/* 3 */  1, 1, 1, 1, 1, 2, 1, 2, 1, 0,
/* 4 */  0, 0, 0, 0, 0, 1, 1, 2, 1, 0,
/* 5 */  0, 0, 1, 1, 1, 1, 2, 2, 1, 0,
/* 6 */  0, 1, 1, 1, 1, 1, 1, 1, 2, 0,
/* 7 */  0, 0, 0, 0, 1, 1, 2, 2, 1, 0,
/* 8 */  0, 0, 0, 0, 0, 1, 2, 2, 1, 0,
/* 9 */  0, 0, 1, 1, 1, 1, 2, 1, 2, 0,
/* 10 */  0, 0, 0, 0, 1, 1, 2, 1, 2, 0,
/* 11 */  0, 0, 0, 0, 0, 1, 2, 1, 2, 0,
/* 12 */  0, 0, 0, 0, 0, 0, 2, 1, 2, 0,
/* 13 */  0, 1, 1, 1, 2, 2, 1, 2, 2, 0,
/* 14 */  0, 0, 0, 0, 1, 1, 2, 2, 2, 0,
/* 15 */  2, 2, 2, 2, 2, 2, 2, 2, 2, 0
};
// For 6.0" 1024x758 panels
const uint8_t u8SixInchMatrix[] = {
    /* 0 */  1, 1, 1, 1, 1, 1, 1, 1, 0,
    /* 1 */  0, 0, 0, 1, 2, 1, 1, 1, 0,
    /* 2 */  0, 0, 0, 1, 1, 1, 2, 1, 0,
    /* 3 */  0, 0, 0, 0, 1, 1, 2, 1, 0,
    /* 4 */  0, 0, 0, 1, 2, 1, 2, 1, 0,
    /* 5 */  0, 0, 0, 0, 2, 1, 2, 1, 0,
    /* 6 */  1, 1, 1, 1, 2, 1, 1, 2, 0,
    /* 7 */  0, 0, 1, 1, 2, 1, 1, 2, 0,
    /* 8 */  0, 0, 0, 1, 2, 1, 1, 2, 0,
    /* 9 */  0, 0, 1, 1, 1, 2, 1, 2, 0,
    /* 10 */ 0, 0, 0, 1, 1, 2, 1, 2, 0,
    /* 11 */ 0, 1, 1, 2, 1, 2, 1, 2, 0,
    /* 12 */ 0, 0, 0, 2, 1, 2, 1, 2, 0,
    /* 13 */ 1, 1, 1, 1, 2, 1, 2, 2, 0,
    /* 14 */ 1, 1, 1, 2, 2, 1, 2, 2, 0,
    /* 15 */ 0, 0, 0, 0, 2, 2, 2, 2, 0
    };

const uint8_t u8M5Matrix[] = {
    /* 0 */  1, 1, 1, 1, 1, 1, 1, 1,
    /* 1 */  2, 2, 1, 1, 2, 1, 1, 1,
    /* 2 */  2, 2, 1, 1, 1, 1, 2, 1,
    /* 3 */  2, 2, 1, 1, 2, 2, 1, 1,
    /* 4 */  2, 2, 2, 2, 1, 1, 2, 1,
    /* 5 */  2, 2, 1, 1, 1, 2, 2, 1,
    /* 6 */  2, 2, 1, 1, 2, 1, 1, 2,
    /* 7 */  2, 2, 2, 1, 2, 1, 1, 2,
    /* 8 */  2, 2, 2, 2, 2, 1, 2, 1,
    /* 9 */  1, 1, 1, 1, 1, 1, 2, 2,
    /* 10 */  2, 2, 1, 1, 1, 1, 2, 2,
    /* 11 */  1, 1, 1, 1, 2, 1, 2, 2,
    /* 12 */  2, 2, 1, 1, 2, 1, 2, 2,
    /* 13 */  2, 1, 1, 2, 2, 1, 2, 2,
    /* 14 */  2, 2, 1, 2, 2, 1, 2, 2,
    /* 15 */  2, 2, 2, 2, 2, 2, 2, 2,
    };
// Forward references
int bbepSetPixel2Clr(void *pb, int x, int y, unsigned char ucColor);
void bbepSetPixelFast2Clr(void *pb, int x, int y, unsigned char ucColor);
int bbepSetPanelSize(FASTEPDSTATE *pState, int width, int height, int flags, int iVCOM);
int bbepSetCustomMatrix(FASTEPDSTATE *pState, const uint8_t *pMatrix, size_t matrix_size);
//
// Pre-defined panels for popular products and boards
//
// width, height, bus_speed, flags, data[8], bus_width, ioPWR, ioSPV, ioCKV, ioSPH, ioOE, ioLE,
// ioCL, ioPWR_Good, ioSDA, ioSCL, ioShiftSTR/Wakeup, ioShiftMask/vcom, ioDCDummy, graymatrix, sizeof(graymatrix), iLinePadding
const BBPANELDEF panelDefs[] = {
    {0,0,0,0,{0},0,0,0,0,0,0,0,0,0,0,0,0,0,0,NULL,0,0,0}, // BB_PANEL_NONE
    {960, 540, 20000000, BB_PANEL_FLAG_NONE, {6,14,7,12,9,11,8,10}, 8, 46, 17, 18, 13, 45, 15,
      16, BB_NOT_USED, BB_NOT_USED, BB_NOT_USED, BB_NOT_USED, BB_NOT_USED, 47, u8M5Matrix, sizeof(u8M5Matrix), 16, -1600}, // BB_PANEL_M5PAPERS3

    {0, 0, 20000000, BB_PANEL_FLAG_NONE, {8,18,17,16, 15,7,6,5,}, 8, 1, 48, 45, 21, 7, 38,
      47, 0, 40, 39, BB_NOT_USED, 0, 2, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1600}, // BB_PANEL_TERMINATOR_2_0_8

    {1024, 758, 13333333, BB_PANEL_FLAG_SLOW_SPH, {4,5,18,19,23,25,26,27}, 8, 4, 2, 32, 33, 0, 2,
      0, 7, 21, 22, 3, 5, 15, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1600}, // BB_PANEL_INKPLATE6PLUS

    {1280, 720, 13333333, BB_PANEL_FLAG_SLOW_SPH | BB_PANEL_FLAG_MIRROR_X, {4,5,18,19,23,25,26,27}, 8, 4, 2, 32, 33, 0, 2,
      0, 7, 21, 22, 3, 5, 0, u8Ink5V2Matrix, sizeof(u8Ink5V2Matrix), 16, -1600}, // BB_PANEL_INKPLATE5V2
//4,3,5,9,6,10,7,11,  15,12,16,13,17,14,18,21
    {0, 0, 20000000, BB_PANEL_FLAG_NONE, {3,46,9,10, 11,12,13,14,   8,18,17,16, 15,7,6,5   }, 16, 1, 48, 45, 21, 7, 38,
      47, 0, 40, 39, BB_NOT_USED, 0, BB_NOT_USED, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1600}, // BB_PANEL_TERMINATOR_2_0

    {0, 0, 20000000, BB_PANEL_FLAG_NONE, {3,46,9,10, 11,12,13,14,   5,6,7,15, 16,17,18,8   }, 16, 1, 48, 45, 21, 7, 38,
      47, 0, 40, 39, BB_NOT_USED, 0, BB_NOT_USED, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1600}, // BB_PANEL_TERMINATOR_2_1_2

    {0, 0, 26666666, BB_PANEL_FLAG_NONE, {5,6,7,15,16,17,18,8}, 8, 11, 45, 48, 41, 9, 42,
      4, 14, 39, 40, BB_NOT_USED, 0, 0, u8M5Matrix, sizeof(u8M5Matrix), 16, -1600}, // BB_PANEL_V7_RAW
    //                                             D8                 15 D0                  D7          STV,CKV,XSTL,OE,XLE
    {960, 540, 20000000, BB_PANEL_FLAG_SLOW_SPH, {11,12,13,14,21,47,45,38}, 8, BB_NOT_USED, BB_NOT_USED, 39, 9, 0, 0,
      10, 0, 2, 42, 1, 0, 46 /* LoRa CS */, u8M5Matrix, sizeof(u8M5Matrix), 16, -1600}, // BB_PANEL_LILYGO_T5PRO 
    {1440, 720, 40000000, BB_PANEL_FLAG_MIRROR_X, {27,28,29,30,31,32,33,34}, 8, BB_NOT_USED, 36, 13, 25, 0, 26,
      24, 0, 7, 8, 0, 0, 11 /* LED1_EN */, u8M5Matrix, sizeof(u8M5Matrix), 16, -1600}, // BB_PANEL_LILYGO_T5P4 
    {1872, 1404, 26666666, BB_PANEL_FLAG_MIRROR_X, {8,18,17,16,15,7,6,5,47,21,14,13,12,11,10,9}, 16, 11, 48, 45, 41, 8, 42,
      4, 14, 39, 40, BB_NOT_USED, 0, 46, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1100}, // BB_PANEL_TRMNL_X
{0, 0, 26666666, BB_PANEL_FLAG_NONE, {2,3,4,5,6,7,8,9}, 8, 26, 45, 51, 46, 47, 48,
      50, 27, 28, 29, 37, 0, 35, u8GrayMatrix, sizeof(u8GrayMatrix), 32, -1600}, // BB_PANEL_EPDINKY_P4
{0, 0, 26666666, BB_PANEL_FLAG_NONE, {10,11,12,13,14,15,16,17,2,3,4,5,6,7,8,9}, 16, 26, 45, 51, 46, 47, 48,
      50, 27, 28, 29, 37, 0, 35, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1600}, // BB_PANEL_EPDINKY_P4_16
    // Original pin definitions from bitbank2/FastEPD tag 1.5.2.
    {0, 0, 20000000, BB_PANEL_FLAG_NONE, {5,6,7,15,16,17,18,8}, 8, 11, 45, 48, 41, 8, 42,
      4, 14, 39, 40, BB_NOT_USED, 0, 0, u8SixInchMatrix, sizeof(u8SixInchMatrix), 16, -1600}, // BB_PANEL_EPDIY_V7
    {0, 0, 20000000, BB_PANEL_FLAG_NONE, {9,10,11,12,13,14,21,47,5,6,7,15,16,17,18,8}, 16, 11, 45, 48, 41, 8, 42,
      4, 14, 39, 40, BB_NOT_USED, 0, 46, u8GrayMatrix, sizeof(u8GrayMatrix), 16, -1600}, // BB_PANEL_EPDIY_V7_16
};
//
// Forward references for panel callback functions
//
// LilyGo T5S3-Pro
int LilyGoEinkPower(void *pBBEP, int bOn);
int LilyGoIOInit(void *pBBEP);
void LilyGoRowControl(void *pBBEP, int iMode);
// M5Stack PaperS3
int PaperS3EinkPower(void *pBBEP, int bOn);
int PaperS3IOInit(void *pBBEP);
void PaperS3RowControl(void *pBBEP, int iMode);
// EPDiy V7
int EPDiyV7EinkPower(void *pBBEP, int bOn);
bool EPDiyV7EinkPowerService(void *pBBEP);
int EPDiyV7IOInit(void *pBBEP);
void EPDiyV7RowControl(void *pBBEP, int iMode);
void EPDiyV7IODeInit(void *pBBEP);
// EPDiy V7 RAW
int EPDiyV7RAWEinkPower(void *pBBEP, int bOn);
int EPDiyV7RAWIOInit(void *pBBEP);
// epdInky
int epdInkyEinkPower(void *pBBEP, int bOn);
int epdInkyIOInit(void *pBBEP);
// Inkplate6PLUS
int Inkplate6PlusEinkPower(void *pBBEP, int bOn);
int Inkplate6PlusIOInit(void *pBBEP);
void Inkplate6PlusRowControl(void *pBBEP, int iMode);
// Inkplate5V2
int Inkplate5V2EinkPower(void *pBBEP, int bOn);
int Inkplate5V2IOInit(void *pBBEP);
void Inkplate5V2RowControl(void *pBBEP, int iMode);
uint8_t EPDiyV7ExtIO(uint8_t iOp, uint8_t iPin, uint8_t iVal);
uint8_t Inkplate5V2ExtIO(uint8_t iOp, uint8_t iPin, uint8_t iVal);

// List of predefined callback functions for the panels supported by bb_epdiy
// BB_EINK_POWER, BB_IO_INIT, BB_ROW_CONTROL
const BBPANELPROCS panelProcs[] = {
    {NULL,NULL,NULL,NULL,NULL}, // BB_PANEL_NONE
    {PaperS3EinkPower, PaperS3IOInit, PaperS3RowControl, NULL, NULL}, // BB_PANEL_M5PAPERS3
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_TERMINATOR_2_0_8
    {Inkplate6PlusEinkPower, Inkplate6PlusIOInit, Inkplate6PlusRowControl, NULL, NULL}, // BB_PANEL_INKPLATE6PLUS
    {Inkplate5V2EinkPower, Inkplate5V2IOInit, Inkplate5V2RowControl, NULL, Inkplate5V2ExtIO}, // Inkplate5V2
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_TERMINATOR_2_0
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_TERMINATOR_2_1_2
    {EPDiyV7RAWEinkPower, EPDiyV7RAWIOInit, EPDiyV7RowControl, NULL, NULL}, // BB_PANEL_V7_RAW
    {LilyGoEinkPower, LilyGoIOInit, LilyGoRowControl, NULL, NULL},// BB_PANEL_LILYGO_T5PRO
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_LILYGO_T5P4  
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_TRMNL_X
    {epdInkyEinkPower, epdInkyIOInit, EPDiyV7RowControl, NULL, NULL}, // BB_PANEL_EPDINKY_P4
    {epdInkyEinkPower, epdInkyIOInit, EPDiyV7RowControl, NULL, NULL}, // BB_PANEL_EPDINKY_P4_16
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_EPDIY_V7
    {EPDiyV7EinkPower, EPDiyV7IOInit, EPDiyV7RowControl, EPDiyV7IODeInit, EPDiyV7ExtIO}, // BB_PANEL_EPDIY_V7_16
};

uint8_t ioRegs[24]; // MCP23017 copy of I/O register state so that we can just write new bits
static uint16_t LUTW_16[256];
static uint16_t LUTB_16[256];
static uint16_t LUTBW_16[256];
// Lookup tables for grayscale mode
static uint8_t *pGrayLower = NULL, *pGrayUpper = NULL;
volatile bool dma_is_done = true;
static uint8_t u8Cache[1024]; // used also for masking a row of 2-bit codes, needs to handle up to 4096 pixels wide
static gpio_num_t u8CKV, u8SPH;
static uint8_t bSlowSPH = 0;

static bool s3_notify_dma_ready(esp_lcd_panel_io_handle_t panel_io, esp_lcd_panel_io_event_data_t *edata, void *user_ctx)
{           
    if (bSlowSPH) {
        gpio_set_level(u8SPH, 1); // CS deactivate
    }
    dma_is_done = true;
    return false;
}           

// Maximum line width = 1024 * 4 = 4096 pixels
#define MAX_TX_SIZE 1024
static esp_lcd_i80_bus_config_t s3_bus_config = {
    .dc_gpio_num = 0,
    .wr_gpio_num = 0,
    .clk_src = /*LCD_CLK_SRC_DEFAULT,*/ LCD_CLK_SRC_PLL160M,
    .data_gpio_nums = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
    .bus_width = 0,
    .max_transfer_bytes = MAX_TX_SIZE, 
    .psram_trans_align = 0, // 0 = use default values
    .sram_trans_align = 0,
};
static esp_lcd_panel_io_i80_config_t s3_io_config = {
        .cs_gpio_num = 0,
        .pclk_hz = 12000000,
        .trans_queue_depth = 4,
        .on_color_trans_done = s3_notify_dma_ready,
        .user_ctx = NULL, // debug
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .dc_levels = {
            .dc_idle_level = 0,
            .dc_cmd_level = 0,
            .dc_dummy_level = 0,
            .dc_data_level = 1,
        },
        .flags = {
            .cs_active_high = 0,
            .reverse_color_bits = 0,
            .swap_color_bytes = 0, // Swap can be done in software (default) or DMA
            .pclk_active_neg = 0,
            .pclk_idle_low = 0,
        },
    };

static esp_lcd_i80_bus_handle_t i80_bus = NULL;
static esp_lcd_panel_io_handle_t io_handle = NULL;
#define PWR_GOOD_OK            0xfa
int bbepReadPowerGood(void)
{
uint8_t uc;
    bbepI2CReadRegister(0x48, 0xf, &uc, 1); // register 0xF contains power good status
    return (uc == PWR_GOOD_OK);
} /* bbepReadPowerGood() */
#define MCP23017_IODIRA   0x00
#define MCP23017_GPPUA    0x0C
#define MCP23017_GPIOA    0x12

void bbepMCP23017Init(void)
{
    bbepI2CReadRegister(0x20, 0, &ioRegs[1], 22); // read all of the MCP23017 registers into RAM
    ioRegs[0] = 0; // starting register for writing
    ioRegs[1] = ioRegs[2] = 0xff;
    bbepI2CWrite(0x20, ioRegs, 23); // write 22 register back starting at 0
} /* bbepMCP23017Init */

void bbepMCPPinMode(uint8_t pin, int mode)
{
    uint8_t ucTemp[4];
    uint8_t port = pin / 8;
    pin &= 7;
    switch (mode) {
        case INPUT:
            ioRegs[MCP23017_IODIRA + port + 1] |= 1 << pin;   // Set it to input
            ioRegs[MCP23017_GPPUA + port + 1] &= ~(1 << pin); // Disable pullup
            break;
        case INPUT_PULLUP:
            ioRegs[MCP23017_IODIRA + port + 1] |= 1 << pin; // Set it to input
            ioRegs[MCP23017_GPPUA + port + 1] |= 1 << pin;  // Enable pullup on that pin
        break;
        case OUTPUT:
            ioRegs[MCP23017_IODIRA + port + 1] &= ~(1 << pin); // Set it to output
            ioRegs[MCP23017_GPPUA + port + 1] &= ~(1 << pin);  // Disable pullup on that pin
            break;
    }
    // Update the MCP registers on the device
    ucTemp[0] = MCP23017_IODIRA + port;
    ucTemp[1] = ioRegs[MCP23017_IODIRA + port + 1];
    bbepI2CWrite(0x20, ucTemp, 2);
    ucTemp[0] = MCP23017_GPPUA + port;
    ucTemp[1] = ioRegs[MCP23017_GPPUA + port + 1];
    bbepI2CWrite(0x20, ucTemp, 2);
} /* bbepMCPPinMode() */

void bbepMCPDigitalWrite(uint8_t pin, uint8_t value)
{
    uint8_t ucTemp[4];
    uint8_t port = pin / 8;
    pin &= 7;
    if (ioRegs[MCP23017_IODIRA + port + 1] & (1 << pin))
        return; // pin is set as an input, can't write to it
    if (value) {
        ioRegs[MCP23017_GPIOA + port + 1] |= (1 << pin);
    } else {
        ioRegs[MCP23017_GPIOA + port + 1] &= ~(1 << pin);
    }
    // Update the MCP register on the device
    ucTemp[0] = MCP23017_GPIOA + port;
    ucTemp[1] = ioRegs[MCP23017_GPIOA + port + 1];
    bbepI2CWrite(0x20, ucTemp, 2);
} /* bbepMCPDigitalWrite() */

uint8_t bbepMCPDigitalRead(uint8_t pin)
{
    uint8_t port = pin / 8;
    pin &= 7;

    bbepI2CReadRegister(0x20, MCP23017_GPIOA + port, &ioRegs[MCP23017_GPIOA + port + 1], 1);
    return (ioRegs[MCP23017_GPIOA + port + 1] & (1 << pin)) ? HIGH : LOW;
} /* bbepMCPDigitalRead() */
//
// Set a specific pin's mode
//
void bbepPCA9535PinMode(uint8_t pin, uint8_t mode)
{
    uint8_t ucTemp[4];
    const uint8_t port = pin / 8;
    
    pin &= 7;
    // Preserve every other pin, including board-owned SD power/buttons on
    // port 1. The software mirror may have been reset by panel init.
    bbepI2CReadRegister(0x20, 6 + port, &ioRegs[6 + port], 1);
    if (mode == INPUT) {
        ioRegs[6 + port] |= (1 << pin);
    } else {
        ioRegs[6 + port] &= ~(1 << pin);
    }
    ucTemp[0] = 6 + port;
    ucTemp[1] = ioRegs[6 + port];
    bbepI2CWrite(0x20, ucTemp, 2); // update pin config
} /* bbepPCA9535PinMode() */

void bbepPCA9535DigitalWrite(uint8_t pin, uint8_t value)
{
    uint8_t ucTemp[4];
    const uint8_t port = pin / 8;
    
    pin &= 7;
    // Read the output latch, not the input level or an uninitialized mirror.
    bbepI2CReadRegister(0x20, 2 + port, &ioRegs[2 + port], 1);
    if (value) {
        ioRegs[2 + port] |= (1 << pin);
    } else {
        ioRegs[2 + port] &= ~(1 << pin);
    }
    ucTemp[0] = 2 + port;
    ucTemp[1] = ioRegs[2 + port];
    bbepI2CWrite(0x20, ucTemp, 2); // update pin state
} /* bbepPCA9535DigitalWrite() */

uint8_t bbepPCA9535DigitalRead(uint8_t pin)
{
    uint8_t uc, port = pin / 8;
    
    pin &= 7;
    bbepI2CReadRegister(0x20, port, &uc, 1);
    uc >>= (pin);
    return (uc & 1);
} /* bbepPCA9535DigitalRead() */

void bbepTPS65186Init(FASTEPDSTATE *pState)
{
    uint8_t ucTemp[8];
    ucTemp[0] = 0x9; // power up sequence register
    ucTemp[1] = 0x1b; // power up sequence
    ucTemp[2] = 0; // power up delay (3ms per rail)
    ucTemp[3] = 0x1b; // power down seq
    ucTemp[4] = 0; // power down delay (6ms per rail);
    bbepI2CWrite(0x48, ucTemp, 5);
}

void bbepPCAL6416Init(void)
{
    bbepI2CReadRegister(0x20, 0, ioRegs, 23); // read all of the registers into memory to start
}
#define PCAL6416A_INPORT0_ARRAY  0
#define PCAL6416A_OUTPORT0_ARRAY 2
#define PCAL6416A_CFGPORT0_ARRAY 6
#define PCAL6416A_PUPDEN_REG0_ARRAY    14
#define PCAL6416A_PUPDSEL_REG0_ARRAY   16
void bbepPCALPinMode(uint8_t pin, uint8_t mode)
{
    uint8_t ucTemp[4];
    uint8_t port = pin / 8;
    pin &= 7;

    switch (mode) {
    case INPUT:
        ioRegs[PCAL6416A_CFGPORT0_ARRAY + port] |= (1 << pin);
        break;
    case OUTPUT:
        // There is a one cacth! Pins are by default (POR) set as HIGH. So first change it to LOW and then set is as
        // output).
        ioRegs[PCAL6416A_CFGPORT0_ARRAY + port] &= ~(1 << pin);
        ioRegs[PCAL6416A_OUTPORT0_ARRAY + port] &= ~(1 << pin);
        break;
    case INPUT_PULLUP:
        ioRegs[PCAL6416A_CFGPORT0_ARRAY + port] |= (1 << pin);
        ioRegs[PCAL6416A_PUPDEN_REG0_ARRAY + port] |= (1 << pin);
        ioRegs[PCAL6416A_PUPDSEL_REG0_ARRAY + port] |= (1 << pin);
        break;
    case INPUT_PULLDOWN:
        ioRegs[PCAL6416A_CFGPORT0_ARRAY + port] |= (1 << pin);
        ioRegs[PCAL6416A_PUPDEN_REG0_ARRAY + port] |= (1 << pin);
        ioRegs[PCAL6416A_PUPDSEL_REG0_ARRAY + port] &= ~(1 << pin);
        break;
    }
    // Update device registers
    ucTemp[0] = PCAL6416A_CFGPORT0_ARRAY + port;
    ucTemp[1] = ioRegs[PCAL6416A_CFGPORT0_ARRAY + port];
    bbepI2CWrite(0x20, ucTemp, 2);
    ucTemp[0] = PCAL6416A_PUPDEN_REG0_ARRAY + port;
    ucTemp[1] = ioRegs[PCAL6416A_PUPDEN_REG0_ARRAY + port];
    bbepI2CWrite(0x20, ucTemp, 2);
    ucTemp[0] = PCAL6416A_PUPDSEL_REG0_ARRAY + port;
    ucTemp[1] = ioRegs[PCAL6416A_PUPDSEL_REG0_ARRAY + port];
    bbepI2CWrite(0x20, ucTemp, 2);
} /* bbepPCALPinMode() */

void bbepPCALDigitalWrite(uint8_t pin, uint8_t value)
{
    uint8_t ucTemp[4];
    uint8_t port = pin / 8;
    pin &= 7;

    if (value) {
        ioRegs[PCAL6416A_OUTPORT0_ARRAY + port] |= (1 << pin);
    } else {
        ioRegs[PCAL6416A_OUTPORT0_ARRAY + port] &= ~(1 << pin);
    }
    ucTemp[0] = PCAL6416A_OUTPORT0_ARRAY + port;
    ucTemp[1] = ioRegs[PCAL6416A_OUTPORT0_ARRAY + port];
    bbepI2CWrite(0x20, ucTemp, 2);
} /* bbepPCALDigitalWrite() */

uint8_t bbepPCALDigitalRead(uint8_t pin)
{
    uint8_t port = pin / 8;
    pin &= 7;
    bbepI2CReadRegister(0x20, PCAL6416A_INPORT0_ARRAY + port, &ioRegs[PCAL6416A_INPORT0_ARRAY + port], 1);
    return ((ioRegs[PCAL6416A_INPORT0_ARRAY + port] >> pin) & 1);
} /* bbepPCALDigitalRead() */
//
// Access to the IO extender
//
uint8_t EPDiyV7ExtIO(uint8_t iOp, uint8_t iPin, uint8_t iVal)
{
    uint8_t val = 0;
    if (iPin < 16) { // IO extenders only have 16 pins
        switch (iOp) {
            case BB_EXTIO_SET_MODE:
                bbepPCA9535PinMode(iPin, iVal);
                break;
            case BB_EXTIO_WRITE:
                bbepPCA9535DigitalWrite(iPin, iVal);
                break;
            case BB_EXTIO_READ:
                val = bbepPCA9535DigitalRead(iPin);
                break;
        }
    }
    return val;
} /* EPDiyV7ExtIO() */
//
// Access to the IO extender
//
uint8_t Inkplate5V2ExtIO(uint8_t iOp, uint8_t iPin, uint8_t iVal)
{
    uint8_t val = 0;
    if (iPin < 16) { // IO extenders only have 16 pins
        switch (iOp) {
            case BB_EXTIO_SET_MODE:
                bbepPCALPinMode(iPin, iVal);
                break;
            case BB_EXTIO_WRITE:
                bbepPCALDigitalWrite(iPin, iVal);
                break;
            case BB_EXTIO_READ:
                val = bbepPCALDigitalRead(iPin);
                break;
        }
    }
    return val;
} /* Inkplate5V2ExtIO() */

//
// Write 8 bits (_state.shift_data) to the shift register
//
void bbepSendShiftData(FASTEPDSTATE *pState)
{
    uint8_t uc = pState->shift_data;
//    Serial.printf("Sending shift data: 0x%02x\n", uc);
    // Clear STR (store) to allow updating the value
    gpio_set_level((gpio_num_t)pState->panelDef.ioShiftSTR, 0);
    for (int i=0; i<8; i++) { // bits get pushed in reverse order (bit 7 first)
        gpio_set_level((gpio_num_t)pState->panelDef.ioSCL, 0);
        if (uc & 0x80)
            gpio_set_level((gpio_num_t)pState->panelDef.ioSDA, 1);
        else
            gpio_set_level((gpio_num_t)pState->panelDef.ioSDA, 0);
        uc <<= 1;
        gpio_set_level((gpio_num_t)pState->panelDef.ioSCL, 1);
    }
    // set STR to write the new data to the output to pins
    gpio_set_level((gpio_num_t)pState->panelDef.ioShiftSTR, 1);
} /* bbepSendShiftData() */
//
// LilyGo T5S3 Pro control functions
//
int LilyGoEinkPower(void *pBBEP, int bOn)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    if (bOn == pState->pwr_on) return BBEP_SUCCESS; // already on
    if (bOn) {
        pState->shift_data |= 0x80; // OE on
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        pState->shift_data &= ~0x02; // !power_disable
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        pState->shift_data |= 0x08; // neg_power_enable
        bbepSendShiftData(pState);
        delayMicroseconds(500);
        pState->shift_data |= 0x04; // pos_power_enable
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        pState->shift_data |= 0x10; // stv = true
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPH, 1);
        pState->pwr_on = 1;
    } else { // off
        pState->shift_data &= ~0x04; // pos_power_enable = false
        bbepSendShiftData(pState);
        delayMicroseconds(10);
        pState->shift_data &= ~0x08; // neg_power_enable = false
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        pState->shift_data |= 0x02; // power_disable = true
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        pState->shift_data &= ~0x80; // OE off
        bbepSendShiftData(pState);
        delayMicroseconds(100);
        pState->shift_data &= ~0x10; // stv = false
        bbepSendShiftData(pState);
        pState->pwr_on = 0;
    }
    return BBEP_SUCCESS;
} /* LilyGoEinkPower() */

int LilyGoIOInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP; 
    bbepPinMode(pState->panelDef.ioSDA, OUTPUT);
    bbepPinMode(pState->panelDef.ioSCL, OUTPUT);
    gpio_set_level((gpio_num_t)pState->panelDef.ioSCL, 0);
    bbepPinMode(pState->panelDef.ioShiftSTR, OUTPUT);
    gpio_set_level((gpio_num_t)pState->panelDef.ioShiftSTR, 0);
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    pState->shift_data = 0x2; // power disable
    pState->shift_data |= 0x20; // ep_scan_direction
    pState->shift_data |= 0x10; // ep_stv
    bbepSendShiftData(pState);
    return BBEP_SUCCESS;

} /* LilyGoIOInit() */

void LilyGoRowControl(void *pBBEP, int iMode)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    if (iMode == ROW_START) {
        pState->shift_data |= 0x40; // ep_mode = true
        bbepSendShiftData(pState);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 1); // CKV on
        delayMicroseconds(7);
        pState->shift_data &= ~0x10; // spv = off
        bbepSendShiftData(pState);
        delayMicroseconds(10);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 1); // CKV on
        delayMicroseconds(8);
        pState->shift_data |= 0x10; // spv = on
        bbepSendShiftData(pState); 
        delayMicroseconds(10);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 1); // CKV on        
    } else if (iMode == ROW_STEP) {
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off
        pState->shift_data |= 0x01; // latch_enable = true
        bbepSendShiftData(pState);
        pState->shift_data &= ~0x01; // latch_enable = false
        bbepSendShiftData(pState);
    }
} /* LilyGoRowControl() */

// Control the DC/DC power circuit of the M5Stack PaperS3
//
int PaperS3EinkPower(void *pBBEP, int bOn)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    if (bOn == pState->pwr_on) return BBEP_SUCCESS; // already on
    if (bOn) {
        gpio_set_level((gpio_num_t)pState->panelDef.ioOE, 1);
        delayMicroseconds(100);
        gpio_set_level((gpio_num_t)pState->panelDef.ioPWR, 1);
        delayMicroseconds(100);
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPV, 1);
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPH, 1);
        pState->pwr_on = 1;
    } else { // power off
        gpio_set_level((gpio_num_t)pState->panelDef.ioPWR, 0);
        delay(1); // give a little time to power down
        gpio_set_level((gpio_num_t)pState->panelDef.ioOE, 0);
        delayMicroseconds(100);
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPV, 0);
        pState->pwr_on = 0;
    }
    return BBEP_SUCCESS;
} /* PaperS3EinkPower() */
#define TPS_REG_ENABLE 0x01
#define TPS_REG_INT2   0x08
#define TPS_REG_UPSEQ0 0x9
#define TPS_REG_UPSEQ1 0xa
#define TPS_REG_DWNSEQ0 0xb
#define TPS_REG_DWNSEQ1 0xc
#define TPS_REG_PG     0x0F

enum {
    EPD_POWER_DOWN_IDLE = 0,
    EPD_POWER_DOWN_WAIT_RAILS,
    EPD_POWER_DOWN_WAIT_DISCHARGE,
};

static uint32_t bbepPowerMillis(void)
{
#ifdef ARDUINO
    return millis();
#else
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
#endif
}

static bool bbepEPDiyV7OutputsOff(void)
{
    // PWRUP, VCOM_CTRL, WAKEUP, GMOD and OE must all be driven low.
    constexpr uint8_t mask = 0xae;
    uint8_t reg = 6;
    uint8_t value = 0xff;
    if (!bbepI2CWrite(0x20, &reg, 1) ||
        bbepI2CRead(0x20, &value, 1) != 1 || (value & mask) != 0)
        return false;
    reg = 0;
    return bbepI2CWrite(0x20, &reg, 1) &&
           bbepI2CRead(0x20, &value, 1) == 1 && (value & mask) == 0;
}

static void bbepEPDiyV7StartPowerDown(FASTEPDSTATE *pState)
{
    bbepPCA9535DigitalWrite(7, 0); // OE off
    bbepPCA9535DigitalWrite(5, 0); // GMOD off
    // Leave a guard after the last row and disable VCOM before the HV rails.
    delayMicroseconds(100);
    uint8_t enable[2] = {TPS_REG_ENABLE, 0x2f};
    bbepI2CWrite(0x68, enable, 2);
    bbepPCA9535DigitalWrite(2, 0);
    bbepPCA9535DigitalWrite(1, 0);
    pState->powerDownLastPG = 0xff;
    pState->powerDownFault = 0;
    pState->powerDownStartedMs = bbepPowerMillis();
    pState->powerDownPhase = EPD_POWER_DOWN_WAIT_RAILS;
    pState->pwr_on = 0;
}

bool EPDiyV7EinkPowerService(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    if (pState->powerDownPhase == EPD_POWER_DOWN_IDLE) return false;

    const uint32_t now = bbepPowerMillis();
    if (pState->powerDownPhase == EPD_POWER_DOWN_WAIT_RAILS) {
        uint8_t u8PG = 0xff;
        uint8_t reg = TPS_REG_PG;
        const bool bReadPG = bbepI2CWrite(0x68, &reg, 1) &&
                             bbepI2CRead(0x68, &u8PG, 1) == 1;
        pState->powerDownLastPG = u8PG;
        const bool bRailsOff = bReadPG && (u8PG & 0xfa) == 0;
        const bool bTimedOut =
            !bRailsOff &&
            (uint32_t)(now - pState->powerDownStartedMs) >= 200;
        if (bRailsOff || bTimedOut) {
            pState->powerDownFault = bTimedOut ? 1 : 0;
            pState->powerDownPhase = EPD_POWER_DOWN_WAIT_DISCHARGE;
            pState->powerDownDeadlineMs = now + 110;
#ifdef ARDUINO
            if (bTimedOut)
                Serial.printf("EPD power: OFF rail timeout PG=0x%02X\n", u8PG);
#endif
        }
    }

    if (pState->powerDownPhase == EPD_POWER_DOWN_WAIT_DISCHARGE &&
        (int32_t)(now - pState->powerDownDeadlineMs) >= 0) {
        uint8_t ucTemp[2] = {TPS_REG_ENABLE, 0x00};
        if (!bbepI2CWrite(0x68, ucTemp, 2)) // EPD_VDD (V3P3) off
            pState->powerDownFault = 1;
        delayMicroseconds(100);
        bbepPCA9535DigitalWrite(3, 0); // WAKEUP off / SLEEP
        if (!bbepEPDiyV7OutputsOff()) {
            pState->powerDownFault = 1;
#ifdef ARDUINO
            Serial.println("EPD power: shutdown control pin verification failed");
#endif
        }
        pState->powerDownPhase = EPD_POWER_DOWN_IDLE;
        return false;
    }
    return true;
}

int EPDiyV7EinkPower(void *pBBEP, int bOn)
{
FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
uint8_t ucTemp[4];
uint8_t u8Value = 0; // I/O bits for the PCA9535
int vcom;
static uint32_t u32PowerUpAttempt = 0;
const bool bED103TC2 = (pState->native_width == 1872 &&
                        pState->native_height == 1404);
const bool bED115OC1 = (pState->native_width == 2760 &&
                        pState->native_height == 2070);
const bool bSequencedPanel = bED103TC2 || bED115OC1;

    if (bOn == pState->pwr_on) return BBEP_SUCCESS;
    if (bOn) {
        const auto failedAfterPowerUp = [&]() {
            if (bSequencedPanel) {
                // PWRUP was asserted even though pwr_on was never set.
                bbepEPDiyV7StartPowerDown(pState);
                while (EPDiyV7EinkPowerService(pState)) vTaskDelay(1);
            }
            return BBEP_IO_ERROR;
        };
        const uint32_t u32Attempt = ++u32PowerUpAttempt;
        const uint8_t u8UPSEQ0 = bED103TC2 ? 0xe1 : 0xe4;
        const uint8_t u8UPSEQ1 = bED103TC2 ? 0xaa : 0x55;
        if (bED103TC2) {
            // Finish the previous shutdown before the TC2 cold-start reset.
            // Keep OC1's existing fast resume path separate.
            while (EPDiyV7EinkPowerService(pState)) vTaskDelay(1);
        }
        const bool bResumePowerDown =
            bED115OC1 &&
            pState->powerDownPhase != EPD_POWER_DOWN_IDLE;
        if (bResumePowerDown) {
            // VDD and WAKEUP are still high.  Cancelling the software tail
            // leaves PWRUP free to request a new cycle; the TPS completes its
            // current rail-down sequence before automatically powering up.
            pState->powerDownPhase = EPD_POWER_DOWN_IDLE;
            pState->powerDownFault = 0;
        } else {
        if (bED103TC2) {
            // ED103TC2 bring-up workaround: force a known SLEEP -> STANDBY
            // transition before programming E1/AA.  A previous failed power-up
            // can leave PWRUP/WAKEUP asserted while pwr_on is still 0, and
            // UPSEQx is writable only with WAKEUP high and PWRUP low.
            // This deliberately conservative 110-ms reset has been verified
            // with ED103TC2.  Keep it until TC2 startup is optimized separately.
            bbepPCA9535DigitalWrite(1, 0); // PWRUP off
            bbepPCA9535DigitalWrite(2, 0); // VCOM CTRL off
            bbepPCA9535DigitalWrite(3, 0); // WAKEUP off
            vTaskDelay(110); // allow the TPS active-discharge interval to finish
        }

        // Both panels require VDD before high voltage and no data activity
        // until VCOM is stable. Other panel types retain their legacy path.
        bbepPCA9535DigitalWrite(7, bSequencedPanel ? 0 : 1); // OE
        bbepPCA9535DigitalWrite(5, bSequencedPanel ? 0 : 1); // GMOD
        bbepPCA9535DigitalWrite(1, 0); // PWRUP must be low in STANDBY
        bbepPCA9535DigitalWrite(2, 0); // VCOM CTRL off while programming
        bbepPCA9535DigitalWrite(3, 1); // WAKEUP on

        if (bSequencedPanel) {
            vTaskDelay(4); // enter STANDBY and enable I2C before programming sequence

            const uint8_t u8DWNSEQ0 = bED115OC1 ? 0x1b : 0x1e;
            const uint8_t u8DWNSEQ1 = bED115OC1 ? 0x00 : 0xe0;
            const int iSeqBytes = 4;
            uint8_t u8SeqReadback[4] = {0, 0, 0, 0};
            int iWrite0OK = 0;
            int iWrite1OK = 0;
            int iWriteDwn0OK = 1;
            int iWriteDwn1OK = 1;
            int iReadAddrOK = 0;
            int iReadCount = 0;
            int iSeqTry = 0;
            bool bSequenceOK = false;
            for (iSeqTry = 1; iSeqTry <= 10; iSeqTry++) {
                ucTemp[0] = TPS_REG_UPSEQ0;
                ucTemp[1] = u8UPSEQ0;
                iWrite0OK = bbepI2CWrite(0x68, ucTemp, 2);

                ucTemp[0] = TPS_REG_UPSEQ1;
                ucTemp[1] = u8UPSEQ1;
                iWrite1OK = bbepI2CWrite(0x68, ucTemp, 2);

                ucTemp[0] = TPS_REG_DWNSEQ0;
                ucTemp[1] = u8DWNSEQ0;
                iWriteDwn0OK = bbepI2CWrite(0x68, ucTemp, 2);

                ucTemp[0] = TPS_REG_DWNSEQ1;
                ucTemp[1] = u8DWNSEQ1;
                iWriteDwn1OK = bbepI2CWrite(0x68, ucTemp, 2);

                uint8_t u8Register = TPS_REG_UPSEQ0;
                iReadAddrOK = bbepI2CWrite(0x68, &u8Register, 1);
                iReadCount = bbepI2CRead(0x68, u8SeqReadback, iSeqBytes);
                bSequenceOK = iWrite0OK && iWrite1OK &&
                    iWriteDwn0OK && iWriteDwn1OK && iReadAddrOK &&
                    iReadCount == iSeqBytes &&
                    u8SeqReadback[0] == u8UPSEQ0 &&
                    u8SeqReadback[1] == u8UPSEQ1 &&
                    u8SeqReadback[2] == u8DWNSEQ0 &&
                    u8SeqReadback[3] == u8DWNSEQ1;
                if (bSequenceOK) break;
                vTaskDelay(2);
            }
            if (!bSequenceOK) {
#ifdef ARDUINO
                Serial.println("EPD power: sequence programming FAILED; high voltage not started");
#endif
                bbepPCA9535DigitalWrite(3, 0); // return TPS to SLEEP
                pState->powerDownFault = !bbepEPDiyV7OutputsOff();
                return BBEP_IO_ERROR;
            }
        }

        if (bSequencedPanel) {
            // Program VCOM before it can be enabled, then turn on the TPS V3P3
            // switch (EPD_VDD) at least 100 us before any high-voltage rail.
            vcom = pState->iVCOM / -10;
            ucTemp[0] = 3;
            ucTemp[1] = (uint8_t)vcom;
            ucTemp[2] = (uint8_t)(vcom >> 8);
            bbepI2CWrite(0x68, ucTemp, 3);

            ucTemp[0] = TPS_REG_ENABLE;
            ucTemp[1] = 0x20; // V3P3_EN only; all high-voltage rails remain off
            bbepI2CWrite(0x68, ucTemp, 2);
            delayMicroseconds(100); // VDD before the first high-voltage rail
        }
        }

        if (bResumePowerDown) {
            // Do not mistake the previous cycle's still-high PWRGOOD for the
            // new cycle.  Wait only until the first rail actually drops; the
            // TPS then finishes its ordered power-down and honors the new
            // PWRUP rising edge automatically.
            int iOldGoodTimeout = 0;
            while (iOldGoodTimeout < 200 && bbepPCA9535DigitalRead(0)) {
                iOldGoodTimeout++;
                vTaskDelay(1);
            }
#ifdef ARDUINO
            if (iOldGoodTimeout >= 200)
                Serial.println("EPD power: old PWRGOOD did not clear");
#endif
        }
        bbepPCA9535DigitalWrite(1, 1); // PWRUP on
        if (!bSequencedPanel) {
            bbepPCA9535DigitalWrite(2, 1); // legacy VCOM CTRL timing
        }
        vTaskDelay(3); // allow time to power up
        int iPinTimeout = 0;
        while (iPinTimeout < 1000 && !bbepPCA9535DigitalRead(0)) {
            iPinTimeout++;
            vTaskDelay(1);
        }
        if (iPinTimeout >= 1000) {
            uint8_t u8PG = 0;
            uint8_t u8INT2 = 0;
            bbepI2CReadRegister(0x68, TPS_REG_PG, &u8PG, 1);
            // Read the latched rail fault immediately. Reading INT2 clears it.
            bbepI2CReadRegister(0x68, TPS_REG_INT2, &u8INT2, 1);
#ifdef ARDUINO
            Serial.printf("EPD power: ON attempt=%lu TIMEOUT "
                          "PCA_PWRGOOD=0 TPS_PG=0x%02X TPS_INT2=0x%02X "
                          "[VB_UV=%u VDDH_UV=%u VN_UV=%u VPOS_UV=%u "
                          "VEE_UV=%u VCOMF=%u VNEG_UV=%u EOC=%u]\n",
                          (unsigned long)u32Attempt, u8PG, u8INT2,
                          (u8INT2 >> 7) & 1, (u8INT2 >> 6) & 1,
                          (u8INT2 >> 5) & 1, (u8INT2 >> 4) & 1,
                          (u8INT2 >> 3) & 1, (u8INT2 >> 2) & 1,
                          (u8INT2 >> 1) & 1, u8INT2 & 1);
#endif
            return failedAfterPowerUp();
        }
        if (bSequencedPanel) {
            // VGG/VGH is now valid. Observe Tgv before VCOM, then enable it at
            // the value programmed in STANDBY and leave ample settling time
            // before enabling the panel drivers/data path (Tvd >= 100 us).
            delayMicroseconds(100);
            bbepPCA9535DigitalWrite(2, 1); // VCOM CTRL on
            ucTemp[0] = TPS_REG_ENABLE;
            ucTemp[1] = 0x3f; // V3P3 + VCOM + all four high-voltage rails
            bbepI2CWrite(0x68, ucTemp, 2);
            delayMicroseconds(1000);
            bbepPCA9535DigitalWrite(7, 1); // OE on after all supplies are stable
            bbepPCA9535DigitalWrite(5, 1); // GMOD on after all supplies are stable
        } else {
            ucTemp[0] = TPS_REG_ENABLE;
            ucTemp[1] = 0x3f; // enable output
            bbepI2CWrite(0x68, ucTemp, 2);
            // Set VCOM for the legacy path after the rails are enabled.
            vcom = pState->iVCOM / -10;
            ucTemp[0] = 3;
            ucTemp[1] = (uint8_t)vcom;
            ucTemp[2] = (uint8_t)(vcom >> 8);
            bbepI2CWrite(0x68, ucTemp, 3);
        }

        int iTimeout = 0;
        u8Value = 0;
        while (iTimeout < 400 && ((u8Value & 0xfa) != 0xfa)) {
            bbepI2CReadRegister(0x68, TPS_REG_PG, &u8Value, 1); // read power good
            iTimeout++;
            vTaskDelay(1);
        }
        if (iTimeout >= 400) {
#ifdef ARDUINO
            Serial.printf("EPD power: ON attempt=%lu TPS_PG TIMEOUT "
                          "value=0x%02X\n",
                          (unsigned long)u32Attempt, u8Value);
#endif
            return failedAfterPowerUp();
        }
        pState->pwr_on = 1;
    } else { // power off
        if (bSequencedPanel) {
            bbepEPDiyV7StartPowerDown(pState);
        } else {
            // Other panel types retain their legacy power-down behavior.
            bbepPCA9535DigitalWrite(7, 0); // OE off
            bbepPCA9535DigitalWrite(5, 0); // GMOD off
            bbepPCA9535DigitalWrite(1, 0); // PWRUP off
            bbepPCA9535DigitalWrite(2, 0); // VCOM CTRL off
            int iTimeout = 0;
            while (iTimeout < 400 && bbepPCA9535DigitalRead(0)) {
                iTimeout++;
                vTaskDelay(1);
            }
            bbepPCA9535DigitalWrite(3, 0); // WAKEUP off
            pState->pwr_on = 0;
            if (iTimeout >= 400) {
                uint8_t u8PG = 0;
                bbepI2CReadRegister(0x68, TPS_REG_PG, &u8PG, 1);
#ifdef ARDUINO
                Serial.printf("EPD power: OFF TIMEOUT PCA_PWRGOOD=1 "
                              "TPS_PG=0x%02X\n", u8PG);
#endif
                return BBEP_IO_ERROR;
            }
        }
    }
    return BBEP_SUCCESS;
} /* EPDiyV7EinkPower() */

int EPDiyV7RAWEinkPower(void *pBBEP, int bOn)
{
FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
uint8_t ucTemp[4];
uint8_t u8Value = 0; // I/O bits for the PCA9535
int vcom;

    if (bOn == pState->pwr_on) return BBEP_SUCCESS;
    if (bOn) {
        //  u8Value |= 4; // STV on DEBUG - not sure why it's not used
        gpio_set_level((gpio_num_t)pState->panelDef.ioOE, 1); // OE on
        gpio_set_level((gpio_num_t)10, 1); // EP_MODE/GMOD on
        gpio_set_level((gpio_num_t)14, 1); // WAKEUP on
        gpio_set_level((gpio_num_t)11, 1); // PWRUP on
        gpio_set_level((gpio_num_t)12, 1); // VCOM CTRL on
        vTaskDelay(1); // allow time to power up
      //  while (!gpio_get_level((gpio_num_t)47)) { }
        ucTemp[0] = TPS_REG_ENABLE;
        ucTemp[1] = 0x3f; // enable output
        bbepI2CWrite(0x68, ucTemp, 2);
        // set VCOM
        vcom = pState->iVCOM / -10; // convert to TPS format
        ucTemp[0] = 3; // vcom voltage register 3+4 = L + H
        ucTemp[1] = (uint8_t)(vcom);
        ucTemp[2] = (uint8_t)(vcom >> 8);
        bbepI2CWrite(0x68, ucTemp, 3);

        int iTimeout = 0;
        u8Value = 0;
        while (iTimeout < 400 && ((u8Value & 0xfa) != 0xfa)) {
            bbepI2CReadRegister(0x68, TPS_REG_PG, &u8Value, 1); // read power good
            iTimeout++;
            vTaskDelay(1);
        }
        if (iTimeout >= 400) {
            // Serial.println("The power_good signal never arrived!");
            return BBEP_IO_ERROR;
        }
        pState->pwr_on = 1;
    } else { // power off
        gpio_set_level((gpio_num_t)pState->panelDef.ioOE, 0); // OE off
        gpio_set_level((gpio_num_t)10, 0); // EP_MODE/GMOD off
        gpio_set_level((gpio_num_t)12, 0); // VCOM CTRL off
        gpio_set_level((gpio_num_t)11, 0); // PWRUP off
        gpio_set_level((gpio_num_t)14, 0); // WAKEUP off
        pState->pwr_on = 0;
    }
    return BBEP_SUCCESS;
} /* EPDiyV7RAWEinkPower() */

int epdInkyEinkPower(void *pBBEP, int bOn)
{
FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
uint8_t ucTemp[4];
uint8_t u8Value = 0; // I/O bits for the PCA9535
int vcom;

    if (bOn == pState->pwr_on) return BBEP_SUCCESS;
    if (bOn) {
        //  u8Value |= 4; // STV on DEBUG - not sure why it's not used
        gpio_set_level((gpio_num_t)pState->panelDef.ioOE, 1); // OE on
        gpio_set_level((gpio_num_t)52, 1); // EP_MODE/GMOD on
        gpio_set_level((gpio_num_t)37, 1); // WAKEUP on
        gpio_set_level((gpio_num_t)26, 1); // PWRUP on
        gpio_set_level((gpio_num_t)49, 1); // VCOM CTRL on
        vTaskDelay(3); // allow time to power up
//        ucTemp[0] = TPS_REG_UPSEQ0;
//        ucTemp[1] = 0xe1;
//        bbepI2CWrite(0x68, ucTemp, 2);

//        ucTemp[0] = TPS_REG_UPSEQ1;
//        ucTemp[1] = 0xaa;
//        bbepI2CWrite(0x68, ucTemp, 2);

        ucTemp[0] = TPS_REG_ENABLE;
        ucTemp[1] = 0x3f; // enable output
        bbepI2CWrite(0x68, ucTemp, 2);
        // set VCOM (usually -1.6v (-1600))
        vcom = pState->iVCOM / -10; // convert to TPS format
        ucTemp[0] = 3; // vcom voltage register 3+4 = L + H
        ucTemp[1] = (uint8_t)vcom;
        ucTemp[2] = (uint8_t)(vcom >> 8);
        bbepI2CWrite(0x68, ucTemp, 3);

        int iTimeout = 0;
        u8Value = 0;
        while (iTimeout < 400 && ((u8Value & 0xfa) != 0xfa)) {
            bbepI2CReadRegister(0x68, TPS_REG_PG, &u8Value, 1); // read power good
            iTimeout++;
            vTaskDelay(1);
        }
        if (iTimeout >= 400) {
            // Serial.println("The power_good signal never arrived!");
            return BBEP_IO_ERROR;
        }
        pState->pwr_on = 1;
    } else { // power off
        gpio_set_level((gpio_num_t)pState->panelDef.ioOE, 0); // OE off
        gpio_set_level((gpio_num_t)52, 0); // EP_MODE/GMOD off
        gpio_set_level((gpio_num_t)49, 0); // VCOM CTRL off
        gpio_set_level((gpio_num_t)26, 0); // PWRUP off
        gpio_set_level((gpio_num_t)37, 0); // WAKEUP off
        pState->pwr_on = 0;
    }
    return BBEP_SUCCESS;
} /* epdInkyEinkPower() */

int Inkplate6PlusEinkPower(void *pBBEP, int bOn)
{
FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
uint8_t ucTemp[4];

    if (bOn == pState->pwr_on) return BBEP_SUCCESS;
    if (bOn) {
        bbepMCPDigitalWrite(pState->panelDef.ioShiftSTR, 1); // WAKEUP on;
        delay(5);
        ucTemp[0] = 0x09;
        ucTemp[1] = 0xe1;
        bbepI2CWrite(0x48, ucTemp, 2);
        // Enable all rails
        ucTemp[0] = 0x01;
        ucTemp[1] = 0x3f;
        bbepI2CWrite(0x48, ucTemp, 2);
        bbepMCPDigitalWrite(pState->panelDef.ioPWR, 1); // PWRUP on;
        //pinsAsOutputs();
        gpio_set_level((gpio_num_t)pState->panelDef.ioLE, 0); // LE off;
        bbepMCPDigitalWrite(pState->panelDef.ioOE, 0); // OE off;
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPH, 1); // SPH on;
        bbepMCPDigitalWrite(1, 1); // GMOD on
        bbepMCPDigitalWrite((uint8_t)pState->panelDef.ioSPV, 1); // SPV on;
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off;
        bbepMCPDigitalWrite(pState->panelDef.ioShiftMask, 1); // VCOM on;
        unsigned long timer = millis();
        do {
            delay(1);
        } while (!bbepReadPowerGood() && (millis() - timer) < 250);
        if ((millis() - timer) >= 250) {
            bbepMCPDigitalWrite(pState->panelDef.ioShiftMask, 0); // VCOM off;
            bbepMCPDigitalWrite(pState->panelDef.ioPWR, 0); // PWR off;
            return BBEP_IO_ERROR;
        }
        bbepMCPDigitalWrite(pState->panelDef.ioOE, 1); // OE on;
        pState->pwr_on = 1;
    } else { // power off
        bbepMCPDigitalWrite(pState->panelDef.ioOE, 0); // OE off;
        bbepMCPDigitalWrite(1, 0); // GMODE off;
        bbepMCPDigitalWrite(pState->panelDef.ioLE, 0); // LE off;
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPH, 0); //SPH off;
        bbepMCPDigitalWrite(pState->panelDef.ioSPV, 0); //SPV off;
        bbepMCPDigitalWrite(pState->panelDef.ioShiftMask, 0); // VCOM off;
        bbepMCPDigitalWrite(pState->panelDef.ioPWR, 0); // PWR off;
        pState->pwr_on = 0;
    }
    return BBEP_SUCCESS;
}
int Inkplate5V2EinkPower(void *pBBEP, int bOn)
{
FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
uint8_t ucTemp[4];

    if (bOn == pState->pwr_on) return BBEP_SUCCESS;
    if (bOn) {
        bbepPCALDigitalWrite(pState->panelDef.ioShiftSTR, 1); // WAKEUP on;
        delay(5);
        ucTemp[0] = 0x09;
        ucTemp[1] = 0xe1;
        bbepI2CWrite(0x48, ucTemp, 2);
        // Enable all rails
        ucTemp[0] = 0x01;
        ucTemp[1] = 0x3f;
        bbepI2CWrite(0x48, ucTemp, 2);
        bbepPCALDigitalWrite(pState->panelDef.ioPWR, 1); // PWR on;
        //pinsAsOutputs();
        gpio_set_level((gpio_num_t)pState->panelDef.ioLE, 0); // LE off;
        bbepPCALDigitalWrite(pState->panelDef.ioOE, 0); // OE off;
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPH, 1); // SPH on;
        bbepPCALDigitalWrite(1, 1); // GMODE on
        bbepPCALDigitalWrite((uint8_t)pState->panelDef.ioSPV, 1); // SPV on;
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off;
        bbepPCALDigitalWrite(pState->panelDef.ioShiftMask, 1); // VCOM on;
        unsigned long timer = millis();
        do {
            delay(1);
        } while (!bbepReadPowerGood() && (millis() - timer) < 250);
        if ((millis() - timer) >= 250) {
            bbepPCALDigitalWrite(pState->panelDef.ioShiftMask, 0); // VCOM off;
            bbepPCALDigitalWrite(pState->panelDef.ioPWR, 0); // PWR off;
            return BBEP_IO_ERROR;
        }
        bbepPCALDigitalWrite(pState->panelDef.ioOE, 1); // OE on;
        pState->pwr_on = 1;
    } else { // power off
        bbepPCALDigitalWrite(pState->panelDef.ioOE, 0); // OE off;
        bbepPCALDigitalWrite(1, 0); // GMODE off;
        bbepPCALDigitalWrite(pState->panelDef.ioLE, 0); // LE off;
        gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 0); // CKV off
        gpio_set_level((gpio_num_t)pState->panelDef.ioSPH, 0); // SPH off;
        bbepPCALDigitalWrite(pState->panelDef.ioSPV, 0); // SPV off;
        bbepPCALDigitalWrite(pState->panelDef.ioShiftMask, 0); // VCOM off;
        bbepPCALDigitalWrite(pState->panelDef.ioPWR, 0); // PWR off;
        pState->pwr_on = 0;
    }
    return BBEP_SUCCESS;
}
//
// Initialize the (non parallel data) lines of the M5Stack PaperS3
//
int PaperS3IOInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    bbepPinMode(pState->panelDef.ioPWR, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPV, OUTPUT);
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
    bbepPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    return BBEP_SUCCESS;
} /* PaperS3IOInit() */
//
// Shut down the IO to save power (EPDiy V7 PCB)
//
void EPDiyV7IODeInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    bbepPinMode(pState->panelDef.ioSPV, INPUT); // set I/O to high impedance
    bbepPinMode(pState->panelDef.ioCKV, INPUT);
    bbepPinMode(pState->panelDef.ioSPH, INPUT);
//    if (pState->panelDef.ioOE < 0x100) bbepPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, INPUT);
    bbepPinMode(pState->panelDef.ioCL, INPUT);
    bbepPCA9535DigitalWrite(3, 1); // turn TPS65185 WAKEUP off
} /* EPDiyV7IODeInit() */
//
// Initialize the IO for the EPDiy V7 PCB
//
int EPDiyV7IOInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
//    if (pState->panelDef.ioPWR < 0x100) bbepPinMode(pState->panelDef.ioPWR, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPV, OUTPUT);
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
//    if (pState->panelDef.ioOE < 0x100) bbepPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    bbepI2CInit((uint8_t)pState->panelDef.ioSDA, (uint8_t)pState->panelDef.ioSCL, pState->bit_bang);
    bbepI2CReadRegister(0x20, 0, ioRegs, 8); // preserve board-owned port 1
    for (int i=1; i<4; i++) { // set 1-7 bits as outputs
        bbepPCA9535DigitalWrite(i, 0); // set outputs low
        bbepPCA9535PinMode(i, OUTPUT); // latch first: no brief TPS enable pulse
    }
    for (int i=5; i<8; i++) {
        bbepPCA9535DigitalWrite(i, 0); // set outputs low
        bbepPCA9535PinMode(i, OUTPUT);
    }
    bbepPCA9535PinMode(0, INPUT); // TPS_PWR_GOOD
    bbepPCA9535PinMode(4, INPUT); // TPS_nINT
    bbepPCA9535PinMode(6, OUTPUT); // ISEL / OC1: 1=16-bit bus, 0=8-bit bus
    bbepPCA9535DigitalWrite(6, (pState->panelDef.bus_width == 16) ? 1 : 0);
    
    return BBEP_SUCCESS;
} /* EPDiyV7IOInit() */
//
// Initialize the IO for the V7 RAW PCB
//
int EPDiyV7RAWIOInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    bbepPinMode(pState->panelDef.ioPWR, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPV, OUTPUT);
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
    bbepPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    bbepPinMode(10, OUTPUT); // EP_MODE
    bbepPinMode(11, OUTPUT); // TPS_PWRUP
    bbepPinMode(12, OUTPUT); // TPS_VCOM_CTRL
    bbepPinMode(14, OUTPUT); // TPS_WAKEUP
    bbepPinMode(47, INPUT); // TPS_POWER_GOOD
    return BBEP_SUCCESS;
} /* EPDiyV7RAWIOInit() */

//
// Initialize the IO for the epdInky P4 PCB
//  
int epdInkyIOInit(void *pBBEP)
{       
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    bbepI2CInit((uint8_t)pState->panelDef.ioSDA, (uint8_t)pState->panelDef.ioSCL, pState->bit_bang);
    bbepPinMode(pState->panelDef.ioPWR, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPV, OUTPUT);
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
    bbepPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    bbepPinMode(52, OUTPUT); // EP_MODE
    bbepPinMode(26, OUTPUT); // TPS_PWRUP
    bbepPinMode(49, OUTPUT); // TPS_VCOM_CTRL
    bbepPinMode(37, OUTPUT); // TPS_WAKEUP
    bbepPinMode(27, INPUT); // TPS_POWER_GOOD
    return BBEP_SUCCESS;
} /* epdInkyIOInit() */

//
// Initialize the IO for the Inkplate6PLUS
//
int Inkplate6PlusIOInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    bbepI2CInit((uint8_t)pState->panelDef.ioSDA, (uint8_t)pState->panelDef.ioSCL, pState->bit_bang);
    bbepMCP23017Init();
    bbepMCPPinMode(pState->panelDef.ioShiftMask, OUTPUT); // VCOM
    bbepMCPPinMode(pState->panelDef.ioPWR, OUTPUT); // PWRUP
    bbepMCPPinMode(pState->panelDef.ioShiftSTR, OUTPUT); // WAKEUP
    bbepMCPPinMode(8, OUTPUT);
    bbepMCPDigitalWrite(8, HIGH);
    bbepMCPPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepMCPPinMode(1, OUTPUT); // GMODE
    bbepMCPPinMode(pState->panelDef.ioSPV, OUTPUT);
    bbepMCPDigitalWrite(pState->panelDef.ioShiftSTR, 1); // WAKEUP on
    delay(1);
    bbepTPS65186Init(pState);
    delay(1);
    bbepMCPDigitalWrite(pState->panelDef.ioShiftSTR, 0); // WAKEUP off
    return BBEP_SUCCESS;
} /* Inkplate6PlusIOInit() */

int Inkplate5V2IOInit(void *pBBEP)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    bbepI2CInit((uint8_t)pState->panelDef.ioSDA, (uint8_t)pState->panelDef.ioSCL, pState->bit_bang);
    bbepPCAL6416Init();
    bbepPCALDigitalWrite(9, LOW);
    bbepPinMode(pState->panelDef.ioCKV, OUTPUT);
    bbepPinMode(pState->panelDef.ioSPH, OUTPUT);
    bbepPinMode(pState->panelDef.ioLE, OUTPUT);
    bbepPinMode(pState->panelDef.ioCL, OUTPUT);
    bbepPCALPinMode(pState->panelDef.ioShiftMask, OUTPUT); // VCOM
    bbepPCALPinMode(pState->panelDef.ioPWR, OUTPUT); // PWRUP
    bbepPCALPinMode(pState->panelDef.ioShiftSTR, OUTPUT); // WAKEUP
    bbepPCALPinMode(8, OUTPUT);
    bbepPCALDigitalWrite(8, HIGH);
    bbepPCALPinMode(pState->panelDef.ioOE, OUTPUT);
    bbepPCALPinMode(1, OUTPUT); // GMODE
    bbepPCALPinMode(pState->panelDef.ioSPV, OUTPUT);
    bbepPCALDigitalWrite(pState->panelDef.ioShiftSTR, 1); // WAKEUP on
    delay(1);
    bbepTPS65186Init(pState);
    delay(1);
    bbepPCALDigitalWrite(pState->panelDef.ioShiftSTR, 0); // WAKEUP off
    return BBEP_SUCCESS;
} /* Inkplate5V2IOInit() */
//
// Start or step the current row on the M5Stack PaperS3
//
void PaperS3RowControl(void *pBBEP, int iType)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    gpio_num_t ckv = (gpio_num_t)pState->panelDef.ioCKV;
    gpio_num_t spv = (gpio_num_t)pState->panelDef.ioSPV;
    gpio_num_t le = (gpio_num_t)pState->panelDef.ioLE;

    if (iType == ROW_START) {
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(7);
        gpio_set_level(spv, 0); // SPV off
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(8);                    
        gpio_set_level(spv, 1); // SPV on
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
    } else if (iType == ROW_STEP) {
        gpio_set_level(ckv, 0); // CKV off
        gpio_set_level(le, 1); // LE toggle
        gpio_set_level(le, 0);
        delayMicroseconds(0);
    }
} /* PaperS3RowControl() */

void EPDiyV7RowControl(void *pBBEP, int iType)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    gpio_num_t ckv = (gpio_num_t)pState->panelDef.ioCKV;
    gpio_num_t spv = (gpio_num_t)pState->panelDef.ioSPV;
    gpio_num_t le = (gpio_num_t)pState->panelDef.ioLE;

    if (iType == ROW_START) {
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(7);
        gpio_set_level(spv, 0); // SPV off
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(8);                    
        gpio_set_level(spv, 1); // SPV on
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
    } else if (iType == ROW_STEP) {
        gpio_set_level(ckv, 0); // CKV off
        gpio_set_level(le, 1); // LE toggle
        gpio_set_level(le, 0);
        delayMicroseconds(0);
    }
}
void Inkplate6PlusRowControl(void *pBBEP, int iType)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    gpio_num_t ckv = (gpio_num_t)pState->panelDef.ioCKV;
    gpio_num_t spv = (gpio_num_t)pState->panelDef.ioSPV;
    gpio_num_t le = (gpio_num_t)pState->panelDef.ioLE;

    if (iType == ROW_START) {
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(7);
        bbepMCPDigitalWrite(spv, 0);
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(8);                    
        bbepMCPDigitalWrite(spv, 1); // SPV on
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        bbepMCPDigitalWrite(pState->panelDef.ioOE, 1);
        gpio_set_level(ckv, 1); // CKV on
    } else if (iType == ROW_STEP) {
        gpio_set_level(ckv, 0); // CKV off
        gpio_set_level(le, 1); // LE toggle
        gpio_set_level(le, 0);
        delayMicroseconds(0);
    }
}
void Inkplate5V2RowControl(void *pBBEP, int iType)
{
    FASTEPDSTATE *pState = (FASTEPDSTATE *)pBBEP;
    gpio_num_t ckv = (gpio_num_t)pState->panelDef.ioCKV;
    gpio_num_t spv = (gpio_num_t)pState->panelDef.ioSPV;
    gpio_num_t le = (gpio_num_t)pState->panelDef.ioLE;

    if (iType == ROW_START) {
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(7);
        bbepPCALDigitalWrite(spv, 0);
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(8);                    
        bbepPCALDigitalWrite(spv, 1); // SPV on
        delayMicroseconds(10);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        gpio_set_level(ckv, 1); // CKV on
        delayMicroseconds(18);
        gpio_set_level(ckv, 0); // CKV off
        delayMicroseconds(0);
        bbepPCALDigitalWrite(pState->panelDef.ioOE, 1); // OE on
        gpio_set_level(ckv, 1); // CKV on
    } else if (iType == ROW_STEP) {
        gpio_set_level(ckv, 0); // CKV off
        gpio_set_level(le, 1); // LE toggle
        gpio_set_level(le, 0);
        delayMicroseconds(0);
    }
}
void bbepRowControl(FASTEPDSTATE *pState, int iType)
{
    (*(pState->pfnRowControl))(pState, iType);
    return;
} /* bbepRowControl() */

// Keep the complete DMA transactions disjoint, including trailing clocks.
// ED115OC1 has a 690-byte payload, which also needs alignment padding between
// the two buffers (the transmitted byte count itself stays unchanged).
static int bbepDMAStride(const FASTEPDSTATE *pState)
{
    return (pState->native_width / 4 + pState->panelDef.iLinePadding + 15) & ~15;
}

static int bbepWaitDMA(void)
{
    if (dma_is_done) return BBEP_SUCCESS;
    const uint32_t started = (uint32_t)micros();
    while (!dma_is_done) {
        if ((uint32_t)((uint32_t)micros() - started) >= 100000U) {
#ifdef ARDUINO
            Serial.println("EPD: row DMA completion timeout");
#endif
            // Do not pretend that an outstanding DMA owns no buffer. A later
            // update must wait for its real completion before reusing memory.
            return BBEP_IO_ERROR;
        }
        delayMicroseconds(1);
    }
    return BBEP_SUCCESS;
}

static int bbepUpdateError(FASTEPDSTATE *pState, int error)
{
    pState->last_error = error;
    if (pState->pfnEinkPower) (*pState->pfnEinkPower)(pState, 0);
    return error;
}

int bbepWriteRow(FASTEPDSTATE *pState, uint8_t *pData, int iLen, int bRowStep)
{
    if (bbepWaitDMA() != BBEP_SUCCESS) return BBEP_IO_ERROR;
    if (pState->pfnUpdateCallback &&
        ((++pState->updateCallbackDivider & 31U) == 0)) {
        (*pState->pfnUpdateCallback)(pState->pUpdateCallbackUser);
    }
    if (bRowStep) {
        bbepRowControl(pState, ROW_STEP);
    }
    if (bSlowSPH) {
        gpio_set_level(u8SPH, 0); // SPH/CS active
    }
    memset(pData + iLen, 0, pState->panelDef.iLinePadding);
    dma_is_done = false;
    gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 1); // CKV on
    const esp_err_t err = esp_lcd_panel_io_tx_color(io_handle, -1, pData, iLen + pState->panelDef.iLinePadding);
    if (err != ESP_OK) {
        // Rejected transactions do not produce a completion callback.
        dma_is_done = true;
        if (bSlowSPH) gpio_set_level(u8SPH, 1);
#ifdef ARDUINO
        Serial.printf("EPD: row DMA submission failed rc=%d\n", (int)err);
#endif
        return BBEP_IO_ERROR;
    }
    return BBEP_SUCCESS;
} /* bbepWriteRow() */

// One source byte always represents eight monochrome pixels. Iterating by
// bytes also handles the last eight pixels of widths such as 2760 and 1448.
static void bbepMonoRow(const FASTEPDSTATE *pState, uint8_t *dst,
                        const uint8_t *src, uint8_t invert)
{
    const int count = pState->native_width / 8;
    const bool mirror = (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) != 0;
    const uint16_t invert16 = invert ? 0xffff : 0;
    for (int x = 0; x < count; ++x) {
        const uint8_t pixel = src[mirror ? count - 1 - x : x] ^ invert;
        const uint16_t code = LUTB_16[pixel] ^ invert16;
        memcpy(dst + x * 2, &code, sizeof(code));
    }
}

static void bbepGrayRow(const FASTEPDSTATE *pState, uint8_t *dst,
                        const uint8_t *src, const uint8_t *upper,
                        const uint8_t *lower, uint8_t invert)
{
    const int count = pState->native_width / 4;
    if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
        for (int x = 0; x < count; ++x)
            dst[x] = invert ^ (upper[src[count * 2 - 1 - x * 2] ^ invert] |
                               lower[src[count * 2 - 2 - x * 2] ^ invert]);
    } else {
        int x = 0;
        for (; x + 3 < count; x += 4, src += 8) {
            dst[x]     = invert ^ (upper[src[0] ^ invert] | lower[src[1] ^ invert]);
            dst[x + 1] = invert ^ (upper[src[2] ^ invert] | lower[src[3] ^ invert]);
            dst[x + 2] = invert ^ (upper[src[4] ^ invert] | lower[src[5] ^ invert]);
            dst[x + 3] = invert ^ (upper[src[6] ^ invert] | lower[src[7] ^ invert]);
        }
        for (; x < count; ++x, src += 2)
            dst[x] = invert ^ (upper[src[0] ^ invert] | lower[src[1] ^ invert]);
    }
}

uint8_t TPS65185PowerGood(void)
{
uint8_t ucTemp[4];

    bbepI2CReadRegister(0x68, 0x0f, ucTemp, 1);
    return ucTemp[0];
}
//
// Initialize the board-specific I/O components (IOInit callback)
// and then initialize the ESP32 LCD API to drive the parallel data bus
//
int bbepIOInit(FASTEPDSTATE *pState)
{
    #ifndef ARDUINO
        esp_log_level_set("gpio", ESP_LOG_NONE);
    #endif
    int rc = (*(pState->pfnIOInit))(pState);
    if (rc != BBEP_SUCCESS) return rc;
    pState->iPartialPasses = 4; // N.B. The default number of passes for partial updates
    pState->iFullPasses = 5; // the default number of passes for smooth and full updates
    // Initialize the ESP32 LCD API to drive parallel data at high speed
    // The code forces the use of a D/C pin, so we must assign it to an unused GPIO on each device
    s3_bus_config.dc_gpio_num = (gpio_num_t)pState->panelDef.ioDCDummy;
    s3_bus_config.wr_gpio_num = (gpio_num_t)pState->panelDef.ioCL;
    s3_bus_config.bus_width = pState->panelDef.bus_width;
    for (int i=0; i<pState->panelDef.bus_width; i++) {
        s3_bus_config.data_gpio_nums[i] = pState->panelDef.data[i];
    }   
    ESP_ERROR_CHECK(esp_lcd_new_i80_bus(&s3_bus_config, &i80_bus));
    s3_io_config.pclk_hz = pState->panelDef.bus_speed;
    if (pState->panelDef.flags & BB_PANEL_FLAG_SLOW_SPH) {
        bSlowSPH = 1;
        u8SPH = (gpio_num_t)pState->panelDef.ioSPH;
        u8CKV = (gpio_num_t)pState->panelDef.ioCKV;
        s3_io_config.cs_gpio_num = -1; // disable hardware CS
    } else {
        s3_io_config.cs_gpio_num = (gpio_num_t)pState->panelDef.ioSPH;
    }
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i80(i80_bus, &s3_io_config, &io_handle));
    dma_is_done = true;
    //Serial.println("IO init done");
    return BBEP_SUCCESS;
} /* bbepIOInit() */
//
// For displays with pre-defined configurations (size, speed, flags, gray matrix)
//
int bbepSetDefinedPanel(FASTEPDSTATE *pState, int iPanel)
{
    if (!pState) return BBEP_ERROR_BAD_PARAMETER;
    if (iPanel < 0 || iPanel >= BBEP_DISPLAY_COUNT) return BBEP_ERROR_BAD_PARAMETER;
    int rc;
    switch (iPanel) {
        case BBEP_DISPLAY_EC060TC1:
            rc = bbepSetPanelSize(pState, 1024, 758, BB_PANEL_FLAG_NONE, -1600);
            if (rc != BBEP_SUCCESS) return rc;
            return bbepSetCustomMatrix(pState, u8SixInchMatrix, sizeof(u8SixInchMatrix));
        case BBEP_DISPLAY_EC060KD1:
            rc = bbepSetPanelSize(pState, 1448, 1072, BB_PANEL_FLAG_NONE, -1600);
            if (rc != BBEP_SUCCESS) return rc;
            return bbepSetCustomMatrix(pState, u8SixInchMatrix, sizeof(u8SixInchMatrix));
        case BBEP_DISPLAY_ED0970TC1:
            rc = bbepSetPanelSize(pState, 1280, 825, BB_PANEL_FLAG_NONE, -1600);
            if (rc != BBEP_SUCCESS) return rc;
            return bbepSetCustomMatrix(pState, u8NineInchMatrix, sizeof(u8NineInchMatrix));
        case BBEP_DISPLAY_ED103TC2:
            rc = bbepSetPanelSize(pState, 1872, 1404, BB_PANEL_FLAG_MIRROR_X, -1600);
            if (rc != BBEP_SUCCESS) return rc;
            return bbepSetCustomMatrix(pState, u8TenPointThreeMatrix, sizeof(u8TenPointThreeMatrix));
        case BBEP_DISPLAY_ED052TC4:
            rc = bbepSetPanelSize(pState, 1280, 720, BB_PANEL_FLAG_MIRROR_X, -1600);
            if (rc != BBEP_SUCCESS) return rc;
            return bbepSetCustomMatrix(pState, u8FivePointTwoMatrix, sizeof(u8FivePointTwoMatrix));
        case BBEP_DISPLAY_ED115OC1:
            // Experimental ED115OC1 VCOM value matching current FastEPD upstream.
            // This is a comparison test, not a substitute for panel-specific calibration.
            rc = bbepSetPanelSize(pState, 2760, 2070, BB_PANEL_FLAG_NONE, -1000);
            if (rc != BBEP_SUCCESS) return rc;
            return bbepSetCustomMatrix(pState, u8ED115OC1Matrix, sizeof(u8ED115OC1Matrix));
    } // switch on panel
    return BBEP_SUCCESS;
} /* bbepSetDefinedPanel() */
//
// For board definitions without an associated display (e.g. EPDiy V7 PCB)
// Set the display size and flags
//
int bbepSetPanelSize(FASTEPDSTATE *pState, int width, int height, int flags, int iVCOM) {
    int iPasses;
    uint8_t *pMatrix;

    if (!pState || width <= 0 || height <= 0) return BBEP_ERROR_BAD_PARAMETER;
    if (pState->iPanelType != BB_PANEL_VIRTUAL &&
        ((width & 7) || width / 4 + pState->panelDef.iLinePadding > MAX_TX_SIZE ||
         pState->panelDef.iLinePadding < 0)) return BBEP_ERROR_BAD_PARAMETER;
    if (pState->pCurrent) return BBEP_ERROR_BAD_PARAMETER; // panel size is already set

    pState->width = pState->native_width = width;
    pState->height = pState->native_height = height;
    pState->iFlags = flags;
    pState->iVCOM = iVCOM;
    // 4bpp streams directly into DMA. In 1bpp the same arena holds the
    // current plane, history and expanded 2bpp drive codes, all disjoint.
    const size_t pixels = (size_t)width * height;
    const size_t monoStride = (pixels / 8 + 15) & ~(size_t)15;
    const size_t arenaSize = pState->iPanelType == BB_PANEL_VIRTUAL
        ? pixels / 2 : 2 * monoStride + pixels / 4;
    pState->pCurrent = (uint8_t *)heap_caps_aligned_alloc(16, arenaSize, MALLOC_CAP_SPIRAM);
    if (!pState->pCurrent) return BBEP_ERROR_NO_MEMORY;
    if (pState->iPanelType == BB_PANEL_VIRTUAL) {
        return BBEP_SUCCESS; // for graphics only
    }
    pState->pPrevious = pState->pCurrent + monoStride;
    pState->pTemp = pState->pCurrent + 2 * monoStride;
    // Each DMA slot includes its own trailing clocks and alignment bytes.
    pState->dma_buf = (uint8_t *)heap_caps_aligned_alloc(
        16, 2 * bbepDMAStride(pState), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    iPasses = (pState->panelDef.iMatrixSize / 16);
    uint8_t *grayLower = (uint8_t *)malloc(256 * iPasses);
    uint8_t *grayUpper = (uint8_t *)malloc(256 * iPasses);
    if (!pState->dma_buf || !grayLower || !grayUpper) {
        free(grayLower);
        free(grayUpper);
        free(pState->dma_buf);
        free(pState->pCurrent);
        pState->dma_buf = pState->pTemp = pState->pPrevious = pState->pCurrent = NULL;
        return BBEP_ERROR_NO_MEMORY;
    }
    memset(pState->dma_buf, 0, 2 * bbepDMAStride(pState));
    free(pGrayLower);
    free(pGrayUpper);
    pGrayLower = grayLower;
    pGrayUpper = grayUpper;
    //Serial.printf("passes = %d\n", iPasses);
    // Prepare grayscale lookup tables
    pMatrix = (uint8_t *)pState->panelDef.pGrayMatrix;
    for (int j = 0; j < iPasses; j++) {
        for (int i = 0; i < 256; i++) {
            if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                pGrayLower[j * 256 + i] = (pMatrix[((i & 0xf)*iPasses)+j] << 2) | (pMatrix[((i >> 4)*iPasses)+j]);
                pGrayUpper[j * 256 + i] = ((pMatrix[((i & 0xf)*iPasses)+j] << 2) | (pMatrix[((i >> 4)*iPasses)+j])) << 4;
            } else {
                pGrayLower[j * 256 + i] = (pMatrix[((i >> 4)*iPasses)+j] << 2) | (pMatrix[((i & 0xf)*iPasses)+j]);
                pGrayUpper[j * 256 + i] = ((pMatrix[((i >> 4)*iPasses)+j] << 2) | (pMatrix[((i & 0xf)*iPasses)+j])) << 4;
            }
        } // for i
    } // for j
    // Create the lookup tables for 1-bit mode. Allow for inverted and mirrored
    for (int i=0; i<256; i++) {
        uint16_t b, w, bw, u16W, u16B, u16BW;
        u16W = u16B = u16BW = 0;
        for (int j=0; j<8; j++) {
            // a 1 means do nothing and 0 means move towards black or white (depending on the LUT)
            if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                if (!(i & (1<<(7-j)))) {
                    w = 2; b = 1;
                    bw = 1;
                } else {
                    w = 3; b = 3;
                    bw = 2;
                }
            } else {
                if (!(i & (0x80>>(7-j)))) {
                    w = 2; b = 1;
                    bw = 1;
                } else {
                    w = 3; b = 3;
                    bw = 2;
                }
            }
            u16W |= (w << (j * 2));
            u16B |= (b << (j * 2));
            u16BW |= (bw << (j * 2));
        } // for j
        LUTW_16[i] = __builtin_bswap16(u16W);
        LUTB_16[i] = __builtin_bswap16(u16B);
        LUTBW_16[i] = __builtin_bswap16(u16BW);
    } // for i
return BBEP_SUCCESS;
} /* setPanelSize() */

//
// Set the individual brightness of the 1 or 2 front lights
//
void bbepSetBrightness(FASTEPDSTATE *pState, uint8_t led1, uint8_t led2)
{
#ifdef ARDUINO
#if (ESP_IDF_VERSION_MAJOR > 4)
    ledcWrite(pState->u8LED1, led1); // PWM (0-255)
    if (pState->u8LED2 != 0xff) {
        ledcWrite(pState->u8LED2, led2);
    }
#else // old API
    ledcWrite(0, led1);
    if (pState->u8LED2 != 0xff) {
        ledcWrite(1, led2);
    }   
#endif
#else // disabled on esp-idf
    (void)pState; (void)led1; (void)led2;
#endif
} /* bbepSetBrightness() */

//
// Initialize the front light(s) if present
//
void bbepInitLights(FASTEPDSTATE *pState, uint8_t led1, uint8_t led2)
{
    pState->u8LED1 = led1;
    pState->u8LED2 = led2;
#ifdef ARDUINO // Arduino-only for now
#if (ESP_IDF_VERSION_MAJOR > 4)
    ledcAttach(led1, 5000, 8); // attach pin to channel 0
    ledcWrite(led1, 0); // set to off to start
    if (led2 != 0xff) {
        ledcAttach(led2, 5000, 8);
        ledcWrite(led2, 0); // set to off
    }
#else // old API
    ledcSetup(0, 5000, 8);
    ledcAttachPin(led1, 0);
    ledcWrite(0, 0);
    if (led2 != 0xff) {
        ledcSetup(1, 5000, 8);
        ledcAttachPin(led2, 1);
        ledcWrite(1, 0);
    }
#endif
#endif // ARDUINO
} /* bbepInitLights() */

//
// Initialize the panel based on the constant name
// Each name points to a configuration with info about the PCB and possibly a display
// e.g. BB_PANEL_M5PAPERs3 has both PCB and display info in a single configuration
//
int bbepInitPanel(FASTEPDSTATE *pState, int iPanel, uint32_t u32Speed)
{
    int rc;
    if (iPanel > 0 && iPanel < BB_PANEL_COUNT) {
        pState->iPanelType = iPanel;
        pState->mode = BB_MODE_1BPP; // start in 1-bit mode
        pState->iFG = BBEP_BLACK;
        pState->iBG = BBEP_TRANSPARENT;
        pState->iVCOM = -1600; // assume VCOM is -1.6V (typical)
        pState->pfnSetPixel = bbepSetPixel2Clr;
        pState->pfnSetPixelFast = bbepSetPixelFast2Clr;
        pState->pCurrent = NULL; // make sure the memory is allocated
        if (iPanel == BB_PANEL_VIRTUAL) {
            pState->pfnExtIO = NULL;
            pState->pfnEinkPower = NULL;
            pState->pfnRowControl = NULL;
            return BBEP_SUCCESS; 
        }
        pState->width = pState->native_width = panelDefs[iPanel].width;
        pState->height = pState->native_height = panelDefs[iPanel].height;
        memcpy(&pState->panelDef, &panelDefs[iPanel], sizeof(BBPANELDEF));
        if (u32Speed) pState->panelDef.bus_speed = u32Speed; // custom speed
        pState->iFlags = pState->panelDef.flags; // copy flags to main class structure
        // Get the 5 callback functions
        pState->pfnEinkPower = panelProcs[iPanel].pfnEinkPower;
        pState->pfnIOInit = panelProcs[iPanel].pfnIOInit;
        pState->pfnIODeInit = panelProcs[iPanel].pfnIODeInit;
        pState->pfnRowControl = panelProcs[iPanel].pfnRowControl;
        pState->pfnExtIO = panelProcs[iPanel].pfnExtIO;
        rc = bbepIOInit(pState);
        if (rc == BBEP_SUCCESS) {
            // allocate memory for the buffers if the paneldef contains the size
            if (pState->width) { // if size is defined
                // VCOM is defined for predefined products
                pState->iVCOM = pState->panelDef.iVCOM;
                rc = bbepSetPanelSize(pState, pState->width, pState->height, pState->iFlags, pState->iVCOM);
                if (rc != BBEP_SUCCESS) return rc; // no memory? stop
            }
        }
        return rc;
    }
    return BBEP_ERROR_BAD_PARAMETER;
} /* bbepInitPanel() */

//
// Allow the user to set up a custom grayscale matrix
// The number of passes is determined by dividing the table size by 16
//
int bbepSetCustomMatrix(FASTEPDSTATE *pState, const uint8_t *pMatrix, size_t matrix_size)
{
int iPasses;

    if (pState == NULL || pMatrix == NULL) return BBEP_ERROR_BAD_PARAMETER;
    if (matrix_size == 0 || (matrix_size & 15) != 0) return BBEP_ERROR_BAD_PARAMETER;
    iPasses = (int)matrix_size / 16;
    uint8_t *grayLower = (uint8_t *)malloc(256 * iPasses);
    uint8_t *grayUpper = (uint8_t *)malloc(256 * iPasses);
    if (!grayLower || !grayUpper) {
        free(grayLower);
        free(grayUpper);
        return BBEP_ERROR_NO_MEMORY;
    }
    // Publish only after both allocations succeed; an OOM keeps the old LUT.
    free(pGrayLower);
    free(pGrayUpper);
    pGrayLower = grayLower;
    pGrayUpper = grayUpper;
    pState->panelDef.pGrayMatrix = pMatrix;
    pState->panelDef.iMatrixSize = matrix_size;
    // Prepare grayscale lookup tables
    for (int j = 0; j < iPasses; j++) {
        for (int i = 0; i < 256; i++) {
            if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                pGrayLower[j * 256 + i] = (pMatrix[((i & 0xf)*iPasses)+j] << 2) | (pMatrix[((i >> 4)*iPasses)+j]);
                pGrayUpper[j * 256 + i] = ((pMatrix[((i & 0xf)*iPasses)+j] << 2) | (pMatrix[((i >> 4)*iPasses)+j])) << 4;
            } else {
                pGrayLower[j * 256 + i] = (pMatrix[((i >> 4)*iPasses)+j] << 2) | (pMatrix[((i & 0xf)*iPasses)+j]);
                pGrayUpper[j * 256 + i] = ((pMatrix[((i >> 4)*iPasses)+j] << 2) | (pMatrix[((i & 0xf)*iPasses)+j])) << 4;
            }
        }
    }
    return BBEP_SUCCESS;
} /* bbepSetCustomMatrix() */
//
// Turn the DC/DC boost circuit on or off
//
int bbepEinkPower(FASTEPDSTATE *pState, int bOn)
{
    if (!pState->pfnEinkPower) return BBEP_ERROR_BAD_PARAMETER;

    return (*(pState->pfnEinkPower))(pState, bOn);
} /* bbepEinkPower() */

bool bbepEinkPowerService(FASTEPDSTATE *pState)
{
    if (!pState || pState->powerDownPhase == EPD_POWER_DOWN_IDLE) return false;
    return EPDiyV7EinkPowerService(pState);
} /* bbepEinkPowerService() */
//
// Fix a rectangle's coordinates for the current rotation and mirroring flags
// returns FALSE (0) if okay, TRUE (1) if invalid
//
int bbepFixRect(FASTEPDSTATE *pState, BB_RECT *pRect, int *iStartCol, int *iEndCol, int *iStartRow, int *iEndRow)
{
    if (pRect->w <= 0 || pRect->h <= 0) return 1;
    int64_t right = (int64_t)pRect->x + pRect->w - 1;
    int64_t bottom = (int64_t)pRect->y + pRect->h - 1;
    if (pRect->x >= pState->width || pRect->y >= pState->height ||
        right < 0 || bottom < 0) return 1;
    *iStartCol = pRect->x < 0 ? 0 : pRect->x;
    *iStartRow = pRect->y < 0 ? 0 : pRect->y;
    *iEndCol = right >= pState->width ? pState->width - 1 : (int)right;
    *iEndRow = bottom >= pState->height ? pState->height - 1 : (int)bottom;
    int i;
    switch (pState->rotation) {
        case 90:
            i = *iStartCol;
            *iStartCol = *iStartRow;
            *iStartRow = pState->width - 1 - *iEndCol;
            *iEndCol = *iEndRow;
            *iEndRow = pState->width - 1 - i;
            break;
        case 270: {
            const int oldLeft = *iStartCol, oldRight = *iEndCol;
            *iStartCol = pState->height - 1 - *iEndRow;
            *iEndCol = pState->height - 1 - *iStartRow;
            *iStartRow = oldLeft;
            *iEndRow = oldRight;
            break;
        }
        case 180:
            i = *iStartCol;
            *iStartCol = pState->width - 1 - *iEndCol;
            *iEndCol = pState->width - 1 - i;
            i = *iStartRow;
            *iStartRow = pState->height - 1 - *iEndRow;
            *iEndRow = pState->height - 1 - i;
            break;
    }
    return 0;
} /* bbepFixRect() */

static void bbepBuildRowMask(const FASTEPDSTATE *pState, int left, int right)
{
    if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
        const int oldLeft = left;
        left = pState->native_width - 1 - right;
        right = pState->native_width - 1 - oldLeft;
    }
    memset(u8Cache, 0, pState->native_width / 4);
    const int first = left / 4, last = right / 4;
    memset(u8Cache + first, 0xff, last - first + 1);
    u8Cache[first] &= 0xff >> ((left & 3) * 2);
    u8Cache[last] &= 0xff << ((3 - (right & 3)) * 2);
}

#define BBEP_TRY_UPDATE(call) do { \
    const int update_rc = (call); \
    if (update_rc != BBEP_SUCCESS) return bbepUpdateError(pState, update_rc); \
} while (0)

// Clear passes use the same disjoint ping-pong slots as image data. Waiting
// before a frame boundary also prevents ROW_START from interrupting its tail.
int bbepClear(FASTEPDSTATE *pState, uint8_t val, uint8_t count, BB_RECT *pRect)
{
    int left = 0, top = 0, right = pState->native_width - 1;
    int bottom = pState->native_height - 1;
    if (pRect && bbepFixRect(pState, pRect, &left, &right, &top, &bottom))
        return BBEP_ERROR_BAD_PARAMETER;
    if (!pState->dma_buf) return BBEP_ERROR_NO_MEMORY;
    BBEP_TRY_UPDATE(bbepWaitDMA());
    if (val == BB_CLEAR_LIGHTEN) val = 0xaa;
    else if (val == BB_CLEAR_DARKEN) val = 0x55;
    else if (val == BB_CLEAR_NEUTRAL) val = 0;
    else val = 0xff;
    const int bytes = pState->native_width / 4;
    const int stride = bbepDMAStride(pState);
    bbepBuildRowMask(pState, left, right);
    for (int x = 0; x < bytes; ++x)
        u8Cache[x] = (val & u8Cache[x]) | (uint8_t)~u8Cache[x];
    for (int pass = 0; pass < count; ++pass) {
        bbepRowControl(pState, ROW_START);
        for (int y = 0; y < pState->native_height; ++y) {
            const int dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y)
                ? pState->native_height - 1 - y : y;
            uint8_t *dst = pState->dma_buf + (y & 1) * stride;
            if (dy < top || dy > bottom) memset(dst, 0xff, bytes);
            else memcpy(dst, u8Cache, bytes);
            BBEP_TRY_UPDATE(bbepWriteRow(pState, dst, bytes, y != 0));
        }
        BBEP_TRY_UPDATE(bbepWaitDMA());
        delayMicroseconds(230);
    }
    return BBEP_SUCCESS;
} /* bbepClear() */
//
// Perform a full update with a single color transition (user selected)
// This allows for a faster and less visually disturbing display that is also faster
// than a normal full update
//
int bbepSmoothUpdate(FASTEPDSTATE *pState, bool bKeepOn, uint8_t u8Color)
{
    int i, pass;
    
    if (pState->iPanelType == BB_PANEL_VIRTUAL) return BBEP_ERROR_BAD_PARAMETER;
    if (pState->mode != BB_MODE_1BPP && pState->mode != BB_MODE_4BPP)
        return BBEP_ERROR_BAD_PARAMETER;

    if (!pState->pCurrent || !pState->pTemp || !pState->dma_buf)
        return BBEP_ERROR_NO_MEMORY;
    BBEP_TRY_UPDATE(bbepWaitDMA());
    if (bbepEinkPower(pState, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    BBEP_TRY_UPDATE(bbepClear(pState, (u8Color == BBEP_WHITE) ? BB_CLEAR_LIGHTEN : BB_CLEAR_DARKEN, 5, NULL));
    // The other update methods transition everything from white. In this case, we
    // need to allow the user to update from black also
    if (pState->mode == BB_MODE_1BPP) {
        // Set the color in multiple passes starting from white or black
        // First create the 2-bit codes per pixel for the changes
        uint8_t *s, *d;
        int dy; // destination Y for flipped displays
        uint8_t u8Invert = (u8Color == BBEP_WHITE) ? 0x00 : 0xff;
        for (i = 0; i < pState->native_height; i++) {
            dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) ? pState->native_height - 1 - i : i;
            s = &pState->pCurrent[i * (pState->native_width/8)];
            d = &pState->pTemp[dy * (pState->native_width/4)];
            bbepMonoRow(pState, d, s, u8Invert);
        } // for i
        // Write N passes of the black data to the whole display
        for (pass = 0; pass < pState->iFullPasses; pass++) {
            bbepRowControl(pState, ROW_START);
            for (i = 0; i < pState->native_height; i++) {
                s = &pState->pTemp[i * (pState->native_width / 4)];
                // Send the data for the row
                uint8_t *row = pState->dma_buf + (i & 1) * bbepDMAStride(pState);
                memcpy(row, s, pState->native_width/4);
                BBEP_TRY_UPDATE(bbepWriteRow(pState, row, (pState->native_width / 4), i != 0));
            }
            BBEP_TRY_UPDATE(bbepWaitDMA());
            delayMicroseconds(230);
        } // for pass
    } else { // must be 4BPP mode
        int dy, iPasses = (pState->panelDef.iMatrixSize / 16); // number of passes
        uint8_t u8Invert = (u8Color == BBEP_WHITE) ? 0x00 : 0xff;
        for (pass = 0; pass < iPasses; pass++) { // number of passes to make 16 unique gray levels
            uint8_t *s, *d = pState->dma_buf;
            uint8_t *pGrayU, *pGrayL;
            pGrayU = pGrayUpper + (pass * 256);
            pGrayL = pGrayLower + (pass * 256);
            bbepRowControl(pState, ROW_START);
            for (i = 0; i < pState->native_height; i++) {
                dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) ? pState->native_height - 1 - i : i;
                s = &pState->pCurrent[dy * (pState->native_width / 2)];
                d = pState->dma_buf + (i & 1) * bbepDMAStride(pState);
                bbepGrayRow(pState, d, s, pGrayU, pGrayL, u8Invert);
                BBEP_TRY_UPDATE(bbepWriteRow(pState, d, pState->native_width / 4, i != 0));
            } // for i
            BBEP_TRY_UPDATE(bbepWaitDMA());
            delayMicroseconds(230);
        } // for pass
    } // 4bpp
    // Set the drivers inside epaper panel into discharge state.
    BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_NEUTRAL, 1, NULL));
    if (pState->mode == BB_MODE_1BPP)
        memcpy(pState->pPrevious, pState->pCurrent,
               (pState->native_width / 8) * pState->native_height);
    if (!bKeepOn) bbepEinkPower(pState, 0);
    return BBEP_SUCCESS;
} /* bbepSmoothUpdate() */
//
// Perform a full (flashing) update given the current mode and pixels
// The time to perform the update can vary greatly depending on the pixel mode
// and selected options
//
// Remember only the deep/light distinction needed by a contrast overlay.
// These are native buffer coordinates, before hardware mirror flags apply.
static bool bbepClipVisible(const FASTEPDSTATE *pState, int &left, int &top,
                           int &right, int &bottom)
{
    if (!pState->pVisibleBW) return false;
    left = max(left, pState->visibleLeftByte * 8);
    right = min(right, (pState->visibleLeftByte + pState->visiblePitch) * 8 - 1);
    top = max(top, pState->visibleTop);
    bottom = min(bottom, pState->visibleTop + pState->visibleHeight - 1);
    return left <= right && top <= bottom;
}

static uint8_t *bbepVisibleRow(FASTEPDSTATE *pState, int y)
{
    return pState->pVisibleBW + (y - pState->visibleTop) * pState->visiblePitch;
}

static void bbepMarkVisibleKnown(FASTEPDSTATE *pState)
{
    pState->visibleKnownLeftByte = pState->visibleLeftByte;
    pState->visibleKnownTop = pState->visibleTop;
    pState->visibleKnownRightByte = pState->visibleLeftByte + pState->visiblePitch;
    pState->visibleKnownBottom = pState->visibleTop + pState->visibleHeight;
}

static void bbepClearVisible(FASTEPDSTATE *pState, uint8_t color)
{
    if (!pState->pVisibleBW) return;
    memset(pState->pVisibleBW, color, (size_t)pState->visiblePitch * pState->visibleHeight);
    bbepMarkVisibleKnown(pState);
}

static void bbepRememberVisible(FASTEPDSTATE *pState, int left, int top,
                                int right, int bottom)
{
    if (!bbepClipVisible(pState, left, top, right, bottom)) return;
    const int pitch = pState->native_width / 8;
    for (int y = top; y <= bottom; ++y) {
        for (int bx = left / 8; bx <= right / 8; ++bx) {
            uint8_t light = 0;
            if (pState->mode == BB_MODE_1BPP) {
                light = pState->pCurrent[y * pitch + bx];
            } else if (pState->mode == BB_MODE_4BPP) {
                const uint8_t *s = &pState->pCurrent[(y * pitch + bx) * 4];
                for (int n = 0; n < 4; ++n) {
                    light |= (s[n] & 0x80) >> (n * 2);
                    light |= ((s[n] & 0x08) << 3) >> (n * 2);
                }
            } else {
                const uint8_t *s = &pState->pCurrent[(y * pitch + bx) * 2];
                for (int n = 0; n < 8; ++n)
                    if (s[n / 4] & (0x80 >> ((n % 4) * 2))) light |= 0x80 >> n;
            }
            uint8_t mask = 0xff;
            if (bx == left / 8) mask &= 0xff >> (left & 7);
            if (bx == right / 8) mask &= 0xff << (7 - (right & 7));
            uint8_t *dst = bbepVisibleRow(pState, y) + (bx - pState->visibleLeftByte);
            *dst = (*dst & (uint8_t)~mask) | (light & mask);
        }
    }
    if (left == pState->visibleLeftByte * 8 &&
        right == (pState->visibleLeftByte + pState->visiblePitch) * 8 - 1 &&
        top == pState->visibleTop && bottom == top + pState->visibleHeight - 1)
        bbepMarkVisibleKnown(pState);
}

int bbepFullUpdate(FASTEPDSTATE *pState, int iClearMode, bool bKeepOn, BB_RECT *pRect)
{
    int i, n, pass, iDMAOff = 0;
    int iStartCol, iStartRow, iEndCol, iEndRow;

#ifdef SHOW_TIME
    long l = millis();
#endif
    if (pState->iPanelType == BB_PANEL_VIRTUAL) return BBEP_ERROR_BAD_PARAMETER;

    if (pRect && bbepFixRect(pState, pRect, &iStartCol, &iEndCol,
                             &iStartRow, &iEndRow)) return BBEP_ERROR_BAD_PARAMETER;
    if (!pState->pCurrent || !pState->pTemp || !pState->dma_buf)
        return BBEP_ERROR_NO_MEMORY;
    BBEP_TRY_UPDATE(bbepWaitDMA());
    if (bbepEinkPower(pState, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    switch (iClearMode) {
        case CLEAR_SLOW_DOUBLE:
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_DARKEN, 4, pRect));
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 8, pRect));
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_DARKEN, 4, pRect));
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 8, pRect));
            break;
        case CLEAR_SLOW:
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_DARKEN, 4, pRect));
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 8, pRect));
            break;
        case CLEAR_FAST:
        case CLEAR_FAST_PREWHITE:
            if (iClearMode == CLEAR_FAST_PREWHITE)
                BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 4, pRect));
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_DARKEN, 3, pRect));
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 4, pRect));
            break;
        case CLEAR_WHITE:
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 8, pRect));
            break;
        case CLEAR_EXTRA_WHITE:
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 12, pRect));
            break;
        case CLEAR_BLACK: // probably a mistake
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_DARKEN, 8, pRect));
            break;
        case CLEAR_EX_FAST:
            // Four white-driving passes only. The common neutral discharge
            // below is still required before sending the final image.
            BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_LIGHTEN, 4, pRect));
            break;
        case CLEAR_NONE: // nothing to do
        default:
            break;
    }
    BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_NEUTRAL, 1, pRect));
#if defined( SHOW_TIME ) && defined( ARDUINO )
    l = millis() - l;
    Serial.printf("clear time = %dms\n", (int)l);
    l = millis();
#endif // SHOW_TIME

    if (!pRect) {
        iStartCol = iStartRow = 0;
        iEndCol = pState->native_width - 1;
        iEndRow = pState->native_height - 1;
    }
    bbepBuildRowMask(pState, iStartCol, iEndCol);
    if (pState->mode == BB_MODE_2BPP) {
        // Do the update as a 'push-all' with both black and white pixels
        // getting pushed at each step. This will allow for this mode to
        // work from any starting point and without flickering
        uint8_t *s, *d;
        uint8_t *u8Gray2BW, *u8Gray2Gray;
        int dy; // destination Y for flipped displays
        // Create fast lookup tables to convert the pixels directly into pushes
        u8Gray2BW = u8Cache;
        u8Gray2Gray = &u8Cache[256];
        for (i=0; i<256; i++) {
            // black/white table
            uint8_t ucB, ucW, uc = i, ucBW = 0, ucGray = 0;
            if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                ucB = 0x40; ucW = 0x80;
            } else {
                ucB = 0x01; ucW = 0x02;
            }
            for (n=0; n<4; n++) { // for each pixel
                if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                    ucBW >>= 2; ucGray >>= 2;
                } else {
                    ucBW <<= 2; ucGray <<= 2;
                }
                switch (uc & 0xc0) {
                    case 0:
                        ucBW |= ucB; // push black
                        ucGray |= ucB; // also push black
                        break;
                    case 0x40:
                        ucBW |= ucB; // push black
                        ucGray |= ucW; // push white
                        break;
                    case 0x80:
                        ucBW |= ucW; // push white
                        ucGray |= ucB; // push black
                        break;
                    case 0xc0:
                        ucBW |= ucW; // push white
                        ucGray |= ucW; // push white
                        break;
                } // switch
                uc <<= 2;
            } // for n
            u8Gray2BW[i] = ucBW;
            u8Gray2Gray[i] = ucGray;
        } // for i
        for (pass = 0; pass < 5; pass++) { // first 5 passes push to primary color
            bbepRowControl(pState, ROW_START);
            iDMAOff = 0;
            for (i = 0; i < pState->native_height; i++) {
                dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) ? pState->native_height - 1 - i : i;
                d = &pState->dma_buf[iDMAOff];
                if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                    s = &pState->pCurrent[(dy * (pState->native_width/4)) + pState->native_width/4 - 1];
                    // push white and black pixels simultaneously
                    for (n = 0; n < (pState->native_width / 4); n++) {
                        *d++ = u8Gray2BW[*s--]; // Turn each byte directly into black or white pushes
                    } // for n
                } else {
                    s = &pState->pCurrent[dy * (pState->native_width/4)];
                    // push white and black pixels simultaneously
                    for (n = 0; n < (pState->native_width / 4); n++) {
                        *d++ = u8Gray2BW[*s++]; // Turn each byte directly into black or white pushes
                    } // for n
                }
                // Send the data for the row
                BBEP_TRY_UPDATE(bbepWriteRow(pState, &pState->dma_buf[iDMAOff], (pState->native_width / 4), (i!=0)));
                iDMAOff ^= bbepDMAStride(pState);
            } // for i
            BBEP_TRY_UPDATE(bbepWaitDMA());
            delayMicroseconds(230);
        } // for pass
        for (pass = 0; pass < 1; pass++) { // final 3 passes push to grays
            bbepRowControl(pState, ROW_START);
            iDMAOff = 0;
            for (i = 0; i < pState->native_height; i++) {
                dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) ? pState->native_height - 1 - i : i;
                d = &pState->dma_buf[iDMAOff];
                if (pState->iFlags & BB_PANEL_FLAG_MIRROR_X) {
                    s = &pState->pCurrent[(dy * (pState->native_width/4)) + pState->native_width/4 - 1];
                    // push white and black pixels simultaneously
                    for (n = 0; n < (pState->native_width / 4); n++) {
                        *d++ = u8Gray2Gray[*s--]; // Turn each byte directly into black or white pushes
                    } // for n
                } else {
                    s = &pState->pCurrent[dy * (pState->native_width/4)];
                    // push light gray and dark gray pixels simultaneously
                    for (n = 0; n < (pState->native_width / 4); n++) {
                        *d++ = u8Gray2Gray[*s++]; // Turn each byte directly into light or dark pushes
                    } // for n
                }
                // Send the data for the row
                BBEP_TRY_UPDATE(bbepWriteRow(pState, &pState->dma_buf[iDMAOff], (pState->native_width / 4), (i!=0)));
                iDMAOff ^= bbepDMAStride(pState);
            } // for i
            BBEP_TRY_UPDATE(bbepWaitDMA());
            delayMicroseconds(230);
        } // for pass
    } else if (pState->mode == BB_MODE_1BPP) {
        // Set the color in multiple passes starting from white
        // First create the 2-bit codes per pixel for the black pixels
        uint8_t *s, *d;
        int dy; // destination Y for flipped displays
        for (i = 0; i < pState->native_height; i++) {
            dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) ? pState->native_height - 1 - i : i;
            if (i >= iStartRow && i <= iEndRow) {
                s = &pState->pCurrent[i * (pState->native_width/8)];
                d = &pState->pTemp[dy * (pState->native_width/4)];
                bbepMonoRow(pState, d, s, 0);
                if (pRect) {
                    for (n = 0; n < pState->native_width / 4; ++n)
                        d[n] &= u8Cache[n];
                }
            } else { // row is not in update area
                d = &pState->pTemp[dy * (pState->native_width/4)];
                memset(d, 0, pState->native_width/4); // skip all these pixels
            }
            //vTaskDelay(0);
        } // for i
        // Write N passes of the black data to the whole display
        for (pass = 0; pass < pState->iFullPasses; pass++) {
            bbepRowControl(pState, ROW_START);
            iDMAOff = 0;
            for (i = 0; i < pState->native_height; i++) {
                d = &pState->dma_buf[iDMAOff];
                s = &pState->pTemp[i * (pState->native_width / 4)];
                // Send the data for the row
                memcpy(d, s, pState->native_width/4);
                BBEP_TRY_UPDATE(bbepWriteRow(pState, d, (pState->native_width / 4), (i!=0)));
                iDMAOff ^= bbepDMAStride(pState);
            }
            BBEP_TRY_UPDATE(bbepWaitDMA());
            delayMicroseconds(230);
        } // for pass
    } else { // must be 4BPP mode
        int dy, iPasses = (pState->panelDef.iMatrixSize / 16); // number of passes
        for (pass = 0; pass < iPasses; pass++) { // number of passes to make 16 unique gray levels
            uint8_t *s, *d;
            uint8_t *pGrayU, *pGrayL;
            pGrayU = pGrayUpper + (pass * 256);
            pGrayL = pGrayLower + (pass * 256);
            bbepRowControl(pState, ROW_START);
            iDMAOff = 0;
            for (i = 0; i < pState->native_height; i++) {
                d = &pState->dma_buf[iDMAOff];
                dy = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) ? pState->native_height - 1 - i : i;
                if (dy >= iStartRow && dy <= iEndRow) { // within the clip rectangle
                    s = &pState->pCurrent[dy * (pState->native_width / 2)];
                    bbepGrayRow(pState, d, s, pGrayU, pGrayL, 0);
                    if (pRect) {
                        for (n = 0; n < pState->native_width / 4; ++n)
                            d[n] &= u8Cache[n];
                    }
                } else { // outside the clip rectangle
                    memset(d, 0, pState->native_width/4);
                }
                BBEP_TRY_UPDATE(bbepWriteRow(pState, d, (pState->native_width / 4), (i!=0)));
                iDMAOff ^= bbepDMAStride(pState); // toggle offset
                //bbepRowControl(pState, ROW_STEP);
            } // for i
            BBEP_TRY_UPDATE(bbepWaitDMA());
            delayMicroseconds(230);
        } // for pass
    } // 4bpp
    // Set the drivers inside epaper panel into discharge state.
    BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_NEUTRAL, 1, pRect));
    if (!bKeepOn) bbepEinkPower(pState, 0);
    if (pState->mode == BB_MODE_1BPP) {
        const int pitch = pState->native_width / 8;
        for (int y = iStartRow; y <= iEndRow; ++y) {
            for (int bx = iStartCol / 8; bx <= iEndCol / 8; ++bx) {
                uint8_t mask = 0xff;
                if (bx == iStartCol / 8) mask &= 0xff >> (iStartCol & 7);
                if (bx == iEndCol / 8) mask &= 0xff << (7 - (iEndCol & 7));
                const int offset = y * pitch + bx;
                pState->pPrevious[offset] = (pState->pPrevious[offset] & (uint8_t)~mask) |
                                           (pState->pCurrent[offset] & mask);
            }
        }
    }
    bbepRememberVisible(pState, iStartCol, iStartRow, iEndCol, iEndRow);
    
#ifdef SHOW_TIME
    l = millis() - l;
#ifdef ARDUINO
    Serial.printf("fullUpdate time: %dms\n", (int)l);
#else
    printf("fullUpdate time: %dms\n", (int)l);
#endif 
#endif // SHOW_TIME
    return BBEP_SUCCESS;
} /* bbepFullUpdate() */

// Generate only a small overlay's drive codes, without borrowing any of
// pCurrent/pPrevious/pTemp: these all alias the reader's next gray page.
static void bbepPartialRegionRow(FASTEPDSTATE *pState, uint8_t *dst,
                                  const uint8_t *pixels, int x, int width,
                                  const uint8_t *active)
{
    const int pitch = pState->native_width / 8;
    memset(dst, 0, pState->native_width / 4);
    for (int bx = x / 8; bx <= (x + width - 1) / 8; ++bx) {
        uint8_t white = 0, black = 0;
        for (int bit = 0; bit < 8; ++bit) {
            const int local = bx * 8 + bit - x;
            if (local < 0 || local >= width) continue;
            if (active && !(active[local / 8] & (0x80 >> (local & 7)))) continue;
            const uint8_t mask = 0x80 >> bit;
            if (pixels[local / 8] & (0x80 >> (local & 7))) white |= mask;
            else black |= mask;
        }
        const uint16_t code = LUTW_16[black] & LUTB_16[white];
        const int target = (pState->iFlags & BB_PANEL_FLAG_MIRROR_X)
            ? pitch - 1 - bx : bx;
        memcpy(dst + target * 2, &code, sizeof(code));
    }
}

// Share gate timing, neutral latch flushing and DMA ownership with ordinary
// partial updates. A null pixels pointer reads the full-size 2bpp code plane.
static int bbepScanPartialRows(FASTEPDSTATE *pState, int iStartLine, int iEndLine,
                               const uint8_t *pixels, int x, int width,
                               const uint8_t *mask)
{
    int i, pass, iDMAOff;
    const int originalStart = iStartLine;
    const bool skipRows = pState->iPanelType == BB_PANEL_TERMINATOR_2_0;
    if (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y) {
        // adjust start/end line to be flipped
        int i;
        iStartLine = pState->native_height - 1 - iStartLine;
        iEndLine = pState->native_height - 1 - iEndLine;
        // now swap them
        i = iStartLine;
        iStartLine = iEndLine;
        iEndLine = i;
    }
    for (pass = 0; pass < pState->iPartialPasses; pass++) { // each pass is about 32ms
        uint8_t *d;
        bbepRowControl(pState, ROW_START);
        iDMAOff = 0;
        int neutralRows = 0;
        for (i = 0; i < pState->native_height; i++) {
            d = &pState->dma_buf[iDMAOff];
            if (i >= iStartLine && i <= iEndLine) {
                neutralRows = 0;
                // Send the data
                const int sourceY = (pState->iFlags & BB_PANEL_FLAG_MIRROR_Y)
                    ? pState->native_height - 1 - i : i;
                if (pixels) {
                    bbepPartialRegionRow(pState, d,
                        pixels + (sourceY - originalStart) * ((width + 7) / 8),
                        x, width, mask ? mask + (sourceY - originalStart) * ((width + 7) / 8) : NULL);
                } else {
                    memcpy(d, pState->pTemp + sourceY * (pState->native_width / 4),
                           pState->native_width / 4);
                }
                BBEP_TRY_UPDATE(bbepWriteRow(pState, d, (pState->native_width / 4), (i!=0)));
            } else if (skipRows && neutralRows >= 2) {
                // Two ordinary neutral transfers first flush the source
                // shift register AND output latch. Keep advancing every gate
                // row; omitting CL data alone would repeat the last colour.
                BBEP_TRY_UPDATE(bbepWaitDMA());
                if (pState->pfnUpdateCallback &&
                    ((++pState->updateCallbackDivider & 31U) == 0))
                    (*pState->pfnUpdateCallback)(pState->pUpdateCallbackUser);
                bbepRowControl(pState, ROW_STEP);
                delayMicroseconds(5);
                gpio_set_level((gpio_num_t)pState->panelDef.ioCKV, 1);
                delayMicroseconds(5);
            } else {
                // Both alternating slots may still contain an active row.
                // Initialize every skipped row, not only the first one.
                memset(d, 0, pState->native_width / 4);
                BBEP_TRY_UPDATE(bbepWriteRow(pState, d, pState->native_width / 4, i != 0));
                ++neutralRows;
            }
            iDMAOff ^= bbepDMAStride(pState);
        }
        BBEP_TRY_UPDATE(bbepWaitDMA());
    } // for each pass

    return BBEP_SUCCESS;
}

int bbepPartialUpdateRegion(FASTEPDSTATE *pState, const uint8_t *pixels,
                            int x, int y, int width, int height, bool bKeepOn,
                            const uint8_t *mask)
{
    if (pState->iPanelType == BB_PANEL_VIRTUAL || !pixels ||
        x < 0 || y < 0 || width <= 0 || height <= 0 ||
        x >= pState->native_width || y >= pState->native_height ||
        width > pState->native_width - x || height > pState->native_height - y)
        return BBEP_ERROR_BAD_PARAMETER;
    if (!pState->dma_buf) return BBEP_ERROR_NO_MEMORY;
    BBEP_TRY_UPDATE(bbepWaitDMA());
    if (bbepEinkPower(pState, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    BBEP_TRY_UPDATE(bbepScanPartialRows(pState, y, y + height - 1, pixels, x, width, mask));
    // Preserve the mandatory final discharge scan, including outside the slot.
    BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_NEUTRAL, 1, NULL));
    int left = x, right = x + width - 1, top = y, bottom = y + height - 1;
    if (bbepClipVisible(pState, left, top, right, bottom)) {
        const int regionPitch = (width + 7) / 8;
        for (int ny = top; ny <= bottom; ++ny) for (int nx = left; nx <= right; ++nx) {
            const int row = ny - y, col = nx - x;
            if (mask && !(mask[row * regionPitch + col / 8] & (0x80 >> (col & 7)))) continue;
            uint8_t *dst = bbepVisibleRow(pState, ny) + (nx / 8 - pState->visibleLeftByte);
            const uint8_t bit = 0x80 >> (nx & 7);
            if (pixels[row * regionPitch + col / 8] & (0x80 >> (col & 7)))
                *dst |= bit;
            else
                *dst &= (uint8_t)~bit;
        }
    }
    if (!bKeepOn) bbepEinkPower(pState, 0);
    return BBEP_SUCCESS;
}

int bbepPartialUpdate(FASTEPDSTATE *pState, bool bKeepOn, int iStartLine, int iEndLine)
{
    int i, n;
#ifdef SHOW_TIME
    long l = millis();
#endif
    if (pState->iPanelType == BB_PANEL_VIRTUAL) return BBEP_ERROR_BAD_PARAMETER;

// Only supported in 1-bit mode (for now)
    if (pState->mode != BB_MODE_1BPP) return BBEP_ERROR_BAD_PARAMETER;

    if (iStartLine < 0) iStartLine = 0;
    if (iEndLine >= pState->native_height) iEndLine = pState->native_height-1;
    if (iEndLine < iStartLine) return BBEP_ERROR_BAD_PARAMETER;
    if (!pState->pCurrent || !pState->pPrevious || !pState->pTemp || !pState->dma_buf)
        return BBEP_ERROR_NO_MEMORY;
    BBEP_TRY_UPDATE(bbepWaitDMA());

    const int originalStart = iStartLine, originalEnd = iEndLine;
    const int pitch = pState->native_width / 8;
    // Do not narrow the caller's bounds: overlays deliberately include a
    // one-pixel margin. A completely unchanged update needs no scan at all.
    if (memcmp(pState->pCurrent + iStartLine * pitch,
               pState->pPrevious + iStartLine * pitch,
               (iEndLine - iStartLine + 1) * pitch) == 0) {
        if (!bKeepOn && pState->pwr_on) bbepEinkPower(pState, 0);
        return BBEP_SUCCESS;
    }
    if (bbepEinkPower(pState, 1) != BBEP_SUCCESS) return BBEP_IO_ERROR;
    for (i = iStartLine; i <= iEndLine; ++i) {
        uint8_t *dst = pState->pTemp + i * pitch * 2;
        for (n = 0; n < pitch; ++n) {
            const int source = i * pitch + ((pState->iFlags & BB_PANEL_FLAG_MIRROR_X)
                ? pitch - 1 - n : n);
            const uint8_t cur = pState->pCurrent[source];
            const uint8_t prev = pState->pPrevious[source];
            const uint16_t code = LUTW_16[prev & (uint8_t)~cur] &
                                  LUTB_16[(uint8_t)~prev & cur];
            memcpy(dst + n * 2, &code, sizeof(code));
        }
    }
    BBEP_TRY_UPDATE(bbepScanPartialRows(pState, iStartLine, iEndLine, NULL, 0, 0, NULL));

// This clear to neutral step is necessary; do not remove
    BBEP_TRY_UPDATE(bbepClear(pState, BB_CLEAR_NEUTRAL, 1, NULL));
    // Unchanged overlay bits are transparent: preserve the underlying gray
    // classification instead of replacing it with the overlay's white canvas.
    int left = 0, right = pState->native_width - 1, top = originalStart, bottom = originalEnd;
    if (bbepClipVisible(pState, left, top, right, bottom)) {
        for (int y = top; y <= bottom; ++y) for (int bx = left / 8; bx <= right / 8; ++bx) {
            const int offset = y * pitch + bx;
            const uint8_t current = pState->pCurrent[offset];
            const uint8_t changed = current ^ pState->pPrevious[offset];
            uint8_t *dst = bbepVisibleRow(pState, y) + (bx - pState->visibleLeftByte);
            *dst = (*dst & (uint8_t)~changed) | (current & changed);
        }
    }

    memcpy(pState->pPrevious + originalStart * pitch,
           pState->pCurrent + originalStart * pitch,
           (originalEnd - originalStart + 1) * pitch);
    if (!bKeepOn) {
        bbepEinkPower(pState, 0);
    }

#ifdef SHOW_TIME
    l = millis() - l;
#ifdef ARDUINO
    Serial.printf("partialUpdate time: %dms\n", (int)l);
#else
    printf("partialUpdate time: %dms\n", (int)l);
#endif
#endif // SHOW_TIME
    return BBEP_SUCCESS;
} /* bbepPartialUpdate() */
//
// Copy the current pixels to the previous
// This facilitates doing partial updates after the power is lost
//
void bbepBackupPlane(FASTEPDSTATE *pState)
{
    if (!pState->pPrevious || !pState->pCurrent) return;
    // pPrevious is the 1-bpp comparison plane embedded in
    // pCurrent's allocation.  Copying a 4-bpp plane here overruns that
    // allocation and corrupts the following PSRAM heap block.  Grayscale full
    // updates do not use the 1-bpp comparison plane, so only back it up when
    // the current framebuffer is actually 1-bpp.
    if (pState->mode != BB_MODE_1BPP) return;
    int iSize = (pState->native_width/8) * pState->native_height;
    memcpy(pState->pPrevious, pState->pCurrent, iSize);
}

// Prepare the two 1bpp planes without touching the panel. This is specifically
// for an overlay drawn after a 4bpp full update: the comparison plane aliases
// valid grayscale framebuffer storage, so it must be explicitly reset before
// bbepPartialUpdate() can interpret it as packed 1bpp history.
void bbepBegin1bppOverlay(FASTEPDSTATE *pState, uint8_t currentColor,
                          uint8_t previousColor)
{
    if (!pState || !pState->pCurrent || !pState->pPrevious) return;
    const int size = (pState->native_width / 8) * pState->native_height;
    const uint8_t current = currentColor == BBEP_WHITE ? 0xff : 0x00;
    const uint8_t previous = previousColor == BBEP_WHITE ? 0xff : 0x00;
    memset(pState->pCurrent, current, size);
    memset(pState->pPrevious, previous, size);
}
#undef BBEP_TRY_UPDATE
#endif // __BB_EP__
