/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test VPN machine profile access policy
 * COPYRIGHT:   Copyright 2026 LiberNT contributors
 */

#include <apitest.h>
#include "vpnsvc_policy.h"

START_TEST(Policy)
{
    ok(VpnCanOperateSystemProfile(LiberntVpnEnumerateProfiles, TRUE, FALSE), "Interactive user can enumerate machine profiles\n");
    ok(VpnCanOperateSystemProfile(LiberntVpnConnect, TRUE, FALSE), "Interactive user can connect machine profiles\n");
    ok(VpnCanOperateSystemProfile(LiberntVpnDisconnect, TRUE, FALSE), "Interactive user can disconnect machine profiles\n");
    ok(VpnCanOperateSystemProfile(LiberntVpnQueryStatus, TRUE, FALSE), "Interactive user can query machine profiles\n");
    ok(!VpnCanOperateSystemProfile(LiberntVpnSaveProfile, TRUE, FALSE), "Interactive user cannot replace machine profile credentials\n");
    ok(!VpnCanOperateSystemProfile(LiberntVpnDeleteProfile, TRUE, FALSE), "Interactive user cannot delete machine profiles\n");
    ok(!VpnCanOperateSystemProfile(LiberntVpnSetStartupMode, TRUE, FALSE), "Interactive user cannot change machine startup mode\n");
    ok(VpnCanOperateSystemProfile(LiberntVpnSaveProfile, TRUE, TRUE), "Administrator can manage machine profiles\n");
    ok(VpnCanOperateSystemProfile(LiberntVpnSaveProfile, FALSE, FALSE), "User can manage their own profiles\n");
    ok(VpnCanDispatchProvider(FALSE), "Provider calls are accepted while the service is running\n");
    ok(!VpnCanDispatchProvider(TRUE), "Provider calls are rejected after service shutdown begins\n");
}
