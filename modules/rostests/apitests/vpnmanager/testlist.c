/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test list for the VPN manager API tests
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#define STANDALONE
#include <apitest.h>

extern void func_Policy(void);
extern void func_DnsSettings(void);

const struct test winetest_testlist[] =
{
    { "DnsSettings", func_DnsSettings },
    { "Policy", func_Policy },
    { 0, 0 }
};
