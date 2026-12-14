/*
 * access_app.h - 智能门禁主应用编排接口
 *
 * 将门禁业务状态机、输入分发、刷卡鉴权、接近低功耗门控与自检联动
 * 封装在本模块中, 让 CubeMX 生成的 main.c 保持轻薄、易于重新生成与维护.
 */
#ifndef __ACCESS_APP_H
#define __ACCESS_APP_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

void AccessApp_Init(void);
void AccessApp_Loop(void);

#ifdef __cplusplus
}
#endif

#endif /* __ACCESS_APP_H */
