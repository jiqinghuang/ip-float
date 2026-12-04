#include "netinfo.h"

// winsock2.h 必须先于 windows.h，否则 ws2ipdef.h 会缺 SCOPE_ID/SOCKET_ADDRESS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <ws2ipdef.h>

#include <windows.h>
#include <iphlpapi.h>

#include <algorithm>
#include <cwctype>
#include <string>
#include <vector>

namespace {

#ifndef IF_TYPE_WWANPP
#define IF_TYPE_WWANPP 243      // 蜂窝上网卡（MinGW 的 ipifcons.h 没带）
#endif
#ifndef IF_TYPE_WWANPP2
#define IF_TYPE_WWANPP2 244
#endif

const wchar_t* kInetKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
const wchar_t* kInetPolicyKey =
    L"Software\\Policies\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
const wchar_t* kLocKey  =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\location";

// MinGW 的 IP_ADAPTER_ADDRESSES::Description 是 PWCHAR；MSVC SDK 是 CHAR*。
// 这里只支持 MinGW（项目实际工具链），所以直接取宽字符版本。
inline std::wstring AdapterDesc(const IP_ADAPTER_ADDRESSES* a)
{
    return a->Description ? a->Description : L"";
}

bool ReadRegStr(HKEY root, const wchar_t* sub, const wchar_t* name, std::wstring& out)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    wchar_t buf[1024] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    LONG rc = RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)buf, &cb);
    RegCloseKey(k);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
    out = buf;
    return true;
}

bool ReadRegDword(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD& out)
{
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    DWORD cb = sizeof(DWORD), type = 0;
    LONG rc = RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)&out, &cb);
    RegCloseKey(k);
    return rc == ERROR_SUCCESS && type == REG_DWORD;
}

std::wstring AddrToStr(const SOCKADDR_INET* a)
{
    if (!a) return L"";
    wchar_t buf[64] = {};
    if (a->si_family == AF_INET) {
        if (!InetNtopW(AF_INET, (void*)&a->Ipv4.sin_addr, buf, 64)) return L"";
    } else if (a->si_family == AF_INET6) {
        if (!InetNtopW(AF_INET6, (void*)&a->Ipv6.sin6_addr, buf, 64)) return L"";
    }
    return buf;
}

// 只看单播地址是不是「公网 IPv6」：排除 loopback / link-local / ULA(fc00::/7)
// 以及 6to4 / Teredo / v4-mapped / 文档前缀 / 组播（见 IsPublicV6Bytes）。
bool IsPublicV6(const SOCKADDR_INET* a, std::wstring& text)
{
    text.clear();
    if (!a || a->si_family != AF_INET6) return false;
    if (!IsPublicV6Bytes((const unsigned char*)&a->Ipv6.sin6_addr)) return false;
    text = AddrToStr(a);
    return !text.empty();
}

struct Adapter {
    DWORD        if4 = 0;
    DWORD        if6 = 0;
    std::wstring desc;
    std::wstring friendly;
    bool         up = false;
    bool         hasGateway = false;
    bool         loopback = false;
    bool         hasMac = false;   // 真实网卡才有 MAC；Wintun / DCO 这类虚拟网卡没有
    ULONG        ifType = 0;
    std::wstring ipv4;
    std::wstring publicV6;
    bool         publicV6Deprecated = false;   // 只有已弃用的地址时为 true
    std::vector<std::wstring> gateways;   // 网关地址（指纹用）
    std::vector<std::wstring> dns;        // DNS 服务器（指纹用）
};

bool LoadAdapters(std::vector<Adapter>& out, std::wstring& err)
{
    ULONG size = 16 * 1024;
    std::vector<BYTE> buf(size);
    ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST;

    bool loaded = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        ULONG rc = GetAdaptersAddresses(AF_UNSPEC, flags, nullptr,
                                       (IP_ADAPTER_ADDRESSES*)buf.data(), &size);
        if (rc == ERROR_SUCCESS) { loaded = true; break; }
        if (rc != ERROR_BUFFER_OVERFLOW) {
            err = L"GetAdaptersAddresses 失败（" + std::to_wstring(rc) + L"）";
            return false;
        }
        buf.resize(size);
    }
    // 连续三次都 overflow（网卡在快速增删）时 buffer 仍可能不完整，别拿它当有效数据解析
    if (!loaded) {
        err = L"GetAdaptersAddresses 连续溢出，网卡列表不稳定";
        return false;
    }

    for (auto* a = (IP_ADAPTER_ADDRESSES*)buf.data(); a; a = a->Next) {
        Adapter ad;
        ad.if4 = a->IfIndex;
        ad.if6 = a->Ipv6IfIndex;
        ad.desc = AdapterDesc(a);
        ad.friendly = a->FriendlyName ? a->FriendlyName : L"";
        ad.up = (a->OperStatus == IfOperStatusUp);
        ad.loopback = (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK);
        ad.ifType = a->IfType;
        ad.hasGateway = (a->FirstGatewayAddress != nullptr);
        ad.hasMac = (a->PhysicalAddressLength >= 6);

        // 网关与 DNS 服务器：只进网络指纹，不参与任何判定。
        // 同一个 TUN 换出口服务器时，网卡地址与路由 next hop 往往不变，
        // 变的是推下来的网关 / DNS —— 不看这两项，「换服务器」触发不了自动刷新。
        for (auto* ga = a->FirstGatewayAddress; ga; ga = ga->Next) {
            if (!ga->Address.lpSockaddr) continue;
            const std::wstring s = AddrToStr((SOCKADDR_INET*)ga->Address.lpSockaddr);
            if (!s.empty()) ad.gateways.push_back(s);
        }
        for (auto* da = a->FirstDnsServerAddress; da; da = da->Next) {
            if (!da->Address.lpSockaddr) continue;
            const std::wstring s = AddrToStr((SOCKADDR_INET*)da->Address.lpSockaddr);
            if (!s.empty()) ad.dns.push_back(s);
        }
        // 枚举顺序不保证稳定，排一下指纹才不会因为顺序抖动而误判「网络变了」
        std::sort(ad.gateways.begin(), ad.gateways.end());
        std::sort(ad.dns.begin(), ad.dns.end());

        for (auto* ua = a->FirstUnicastAddress; ua; ua = ua->Next) {
            auto* sa = (SOCKADDR_INET*)ua->Address.lpSockaddr;
            if (!sa) continue;
            if (sa->si_family == AF_INET && ad.ipv4.empty()) {
                std::wstring s = AddrToStr(sa);
                if (s != L"127.0.0.1") ad.ipv4 = s;
            } else if (sa->si_family == AF_INET6) {
                // DAD 试探中 / 冲突的地址还没真正可用，不能算「本机有公网 v6」
                if (ua->DadState == IpDadStateTentative ||
                    ua->DadState == IpDadStateDuplicate) continue;
                std::wstring s;
                if (!IsPublicV6(sa, s)) continue;
                const bool deprecated = (ua->DadState == IpDadStateDeprecated);
                // 同一块网卡上优先留 Preferred 的；只有 Deprecated 时才用它
                if (ad.publicV6.empty() || (ad.publicV6Deprecated && !deprecated)) {
                    ad.publicV6 = s;
                    ad.publicV6Deprecated = deprecated;
                }
            }
        }
        out.push_back(std::move(ad));
    }
    return true;
}

bool BestRoute(const wchar_t* dest, WORD family, DWORD& ifIndex, std::wstring& nextHop)
{
    SOCKADDR_INET dst = {};
    dst.si_family = family;
    int ok = 0;
    if (family == AF_INET) {
        dst.Ipv4.sin_family = AF_INET;
        ok = InetPtonW(AF_INET, dest, &dst.Ipv4.sin_addr);
    } else {
        dst.Ipv6.sin6_family = AF_INET6;
        ok = InetPtonW(AF_INET6, dest, &dst.Ipv6.sin6_addr);
    }
    if (ok != 1) return false;

    MIB_IPFORWARD_ROW2 row = {};
    SOCKADDR_INET src = {};
    if (GetBestRoute2(nullptr, 0, nullptr, &dst, 0, &row, &src) != NO_ERROR) return false;
    ifIndex = row.InterfaceIndex;
    nextHop = AddrToStr(&row.NextHop);
    return true;
}

// 一处代理设置（策略或普通设置，用户或机器）
struct ProxySetting {
    bool         enabled = false;      // ProxyEnable == 1
    bool         hasServer = false;
    std::wstring server;
    bool         pac = false;          // AutoConfigURL 非空
    bool         autoDetect = false;   // 「自动检测设置」(WPAD)
};

ProxySetting ReadProxySetting(HKEY root, const wchar_t* sub)
{
    ProxySetting s;
    DWORD v = 0;
    if (ReadRegDword(root, sub, L"ProxyEnable", v)) s.enabled = (v != 0);
    std::wstring str;
    if (ReadRegStr(root, sub, L"ProxyServer", str) && !str.empty()) {
        s.hasServer = true;
        s.server = str;
    }
    if (ReadRegStr(root, sub, L"AutoConfigURL", str) && !str.empty()) s.pac = true;
    if (ReadRegDword(root, sub, L"AutoDetect", v)) s.autoDetect = (v != 0);
    return s;
}

int ReadLocationConsent()
{
    for (HKEY root : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
        std::wstring v;
        if (!ReadRegStr(root, kLocKey, L"Value", v)) continue;
        if (_wcsicmp(v.c_str(), L"Allow") == 0) return 1;
        if (_wcsicmp(v.c_str(), L"Deny") == 0) return 0;
        return -1;
    }
    return -1;
}

} // namespace

bool IsPublicV6Bytes(const unsigned char* b)
{
    if (!b) return false;

    bool allZero = true;
    for (int i = 0; i < 16; ++i) if (b[i]) { allZero = false; break; }
    if (allZero) return false;                                        // ::
    if (b[0] == 0xFF) return false;                                   // ff00::/8 组播
    if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) return false;          // fe80::/10 link-local
    if ((b[0] & 0xFE) == 0xFC) return false;                          // fc00::/7 unique-local
    if (b[0] == 0x20 && b[1] == 0x02) return false;                   // 2002::/16 6to4
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x00 && b[3] == 0x00)
        return false;                                                 // 2001::/32 Teredo
    if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0D && b[3] == 0xB8)
        return false;                                                 // 2001:db8::/32 文档前缀

    bool v4mapped = true;
    for (int i = 0; i < 10; ++i) if (b[i]) { v4mapped = false; break; }
    if (v4mapped && b[10] == 0xFF && b[11] == 0xFF) return false;     // ::ffff:a.b.c.d

    bool loopback = true;
    for (int i = 0; i < 15; ++i) if (b[i]) { loopback = false; break; }
    if (loopback && b[15] == 1) return false;                         // ::1

    return true;
}

// ── 隧道网卡判定（纯函数，单测直接覆盖）──────────────────────────────
// 判定对象是**默认路由落在的那块网卡**：它是不是隧道 / 虚拟网卡。
// 旧实现是「它不是主物理网卡就算隧道」，多网卡机器上（有线 + Wi-Fi 同时连、
// Hyper-V / VMware 的 vEthernet）会把第二块物理网卡误判成隧道。
bool IsTunnelAdapter(unsigned long ifType, bool hasMac, const std::wstring& desc,
                     const std::wstring& friendly)
{
    // 1) 类型直接说明问题：Wintun / WireGuard / sing-box / clash 走 131，
    //    部分 VPN 客户端的私有虚拟网卡走 53。系统自带的 Teredo / 6to4 / ISATAP
    //    也是 131 —— 它们确实把流量隧道化了，算隧道没毛病。
    if (ifType == IF_TYPE_TUNNEL || ifType == IF_TYPE_PROP_VIRTUAL) return true;

    // 2) 名字命中常见隧道 / 代理客户端（描述和友好名都看）。
    static const wchar_t* kKeys[] = {
        L"wintun", L"wireguard", L"sing-box", L"singbox", L"clash", L"mihomo",
        L"tun2socks", L"openvpn", L"tap-windows", L"anyconnect", L"fortinet",
        L"forticlient", L"zerotier", L"tailscale", L"nekoray", L"v2ray", L"xray",
        L"tunnel", L"vpn"
    };
    auto hit = [](const std::wstring& s) {
        if (s.empty()) return false;
        std::wstring lower;
        lower.reserve(s.size());
        for (wchar_t c : s) lower += (wchar_t)towlower(c);
        for (const wchar_t* k : kKeys)
            if (lower.find(k) != std::wstring::npos) return true;
        return false;
    };
    if (hit(desc) || hit(friendly)) return true;

    // 3) 没有 MAC 的网卡通常是虚拟的 —— 但 PPPoE / 蜂窝 / 蓝牙 PAN 这类物理链路
    //    本来就没有 MAC，不能因为「没 MAC」就算成隧道。
    if (!hasMac) {
        switch (ifType) {
        case IF_TYPE_PPP:
        case IF_TYPE_WWANPP:
        case IF_TYPE_WWANPP2:
            return false;
        default:
            return true;
        }
    }
    return false;
}

bool CollectNetFacts(NetFacts& out)
{
    out = NetFacts();

    // ── 系统代理 ──────────────────────────────────────────────────────
    // 优先级：用户策略 > 机器策略 > 用户设置 > 机器设置（后者还要看
    // ProxySettingsPerUser：== 0 时机器设置才生效）。
    // 显式配置（静态代理或 PAC）取优先级最高的那一处；只留着地址但没启用的
    // （关掉代理后值还在）仅用于展示。
    {
        struct Src { HKEY root; const wchar_t* key; const wchar_t* label; };
        const Src userPolicy  = { HKEY_CURRENT_USER,  kInetPolicyKey, L"用户策略" };
        const Src machPolicy  = { HKEY_LOCAL_MACHINE, kInetPolicyKey, L"机器策略" };
        const Src userSetting = { HKEY_CURRENT_USER,  kInetKey,       L"用户设置" };
        const Src machSetting = { HKEY_LOCAL_MACHINE, kInetKey,       L"机器设置" };

        DWORD perUser = 1;
        ReadRegDword(HKEY_LOCAL_MACHINE, kInetPolicyKey, L"ProxySettingsPerUser", perUser);

        std::vector<const Src*> order = { &userPolicy, &machPolicy, &userSetting };
        if (perUser == 0) order.push_back(&machSetting);

        for (const Src* src : order) {
            const ProxySetting s = ReadProxySetting(src->root, src->key);
            if (s.autoDetect) out.wpadEnabled = true;

            const bool explicitOn = (s.enabled && s.hasServer) || s.pac;
            if (explicitOn && out.proxySource.empty()) {
                out.proxySource = src->label;
                out.proxyEnabled = s.enabled && s.hasServer;
                if (out.proxyEnabled) out.proxyServer = s.server;
                out.pacConfigured = s.pac;
            }
            if (out.proxyServer.empty() && s.hasServer) out.proxyServer = s.server;
        }
        out.proxyConfigured = !out.proxyServer.empty() || out.pacConfigured;
    }

    // ── 网卡 ──────────────────────────────────────────────────────────
    std::vector<Adapter> ads;
    std::wstring err;
    if (!LoadAdapters(ads, err)) {
        out.err = err;
        return false;
    }

    // 网络指纹：所有 UP 网卡的地址 + 网关 + DNS + 默认路由 + 代理设置。
    // 不只看主网卡：VPN 服务器切换时 TUN 的本地地址 / 路由 next hop 未必变，
    // 但推下来的网关 / DNS 通常会变；只盯主网卡会漏掉「出口换了但物理网卡没动」。
    {
        std::vector<std::wstring> parts;
        for (const auto& a : ads) {
            if (!a.up || a.loopback) continue;
            std::wstring part = std::to_wstring(a.if4) + L"|" + std::to_wstring(a.if6) + L"|" +
                                a.friendly + L"|" + a.ipv4 + L"|" + a.publicV6 + L"|" +
                                (a.hasGateway ? L"gw" : L"-");
            for (const auto& g : a.gateways) part += L"|gw:" + g;
            for (const auto& d : a.dns)      part += L"|dns:" + d;
            parts.push_back(part);
        }
        std::sort(parts.begin(), parts.end());
        for (const auto& p : parts) { out.fingerprint += p; out.fingerprint += L'\n'; }
        out.fingerprint += L"proxy|" + std::wstring(out.proxyEnabled ? L"1" : L"0") +
                           L"|" + out.proxyServer + L"|" +
                           (out.pacConfigured ? L"pac" : L"-") + L"|" +
                           (out.wpadEnabled ? L"wpad" : L"-") + L"|" +
                           out.proxySource + L"\n";
    }

    // 主物理网卡（只用来展示 LAN IP / 网卡名，**不参与隧道判定**）：
    // UP、非回环、有默认网关、有 MAC，优先无线 / 以太。
    // 隧道判定问的是「默认路由落在的那块网卡是不是隧道」，见 IsTunnelAdapter。
    const Adapter* primary = nullptr;
    for (const auto& a : ads) {
        if (!a.up || a.loopback || !a.hasGateway || a.if4 == 0 || !a.hasMac) continue;
        if (a.ifType == IF_TYPE_IEEE80211 || a.ifType == IF_TYPE_ETHERNET_CSMACD) {
            primary = &a;
            break;
        }
        if (!primary) primary = &a;
    }
    if (!primary) {
        // 极端环境（比如没有 MAC 的拨号网卡）：退回宽松条件，至少还能给出点什么
        for (const auto& a : ads) {
            if (!a.up || a.loopback || !a.hasGateway || a.if4 == 0) continue;
            primary = &a;
            break;
        }
    }
    if (primary) {
        out.lanIp = primary->ipv4;
        out.lanAdapter = primary->friendly;
    }
    out.fingerprint += L"primary|" + out.lanAdapter + L"|" + out.lanIp + L"\n";

    // 全局 IPv6：优先取主网卡的
    if (primary && !primary->publicV6.empty()) {
        out.hasPublicV6 = true;
        out.publicV6 = primary->publicV6;
    } else {
        for (const auto& a : ads) {
            if (!a.up || a.loopback || a.publicV6.empty()) continue;
            out.hasPublicV6 = true;
            out.publicV6 = a.publicV6;
            break;
        }
    }

    // ── 隧道：默认路由落在的那块网卡是不是隧道网卡 ────────────────────
    auto findAdapter = [&](DWORD idx, bool v6) -> const Adapter* {
        if (idx == 0) return nullptr;
        for (const auto& a : ads) {
            if ((v6 ? a.if6 : a.if4) == idx) return &a;
        }
        return nullptr;
    };
    auto adapterName = [](const Adapter& a) -> std::wstring {
        return a.friendly.empty() ? a.desc : a.friendly;
    };
    auto isTunnel = [](const Adapter& a) {
        return !a.loopback && IsTunnelAdapter(a.ifType, a.hasMac, a.desc, a.friendly);
    };

    DWORD idx4 = 0, idx6 = 0;
    std::wstring hop4, hop6;
    if (BestRoute(L"1.1.1.1", AF_INET, idx4, hop4)) {
        out.fingerprint += L"route4|" + std::to_wstring(idx4) + L"|" + hop4 + L"\n";
        if (const Adapter* eg = findAdapter(idx4, false)) {
            out.tunDefaultV4 = isTunnel(*eg);
            if (out.tunDefaultV4) {
                out.tunIfName = adapterName(*eg);
                out.tunAdapter = out.tunIfName;
            }
        }
    }
    if (BestRoute(L"2606:4700:4700::1111", AF_INET6, idx6, hop6)) {
        out.fingerprint += L"route6|" + std::to_wstring(idx6) + L"|" + hop6 + L"\n";
        // 这里不能要求「主网卡有 IPv6」才判定：物理网卡禁用 IPv6 时 Ipv6IfIndex 为 0，
        // 那时 v6 默认路由必然落在别的网卡上，旧写法会把它判成「未接管」，
        // 于是「有公网 v6 却没走隧道」被误报成泄漏。
        if (const Adapter* eg = findAdapter(idx6, true)) {
            out.tunDefaultV6 = isTunnel(*eg);
            if (out.tunDefaultV6 && out.tunIfName.empty()) {
                out.tunIfName = adapterName(*eg);
                out.tunAdapter = out.tunIfName;
            }
        }
    }
    out.fingerprint += L"tun|" + std::wstring(out.tunDefaultV4 ? L"4" : L"-") +
                       std::wstring(out.tunDefaultV6 ? L"6" : L"-") + L"|" +
                       out.tunIfName + L"\n";

    // ── 时区 ──────────────────────────────────────────────────────────
    TIME_ZONE_INFORMATION tzi = {};
    DWORD tzState = GetTimeZoneInformation(&tzi);
    int bias = (int)tzi.Bias;
    if (tzState == TIME_ZONE_ID_DAYLIGHT)      bias += (int)tzi.DaylightBias;
    else if (tzState == TIME_ZONE_ID_STANDARD) bias += (int)tzi.StandardBias;
    out.localOffsetMinutes = -bias;
    out.localTzName = tzi.StandardName;
    out.fingerprint += L"tz|" + std::to_wstring(out.localOffsetMinutes) + L"\n";

    // ── 定位服务 ──────────────────────────────────────────────────────
    out.locationConsent = ReadLocationConsent();
    return true;
}

std::wstring NetworkKey()
{
    NetFacts f;
    if (!CollectNetFacts(f)) return std::wstring();
    return f.fingerprint;
}
