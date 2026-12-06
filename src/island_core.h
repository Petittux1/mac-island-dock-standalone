#pragma once

#include <windows.h>

bool StandaloneIslandInit();
void StandaloneIslandUninit();
void StandaloneIslandReloadSettings();
HWND StandaloneIslandGetMainHwnd();
void StandaloneIslandTriggerLauncher();
void StandaloneIslandHandleTrayCopyData(const COPYDATASTRUCT* cds);
void StandaloneIslandSendTrayIcons();
bool StandaloneIslandHandleTaskbarIpc(HWND sender,
                                      const COPYDATASTRUCT* cds,
                                      LRESULT* outResult,
                                      bool* outShouldBroadcastTaskbarCreated);
LRESULT StandaloneIslandHandleTrayRect(const COPYDATASTRUCT* cds,
                                       bool underMouse,
                                       bool meanwhile);
void StandaloneIslandKeepTrayIcons();
void StandaloneIslandTakeBackTrayIcons();
int StandaloneIslandGetTrayIconCount();
