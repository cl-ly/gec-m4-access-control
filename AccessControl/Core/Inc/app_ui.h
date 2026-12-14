/*
 * app_ui.h - 门禁 OLED 页面渲染与增量刷新层
 *
 * 本模块仅负责将只读状态快照 AppUi_View 绘制到 SSD1306 128x64 屏,
 * 不直接操作传感器或业务状态. 8x16 字库每行占两条 page, 行号固定落 0/2/4/6
 * (故障页整屏居中单行落 page 3).
 */
#ifndef __APP_UI_H
#define __APP_UI_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"
#include "flash_store.h"
#include "rc522.h"

#define APPUI_PAGE_PWD   0u
#define APPUI_PAGE_RFID  1u
#define APPUI_PAGE_DIST  2u
#define APPUI_PAGE_HELP  3u
#define APPUI_PAGE_NUM   4u

/* 最近一次刷卡结果编码 */
#define APPUI_RFID_NONE  0u
#define APPUI_RFID_MATCH 1u
#define APPUI_RFID_DENY  2u

typedef struct
{
    const char    *pwd_buf;
    uint8_t        pwd_len;
    const uint8_t *card_uid;
    uint8_t        card_ok;
    uint8_t        rfid_ok;
    uint8_t        rfid_ver;
    uint8_t        rfid_test;
    uint8_t        last_rfid;
    uint16_t       dist_cm;
    uint8_t        dist_ok;
    uint8_t        dist_absent;
    uint8_t        dist_idle_high;
    uint16_t       dist_width_us;
    uint8_t        dist_hits;
    uint16_t       prox_near_cm;
    uint8_t        page;
    uint8_t        fault_mask;
    uint8_t        fault_slot;
    uint16_t       hold_ms;
} AppUi_View;

void    AppUi_ResetCache(void);
void    AppUi_ShowIdle(const AppUi_View *view);
void    AppUi_DrawPwdLine(uint8_t page, const char *buf, uint8_t len);
void    AppUi_DrawPwd(const char *buf, uint8_t len);
void    AppUi_DistRefresh(const AppUi_View *view);
uint8_t AppUi_FaultShown(void);

void    AppUi_ShowOpen(void);
void    AppUi_ShowWrong(void);
void    AppUi_ShowLock(void);
void    AppUi_ShowCardMsg(const char *msg);
void    AppUi_ShowNotice(const char *line1, uint8_t x1, const char *line2, uint8_t x2);
void    AppUi_ShowInputScreen(const uint8_t *title, uint8_t tnum,
                              const char *buf, uint8_t len);
void    AppUi_ShowPwdSaved(void);

#ifdef __cplusplus
}
#endif

#endif /* __APP_UI_H */
