/*
 * PROJECT:     LiberNT kernel-mode tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Run the WSK client control tests
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <kmt_test.h>

START_TEST(WskControl)
{
    DWORD Error = KmtLoadAndOpenDriver(L"WskControl", TRUE);

    ok_eq_ulong(Error, ERROR_SUCCESS);
    if (Error != ERROR_SUCCESS)
        return;

    Error = KmtSendToDriver(1);
    ok_eq_ulong(Error, ERROR_SUCCESS);
    KmtCloseDriver();
    KmtUnloadDriver();
}
