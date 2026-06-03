#pragma once

#ifdef __cplusplus
extern "C" {
#endif

void DisplayPort_Init(void);
int DisplayPort_Lock(int lock);
void DisplayPort_Unlock(void);
void DisplayPort_ForceFullRefresh(void);

#ifdef __cplusplus
}
#endif
