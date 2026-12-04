#pragma once

#include <string>

// 只「读取系统事实」，不做任何判定。
// 故意不 include windows.h —— 让 probe.cpp / 单测能轻量引用这份结构。
struct NetFacts {
    // ── 系统代理（HKCU\...\Internet Settings）─────────────────────────
    bool         proxyEnabled    = false;   // ProxyEnable == 1
    bool         proxyConfigured = false;   // 有 ProxyServer 或 AutoConfigURL
    std::wstring proxyServer;               // 例如 "127.0.0.1:10808"
    bool         pacConfigured   = false;   // AutoConfigURL 非空（PAC 优先级高于 ProxyServer）

    // ── 隧道 ──────────────────────────────────────────────────────────
    // 「是否接管」= 到目标的默认路由落在的那块网卡**是不是隧道/虚拟网卡**
    // （类型 / 名字 / 有没有 MAC 一起看，见 IsTunnelAdapter）。
    // 故意不看「是不是主物理网卡」：多网卡机器上（有线 + Wi-Fi 同时连、
    // Hyper-V / VMware 的 vEthernet）第二块物理网卡会被误判成隧道。
    bool         tunDefaultV4 = false;
    bool         tunDefaultV6 = false;
    std::wstring tunAdapter;                // 接管默认路由的隧道网卡（v4 优先，其次 v6；空 = 没有）
    std::wstring tunIfName;

    // ── 本机地址 ──────────────────────────────────────────────────────
    std::wstring lanIp;                     // 主物理网卡的 IPv4
    std::wstring lanAdapter;
    bool         hasPublicV6 = false;       // 有全局（非 link-local / 非 ULA）IPv6
    std::wstring publicV6;

    // ── 时区 ──────────────────────────────────────────────────────────
    int          localOffsetMinutes = 0;    // 相对 UTC，东八区 = 480
    std::wstring localTzName;

    // ── 定位服务 ──────────────────────────────────────────────────────
    int          locationConsent = -1;      // -1 未知 / 0 关 / 1 开

    std::wstring err;                       // 采集失败原因（空 = 正常）
    std::wstring fingerprint;               // 网络指纹：网卡地址 + 默认路由 + 代理设置
};

// 全量采集；个别字段读不到只留空，不整体失败。
bool CollectNetFacts(NetFacts& out);

// 纯判定：这块网卡是不是隧道 / 虚拟网卡。不读系统，单测可以直接覆盖。
// ifType 用 unsigned long 而不是 ULONG，是为了不让这份头文件带进 windows.h。
bool IsTunnelAdapter(unsigned long ifType, bool hasMac, const std::wstring& desc,
                     const std::wstring& friendly);

// 轻量网络指纹：默认路由接口 + 本机地址 + 代理设置。
// 只用于「变了就刷新」的去重，不参与任何判定；失败返回空串。
std::wstring NetworkKey();
