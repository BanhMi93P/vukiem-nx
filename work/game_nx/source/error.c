#include <switch.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>

#include "error.h"
#include "debug_log.h"
#include "util.h"

void fatal_error(const char *fmt, ...) {
  char msg[1024];
  va_list list;
  va_start(list, fmt);
  vsnprintf(msg, sizeof(msg), fmt, list);
  va_end(list);

  LOGF("fatal", "%s", msg);
  debug_log_flush();

  PadState pad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad);
  consoleInit(NULL);
  printf("FATAL ERROR:\n%s\n\nPress A or + to exit.\n", msg);
  consoleUpdate(NULL);

  while (appletMainLoop()) {
    padUpdate(&pad);
    u64 keys = padGetButtonsDown(&pad);
    if (keys & (HidNpadButton_A | HidNpadButton_Plus)) break;
  }
  consoleExit(NULL);
  exit(1);
}
