#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "galaxy_protocol.h"

using namespace starpilot;

namespace {

void testIpv4Helpers() {
  uint32_t ip = 0;
  assert(parseIpv4("192.168.1.42", ip));
  assert(ipv4ToString(ip) == "192.168.1.42");
  assert(isPrivateLanIp(ip));

  assert(parseIpv4("172.31.254.1", ip));
  assert(isPrivateLanIp(ip));

  assert(parseIpv4("10.0.0.5", ip));
  assert(isPrivateLanIp(ip));

  assert(parseIpv4("169.254.10.2", ip));
  assert(isPrivateLanIp(ip));

  assert(parseIpv4("8.8.8.8", ip));
  assert(!isPrivateLanIp(ip));

  assert(!parseIpv4("192.168.1.256", ip));
  assert(!parseIpv4("192.168.01.1", ip));
  assert(!parseIpv4("galaxy.local", ip));
  assert(!parseIpv4("", ip));
}

void testHostAndOriginHeaders() {
  assert(buildHostHeader("192.168.1.42", 8082, false) == "192.168.1.42:8082");
  assert(buildOriginHeader("192.168.1.42:8082", false) == "http://192.168.1.42:8082");

  assert(buildHostHeader("galaxy.example.com", 443, true) == "galaxy.example.com");
  assert(buildOriginHeader("galaxy.example.com", true) == "https://galaxy.example.com");

  assert(buildHostHeader("galaxy.example.com", 8443, true) == "galaxy.example.com:8443");
  assert(buildOriginHeader("galaxy.example.com:8443", true) == "https://galaxy.example.com:8443");
}

void testReverseProxyOriginParsing() {
  auto ok = parseReverseProxyOrigin("https://galaxy.example.com");
  assert(ok.valid);
  assert(ok.host == "galaxy.example.com");
  assert(ok.port == 443);
  assert(ok.hostHeader == "galaxy.example.com");
  assert(ok.origin == "https://galaxy.example.com");

  auto okPort = parseReverseProxyOrigin("https://galaxy.example.com:8443");
  assert(okPort.valid);
  assert(okPort.host == "galaxy.example.com");
  assert(okPort.port == 8443);
  assert(okPort.hostHeader == "galaxy.example.com:8443");

  // Must reject non-HTTPS, trailing slash, path, query, port 0 (mirrors http_server.py).
  assert(!parseReverseProxyOrigin("http://galaxy.example.com").valid);
  assert(!parseReverseProxyOrigin("https://galaxy.example.com/").valid);
  assert(!parseReverseProxyOrigin("https://galaxy.example.com/api").valid);
  assert(!parseReverseProxyOrigin("https://galaxy.example.com:0").valid);
}

void testSessionCookieParsing() {
  auto c = parseSessionCookie(
      "galaxy_session=abc123_XYZ-token; HttpOnly; SameSite=Strict; Path=/; Max-Age=1800");
  assert(c.valid);
  assert(!c.cleared);
  assert(c.token == "abc123_XYZ-token");
  assert(c.maxAgeSeconds == 1800);

  auto revoked = parseSessionCookie(
      "galaxy_session=; HttpOnly; SameSite=Strict; Path=/; Max-Age=0");
  assert(!revoked.valid);
  assert(revoked.cleared);

  auto unrelated = parseSessionCookie("other_cookie=foo; Path=/");
  assert(!unrelated.valid);
  assert(!unrelated.cleared);
}

void testSessionResponseParsing() {
  auto lan = parseSessionResponse(
      R"({"authenticated":true,"state":"configured","localAccess":true})");
  assert(lan.isGalaxyServer);
  assert(lan.authenticated);
  assert(lan.localAccess);
  assert(lan.state == "configured");

  auto proxy = parseSessionResponse(
      R"({"authenticated": false, "localAccess": false, "state": "configured"})");
  assert(proxy.isGalaxyServer);
  assert(!proxy.authenticated);
  assert(!proxy.localAccess);
  assert(proxy.state == "configured");

  // Reject unrelated JSON server on port 8082.
  auto randomServer = parseSessionResponse(R"({"status":"ok","version":"1.0"})");
  assert(!randomServer.isGalaxyServer);
}

void testLoginPayloadEscaping() {
  assert(buildLoginPayload("simplepass") == R"({"password":"simplepass"})");
  assert(buildLoginPayload("a\"b\\c\nd") == R"({"password":"a\"b\\c\nd"})");
}

void testSubnetCandidates() {
  uint32_t localIp = 0, mask = 0, gw = 0;
  assert(parseIpv4("172.31.254.10", localIp));
  assert(parseIpv4("255.255.255.0", mask));
  assert(parseIpv4("172.31.254.1", gw));

  auto list = buildSubnetCandidates(localIp, mask, gw);
  assert(list.size() == 253);          // 254 usable hosts minus self (.10)
  assert(list.front() == gw);          // Gateway / hotspot IP probed first
  for (uint32_t ip : list) {
    assert(ip != localIp);
    assert((ip & 0xFF) != 0);
    assert((ip & 0xFF) != 255);
  }

  // Wide /16 subnet must be clamped to the local /24 around localIp.
  uint32_t wideLocal = 0, wideMask = 0, wideGw = 0;
  assert(parseIpv4("10.20.30.40", wideLocal));
  assert(parseIpv4("255.255.0.0", wideMask));
  assert(parseIpv4("10.20.0.1", wideGw));
  auto wideList = buildSubnetCandidates(wideLocal, wideMask, wideGw);
  assert(wideList.size() == 253);
  for (uint32_t ip : wideList) {
    assert((ip & 0xFFFFFF00u) == (wideLocal & 0xFFFFFF00u));
  }
}

}  // namespace

int main() {
  testIpv4Helpers();
  testHostAndOriginHeaders();
  testReverseProxyOriginParsing();
  testSessionCookieParsing();
  testSessionResponseParsing();
  testLoginPayloadEscaping();
  testSubnetCandidates();
  std::puts("All StarPilot Galaxy protocol unit tests PASSED.");
  return 0;
}
