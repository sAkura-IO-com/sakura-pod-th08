/**
 * @file board_pins.h
 * @brief 板级引脚表（SakuraPod / FakePodNano Pro V1，ESP32-S31）
 *
 * 所有驱动的引脚只能从这里取，禁止在 .c 里再写裸 GPIO_NUM_x。
 */
#pragma once

#include "driver/gpio.h"

/* ---------------------------- QSPI AMOLED ---------------------------- */
#define BOARD_LCD_CS          GPIO_NUM_37
#define BOARD_LCD_PCLK        GPIO_NUM_38
#define BOARD_LCD_DATA0       GPIO_NUM_39
#define BOARD_LCD_DATA1       GPIO_NUM_40
#define BOARD_LCD_DATA2       GPIO_NUM_42
#define BOARD_LCD_DATA3       GPIO_NUM_43
#define BOARD_LCD_RST         GPIO_NUM_36
#define BOARD_LCD_VCI_EN      GPIO_NUM_44
#define BOARD_LCD_TE          GPIO_NUM_35

/* ------------------------- 触摸 / I²C0 总线 -------------------------- */
#define BOARD_TOUCH_SCL       GPIO_NUM_47
#define BOARD_TOUCH_SDA       GPIO_NUM_48
#define BOARD_TOUCH_RST       GPIO_NUM_46
#define BOARD_TOUCH_INT       GPIO_NUM_45

/* ----------------------------- SDMMC -------------------------------- */
#define BOARD_SD_CLK          GPIO_NUM_24
#define BOARD_SD_CMD          GPIO_NUM_25
#define BOARD_SD_D0           GPIO_NUM_20
#define BOARD_SD_D1           GPIO_NUM_21
#define BOARD_SD_D2           GPIO_NUM_22
#define BOARD_SD_D3           GPIO_NUM_23

/* --------------------------- AXP2101 PMU ---------------------------- */
#define BOARD_PMU_INT         GPIO_NUM_49

/* ------------------------ 音频（I2S1 + DAC） ------------------------- */
#define BOARD_I2S_BCLK        GPIO_NUM_52
#define BOARD_I2S_WS          GPIO_NUM_51
#define BOARD_I2S_DOUT        GPIO_NUM_50

#define BOARD_DAC_RST         GPIO_NUM_53
#define BOARD_DAC_I2C_SCL     GPIO_NUM_54
#define BOARD_DAC_I2C_SDA     GPIO_NUM_55

/* ----------------------------- 按键 --------------------------------- */
#define BOARD_BUTTON_DOWN     GPIO_NUM_61
