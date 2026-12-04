// 纯逻辑单测：脱敏 + FetchIpInfo / RunDiag 的边界。不联网、不建窗口。
// 脱敏是「贴 issue 前」唯一的一道防线，而且 GUI 的「复制脱敏」也走同一套代码，
// 所以这里用「报告全文里不残留任何敏感原值」这条不变量来钉它。
#include "../src/diag.h"
#include "../src/netinfo.h"
#include "../src/probe.h"
#include "../src/util.h"

#include <windows.h>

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

void CheckW(const std::wstring& got, const std::wstring& want, const char* what)
{
    if (got == want) {
        printf("ok   %s\n", what);
    } else {
        ++g_failures;
        printf("FAIL %s\n  got  = [%s]\n  want = [%s]\n",
               what, WideToUtf8(got).c_str(), WideToUtf8(want).c_str());
    }
}

// 报告里会出现敏感值的所有位置
std::wstring AllText(const Diagnosis& d)
{
    std::wstring t = d.summary + L"\n" + d.evidence + L"\n";
    for (const auto& l : d.lines) t += l.label + L" " + l.value + L" " + l.note + L"\n";
    return t;
}

// 一个「什么都齐」的输入：两条 v4 路、v6、DNS、代理、隧道网卡全都有值
ProbeInput Rich()
{
    ProbeInput in;
    in.facts.lanIp = L"192.168.31.7";
    in.facts.lanAdapter = L"WLAN-客厅";
    in.facts.proxyEnabled = true;
    in.facts.proxyServer = L"127.0.0.1:10808";
    in.facts.tunDefaultV4 = true;
    in.facts.tunDefaultV6 = true;
    in.facts.tunIfName = L"singbox_tun";
    in.facts.tunAdapter = L"singbox_tun";
    in.facts.hasPublicV6 = true;
    in.facts.publicV6 = L"2408:84e2:480:77c9::1";
    in.facts.localOffsetMinutes = 480;

    in.v4.ok = true;
    in.v4.ip = L"45.77.144.7";
    in.v4.country = L"US";
    in.v4.asn = L"AS20473";
    in.v4.org = L"Vultr";
    in.v4.utcOffsetMinutes = 480;
    in.v4.viaProxy = true;

    in.v4DirectChecked = true;
    in.v4Direct.ok = true;
    in.v4Direct.ip = L"203.0.113.9";

    in.v6.ok = true;
    in.v6.ip = L"2001:db8::42";
    in.v6.asn = L"AS20473";

    in.dnsChecked = true;
    in.dnsResolverIp = L"1.1.1.1";
    in.dnsResolverCountry = L"US";
    in.dnsResolverOrg = L"Cloudflare";
    return in;
}

void TestRedact()
{
    printf("\n-- redact --\n");
    const ProbeInput in = Rich();
    const Diagnosis d = Diagnose(in);
    Diagnosis r = d;
    RedactDiagnosis(r, in, in.facts);

    const std::wstring text = AllText(r);
    const wchar_t* secrets[] = {
        L"45.77.144.7",                 // v4 出口
        L"203.0.113.9",                 // v4 直连
        L"2001:db8::42",                // v6 出口
        L"2408:84e2:480:77c9::1",       // 本机公网 v6
        L"192.168.31.7",                // LAN
        L"1.1.1.1",                     // DNS 解析器
        L"127.0.0.1:10808",             // 系统代理
        L"singbox_tun",                 // 隧道网卡
        L"WLAN-客厅",                   // 物理网卡
    };
    for (const wchar_t* s : secrets) {
        Check(text.find(s) == std::wstring::npos, "redact: 报告里不残留敏感原值");
    }

    Check(text.find(L"<IPv4>") != std::wstring::npos, "redact: 出现 <IPv4> 占位符");
    Check(text.find(L"<IPv4_DIRECT>") != std::wstring::npos, "redact: 出现 <IPv4_DIRECT> 占位符");
    Check(text.find(L"<ADAPTER>") != std::wstring::npos, "redact: 出现 <ADAPTER> 占位符");

    // 脱敏只换字面量，不许动判定
    Check(r.verdict == d.verdict, "redact: 总判定不变");
    Check(r.summary == d.summary, "redact: 结论不变");
    Check(r.lines.size() == d.lines.size(), "redact: 行数不变");
    bool sevSame = r.lines.size() == d.lines.size();
    for (size_t i = 0; sevSame && i < d.lines.size(); ++i)
        sevSame = (r.lines[i].sev == d.lines[i].sev) && (r.lines[i].na == d.lines[i].na);
    Check(sevSame, "redact: 每行严重度 / 不适用标记不变");
}

void TestNoNetworkGuards()
{
    printf("\n-- guards --\n");
    // 没有数据源：不该联网，也不该崩
    IpInfo info;
    std::wstring err, errFull;
    Check(!FetchIpInfo({}, info, err, errFull), "fetch: 空源列表返回 false");
    CheckW(err, L"没有可用数据源", "fetch: 空源列表的原因");

    // 没有输出路径：直接失败，不读配置、不碰网络
    DiagRequest req;
    std::wstring derr;
    int code = -1;
    Check(!RunDiag(req, derr, code), "diag: 空路径返回 false");
    Check(!derr.empty(), "diag: 空路径给出原因");
    Check(code == 0, "diag: 空路径退出码保持 0");
}

} // namespace

int main()
{
    TestRedact();
    TestNoNetworkGuards();

    if (g_failures == 0) {
        printf("\nall tests passed\n");
        return 0;
    }
    printf("\n%d test(s) failed\n", g_failures);
    return 1;
}
