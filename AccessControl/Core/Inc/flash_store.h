/*
 * flash_store.h - 片内 Flash 持久化服务 (密码与门卡记录)
 *
 * STM32F407ZET6 共 512 KB Flash (0x08000000..0x0807FFFF, 核验自 RM0090 扇区表):
 *   扇区 0..1 (0x08000000..0x08007FFF, 32 KB) : 门禁固件代码
 *   扇区 5    (0x08020000..0x0803FFFF, 128 KB): 已配对的 RFID 门卡记录
 *   扇区 6    (0x08040000..0x0805FFFF, 128 KB): 门禁密码记录
 *   扇区 7    (0x08060000..0x0807FFFF, 128 KB): 尾部 0x0807C000 预留给键盘线对表
 */
#ifndef __FLASH_STORE_H
#define __FLASH_STORE_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include "rc522.h"

#define FLASHSTORE_PWD_MIN   4u
#define FLASHSTORE_PWD_MAX   6u

/* 校验密码字符合法性: 仅允许数字 0-9 与字母 A-D */
uint8_t FlashStore_CharValid(char c);

/* 从扇区 6 读入密码; 成功返回 1 并写入 pwd/len, 否则保持调用方原值返回 0 */
uint8_t FlashStore_LoadPwd(char *pwd, uint8_t *len);
/* 将密码写入扇区 6 并回读校验; 成功返回 1 */
uint8_t FlashStore_SavePwd(const char *pwd, uint8_t len);

/* 从扇区 5 读入门卡 5 字节 UID+BCC (兼容旧版 V1 格式); 成功返回 1 */
uint8_t FlashStore_LoadCard(uint8_t *uid);
/* 将门卡 5 字节 UID+BCC 按 V2 格式写入扇区 5 并回读校验; 成功返回 1 */
uint8_t FlashStore_SaveCard(const uint8_t *uid);
/* 擦除扇区 5 门卡记录; 成功返回 1 */
uint8_t FlashStore_ClearCard(void);

#ifdef __cplusplus
}
#endif

#endif /* __FLASH_STORE_H */
