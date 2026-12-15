#pragma once

#include <string>
#include <vector>

#include "ipinfo.h"
#include "netinfo.h"

// 严重度。Skip 表示「没测/读不到」，它**不是**通过；
// Unknown 表示「测了但失败 / 读不到，结论无从判断」—— 同样不参与总判定，
// 但会让 Diagnosis::inconclusive 置位，卡片圆点、托盘 tooltip 与 --fail-on
// 都据此把它和「真发现问题」区分开。
enum class Sev { Ok, Warn, Bad, Skip, Unknown };

enum class LineId {
    Facts, Tunnel, V6Route, Proxy,
    ExitV4, ExitV4Direct, ExitV6, V6Local, Asn, Expect, Tz, Dns
};

struct ProbeLine {
    LineId       id    = LineId::Tunnel;
    std::wstring label;
    std::wstring value;
    Sev          sev   = Sev::Skip;
    bool         na    = false; // true = 这个检查在当前配置下不适用（≠ 没测到）
    std::wstring note;          // 依据 / 补充说明，可为空
};

// 一次出口探测的结果（v4 或 v6 各一份）
const int kUnknownOffset = kNoOffset;

struct ExitProbe {
    bool         ok = false;
    std::wstring ip;
    std::wstring country, region, city;
    std::wstring asn, org;
    bool         isHosting = false;
    bool         isProxy   = false;
    bool         isVpn     = false;
    int          utcOffsetMinutes = kUnknownOffset;
    bool         tlsLenient = false;   // 严格校验失败后降级才拿到结果
    bool         viaProxy   = false;   // 这次探测走的是系统代理 / TUN（false = 直连）
    std::wstring err;
};

struct ProbeInput {
    NetFacts     facts;
    // 本机网络事实是否采集成功。false 时隧道 / 路由 / 路径三项都无从判断 ——
    // 既不能报「不适用」（空心点），也不能算通过；诊断会单独出一行
    // 「本机网络：采集失败」，总判定不会是「未发现泄漏」。
    bool         factsOk = true;
    ExitProbe    v4;
    ExitProbe    v6;

    // 直连（绕过系统代理）探到的 v4 出口。只有配置了系统代理 / PAC 时才探：
    // 主数据源是走代理拿的，不走代理的程序会从这里漏出去，而这一类泄漏
    // 以前完全检测不到。v4DirectChecked = false 时诊断不出这一行。
    bool         v4DirectChecked = false;
    ExitProbe    v4Direct;
    bool         dnsChecked = false;
    std::wstring dnsResolverIp;
    std::wstring dnsResolverCountry;   // 解析器出口 IP 的归属国（可能为空）
    std::wstring dnsResolverOrg;       // 解析器出口 IP 的运营商，用来识别公共 DNS
    std::wstring dnsError;             // 查询失败时的原因（错误码），空 = 没失败

    // 可选期望出口：空 = 不检查。配置后诊断里多一行「期望」，
    // 不匹配只影响总判定和诊断窗口，不在卡片上新增第六个徽章。
    std::wstring expectedCountry;      // 国家码，例如 JP
    std::wstring expectedAsn;          // 规范化为 AS20473

    // true = 不把「IP 时区 ≠ 本机时区」当成可疑项（远程办公/跨时区常驻）
    bool         ignoreTimezone = false;
};

struct Diagnosis {
    Sev                    verdict = Sev::Skip;
    // 关键探测失败（v4 出口探不到 / 本机网络事实读不到）时置位：
    // 结论是「无法判断」，既不是「发现问题」也不是「未发现泄漏」。
    bool                   inconclusive = false;
    std::wstring           summary;
    std::wstring           evidence;
    std::vector<ProbeLine> lines;

    const ProbeLine* Find(LineId id) const
    {
        for (const auto& l : lines) if (l.id == id) return &l;
        return nullptr;
    }
};

// 纯函数：不联网、不读系统。全部输入来自 ProbeInput，方便单测。
Diagnosis Diagnose(const ProbeInput& in);

// 对外报告用的总判定：关键探测失败（inconclusive）且没有真正发现 Bad/Warn 时，
// 必须报 Unknown，不能把「无法判断」写成 OK。GUI 判断逻辑不受影响。
Sev ReportedVerdict(const Diagnosis& d);

// 卡片第三行的 5 个徽章，顺序固定：TUN / V6 / 路径 / 时区 / DNS
struct Badge {
    std::wstring label;
    Sev          sev = Sev::Skip;
    bool         na  = false;   // 不适用：卡片画空心点
};
std::vector<Badge> BuildBadges(const Diagnosis& d);

// 文本输出用（ASCII，避免任何字体问题）
const char* SevTag(Sev s);
