#pragma once

#include <string>

// GET 一个 URL，成功时 body 为响应体（上限 1 MiB）。
// 失败时 err 是给用户看的中文原因（含 WinHTTP 错误码 / HTTP 状态码）。
// timeoutMs <= 0 时用默认超时（8s）。探测类请求会传更短的值，避免拖慢刷新。
// **timeoutMs 是整条链的总预算**：跟随重定向时每一跳只能用剩下的部分。
// 3xx 会自动跟随（最多 3 跳）；https 不允许降级到明文 http。
// direct = true 时**绕过系统代理**，只走路由表（测 TUN 隧道必须这样，
// 否则 IPv6 字面量会被 HTTP 代理的 CONNECT 卡住，误报「不可达」）。
// lenientTls = true 时忽略证书 CA/用途/域名/日期错误，**只用于公网 IP 回显探针**；
// 普通数据源请求必须保持严格校验。
bool HttpGet(const std::wstring& url, std::string& body, std::wstring& err,
             int timeoutMs = 0, bool direct = false, bool lenientTls = false);

// 错误文本里是否含证书校验类 WinHTTP 码。调用方据此决定「严格失败后是否降级」。
// 按完整的数字串比对，不是子串 —— 子串会把 112037 误判成 12037。
bool IsTlsCertErrorText(const std::wstring& err);

// 把重定向的 Location 解析成绝对 URL（支持绝对 / 协议相对 / 根相对 / 相对路径）。
// 只允许 http/https，且拒绝 https → 明文 http 的降级。导出是为了单测。
bool ResolveRedirectUrl(const std::wstring& base, const std::wstring& location,
                        std::wstring& out, std::wstring& err);
