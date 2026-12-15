// 纯逻辑单测：诊断判定 + 徽章。不建窗口、不联网。
// 重点覆盖两个坑：
//   1) TUN 只接管 v4、本机却有公网 v6 —— 必须判成 BAD，不能判 OK
//   2) 探测失败 —— 不能冒充「未发现泄漏」
#include "../src/netinfo.h"
#include "../src/probe.h"
#include "../src/util.h"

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

void CheckSev(Sev got, Sev want, const char* what)
{
    if (got == want) {
        printf("ok   %s\n", what);
    } else {
        ++g_failures;
        printf("FAIL %s\n  got  = [%s]\n  want = [%s]\n", what, SevTag(got), SevTag(want));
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

// 干净场景：TUN 接管 v4+v6，双栈出口同源，时区一致，系统代理已关
ProbeInput Base()
{
    ProbeInput in;
    in.facts.lanIp = L"172.20.10.12";
    in.facts.lanAdapter = L"WLAN";
    in.facts.localOffsetMinutes = 480;
    in.facts.localTzName = L"China Standard Time";
    in.facts.tunDefaultV4 = true;
    in.facts.tunDefaultV6 = true;
    in.facts.tunIfName = L"singbox_tun";
    in.facts.hasPublicV6 = true;
    in.facts.publicV6 = L"2408:84e2:480:77c9::1";
    in.facts.proxyConfigured = true;
    in.facts.proxyEnabled = false;
    in.facts.proxyServer = L"127.0.0.1:10808";

    in.v4.ok = true;
    in.v4.ip = L"45.77.144.7";
    in.v4.country = L"United States";
    in.v4.region = L"New Jersey";
    in.v4.asn = L"AS20473";
    in.v4.org = L"Vultr";
    in.v4.isHosting = true;
    in.v4.utcOffsetMinutes = 480;    // 与本机一致，先测「全绿」

    in.v6.ok = true;
    in.v6.ip = L"2001:db8::42";      // 真正的 v6 地址（文档前缀）
    in.v6.asn = L"AS20473";          // 与 v4 同 ASN = 同源
    return in;
}

void TestClean()
{
    printf("\n-- clean --\n");
    Diagnosis d = Diagnose(Base());
    CheckSev(d.verdict, Sev::Ok, "clean: verdict ok");
    CheckW(d.summary, L"未发现泄漏", "clean: summary");
    Check(d.lines.size() == 8, "clean: 8 lines");
    CheckSev(d.Find(LineId::Tunnel)->sev, Sev::Ok, "clean: tunnel ok");
    Check(!d.Find(LineId::Tunnel)->na, "clean: tunnel is applicable when TUN is on");
    CheckSev(d.Find(LineId::V6Route)->sev, Sev::Ok, "clean: v6 route ok");
    CheckSev(d.Find(LineId::ExitV6)->sev, Sev::Ok, "clean: exit v6 same as v4");
    CheckSev(d.Find(LineId::Proxy)->sev, Sev::Ok, "clean: path is TUN");
    CheckW(d.Find(LineId::Proxy)->value, L"TUN", "clean: path value");
}

// 坑 1：v6 没被接管，但本机有公网 v6 —— 结构性泄漏
void TestV6NotTunneled()
{
    printf("\n-- v6 not tunneled --\n");
    ProbeInput in = Base();
    in.facts.tunDefaultV6 = false;
    in.v6.ok = false;                 // 直连 v6 大概率打不通
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::V6Route)->sev, Sev::Bad, "v6leak: v6 route bad");
    CheckSev(d.Find(LineId::Tunnel)->sev, Sev::Warn, "v6leak: tunnel warns about v6");
    CheckSev(d.verdict, Sev::Bad, "v6leak: verdict bad");
    Check(d.summary.find(L"泄漏") != std::wstring::npos, "v6leak: summary mentions leak");
}

// 坑 1 的反面：没有公网 v6 时不能误报
void TestNoPublicV6()
{
    printf("\n-- no public v6 --\n");
    ProbeInput in = Base();
    in.facts.hasPublicV6 = false;
    in.facts.publicV6.clear();
    in.facts.tunDefaultV6 = false;
    in.v6.ok = false;
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::V6Route)->sev, Sev::Skip, "nov6: v6 route skipped");
    CheckSev(d.Find(LineId::ExitV6)->sev, Sev::Skip, "nov6: exit v6 skipped");
    CheckSev(d.verdict, Sev::Ok, "nov6: verdict still ok");
}

// 远端回显拿不到时：出口地址必须写「未取到」，本机公网 IPv6 单独一行，不能混在一起。
void TestV6LocalFallback()
{
    printf("\n-- v6 local fallback --\n");
    ProbeInput in = Base();
    in.v6.ok = true;
    in.v6.ip.clear();
    Diagnosis d = Diagnose(in);

    const ProbeLine* exit = d.Find(LineId::ExitV6);
    Check(exit != nullptr, "v6fallback: exit line exists");
    if (exit) {
        CheckW(exit->value, L"未取到", "v6fallback: exit value is not the local address");
        CheckSev(exit->sev, Sev::Skip, "v6fallback: unknown exit is skip");
    }

    const ProbeLine* local = d.Find(LineId::V6Local);
    Check(local != nullptr, "v6fallback: local line exists");
    if (local) {
        CheckW(local->value, in.facts.publicV6, "v6fallback: local line shows public v6");
        CheckSev(local->sev, Sev::Skip, "v6fallback: local line is informational");
    }
}

// 坑 2：双栈出口不同源
void TestExitMismatch()
{
    printf("\n-- exit mismatch --\n");
    ProbeInput in = Base();
    in.v6.ip = L"2408:84e2:480:77c9::1";
    in.v6.asn = L"AS4134";       // 和 v4 的 AS20473 不同
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::ExitV6)->sev, Sev::Warn, "mismatch: exit v6 warns");
    CheckSev(d.verdict, Sev::Warn, "mismatch: verdict warn");
    Check(d.Find(LineId::ExitV6)->note.find(L"AS4134") != std::wstring::npos,
          "mismatch: note names the v6 asn");
}

// 正常双栈：地址不同但 ASN 相同 —— 不能报警
void TestExitSameAsn()
{
    puts("== same asn, different address ==");
    ProbeInput in = Base();
    in.v6.ip = L"2600:1f18::1";
    in.v6.asn = L"AS20473";
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::ExitV6)->sev, Sev::Ok, "same-asn: ok despite different address");
    Check(d.Find(LineId::ExitV6)->value.find(L"同源") != std::wstring::npos,
          "same-asn: value says tongyuan");
}

// 拿不到 v6 归属：只报地址，不判也不警
void TestExitNoAsn()
{
    puts("== v6 without asn ==");
    ProbeInput in = Base();
    in.v6.ip = L"2600:1f18::1";
    in.v6.asn.clear();
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::ExitV6)->sev, Sev::Skip, "no-asn: skip, not warn");
    CheckSev(d.verdict, Sev::Ok, "no-asn: verdict stays ok");
}

void TestTimezone()
{
    printf("\n-- timezone --\n");
    ProbeInput in = Base();
    in.v4.utcOffsetMinutes = -300;    // 美国东部冬令时
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::Tz)->sev, Sev::Warn, "tz: mismatch warns");
    CheckSev(d.verdict, Sev::Warn, "tz: verdict warn");
    Check(d.Find(LineId::Tz)->note.find(L"-5") != std::wstring::npos, "tz: note shows ip offset");

    ProbeInput unknown = Base();
    unknown.v4.utcOffsetMinutes = kUnknownOffset;
    CheckSev(Diagnose(unknown).Find(LineId::Tz)->sev, Sev::Skip, "tz: unknown is skip");
}

void TestIgnoreTimezone()
{
    printf("\n-- ignore timezone --\n");
    ProbeInput in = Base();
    in.v4.utcOffsetMinutes = -300;
    in.ignoreTimezone = true;
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::Tz)->sev, Sev::Skip, "tzignore: skip");
    Check(d.Find(LineId::Tz)->na, "tzignore: hollow badge");
    CheckSev(d.verdict, Sev::Ok, "tzignore: verdict stays ok");
}

void TestProxyOverlay()
{
    printf("\n-- proxy overlay --\n");
    ProbeInput in = Base();
    in.facts.proxyEnabled = true;     // TUN 开着还留着系统代理
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::Proxy)->sev, Sev::Warn, "proxy: overlay warns");
    CheckSev(d.verdict, Sev::Warn, "proxy: verdict warn");

    ProbeInput pac = Base();
    pac.facts.pacConfigured = true;
    CheckSev(Diagnose(pac).Find(LineId::Proxy)->sev, Sev::Warn, "proxy: pac warns");
}

// 期望出口：配置后只影响总判定和诊断行，不新增卡片徽章；空配置不产生该行。
void TestExpectation()
{
    printf("\n-- expected exit --\n");
    ProbeInput in = Base();
    in.v4.country = L"JP";
    in.expectedCountry = L"JP";
    in.expectedAsn = L"20473";       // 应规范化为 AS20473
    Diagnosis d = Diagnose(in);
    const ProbeLine* ok = d.Find(LineId::Expect);
    Check(ok != nullptr, "expect: line exists when configured");
    if (ok) CheckSev(ok->sev, Sev::Ok, "expect: match ok");
    CheckSev(d.verdict, Sev::Ok, "expect: matching verdict ok");

    ProbeInput bad = Base();
    bad.v4.country = L"US";
    bad.expectedCountry = L"JP";
    bad.expectedAsn = L"AS20473";
    Diagnosis db = Diagnose(bad);
    const ProbeLine* mismatch = db.Find(LineId::Expect);
    Check(mismatch != nullptr, "expect: mismatch line exists");
    if (mismatch) CheckSev(mismatch->sev, Sev::Warn, "expect: mismatch warns");
    CheckSev(db.verdict, Sev::Warn, "expect: mismatch verdict warn");

    ProbeInput none = Base();
    Check(none.expectedCountry.empty() && none.expectedAsn.empty(), "expect: default off");
    Check(Diagnose(none).Find(LineId::Expect) == nullptr, "expect: no line when unset");
}

// 坑 3：探测失败不能冒充「未发现泄漏」，也不能冒充「发现问题」
void TestProbeFailed()
{
    printf("\n-- probe failed --\n");
    ProbeInput in = Base();
    in.v4.ok = false;
    in.v4.ip.clear();
    in.v4.err = L"WinHttpSendRequest 失败（12002）";
    in.v6.ok = false;
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::ExitV4)->sev, Sev::Unknown, "failed: exit v4 is unknown, not bad");
    Check(d.inconclusive, "failed: inconclusive");
    CheckSev(d.verdict, Sev::Ok, "failed: 探测失败不算发现问题");
    CheckSev(ReportedVerdict(d), Sev::Unknown, "failed: reported verdict is UNK");
    CheckW(d.summary, L"出口探测失败，无法判断", "failed: summary does not claim clean");
}

void TestReportedVerdict()
{
    printf("\n-- reported verdict --\n");
    Diagnosis d;
    d.verdict = Sev::Ok;
    d.inconclusive = true;
    CheckSev(ReportedVerdict(d), Sev::Unknown, "reported: inconclusive ok -> unknown");
    d.verdict = Sev::Warn;
    CheckSev(ReportedVerdict(d), Sev::Warn, "reported: inconclusive warn stays warn");
    d.verdict = Sev::Bad;
    CheckSev(ReportedVerdict(d), Sev::Bad, "reported: inconclusive bad stays bad");
    d.inconclusive = false;
    d.verdict = Sev::Ok;
    CheckSev(ReportedVerdict(d), Sev::Ok, "reported: conclusive ok stays ok");
}

// B-5：系统代理在用时 v4 要单独探一次直连；两条路不同就是一类泄漏
void TestV4Direct()
{
    printf("\n-- v4 direct --\n");
    // 只开系统代理、没隧道、没有公网 v6：这样总判定只由「v4 直连」这一行决定
    ProbeInput base = Base();
    base.facts.tunDefaultV4 = false;
    base.facts.tunDefaultV6 = false;
    base.facts.hasPublicV6 = false;
    base.facts.publicV6.clear();
    base.facts.proxyEnabled = true;
    base.facts.proxyConfigured = true;
    base.facts.proxyServer = L"127.0.0.1:10808";
    base.v6.ok = false;

    Check(Diagnose(base).Find(LineId::ExitV4Direct) == nullptr,
          "v4direct: 没探就不出这一行");
    CheckSev(Diagnose(base).verdict, Sev::Ok, "v4direct: 基线是 OK");

    ProbeInput same = base;
    same.v4DirectChecked = true;
    same.v4Direct.ok = true;
    same.v4Direct.ip = same.v4.ip;
    Diagnosis ds = Diagnose(same);
    CheckSev(ds.Find(LineId::ExitV4Direct)->sev, Sev::Ok, "v4direct: 一致是 OK");
    CheckW(ds.Find(LineId::ExitV4Direct)->value, L"与出口一致", "v4direct: 一致的值");
    CheckSev(ds.verdict, Sev::Ok, "v4direct: 一致时总判定仍 OK");

    ProbeInput diff = same;
    diff.v4Direct.ip = L"198.51.100.9";
    Diagnosis dd = Diagnose(diff);
    CheckSev(dd.Find(LineId::ExitV4Direct)->sev, Sev::Warn, "v4direct: 不同是 WARN");
    Check(dd.Find(LineId::ExitV4Direct)->note.find(L"198.51.100.9") != std::wstring::npos,
          "v4direct: note 点明会暴露的地址");
    CheckSev(dd.verdict, Sev::Warn, "v4direct: 不同让总判定变 WARN");

    ProbeInput fail = same;
    fail.v4Direct.ok = false;
    fail.v4Direct.err = L"12029：无法连接";
    Diagnosis df = Diagnose(fail);
    CheckSev(df.Find(LineId::ExitV4Direct)->sev, Sev::Skip, "v4direct: 探测失败是 Skip");
    CheckSev(df.verdict, Sev::Ok, "v4direct: 探测失败不连累别的判定");
}

// B-5：两条探测走的路不同时，「不同源」要写清楚
void TestExitV6PathNote()
{
    printf("\n-- v6 path note --\n");
    ProbeInput in = Base();
    in.v6.asn = L"AS4134";
    in.v4.viaProxy = true;      // v4 走系统代理，v6 直连
    const ProbeLine* l = Diagnose(in).Find(LineId::ExitV6);
    Check(l != nullptr && l->note.find(L"v4 走系统代理") != std::wstring::npos,
          "v6path: note 说明两条路不同");

    ProbeInput same = in;
    same.v4.viaProxy = false;
    const ProbeLine* l2 = Diagnose(same).Find(LineId::ExitV6);
    Check(l2 != nullptr && l2->note.find(L"走系统代理") == std::wstring::npos,
          "v6path: 同路时不多嘴");
}

// B-9：期望填国家码、数据源只给全名时不能报黄
void TestExpectCountryName()
{
    printf("\n-- expected country full name --\n");
    ProbeInput in = Base();
    in.v4.country = L"Japan";        // 自定义源只给全名
    in.expectedCountry = L"JP";
    Diagnosis d = Diagnose(in);
    const ProbeLine* l = d.Find(LineId::Expect);
    Check(l != nullptr, "expectname: 出行");
    if (l) {
        CheckSev(l->sev, Sev::Skip, "expectname: 无法核对是 Skip，不是 WARN");
        CheckW(l->value, L"无法核对", "expectname: 值写明无法核对");
    }
    CheckSev(d.verdict, Sev::Ok, "expectname: 不影响总判定");

    ProbeInput full = in;
    full.expectedCountry = L"Japan";
    CheckSev(Diagnose(full).Find(LineId::Expect)->sev, Sev::Ok, "expectname: 填全名能核对上");

    ProbeInput real = Base();
    real.v4.country = L"US";
    real.expectedCountry = L"JP";
    CheckSev(Diagnose(real).Find(LineId::Expect)->sev, Sev::Warn, "expectname: 真不符仍然 WARN");
}

// 没开隧道/代理时，v6 直连是正常上网，不该报黄
void TestNoProxyV6Direct()
{
    printf("\n-- no tunnel, v6 direct --\n");
    ProbeInput in = Base();
    in.facts.tunDefaultV4 = false;
    in.facts.tunDefaultV6 = false;
    in.facts.proxyEnabled = false;
    in.facts.proxyConfigured = false;
    in.facts.proxyServer.clear();
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::Tunnel)->sev, Sev::Skip, "novpn: tunnel skipped");
    CheckSev(d.Find(LineId::V6Route)->sev, Sev::Skip, "novpn: v6 direct is not a leak");
    CheckSev(d.verdict, Sev::Ok, "novpn: verdict ok");
    // 「不适用」必须和「没测到」区分开，否则健康状态看起来像探测失败
    Check(d.Find(LineId::Tunnel)->na, "novpn: tunnel marked not-applicable");
    Check(d.Find(LineId::V6Route)->na, "novpn: v6 route marked not-applicable");
    std::vector<Badge> b = BuildBadges(d);
    Check(b[0].na, "novpn: TUN badge is hollow");
    Check(b[1].na, "novpn: V6 badge is hollow");
    Check(b[2].na, "novpn: 路径 badge is hollow when nothing is configured");
}

// A-1：本机网络事实采集失败 —— 绝不能变成「未发现泄漏」的假绿
void TestFactsFailed()
{
    printf("\n-- facts failed --\n");
    ProbeInput in = Base();
    in.factsOk = false;
    in.facts.err = L"GetAdaptersAddresses 失败（111）";
    Diagnosis d = Diagnose(in);

    const ProbeLine* facts = d.Find(LineId::Facts);
    Check(facts != nullptr, "facts: 多一行「本机网络」");
    if (facts) {
        CheckSev(facts->sev, Sev::Unknown, "facts: 采集失败是 Unknown，不是 BAD");
        CheckW(facts->value, L"采集失败", "facts: 值写明采集失败");
        Check(facts->note.find(L"111") != std::wstring::npos, "facts: note 带出错误码");
    }

    // 隧道 / 路由 / 路径：没读到就是没读到，不能画成「不适用」的空心点
    for (LineId id : { LineId::Tunnel, LineId::V6Route, LineId::Proxy }) {
        const ProbeLine* l = d.Find(id);
        Check(l != nullptr, "facts: 三项都还在");
        if (l) {
            CheckSev(l->sev, Sev::Skip, "facts: 三项都是 Skip");
            Check(!l->na, "facts: 不能标成「不适用」（空心点）");
            CheckW(l->value, L"未知", "facts: 值是「未知」");
        }
    }

    Check(d.inconclusive, "facts: inconclusive");
    CheckSev(d.verdict, Sev::Ok, "facts: 采集失败不算发现问题");
    CheckSev(ReportedVerdict(d), Sev::Unknown, "facts: reported verdict is UNK");
    CheckW(d.summary, L"本机网络信息采集失败，无法判断", "facts: 结论不冒充未发现泄漏");
    Check(d.evidence.find(L"采集失败") != std::wstring::npos, "facts: 依据里带上采集失败");

    std::vector<Badge> b = BuildBadges(d);
    Check(b.size() == 5, "facts: 仍是 5 个徽章");
    Check(!b[0].na && !b[1].na && !b[2].na,
          "facts: TUN/V6/路径 是实心灰（没测到）而不是空心");
}

// A-2 / A-3 的连带场景：只有 v6 走隧道 —— 不能说成「未使用」，也不能报泄漏
void TestV6OnlyTunnel()
{
    printf("\n-- v6 only tunnel --\n");
    ProbeInput in = Base();
    in.facts.tunDefaultV4 = false;
    in.facts.tunDefaultV6 = true;
    in.facts.tunIfName = L"singbox_tun";
    in.facts.tunAdapter = L"singbox_tun";
    in.facts.proxyEnabled = false;
    in.facts.proxyConfigured = false;
    in.facts.proxyServer.clear();
    Diagnosis d = Diagnose(in);

    CheckW(d.Find(LineId::Tunnel)->value, L"仅接管 IPv6", "v6only: 隧道行写明只接管 v6");
    CheckSev(d.Find(LineId::Tunnel)->sev, Sev::Ok, "v6only: 隧道行不是问题");
    CheckSev(d.Find(LineId::V6Route)->sev, Sev::Ok, "v6only: v6 路由已接管");
    CheckW(d.Find(LineId::V6Route)->value, L"已接管", "v6only: v6 路由的值");
    CheckSev(d.Find(LineId::Proxy)->sev, Sev::Skip, "v6only: v4 直连，路径不适用");
    CheckSev(d.verdict, Sev::Ok, "v6only: 总判定 OK（不是泄漏）");
}

// C-4：只配了 PAC 也算走代理 —— 以前 v6 路由会被标成「直连 · 不适用」
void TestPacOnly()
{
    printf("\n-- pac only --\n");
    ProbeInput in = Base();
    in.facts.tunDefaultV4 = false;
    in.facts.tunDefaultV6 = false;
    in.facts.proxyEnabled = false;
    in.facts.pacConfigured = true;
    in.v6.ok = false;
    Diagnosis d = Diagnose(in);
    CheckSev(d.Find(LineId::V6Route)->sev, Sev::Warn, "pac: 只配 PAC 时 v6 直连是存疑");
    CheckSev(d.Find(LineId::Proxy)->sev, Sev::Ok, "pac: 出口路径是系统代理");
    CheckSev(d.verdict, Sev::Warn, "pac: 总判定 WARN");
}

// C-4：开了 WPAD（自动检测）不能断言「直连」，但也不因此报黄
void TestWpad()
{
    printf("\n-- wpad --\n");
    ProbeInput in = Base();
    in.facts.tunDefaultV4 = false;
    in.facts.tunDefaultV6 = false;
    in.facts.proxyEnabled = false;
    in.facts.proxyConfigured = false;
    in.facts.proxyServer.clear();
    in.facts.wpadEnabled = true;
    in.facts.hasPublicV6 = false;
    in.facts.publicV6.clear();
    in.v6.ok = false;
    Diagnosis d = Diagnose(in);

    const ProbeLine* p = d.Find(LineId::Proxy);
    Check(p != nullptr && p->value == L"直连？", "wpad: 路径行写明不确定");
    Check(p != nullptr && !p->na, "wpad: 画实心灰（没测到）而不是空心");
    CheckSev(d.verdict, Sev::Ok, "wpad: 不因为 WPAD 就报黄");
    std::vector<Badge> b = BuildBadges(d);
    Check(b.size() == 5 && !b[2].na, "wpad: 路径徽章是实心灰");
}

void TestBadges()
{
    printf("\n-- badges --\n");
    Diagnosis d = Diagnose(Base());
    std::vector<Badge> b = BuildBadges(d);
    Check(b.size() == 5, "badges: 5 badges");
    CheckW(b[0].label, L"TUN", "badges: 0 is TUN");
    CheckW(b[1].label, L"V6", "badges: 1 is V6");
    CheckW(b[2].label, L"路径", "badges: 2 is 路径");
    CheckW(b[3].label, L"时区", "badges: 3 is 时区");
    CheckW(b[4].label, L"DNS", "badges: 4 is DNS");
    CheckSev(b[4].sev, Sev::Skip, "badges: DNS is skip before it is checked");

    ProbeInput in = Base();
    in.facts.tunDefaultV6 = false;
    in.v6.ok = false;
    std::vector<Badge> b2 = BuildBadges(Diagnose(in));
    CheckSev(b2[1].sev, Sev::Bad, "badges: V6 badge reflects leak");
}

} // namespace

int main()
{
    TestClean();
    TestV6NotTunneled();
    TestNoPublicV6();
    TestV6LocalFallback();
    TestExitMismatch();
    TestExitSameAsn();
    TestExitNoAsn();
    TestTimezone();
    TestIgnoreTimezone();
    TestProxyOverlay();
    TestExpectation();
    TestNoProxyV6Direct();
    TestProbeFailed();
    TestReportedVerdict();
    TestFactsFailed();
    TestV6OnlyTunnel();
    TestV4Direct();
    TestExitV6PathNote();
    TestExpectCountryName();
    TestPacOnly();
    TestWpad();
    TestBadges();

    if (g_failures == 0) {
        printf("\nall tests passed\n");
        return 0;
    }
    printf("\n%d test(s) failed\n", g_failures);
    return 1;
}
