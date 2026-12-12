#define STANDALONE
#include <apitest.h>

extern void func_DnsQuery(void);
extern void func_HostsFile(void);
extern void func_ResolverCore(void);
extern void func_VpnDns(void);

const struct test winetest_testlist[] =
{
    { "DnsQuery", func_DnsQuery },
    { "HostsFile", func_HostsFile },
    { "ResolverCore", func_ResolverCore },
    { "VpnDns", func_VpnDns },
    { 0, 0 }
};
