/*
 * access_app.c - 智能门禁主应用编排与状态机实现
 */
#include "access_app.h"
#include "app_ui.h"
#include "beep.h"
#include "boardkey.h"
#include "c4.h"
#include "flash_store.h"
#include "hc_sr04.h"
#include "keypad.h"
#include "oled.h"
#include "rc522.h"
#include "selfcheck.h"

#define APP_OPEN_MS          2500u
#define APP_DENY_MS          1200u
#define APP_LOCK_MS          3000u
#define APP_NOTICE_MS        1500u
#define APP_MAX_FAIL         3u

/* 接近门控参数: 距离 < 50 cm 保持唤醒, 远离持续 1.2 s 熄屏并进入 WFI 睡眠 */
#define APP_PROX_NEAR_CM     50u
#define APP_PROX_FAR_MS      1200u
#define APP_PROX_POLL_MS     300u
#define APP_PROX_KEY_HOLD_MS 6000u

typedef struct
{
    char     pwd[FLASHSTORE_PWD_MAX];
    uint8_t  pwd_len;
    char     input[FLASHSTORE_PWD_MAX];
    uint8_t  input_len;
    uint8_t  fail_cnt;

    uint8_t  card[RC522_UID_LEN];
    uint8_t  card_ok;
    uint8_t  last_rfid;
    uint8_t  rfid_test;

    uint8_t  page;
    uint8_t  disp_on;
    uint16_t far_ms;
    uint16_t hold_ms;
    uint32_t prox_tick;

    uint16_t dist_cm;
    uint8_t  dist_ok;

    uint8_t  fault_latch;
    uint8_t  fault_slot;
    uint32_t fault_tick;
} AccessApp_Ctx;

static AccessApp_Ctx s_app;

/* 延时期间持续轮询蜂鸣器定时停音, 防止非阻塞按键提示音在延时内长鸣 */
static void AccessApp_DelayMs(uint32_t ms)
{
    uint32_t start = HAL_GetTick();

    while ((uint32_t)(HAL_GetTick() - start) < ms)
    {
        Beep_Poll();
    }
}

static void AccessApp_BuildView(AppUi_View *view)
{
    view->pwd_buf        = s_app.input;
    view->pwd_len        = s_app.input_len;
    view->card_uid       = s_app.card;
    view->card_ok        = s_app.card_ok;
    view->rfid_ok        = SelfCheck_RfidOk();
    view->rfid_ver       = SelfCheck_RfidVersion();
    view->rfid_test      = s_app.rfid_test;
    view->last_rfid      = s_app.last_rfid;
    view->dist_cm        = s_app.dist_cm;
    view->dist_ok        = s_app.dist_ok;
    view->dist_absent    = g_sr04.absent;
    view->dist_idle_high = g_sr04.idle_high;
    view->dist_width_us  = g_sr04.width_us;
    view->dist_hits      = g_sr04.hits;
    view->prox_near_cm   = APP_PROX_NEAR_CM;
    view->page           = s_app.page;
    view->fault_mask     = SelfCheck_GetMask();
    view->fault_slot     = s_app.fault_slot;
    view->hold_ms        = s_app.hold_ms;
}

static void AccessApp_ShowIdle(void)
{
    AppUi_View view;

    AccessApp_BuildView(&view);
    AppUi_ShowIdle(&view);
}

static void AccessApp_RefreshDist(void)
{
    AppUi_View view;

    AccessApp_BuildView(&view);
    AppUi_DistRefresh(&view);
}

static void AccessApp_ResetInput(void)
{
    uint8_t i;

    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        s_app.input[i] = 0;
    }
    s_app.input_len = 0u;
}

static uint8_t AccessApp_BufEqual(const char *a, uint8_t la, const char *b, uint8_t lb)
{
    uint8_t i;

    if (la != lb)
    {
        return 0u;
    }

    for (i = 0u; i < la; i++)
    {
        if (a[i] != b[i])
        {
            return 0u;
        }
    }

    return 1u;
}

static void AccessApp_SwitchPage(uint8_t forward)
{
    if (forward != 0u)
    {
        s_app.page++;
        if (s_app.page >= APPUI_PAGE_NUM)
        {
            s_app.page = 0u;
        }
    }
    else
    {
        s_app.page = (s_app.page == 0u) ? (uint8_t)(APPUI_PAGE_NUM - 1u)
                                        : (uint8_t)(s_app.page - 1u);
    }

    AccessApp_ShowIdle();
}

static void AccessApp_WaitKeysReleased(void)
{
    uint8_t a = 0u;
    uint8_t b = 0u;

    while (Keypad_RawPair(&a, &b) != 0u)
    {
        AccessApp_DelayMs(KEYPAD_RELEASE_MS);
    }
}

/* 改密输入页: 静态标题和提示只画一次, 仅在输入变化时局部刷新密码行, 消除闪烁 */
static uint8_t AccessApp_ReadPwd(const uint8_t *title, uint8_t tnum,
                                 char *out, uint8_t *outlen)
{
    uint8_t i;
    uint8_t len = 0u;
    char    key;

    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        out[i] = 0;
    }

    AppUi_ShowInputScreen(title, tnum, out, len);

    for (;;)
    {
        Beep_Poll();
        key = Keypad_Scan();
        if (key == 0)
        {
            continue;
        }

        Beep_SetVolume(BEEP_VOLUME_KEY);
        Beep_StartMs(BEEP_MS_KEY);

        if (key == '*')
        {
            return 0u;
        }
        if (key == '#')
        {
            if (len >= FLASHSTORE_PWD_MIN)
            {
                *outlen = len;
                return 1u;
            }
            continue;
        }
        if ((FlashStore_CharValid(key) != 0u) && (len < FLASHSTORE_PWD_MAX))
        {
            out[len] = key;
            len++;
            AppUi_DrawPwdLine(2u, out, len);
        }
    }
}

static void AccessApp_ChangePwd(void)
{
    static const uint8_t t_old[]   = { G_JIU, G_MI, G_MA };
    static const uint8_t t_new[]   = { G_XIN, G_MI, G_MA };
    static const uint8_t t_again[] = { G_ZAI, G_CI, G_SHU, G_RU };
    char    a[FLASHSTORE_PWD_MAX];
    char    b[FLASHSTORE_PWD_MAX];
    uint8_t la = 0u;
    uint8_t lb = 0u;
    uint8_t i;

    if (AccessApp_ReadPwd(t_old, 3u, a, &la) == 0u)
    {
        AccessApp_ShowIdle();
        return;
    }

    if (AccessApp_BufEqual(a, la, s_app.pwd, s_app.pwd_len) == 0u)
    {
        AppUi_ShowNotice("OLD PWD WRONG", 0u, 0, 0u);
        AccessApp_DelayMs(APP_NOTICE_MS);
        AccessApp_ShowIdle();
        return;
    }

    if (AccessApp_ReadPwd(t_new, 3u, a, &la) == 0u)
    {
        AccessApp_ShowIdle();
        return;
    }

    if (AccessApp_ReadPwd(t_again, 4u, b, &lb) == 0u)
    {
        AccessApp_ShowIdle();
        return;
    }

    if (AccessApp_BufEqual(a, la, b, lb) == 0u)
    {
        AppUi_ShowNotice("MISMATCH", 8u, "NOT SAVED", 4u);
        AccessApp_DelayMs(APP_NOTICE_MS);
        AccessApp_ShowIdle();
        return;
    }

    if (FlashStore_SavePwd(a, la) == 0u)
    {
        AppUi_ShowNotice("SAVE FAILED", 4u, 0, 0u);
        AccessApp_DelayMs(APP_NOTICE_MS);
        AccessApp_ShowIdle();
        return;
    }

    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        s_app.pwd[i] = a[i];
    }
    s_app.pwd_len = la;

    AppUi_ShowPwdSaved();
    AccessApp_DelayMs(APP_NOTICE_MS);
    AccessApp_ShowIdle();
}

static void AccessApp_ClearCard(void)
{
    uint8_t i;

    (void)FlashStore_ClearCard();

    for (i = 0u; i < RC522_UID_LEN; i++)
    {
        s_app.card[i] = 0u;
    }
    s_app.card_ok = 0u;
}

static void AccessApp_WaitCardRemoved(void)
{
    uint8_t uid[RC522_UID_LEN];
    uint8_t n;

    for (n = 0u; n < 40u; n++)
    {
        if (RC522_ReadCard(uid) == 0u)
        {
            return;
        }
        AccessApp_DelayMs(50u);
    }
}

static void AccessApp_PollRfid(void)
{
    uint8_t uid[RC522_UID_LEN];
    uint8_t i;
    uint8_t ok;

    if (SelfCheck_RfidOk() == 0u)
    {
        return;
    }

    if (RC522_ReadCard(uid) == 0u)
    {
        return;
    }

    /* 还没配卡: 首次刷卡自动配对并写入扇区 5 */
    if (s_app.card_ok == 0u)
    {
        if (FlashStore_SaveCard(uid) != 0u)
        {
            for (i = 0u; i < RC522_UID_LEN; i++)
            {
                s_app.card[i] = uid[i];
            }
            s_app.card_ok = 1u;
            AppUi_ShowCardMsg("CARD PAIRED");
        }
        else
        {
            AppUi_ShowCardMsg("PAIR FAILED");
        }
        AccessApp_DelayMs(APP_DENY_MS);
        AccessApp_WaitCardRemoved();
        AccessApp_ResetInput();
        AccessApp_ShowIdle();
        return;
    }

    ok = 1u;
    for (i = 0u; i < RC522_UID_LEN; i++)
    {
        if (uid[i] != s_app.card[i])
        {
            ok = 0u;
        }
    }

    if (ok != 0u)
    {
        s_app.fail_cnt  = 0u;
        s_app.last_rfid = APPUI_RFID_MATCH;
        AppUi_ShowOpen();
        AccessApp_DelayMs(APP_OPEN_MS);
    }
    else
    {
        s_app.last_rfid = APPUI_RFID_DENY;
        AppUi_ShowCardMsg("CARD DENIED");
        AccessApp_DelayMs(APP_DENY_MS);
    }

    AccessApp_WaitCardRemoved();
    AccessApp_ResetInput();
    AccessApp_ShowIdle();
}

static void AccessApp_RfidSelfTest(void)
{
    if ((s_app.card_ok == 0u) || (SelfCheck_RfidOk() == 0u))
    {
        return;
    }

    /* 仅在 RAM 翻转首字节用于单卡拒卡验证, 不写 Flash, 重启自动恢复 */
    s_app.card[0]   = (uint8_t)(s_app.card[0] ^ 0x5Au);
    s_app.rfid_test = 1u;
    s_app.last_rfid = APPUI_RFID_NONE;
    AccessApp_ShowIdle();
}

static void AccessApp_DisplaySet(uint8_t on)
{
    if (on != 0u)
    {
        if (s_app.disp_on == 0u)
        {
            OLED_DisplayOn();
            s_app.disp_on = 1u;
            s_app.far_ms  = 0u;
            AccessApp_ShowIdle();
        }
    }
    else
    {
        if (s_app.disp_on != 0u)
        {
            OLED_DisplayOff();
            s_app.disp_on = 0u;
        }
    }
}

static void AccessApp_WakeByKey(void)
{
    s_app.hold_ms = APP_PROX_KEY_HOLD_MS;
    AccessApp_DisplaySet(1u);
}

static void AccessApp_DecHoldMs(void)
{
    if (s_app.hold_ms > APP_PROX_POLL_MS)
    {
        s_app.hold_ms = (uint16_t)(s_app.hold_ms - APP_PROX_POLL_MS);
    }
    else
    {
        s_app.hold_ms = 0u;
    }
}

static void AccessApp_PollPower(void)
{
    uint16_t cm   = 0u;
    uint32_t now  = HAL_GetTick();
    uint8_t  near = 0u;
    uint8_t  mask;

    if ((uint32_t)(now - s_app.prox_tick) < APP_PROX_POLL_MS)
    {
        if ((s_app.disp_on == 0u) && (Beep_Active() == 0u))
        {
            HAL_PWR_EnterSLEEPMode(PWR_MAINREGULATOR_ON, PWR_SLEEPENTRY_WFI);
        }
        return;
    }
    s_app.prox_tick = now;

    if (HCSR04_MeasureCm(&cm) != 0u)
    {
        s_app.dist_ok = 1u;
        s_app.dist_cm = cm;
        near = (cm < APP_PROX_NEAR_CM) ? 1u : 0u;
    }
    else
    {
        s_app.dist_ok = 0u;
    }

    SelfCheck_Poll(now);
    mask = SelfCheck_GetMask();

    if (mask != 0u)
    {
        s_app.far_ms = 0u;
        AccessApp_DisplaySet(1u);

        if (s_app.fault_latch == 0u)
        {
            s_app.fault_latch = 1u;
            s_app.hold_ms     = 0u;
            s_app.page        = APPUI_PAGE_PWD;
            s_app.fault_slot  = 0u;
            s_app.fault_tick  = now;
            AccessApp_ShowIdle();
        }
        else if (s_app.hold_ms > 0u)
        {
            AccessApp_DecHoldMs();
            if (s_app.hold_ms == 0u)
            {
                AccessApp_ShowIdle();
            }
        }
        else if (SelfCheck_FaultCount(mask) > 1u)
        {
            if ((uint32_t)(now - s_app.fault_tick) >= SELFCHECK_CYCLE_MS)
            {
                s_app.fault_tick = now;
                s_app.fault_slot++;
                if ((s_app.page == APPUI_PAGE_PWD) && (s_app.disp_on != 0u))
                {
                    AccessApp_ShowIdle();
                }
            }
        }
        else if ((s_app.page == APPUI_PAGE_PWD) && (AppUi_FaultShown() == 0u))
        {
            AccessApp_ShowIdle();
        }

        if ((s_app.page == APPUI_PAGE_DIST) && (s_app.disp_on != 0u))
        {
            AccessApp_RefreshDist();
        }

        return;
    }

    if (s_app.fault_latch != 0u)
    {
        s_app.fault_latch = 0u;
        s_app.hold_ms     = 0u;
        s_app.fault_slot  = 0u;
        AccessApp_ShowIdle();
    }

    if (near != 0u)
    {
        s_app.far_ms = 0u;
        AccessApp_DisplaySet(1u);
    }
    else if (s_app.disp_on != 0u)
    {
        if (s_app.hold_ms > 0u)
        {
            AccessApp_DecHoldMs();
            s_app.far_ms = 0u;
        }
        else
        {
            if (s_app.far_ms <= APP_PROX_FAR_MS)
            {
                s_app.far_ms = (uint16_t)(s_app.far_ms + APP_PROX_POLL_MS);
            }
            if (s_app.far_ms >= APP_PROX_FAR_MS)
            {
                AccessApp_DisplaySet(0u);
            }
        }
    }

    if ((s_app.page == APPUI_PAGE_DIST) && (s_app.disp_on != 0u))
    {
        AccessApp_RefreshDist();
    }
}

static void AccessApp_HandleKey(char key)
{
    if (C4_Active() != 0u)
    {
        return;
    }

    if ((s_app.page == APPUI_PAGE_RFID) && (key == 'D'))
    {
        AccessApp_RfidSelfTest();
        return;
    }

    if (s_app.page != APPUI_PAGE_PWD)
    {
        s_app.page = APPUI_PAGE_PWD;
        AccessApp_ShowIdle();
    }

    if (key == '*')
    {
        C4_Reset();
        AccessApp_ResetInput();
        AppUi_DrawPwd(s_app.input, s_app.input_len);
        return;
    }

    if ((key == '#') && (C4_Take() != 0u))
    {
        Beep_Off();
        AccessApp_ResetInput();
        return;
    }

    if (key == '#')
    {
        if (s_app.input_len == 0u)
        {
            AccessApp_ChangePwd();
            return;
        }

        if (AccessApp_BufEqual(s_app.input, s_app.input_len,
                               s_app.pwd, s_app.pwd_len) != 0u)
        {
            s_app.fail_cnt = 0u;
            AppUi_ShowOpen();
            AccessApp_DelayMs(APP_OPEN_MS);
        }
        else
        {
            if (s_app.fail_cnt < APP_MAX_FAIL)
            {
                s_app.fail_cnt++;
            }

            if (s_app.fail_cnt >= APP_MAX_FAIL)
            {
                AccessApp_ResetInput();
                AppUi_ShowLock();
                AccessApp_DelayMs(APP_LOCK_MS);
                s_app.fail_cnt = 0u;
            }
            else
            {
                AppUi_ShowWrong();
                AccessApp_DelayMs(APP_DENY_MS);
            }
        }

        AccessApp_ResetInput();
        AccessApp_ShowIdle();
        return;
    }

    C4_Feed(key);

    if ((FlashStore_CharValid(key) != 0u) && (s_app.input_len < FLASHSTORE_PWD_MAX))
    {
        s_app.input[s_app.input_len] = key;
        s_app.input_len++;
        AppUi_DrawPwd(s_app.input, s_app.input_len);
    }
}

void AccessApp_Init(void)
{
    uint8_t boot_a = 0u;
    uint8_t boot_b = 0u;
    uint8_t i;

    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        s_app.pwd[i]   = 0;
        s_app.input[i] = 0;
    }
    s_app.pwd[0]  = '1';
    s_app.pwd[1]  = '2';
    s_app.pwd[2]  = '3';
    s_app.pwd[3]  = '4';
    s_app.pwd_len = 4u;

    for (i = 0u; i < RC522_UID_LEN; i++)
    {
        s_app.card[i] = 0u;
    }
    s_app.card_ok     = 0u;
    s_app.input_len   = 0u;
    s_app.fail_cnt    = 0u;
    s_app.last_rfid   = APPUI_RFID_NONE;
    s_app.rfid_test   = 0u;
    s_app.page        = APPUI_PAGE_PWD;
    s_app.disp_on     = 1u;
    s_app.far_ms      = 0u;
    s_app.hold_ms     = 0u;
    s_app.prox_tick   = 0u;
    s_app.dist_cm     = 0u;
    s_app.dist_ok     = 0u;
    s_app.fault_latch = 0u;
    s_app.fault_slot  = 0u;
    s_app.fault_tick  = 0u;

    OLED_Init();
    Keypad_Init();

    /* 上电时按住任意薄膜键清除已配对门卡 */
    if (Keypad_RawPair(&boot_a, &boot_b) != 0u)
    {
        AccessApp_ClearCard();
        AccessApp_WaitKeysReleased();
    }

    BoardKey_Init();
    HCSR04_Init();
    (void)FlashStore_LoadPwd(s_app.pwd, &s_app.pwd_len);
    s_app.card_ok = FlashStore_LoadCard(s_app.card);
    SelfCheck_Init();
    AccessApp_ResetInput();
    AccessApp_ShowIdle();

    Beep_Init();
    Beep_SetVolume(BEEP_VOLUME_BOOT);
    Beep_BeepMs(BEEP_MS_BOOT);

    C4_Init();
}

void AccessApp_Loop(void)
{
    char    key;
    uint8_t bk;

    Beep_Poll();

    key = Keypad_Scan();
    if (key != 0)
    {
        AccessApp_WakeByKey();

        /* 彩蛋未运行时给短按键提示音; 先起振再进按键逻辑, 延时内会自动收声 */
        if (C4_Active() == 0u)
        {
            Beep_SetVolume(BEEP_VOLUME_KEY);
            Beep_StartMs(BEEP_MS_KEY);
        }

        AccessApp_HandleKey(key);
    }
    else
    {
        bk = BoardKey_Scan();

        if (bk != 0u)
        {
            AccessApp_WakeByKey();
            AccessApp_SwitchPage((bk == BOARDKEY_S1) ? 1u : 0u);
        }
        else if (s_app.disp_on != 0u)
        {
            AccessApp_PollRfid();
        }
    }

    if (C4_Active() != 0u)
    {
        AccessApp_WakeByKey();
    }

    if (C4_Poll() != 0u)
    {
        AccessApp_ShowIdle();
    }

    AccessApp_PollPower();
}
