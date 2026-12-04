#pragma once

#include <string>
#include <vector>

#include "ipinfo.h"
#include "probe.h"

enum class DiagFailOn { None, Bad, Warn };

// --diag 的入参。配置是**只读**的：数据源、期望出口、忽略时区都跟 GUI 走，
// 这样同一个网络在两处不会给出不同结论。
struct DiagRequest {
    std::wstring outPath;
    bool         redact = false;
    DiagFailOn   failOn = DiagFailOn::None;
    std::wstring iniPath;               // --ini；空 = 按默认位置找（只读）
    bool         sourceOverridden = false;   // --source
    std::wstring source;
};

// --diag <path>：采集本机事实 → 探测出口 → 判定 → 写 .txt（+ .json sidecar）。
// 不建窗口、只读配置、绝不写回。
// redact 会把 IP / 网卡名 / 代理地址替换成占位符。
// 退出码：0 = 没事；2 = --fail-on 命中（真发现问题）；3 = 关键探测失败、
// 结论无从判断（只在给了 --fail-on 时才用 3）。
bool RunDiag(const DiagRequest& req, std::wstring& err, int& exitCode);

// 卡片自动轮询用：拿已有的 IpInfo 当 v4 基准，补上本机事实、时区偏移和 v6 出口。
// 只读系统 + 短超时请求，失败只影响对应徽章，不影响主流程。
// expectedCountry / expectedAsn 为空表示不检查期望出口。
// force = true 时绕过 v6 出口缓存与系统 DNS 缓存（用户显式刷新/打开诊断面板）。
bool ProbeExits(const IpInfo& base, ProbeInput& out,
                const std::wstring& expectedCountry = std::wstring(),
                const std::wstring& expectedAsn = std::wstring(),
                bool force = false);

// 按顺序试数据源，第一个能解析出 IpInfo 的就返回 true。
// err = 最后一条短原因；errFull = 每个源的原因并列。
bool FetchIpInfo(const std::vector<std::wstring>& sources, IpInfo& out,
                 std::wstring& err, std::wstring& errFull);

// 脱敏后的诊断副本：把 IP / 网卡名 / 代理地址换成占位符，判定结果不变。
// GUI 的「复制脱敏」和 --diag --redact 共用这一套。
void RedactDiagnosis(Diagnosis& d, const ProbeInput& in, const NetFacts& f);
