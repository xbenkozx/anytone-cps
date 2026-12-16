// `anytone-cli ports` and `anytone-cli firmware check|probe|flash`: the command line of anytone-lib/firmware_update.h.
// Usage, steps and exit codes: cli/README.md.
#pragma once

#include <QStringList>

// The usage lines of both commands, for the CLI's help text.
extern const char *const kFirmwareUsage;

// `args` is the command line behind the program name, starting with "firmware". Returns the exit code of the CLI:
// 0 success, 1 failure (port, radio, transfer), 2 refused (command line, package).
int firmwareCommand(const QStringList &args);

// `anytone-cli ports`: the serial ports with their USB vendor:product id, to find the radio in update mode.
int portsCommand();
