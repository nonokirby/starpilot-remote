#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace starpilot {

struct SessionCookie {
  std::string token;
  uint32_t maxAgeSeconds = 1800;  // Matches StarPilot LocalSessions.LIFETIME (30 min)
  bool cleared = false;           // True when server sent Max-Age=0 or empty value
  bool valid = false;
};

struct SessionInfo {
  bool isGalaxyServer = false;  // True only if JSON matches StarPilot /api/auth/session schema
  bool authenticated = false;
  bool localAccess = false;
  bool gatewayAccess = false;
  std::string state;            // "configured", "setup_required", "unavailable"
};

struct ParsedProxyOrigin {
  bool valid = false;
  std::string host;
  uint16_t port = 443;
  std::string hostHeader;  // Exact Host header (omits :443, includes nonstandard ports)
  std::string origin;      // Exact Origin header ("https://<hostHeader>")
};

// Format IPv4 packed in host byte order (a<<24 | b<<16 | c<<8 | d) to dotted string.
std::string ipv4ToString(uint32_t ipHostOrder);

// Parse dotted IPv4 string to host byte order. Returns false on invalid input.
bool parseIpv4(const std::string& text, uint32_t& outHostOrder);

// Returns true for RFC1918 + link-local IPv4 ranges matching StarPilot local_hostnames.py.
bool isPrivateLanIp(uint32_t ipHostOrder);

// Build exact Host header expected by StarPilot server.py allowed_authority().
std::string buildHostHeader(const std::string& hostOrIp, uint16_t port, bool useHttps);

// Build exact Origin header required by StarPilot server.py local_request(mutation=True).
std::string buildOriginHeader(const std::string& hostHeader, bool useHttps);

// Parse and validate an HTTPS reverse proxy origin (mirrors http_server.py ReverseProxy.validated).
ParsedProxyOrigin parseReverseProxyOrigin(const std::string& url);

// Extract `galaxy_session=<token>` and optional `Max-Age=<sec>` from a Set-Cookie header value.
SessionCookie parseSessionCookie(const std::string& setCookieHeader);

// Parse JSON body returned by GET /api/auth/session and verify StarPilot schema.
SessionInfo parseSessionResponse(const std::string& jsonBody);

// Build JSON body `{"password":"..."}` with proper JSON string escaping.
std::string buildLoginPayload(const std::string& password);

// Generate ordered /24 candidate host IPs to probe when mDNS fails.
// Prioritizes gatewayIp and StarPilot hotspot IP (172.31.254.1) when in range,
// excludes localIp, network address, and broadcast address.
std::vector<uint32_t> buildSubnetCandidates(uint32_t localIpHostOrder,
                                            uint32_t subnetMaskHostOrder,
                                            uint32_t gatewayIpHostOrder);

}  // namespace starpilot
