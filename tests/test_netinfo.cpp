// 纯逻辑单测：隧道网卡判定（IsTunnelAdapter）。不读系统、不联网。
// 重点覆盖 A-3 的回归点：多网卡机器上第二块物理网卡不能被当成隧道。
#include "../src/netinfo.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void Check(bool cond, const char* what)
{
    if (cond) {
        printf("ok   %s\n", what);
    } else {
        ++g_failures;
        printf("FAIL %s\n", what);
    }
}

// IF_TYPE_* 的常用取值（不引 windows.h，免得单测拖进一堆 SDK 头）
const unsigned long kEthernet = 6;     // IF_TYPE_ETHERNET_CSMACD
const unsigned long kWifi     = 71;    // IF_TYPE_IEEE80211
const unsigned long kPpp      = 23;    // IF_TYPE_PPP
const unsigned long kPropVirt = 53;    // IF_TYPE_PROP_VIRTUAL
const unsigned long kTunnel   = 131;   // IF_TYPE_TUNNEL
const unsigned long kWwan     = 243;   // IF_TYPE_WWANPP

// 32 个十六进制字符 → 16 字节
struct V6 { unsigned char b[16]; };

V6 MakeV6(const char* hex)
{
    V6 v = {};
    for (int i = 0; i < 16; ++i) {
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return 0;
        };
        v.b[i] = (unsigned char)(nib(hex[i * 2]) * 16 + nib(hex[i * 2 + 1]));
    }
    return v;
}

void TestPublicV6()
{
    printf("\n-- public v6 --\n");
    auto pub = [](const char* hex) {
        const V6 v = MakeV6(hex);
        return IsPublicV6Bytes(v.b);
    };

    Check(pub("20014860486000000000000000008888"), "v6: 全球单播算公网");
    Check(pub("240884e2048077c90000000000000001"), "v6: 2408:: 算公网");

    Check(!pub("00000000000000000000000000000000"), "v6: :: 不算");
    Check(!pub("00000000000000000000000000000001"), "v6: ::1 不算");
    Check(!pub("fe800000000000000000000000000001"), "v6: fe80::/10 不算");
    Check(!pub("fd000000000000000000000000000001"), "v6: fc00::/7 不算");
    Check(!pub("ff020000000000000000000000000001"), "v6: ff00::/8 组播不算");
    // C-3 的回归点：以前这些都会被当成公网 v6，开着隧道时误报泄漏
    Check(!pub("20020a00000100000000000000000001"), "v6: 2002::/16 6to4 不算");
    Check(!pub("200100004136e378800063bf3ffffdd2"), "v6: 2001::/32 Teredo 不算");
    Check(!pub("20010db800000000000000000000042"), "v6: 2001:db8::/32 文档前缀不算");
    Check(!pub("00000000000000000000ffffcb007109"), "v6: ::ffff:a.b.c.d 不算");
    Check(!IsPublicV6Bytes(nullptr), "v6: 空指针不算");
}

} // namespace

int main()
{
    // ── 明确的隧道 ──────────────────────────────────────────────────
    Check(IsTunnelAdapter(kTunnel, false, L"Wintun Userspace Tunnel", L"sing-box_tun"),
          "tunnel: Wintun 类型 131");
    Check(IsTunnelAdapter(kTunnel, false, L"", L"Mihomo"),
          "tunnel: 131 + 友好名");
    Check(IsTunnelAdapter(kPropVirt, true, L"", L"VPN Client"),
          "tunnel: 私有虚拟网卡 53");
    Check(IsTunnelAdapter(kEthernet, true, L"TAP-Windows Adapter V9", L"本地连接"),
          "tunnel: 名字命中 tap-windows");
    Check(IsTunnelAdapter(kEthernet, true, L"", L"Clash Verge"),
          "tunnel: 名字命中 clash");
    Check(IsTunnelAdapter(kEthernet, true, L"", L"WireGuard Tunnel"),
          "tunnel: 名字命中 wireguard");
    Check(IsTunnelAdapter(kEthernet, true, L"WINTUN", L""),
          "name: 大小写不敏感");

    // ── 必须判成「不是隧道」：多网卡 / 虚拟交换机 / 拨号 ─────────────
    // 旧实现（“不是主物理网卡就算隧道”）会把下面这些全判成隧道
    Check(!IsTunnelAdapter(kEthernet, true, L"Intel(R) Ethernet Connection", L"以太网 2"),
          "physical: 第二块有线网卡不是隧道");
    Check(!IsTunnelAdapter(kWifi, true, L"Intel(R) Wi-Fi 6 AX200", L"WLAN"),
          "physical: 无线网卡不是隧道");
    Check(!IsTunnelAdapter(kEthernet, true, L"Hyper-V Virtual Ethernet Adapter",
                           L"vEthernet (Default Switch)"),
          "physical: Hyper-V vEthernet 不是隧道");
    Check(!IsTunnelAdapter(kEthernet, true, L"VMware Virtual Ethernet Adapter", L"VMnet8"),
          "physical: VMware VMnet 不是隧道");
    Check(!IsTunnelAdapter(kPpp, false, L"", L"宽带连接"),
          "physical: PPPoE 没有 MAC 也不是隧道");
    Check(!IsTunnelAdapter(kWwan, false, L"", L"蜂窝"),
          "physical: 蜂窝上网卡没有 MAC 也不是隧道");

    // ── 没 MAC 的未知虚拟网卡仍然算隧道 ─────────────────────────────
    Check(IsTunnelAdapter(kEthernet, false, L"", L"未知虚拟网卡"),
          "virtual: 没 MAC 的以太类型算隧道");

    TestPublicV6();

    if (g_failures == 0) {
        printf("\nall tests passed\n");
        return 0;
    }
    printf("\n%d test(s) failed\n", g_failures);
    return 1;
}
