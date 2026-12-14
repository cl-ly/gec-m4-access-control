/*
 * flash_store.c - 片内 Flash 扇区持久化实现
 *
 * 统一封装 HAL Flash 的解锁、清标志、扇区擦除、按字编程、上锁与回读校验,
 * 消除原先散落在 main.c 中的多份重复 Flash 操作逻辑.
 */
#include "flash_store.h"
#include "stm32f4xx_hal_flash.h"
#include "stm32f4xx_hal_flash_ex.h"

/* 密码记录存放在扇区 6 (128 KB, 起始 0x08040000) */
#define PWD_SAVE_ADDR      0x08040000u
#define PWD_SAVE_SECTOR    FLASH_SECTOR_6
#define PWD_SAVE_MAGIC     0x50574433u

/* 门卡记录存放在扇区 5 (128 KB, 起始 0x08020000)
   V2 用两个 32 位字完整存放 UID0..3 与 BCC, 修正 V1 将 5 字节塞进单个 uint32_t
   导致的 32 位移位未定义行为与 BCC 丢失问题; 读取时仍向后兼容 V1. */
#define RFID_SAVE_ADDR     0x08020000u
#define RFID_SAVE_SECTOR   FLASH_SECTOR_5
#define RFID_SAVE_MAGIC_V1 0x52464944u
#define RFID_SAVE_MAGIC_V2 0x52464932u

#define FLASH_ALL_FLAGS (FLASH_FLAG_EOP    | FLASH_FLAG_OPERR  | FLASH_FLAG_WRPERR | \
                         FLASH_FLAG_PGAERR | FLASH_FLAG_PGPERR | FLASH_FLAG_PGSERR)

static uint8_t FlashStore_EraseSector(uint32_t sector)
{
    FLASH_EraseInitTypeDef erase = {0};
    uint32_t sector_error = 0u;
    uint8_t  ok = 1u;

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_ALL_FLAGS);

    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.Sector       = sector;
    erase.NbSectors    = 1u;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    if (HAL_FLASHEx_Erase(&erase, &sector_error) != HAL_OK)
    {
        ok = 0u;
    }

    HAL_FLASH_Lock();

    return ok;
}

static uint8_t FlashStore_WriteWords(uint32_t sector, uint32_t addr,
                                     const uint32_t *words, uint8_t count)
{
    FLASH_EraseInitTypeDef   erase = {0};
    uint32_t                 sector_error = 0u;
    uint8_t                  i;
    uint8_t                  ok = 1u;
    const volatile uint32_t *chk = (const volatile uint32_t *)addr;

    if ((words == 0) || (count == 0u))
    {
        return 0u;
    }

    HAL_FLASH_Unlock();
    __HAL_FLASH_CLEAR_FLAG(FLASH_ALL_FLAGS);

    erase.TypeErase    = FLASH_TYPEERASE_SECTORS;
    erase.Sector       = sector;
    erase.NbSectors    = 1u;
    erase.VoltageRange = FLASH_VOLTAGE_RANGE_3;

    if (HAL_FLASHEx_Erase(&erase, &sector_error) != HAL_OK)
    {
        ok = 0u;
    }

    for (i = 0u; (i < count) && (ok != 0u); i++)
    {
        if (HAL_FLASH_Program(FLASH_TYPEPROGRAM_WORD, addr + ((uint32_t)i * 4u),
                              (uint64_t)words[i]) != HAL_OK)
        {
            ok = 0u;
        }
    }

    HAL_FLASH_Lock();

    if (ok != 0u)
    {
        for (i = 0u; i < count; i++)
        {
            if (chk[i] != words[i])
            {
                ok = 0u;
                break;
            }
        }
    }

    return ok;
}

uint8_t FlashStore_CharValid(char c)
{
    if ((c >= '0') && (c <= '9'))
    {
        return 1u;
    }
    if ((c >= 'A') && (c <= 'D'))
    {
        return 1u;
    }

    return 0u;
}

uint8_t FlashStore_LoadPwd(char *pwd, uint8_t *len)
{
    const volatile uint32_t *src = (const volatile uint32_t *)PWD_SAVE_ADDR;
    char     tmp[FLASHSTORE_PWD_MAX];
    uint32_t w1;
    uint32_t w2;
    uint8_t  stored_len;
    uint8_t  i;

    if ((pwd == 0) || (len == 0))
    {
        return 0u;
    }

    if (src[0] != PWD_SAVE_MAGIC)
    {
        return 0u;
    }

    w1         = src[1];
    w2         = src[2];
    stored_len = (uint8_t)(w1 & 0xFFu);

    if ((stored_len < FLASHSTORE_PWD_MIN) || (stored_len > FLASHSTORE_PWD_MAX))
    {
        return 0u;
    }

    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        char c;

        if (i < 3u)
        {
            c = (char)((w1 >> (8u * (i + 1u))) & 0xFFu);
        }
        else
        {
            c = (char)((w2 >> (8u * (i - 3u))) & 0xFFu);
        }

        if (i < stored_len)
        {
            if (FlashStore_CharValid(c) == 0u)
            {
                return 0u;
            }
            tmp[i] = c;
        }
        else
        {
            tmp[i] = 0;
        }
    }

    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        pwd[i] = tmp[i];
    }
    *len = stored_len;

    return 1u;
}

uint8_t FlashStore_SavePwd(const char *pwd, uint8_t len)
{
    uint32_t words[3];
    uint32_t w1 = 0u;
    uint32_t w2 = 0u;
    uint8_t  i;

    if ((pwd == 0) || (len < FLASHSTORE_PWD_MIN) || (len > FLASHSTORE_PWD_MAX))
    {
        return 0u;
    }

    for (i = 0u; i < len; i++)
    {
        if (FlashStore_CharValid(pwd[i]) == 0u)
        {
            return 0u;
        }
    }

    w1 = (uint32_t)len;
    for (i = 0u; (i < 3u) && (i < len); i++)
    {
        w1 |= ((uint32_t)(uint8_t)pwd[i]) << (8u * (i + 1u));
    }
    for (i = 3u; i < len; i++)
    {
        w2 |= ((uint32_t)(uint8_t)pwd[i]) << (8u * (i - 3u));
    }

    words[0] = PWD_SAVE_MAGIC;
    words[1] = w1;
    words[2] = w2;

    return FlashStore_WriteWords(PWD_SAVE_SECTOR, PWD_SAVE_ADDR, words, 3u);
}

uint8_t FlashStore_LoadCard(uint8_t *uid)
{
    const volatile uint32_t *src = (const volatile uint32_t *)RFID_SAVE_ADDR;
    uint8_t  tmp[RC522_UID_LEN];
    uint32_t magic;
    uint32_t w1;
    uint8_t  i;
    uint8_t  bcc;

    if (uid == 0)
    {
        return 0u;
    }

    magic = src[0];
    if ((magic != RFID_SAVE_MAGIC_V2) && (magic != RFID_SAVE_MAGIC_V1))
    {
        return 0u;
    }

    w1 = src[1];
    for (i = 0u; i < 4u; i++)
    {
        tmp[i] = (uint8_t)((w1 >> (8u * i)) & 0xFFu);
    }

    if ((tmp[0] | tmp[1] | tmp[2] | tmp[3]) == 0u)
    {
        return 0u;
    }

    bcc = (uint8_t)(tmp[0] ^ tmp[1] ^ tmp[2] ^ tmp[3]);

    if (magic == RFID_SAVE_MAGIC_V2)
    {
        tmp[4] = (uint8_t)(src[2] & 0xFFu);
        if (tmp[4] != bcc)
        {
            return 0u;
        }
    }
    else
    {
        /* 兼容旧版 V1 记录: 旧版只保存了 UID0..3, 这里按异或规则还原 BCC */
        tmp[4] = bcc;
    }

    for (i = 0u; i < RC522_UID_LEN; i++)
    {
        uid[i] = tmp[i];
    }

    return 1u;
}

uint8_t FlashStore_SaveCard(const uint8_t *uid)
{
    uint32_t words[3];
    uint32_t w1 = 0u;
    uint8_t  i;
    uint8_t  bcc;

    if (uid == 0)
    {
        return 0u;
    }

    if ((uid[0] | uid[1] | uid[2] | uid[3]) == 0u)
    {
        return 0u;
    }

    bcc = (uint8_t)(uid[0] ^ uid[1] ^ uid[2] ^ uid[3]);
    if (uid[4] != bcc)
    {
        return 0u;
    }

    for (i = 0u; i < 4u; i++)
    {
        w1 |= ((uint32_t)uid[i]) << (8u * i);
    }

    words[0] = RFID_SAVE_MAGIC_V2;
    words[1] = w1;
    words[2] = (uint32_t)uid[4];

    return FlashStore_WriteWords(RFID_SAVE_SECTOR, RFID_SAVE_ADDR, words, 3u);
}

uint8_t FlashStore_ClearCard(void)
{
    return FlashStore_EraseSector(RFID_SAVE_SECTOR);
}
