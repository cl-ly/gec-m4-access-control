/*
 * selfcheck.c - 硬件在位巡检与故障表实现
 */
#include "selfcheck.h"
#include "hc_sr04.h"
#include "rc522.h"

typedef struct
{
    uint8_t     bit;
    const char *label;
} SelfCheck_Item;

/* 报错文案严格遵守 !(具体器件)! 且不超过 16 字符, 便于后续扩展更多可回读外设 */
static const SelfCheck_Item s_items[] =
{
    { SELFCHECK_BIT_SR04, "!(NO HC-SR04)!" },
    { SELFCHECK_BIT_RFID, "!(NO RC522)!"   }
};

#define SELFCHECK_ITEM_NUM ((uint8_t)(sizeof(s_items) / sizeof(s_items[0])))

static uint8_t  s_rfid_ok         = 0u;
static uint8_t  s_rfid_ver        = 0u;
static uint32_t s_rfid_check_tick = 0u;

void SelfCheck_Init(void)
{
    s_rfid_ok         = RC522_Init();
    s_rfid_ver        = RC522_GetVersion();
    s_rfid_check_tick = HAL_GetTick();
}

void SelfCheck_Poll(uint32_t now_ms)
{
    uint8_t ver;

    /* 在位时周期回读 VersionReg, 缺失时按同节拍重新初始化, 插拔均无需按 RESET */
    if ((uint32_t)(now_ms - s_rfid_check_tick) < SELFCHECK_RFID_POLL_MS)
    {
        return;
    }
    s_rfid_check_tick = now_ms;

    if (s_rfid_ok != 0u)
    {
        ver = RC522_GetVersion();
        if ((ver == 0x00u) || (ver == 0xFFu))
        {
            s_rfid_ok = 0u;
        }
        else
        {
            s_rfid_ver = ver;
        }
    }
    else if (RC522_Init() != 0u)
    {
        s_rfid_ok  = 1u;
        s_rfid_ver = RC522_GetVersion();
    }
}

uint8_t SelfCheck_GetMask(void)
{
    uint8_t mask = 0u;

    if (g_sr04.absent != 0u)
    {
        mask |= SELFCHECK_BIT_SR04;
    }
    if (s_rfid_ok == 0u)
    {
        mask |= SELFCHECK_BIT_RFID;
    }

    return mask;
}

uint8_t SelfCheck_FaultActive(void)
{
    return (SelfCheck_GetMask() != 0u) ? 1u : 0u;
}

uint8_t SelfCheck_FaultCount(uint8_t mask)
{
    uint8_t n = 0u;
    uint8_t i;

    for (i = 0u; i < SELFCHECK_ITEM_NUM; i++)
    {
        if ((mask & s_items[i].bit) != 0u)
        {
            n++;
        }
    }

    return n;
}

const char *SelfCheck_FaultName(uint8_t mask, uint8_t slot)
{
    uint8_t seen = 0u;
    uint8_t i;

    for (i = 0u; i < SELFCHECK_ITEM_NUM; i++)
    {
        if ((mask & s_items[i].bit) == 0u)
        {
            continue;
        }
        if (seen == slot)
        {
            return s_items[i].label;
        }
        seen++;
    }

    return "!(SELFCHECK)!";
}

uint8_t SelfCheck_RfidOk(void)
{
    return s_rfid_ok;
}

uint8_t SelfCheck_RfidVersion(void)
{
    return s_rfid_ver;
}
