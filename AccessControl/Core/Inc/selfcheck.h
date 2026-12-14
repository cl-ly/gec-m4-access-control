/*
 * selfcheck.h - 硬件模块在位自检与故障名称表
 *
 * 自检只覆盖软件能电气回读的模块:
 *   HC-SR04 : 连续无回波时临时打开内部上拉测回波线浮空状态 (g_sr04.absent)
 *   RC522   : 周期回读 VersionReg, 0x00 / 0xFF 判缺失并尝试重新初始化
 * 薄膜键盘、蜂鸣器与 OLED 仅有写通道或干接点, 电气上不可回读, 不入自检表.
 */
#ifndef __SELFCHECK_H
#define __SELFCHECK_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

#define SELFCHECK_BIT_SR04      0x01u
#define SELFCHECK_BIT_RFID      0x02u

/* 读卡器在位巡检与多故障单行轮转周期 */
#define SELFCHECK_RFID_POLL_MS  1000u
#define SELFCHECK_CYCLE_MS      2000u

void        SelfCheck_Init(void);
void        SelfCheck_Poll(uint32_t now_ms);

uint8_t     SelfCheck_GetMask(void);
uint8_t     SelfCheck_FaultActive(void);
uint8_t     SelfCheck_FaultCount(uint8_t mask);
const char *SelfCheck_FaultName(uint8_t mask, uint8_t slot);

uint8_t     SelfCheck_RfidOk(void);
uint8_t     SelfCheck_RfidVersion(void);

#ifdef __cplusplus
}
#endif

#endif /* __SELFCHECK_H */
