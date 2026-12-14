/*
 * app_ui.c - 门禁 OLED 页面绘制与增量更新实现
 */
#include "app_ui.h"
#include "oled.h"
#include "selfcheck.h"

/* 距离页增量刷新缓存, 避免无变化时反复写总线导致列指针偏移 */
static char     s_shown_val[16];
static uint8_t  s_shown_msg   = 0u;
static uint16_t s_shown_w     = 0xFFFFu;
static uint8_t  s_shown_hits  = 0xFFu;
static uint8_t  s_fault_shown = 0u;

static void AppUi_CenterCN(uint8_t page, const uint8_t *seq, uint8_t num)
{
    uint16_t w = (uint16_t)num * 16u;
    uint8_t  x = (w >= 128u) ? 0u : (uint8_t)((128u - w) / 2u);

    OLED_ClearArea(0u, page, 127u, (uint8_t)(page + 1u));
    OLED_ShowCNSeq(x, page, seq, num);
}

static void AppUi_DrawTitle(void)
{
    static const uint8_t title[] = { G_QING, G_SHU, G_RU, G_MI, G_MA };

    AppUi_CenterCN(0u, title, 5u);
}

static void AppUi_DrawHint(void)
{
    OLED_ClearArea(0u, 6u, 127u, 7u);
    OLED_ShowString(0u, 6u, "*CLR #:OK  S1/S2");
}

static void AppUi_HexByte(char *out, uint8_t value)
{
    static const char HEXDIG[] = "0123456789ABCDEF";

    out[0] = HEXDIG[(value >> 4) & 0x0Fu];
    out[1] = HEXDIG[value & 0x0Fu];
}

/* 以米为单位保留两位小数, 限幅 9.99 m 防止整位超出单字符范围 */
static void AppUi_FormatMeters(char *out, uint8_t valid, uint16_t cm)
{
    uint8_t whole;
    uint8_t frac;

    if (valid == 0u)
    {
        out[0] = '-';
        out[1] = '.';
        out[2] = '-';
        out[3] = '-';
        out[4] = ' ';
        out[5] = 'm';
        out[6] = '\0';
        return;
    }

    if (cm > 999u)
    {
        cm = 999u;
    }

    whole = (uint8_t)(cm / 100u);
    frac  = (uint8_t)(cm % 100u);

    out[0] = (char)('0' + whole);
    out[1] = '.';
    out[2] = (char)('0' + (frac / 10u));
    out[3] = (char)('0' + (frac % 10u));
    out[4] = ' ';
    out[5] = 'm';
    out[6] = '\0';
}

/* 仅当字符串确实变化时更新缓存并返回 1, 始终保证 cache 以 '\0' 结尾 */
static uint8_t AppUi_TextChanged(char *cache, const char *text)
{
    uint8_t i = 0u;
    uint8_t changed = 0u;

    for (;;)
    {
        if (cache[i] != text[i])
        {
            changed  = 1u;
            cache[i] = text[i];
        }
        if (text[i] == '\0')
        {
            return changed;
        }
        i++;
        if (i >= 15u)
        {
            if (cache[15] != '\0')
            {
                changed   = 1u;
                cache[15] = '\0';
            }
            return changed;
        }
    }
}

static uint8_t AppUi_DistMsgCode(const AppUi_View *view)
{
    if (view->dist_absent != 0u)
    {
        return 5u;
    }
    if (view->dist_idle_high != 0u)
    {
        return 1u;
    }
    if (view->dist_ok == 0u)
    {
        return 2u;
    }

    return (view->dist_cm < view->prox_near_cm) ? 3u : 4u;
}

static void AppUi_PageFault(const AppUi_View *view)
{
    uint8_t     cnt = SelfCheck_FaultCount(view->fault_mask);
    const char *err;
    uint8_t     len = 0u;
    uint8_t     x;

    if (cnt == 0u)
    {
        return;
    }

    err = SelfCheck_FaultName(view->fault_mask, (uint8_t)(view->fault_slot % cnt));

    while ((err[len] != '\0') && (len < 16u))
    {
        len++;
    }

    x = (uint8_t)((128u - ((uint16_t)len * 8u)) / 2u);

    OLED_Clear();
    OLED_ShowString(x, 3u, err);

    s_fault_shown = 1u;
}

static void AppUi_PagePwd(const AppUi_View *view)
{
    AppUi_DrawTitle();
    AppUi_DrawPwd(view->pwd_buf, view->pwd_len);

    OLED_ClearArea(0u, 4u, 127u, 5u);
    OLED_ShowString(0u, 4u, (view->rfid_ok != 0u) ? "#=CHG  RFID ON" : "#=CHG  RFID --");

    AppUi_DrawHint();
}

static void AppUi_PageRfid(const AppUi_View *view)
{
    char    line[17];
    uint8_t i;

    OLED_ShowString(20u, 0u, "RFID STATUS");

    if (view->rfid_ok != 0u)
    {
        line[0] = 'V';
        line[1] = 'E';
        line[2] = 'R';
        line[3] = ' ';
        line[4] = '0';
        line[5] = 'x';
        AppUi_HexByte(&line[6], view->rfid_ver);
        line[8] = '\0';
    }
    else
    {
        line[0] = 'N';
        line[1] = 'O';
        line[2] = ' ';
        line[3] = 'R';
        line[4] = 'E';
        line[5] = 'A';
        line[6] = 'D';
        line[7] = 'E';
        line[8] = 'R';
        line[9] = '\0';
    }
    OLED_ShowString(0u, 2u, line);

    line[0] = 'U';
    line[1] = 'I';
    line[2] = 'D';
    line[3] = ' ';
    if ((view->card_ok != 0u) && (view->card_uid != 0))
    {
        for (i = 0u; i < 4u; i++)
        {
            AppUi_HexByte(&line[4u + (i * 3u)], view->card_uid[i]);
            if (i < 3u)
            {
                line[6u + (i * 3u)] = ' ';
            }
        }
        line[15] = '\0';
    }
    else
    {
        line[4]  = '-';
        line[5]  = '-';
        line[6]  = ' ';
        line[7]  = 'N';
        line[8]  = 'O';
        line[9]  = ' ';
        line[10] = 'C';
        line[11] = 'A';
        line[12] = 'R';
        line[13] = 'D';
        line[14] = '\0';
    }
    OLED_ShowString(0u, 4u, line);

    if (view->rfid_test != 0u)
    {
        OLED_ShowString(0u, 6u, (view->last_rfid == APPUI_RFID_DENY) ? "TEST DENY  OK" : "TEST SWIPE CARD");
        return;
    }

    line[0] = 'L';
    line[1] = 'A';
    line[2] = 'S';
    line[3] = 'T';
    line[4] = ' ';
    if (view->last_rfid == APPUI_RFID_MATCH)
    {
        line[5]  = 'M';
        line[6]  = 'A';
        line[7]  = 'T';
        line[8]  = 'C';
        line[9]  = 'H';
        line[10] = '\0';
    }
    else if (view->last_rfid == APPUI_RFID_DENY)
    {
        line[5]  = 'D';
        line[6]  = 'E';
        line[7]  = 'N';
        line[8]  = 'Y';
        line[9]  = ' ';
        line[10] = '\0';
    }
    else
    {
        line[5] = '-';
        line[6] = '-';
        line[7] = '-';
        line[8] = '\0';
    }
    OLED_ShowString(24u, 6u, line);
}

static void AppUi_PageDist(const AppUi_View *view)
{
    OLED_ShowString(24u, 0u, "ULTRASONIC");
    AppUi_ResetCache();
    AppUi_DistRefresh(view);
}

static void AppUi_PageHelp(void)
{
    OLED_ShowString(44u, 0u, "HELP");
    OLED_ShowString(0u, 2u, "0-9 A-D = INPUT");
    OLED_ShowString(0u, 4u, "*CLR  # = OPEN");
    OLED_ShowString(0u, 6u, "EMPTY# =CHG PWD");
}

void AppUi_ResetCache(void)
{
    s_shown_val[0] = '\0';
    s_shown_msg    = 0u;
    s_shown_w      = 0xFFFFu;
    s_shown_hits   = 0xFFu;
}

void AppUi_DrawPwdLine(uint8_t page, const char *buf, uint8_t len)
{
    uint8_t i;

    OLED_ClearArea(0u, page, 127u, (uint8_t)(page + 1u));
    OLED_ShowString(16u, page, "PWD");
    for (i = 0u; i < FLASHSTORE_PWD_MAX; i++)
    {
        char ch = ((buf != 0) && (i < len)) ? buf[i] : '_';
        OLED_ShowChar((uint8_t)(56u + i * 8u), page, ch);
    }
}

void AppUi_DrawPwd(const char *buf, uint8_t len)
{
    AppUi_DrawPwdLine(2u, buf, len);
}

void AppUi_DistRefresh(const AppUi_View *view)
{
    char     line[8];
    char     diag[17];
    uint16_t w;
    uint8_t  code;

    if (view == 0)
    {
        return;
    }

    AppUi_FormatMeters(line, view->dist_ok, view->dist_cm);
    if (AppUi_TextChanged(s_shown_val, line) != 0u)
    {
        OLED_ClearArea(32u, 2u, 127u, 3u);
        OLED_ShowString(40u, 2u, line);
    }

    code = AppUi_DistMsgCode(view);
    if (code != s_shown_msg)
    {
        s_shown_msg = code;
        OLED_ClearArea(0u, 4u, 127u, 5u);

        if (s_shown_msg == 1u)
        {
            OLED_ShowString(12u, 4u, "!(STUCK HIGH)!");
        }
        else if (s_shown_msg == 2u)
        {
            OLED_ShowString(20u, 4u, "!(NO ECHO)!");
        }
        else if (s_shown_msg == 3u)
        {
            OLED_ShowString(0u, 4u, "NEAR <0.50m");
        }
        else if (s_shown_msg == 4u)
        {
            OLED_ShowString(0u, 4u, "FAR >=0.50m");
        }
        else
        {
            OLED_ShowString(8u, 4u, "!(NO HC-SR04)!");
            OLED_ClearArea(0u, 6u, 127u, 7u);
            OLED_ShowString(12u, 6u, "!(CHECK WIRE)!");
        }

        s_shown_w    = 0xFFFFu;
        s_shown_hits = 0xFFu;
    }

    if (view->dist_absent != 0u)
    {
        return;
    }

    w = view->dist_width_us;
    diag[0]  = 'W';
    diag[1]  = ':';
    diag[2]  = (char)('0' + ((w / 1000u) % 10u));
    diag[3]  = (char)('0' + ((w / 100u) % 10u));
    diag[4]  = (char)('0' + ((w / 10u) % 10u));
    diag[5]  = (char)('0' + (w % 10u));
    diag[6]  = 'u';
    diag[7]  = 's';
    diag[8]  = ' ';
    diag[9]  = 'H';
    diag[10] = ':';
    diag[11] = (char)('0' + ((view->dist_hits / 10u) % 10u));
    diag[12] = (char)('0' + (view->dist_hits % 10u));
    diag[13] = '\0';

    if ((w != s_shown_w) || (view->dist_hits != s_shown_hits))
    {
        s_shown_w    = w;
        s_shown_hits = view->dist_hits;
        OLED_ClearArea(0u, 6u, 127u, 7u);
        OLED_ShowString(8u, 6u, diag);
    }
}

void AppUi_ShowIdle(const AppUi_View *view)
{
    if (view == 0)
    {
        return;
    }

    /* 首页优先级最高: 自检存在故障且不在按键保持期内时, 密码页让位给故障页 */
    if ((view->page == APPUI_PAGE_PWD) && (view->fault_mask != 0u) && (view->hold_ms == 0u))
    {
        AppUi_PageFault(view);
        return;
    }

    s_fault_shown = 0u;
    OLED_Clear();

    if (view->page == APPUI_PAGE_RFID)
    {
        AppUi_PageRfid(view);
    }
    else if (view->page == APPUI_PAGE_DIST)
    {
        AppUi_PageDist(view);
    }
    else if (view->page == APPUI_PAGE_HELP)
    {
        AppUi_PageHelp();
    }
    else
    {
        AppUi_PagePwd(view);
    }
}

uint8_t AppUi_FaultShown(void)
{
    return s_fault_shown;
}

void AppUi_ShowOpen(void)
{
    static const uint8_t t1[] = { G_YI, G_KAI, G_MEN };
    static const uint8_t t2[] = { G_CHENG, G_GONG };

    OLED_Clear();
    AppUi_CenterCN(0u, t1, 3u);
    OLED_ShowString(44u, 4u, "OPEN");
    OLED_ShowCNSeq(48u, 6u, t2, 2u);
}

void AppUi_ShowWrong(void)
{
    static const uint8_t t1[] = { G_MI, G_MA, G_CUO, G_WU };

    OLED_Clear();
    AppUi_CenterCN(0u, t1, 4u);
    OLED_ShowString(56u, 4u, "RETRY");
}

void AppUi_ShowLock(void)
{
    static const uint8_t t1[] = { G_MI, G_MA, G_CUO, G_WU };
    static const uint8_t t2[] = { G_SUO, G_DING };

    OLED_Clear();
    AppUi_CenterCN(0u, t1, 4u);
    AppUi_CenterCN(4u, t2, 2u);
    OLED_ShowString(56u, 6u, "3s");
}

void AppUi_ShowCardMsg(const char *msg)
{
    OLED_ClearArea(0u, 4u, 127u, 5u);
    OLED_ShowString(0u, 4u, msg);
}

void AppUi_ShowNotice(const char *line1, uint8_t x1, const char *line2, uint8_t x2)
{
    OLED_Clear();
    if (line1 != 0)
    {
        OLED_ShowString(x1, 2u, line1);
    }
    if (line2 != 0)
    {
        OLED_ShowString(x2, 4u, line2);
    }
}

void AppUi_ShowInputScreen(const uint8_t *title, uint8_t tnum,
                           const char *buf, uint8_t len)
{
    OLED_Clear();
    AppUi_CenterCN(0u, title, tnum);
    AppUi_DrawPwdLine(2u, buf, len);
    OLED_ClearArea(0u, 6u, 127u, 7u);
    OLED_ShowString(0u, 6u, "*:BACK #:NEXT");
}

void AppUi_ShowPwdSaved(void)
{
    static const uint8_t t_done[] = { G_MI, G_MA, G_YI, G_XIU, G_GAI };

    OLED_Clear();
    AppUi_CenterCN(0u, t_done, 5u);
    OLED_ShowString(28u, 4u, "SAVED");
}
