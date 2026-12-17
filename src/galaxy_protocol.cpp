#include "galaxy_protocol.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>

namespace starpilot {

namespace {

std::string trim(const std::string& s) {
  size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
    ++start;
  }
  size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return s.substr(start, end - start);
}

std::string toLower(const std::string& s) {
  std::string out = s;
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

// Minimal JSON key finder for flat objects returned by /api/auth/session.
// Handles whitespace around ':' and avoids matching inside string values.
bool findJsonKeyPos(const std::string& json, const std::string& key, size_t& outValuePos) {
  const std::string quoted = "\"" + key + "\"";
  bool inString = false;
  bool escaped = false;
  int depth = 0;

  for (size_t i = 0; i < json.size(); ++i) {
    char c = json[i];
    if (inString) {
      if (escaped) {
        escaped = false;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        inString = false;
      }
      continue;
    }

    if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      --depth;
    } else if (c == '"') {
      if (depth == 1 && i + quoted.size() <= json.size() &&
          json.compare(i, quoted.size(), quoted) == 0) {
        size_t pos = i + quoted.size();
        while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
          ++pos;
        }
        if (pos < json.size() && json[pos] == ':') {
          ++pos;
          while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) {
            ++pos;
          }
          outValuePos = pos;
          return true;
        }
      }
      inString = true;
    }
  }
  return false;
}

bool extractJsonBool(const std::string& json, const std::string& key, bool& outVal) {
  size_t pos = 0;
  if (!findJsonKeyPos(json, key, pos)) {
    return false;
  }
  if (json.compare(pos, 4, "true") == 0) {
    outVal = true;
    return true;
  }
  if (json.compare(pos, 5, "false") == 0) {
    outVal = false;
    return true;
  }
  return false;
}

bool extractJsonString(const std::string& json, const std::string& key, std::string& outVal) {
  size_t pos = 0;
  if (!findJsonKeyPos(json, key, pos) || pos >= json.size() || json[pos] != '"') {
    return false;
  }
  ++pos;
  std::string result;
  while (pos < json.size()) {
    char c = json[pos++];
    if (c == '\\' && pos < json.size()) {
      char esc = json[pos++];
      switch (esc) {
        case '"':  result.push_back('"'); break;
        case '\\': result.push_back('\\'); break;
        case '/':  result.push_back('/'); break;
        case 'n':  result.push_back('\n'); break;
        case 'r':  result.push_back('\r'); break;
        case 't':  result.push_back('\t'); break;
        default:   result.push_back(esc); break;
      }
    } else if (c == '"') {
      outVal = result;
      return true;
    } else {
      result.push_back(c);
    }
  }
  return false;
}

}  // namespace

std::string ipv4ToString(uint32_t ipHostOrder) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                static_cast<unsigned>((ipHostOrder >> 24) & 0xFF),
                static_cast<unsigned>((ipHostOrder >> 16) & 0xFF),
                static_cast<unsigned>((ipHostOrder >> 8) & 0xFF),
                static_cast<unsigned>(ipHostOrder & 0xFF));
  return std::string(buf);
}

bool parseIpv4(const std::string& text, uint32_t& outHostOrder) {
  unsigned octets[4] = {0, 0, 0, 0};
  int part = 0;
  int digits = 0;
  unsigned value = 0;

  if (text.empty()) {
    return false;
  }

  for (size_t i = 0; i <= text.size(); ++i) {
    char c = (i < text.size()) ? text[i] : '.';
    if (c == '.') {
      if (digits == 0 || value > 255 || part >= 4) {
        return false;
      }
      octets[part++] = value;
      value = 0;
      digits = 0;
    } else if (c >= '0' && c <= '9') {
      if (digits > 0 && value == 0) {
        return false;  // Reject leading zeros like "01"
      }
      value = value * 10 + static_cast<unsigned>(c - '0');
      ++digits;
      if (digits > 3) {
        return false;
      }
    } else {
      return false;
    }
  }

  if (part != 4) {
    return false;
  }
  outHostOrder = (static_cast<uint32_t>(octets[0]) << 24) |
                 (static_cast<uint32_t>(octets[1]) << 16) |
                 (static_cast<uint32_t>(octets[2]) << 8) |
                 static_cast<uint32_t>(octets[3]);
  return true;
}

bool isPrivateLanIp(uint32_t ip) {
  const uint8_t a = static_cast<uint8_t>((ip >> 24) & 0xFF);
  const uint8_t b = static_cast<uint8_t>((ip >> 16) & 0xFF);
  if (a == 10) return true;                          // 10.0.0.0/8
  if (a == 172 && b >= 16 && b <= 31) return true;   // 172.16.0.0/12
  if (a == 192 && b == 168) return true;             // 192.168.0.0/16
  if (a == 169 && b == 254) return true;             // 169.254.0.0/16
  return false;
}

std::string buildHostHeader(const std::string& hostOrIp, uint16_t port, bool useHttps) {
  if (useHttps) {
    if (port == 443) {
      return hostOrIp;
    }
    return hostOrIp + ":" + std::to_string(port);
  }
  // StarPilot server.py allowed_authority() requires literal "<ip>:<port>" for direct LAN HTTP,
  // even if someone runs it on port 80 (portless is rejected on /api/* paths).
  return hostOrIp + ":" + std::to_string(port);
}

std::string buildOriginHeader(const std::string& hostHeader, bool useHttps) {
  return (useHttps ? "https://" : "http://") + hostHeader;
}

ParsedProxyOrigin parseReverseProxyOrigin(const std::string& url) {
  ParsedProxyOrigin out;
  const std::string prefix = "https://";
  if (url.size() <= prefix.size() || url.compare(0, prefix.size(), prefix) != 0) {
    return out;
  }
  const std::string authority = url.substr(prefix.size());
  // Mirror StarPilot ReverseProxy.validated: no path, query, fragment, userinfo, or trailing slash.
  if (authority.empty() || authority.find('/') != std::string::npos ||
      authority.find('?') != std::string::npos || authority.find('#') != std::string::npos ||
      authority.find('@') != std::string::npos || authority.find(' ') != std::string::npos) {
    return out;
  }

  std::string host = authority;
  uint16_t port = 443;
  size_t colon = authority.rfind(':');
  if (colon != std::string::npos) {
    host = authority.substr(0, colon);
    std::string portStr = authority.substr(colon + 1);
    if (portStr.empty() || portStr.size() > 5) {
      return out;
    }
    for (char c : portStr) {
      if (!std::isdigit(static_cast<unsigned char>(c))) {
        return out;
      }
    }
    long parsed = std::strtol(portStr.c_str(), nullptr, 10);
    if (parsed <= 0 || parsed > 65535) {
      return out;
    }
    port = static_cast<uint16_t>(parsed);
  }
  if (host.empty()) {
    return out;
  }

  out.valid = true;
  out.host = host;
  out.port = port;
  out.hostHeader = authority;
  out.origin = url;
  return out;
}

SessionCookie parseSessionCookie(const std::string& setCookieHeader) {
  SessionCookie out;
  if (setCookieHeader.empty()) {
    return out;
  }

  size_t start = 0;
  bool foundCookie = false;
  while (start < setCookieHeader.size()) {
    size_t semi = setCookieHeader.find(';', start);
    std::string part = trim(setCookieHeader.substr(
        start, semi == std::string::npos ? std::string::npos : semi - start));
    start = (semi == std::string::npos) ? setCookieHeader.size() : semi + 1;

    size_t eq = part.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    std::string name = trim(part.substr(0, eq));
    std::string value = trim(part.substr(eq + 1));

    if (!foundCookie && name == "galaxy_session") {
      foundCookie = true;
      if (value.empty()) {
        out.cleared = true;
      } else if (value.size() <= 128) {
        out.token = value;
      }
    } else if (foundCookie && toLower(name) == "max-age") {
      char* endPtr = nullptr;
      long age = std::strtol(value.c_str(), &endPtr, 10);
      if (endPtr != value.c_str() && *endPtr == '\0') {
        if (age <= 0) {
          out.cleared = true;
          out.maxAgeSeconds = 0;
        } else {
          out.maxAgeSeconds = static_cast<uint32_t>(age);
        }
      }
    }
  }

  if (foundCookie && !out.cleared && !out.token.empty()) {
    out.valid = true;
  }
  return out;
}

SessionInfo parseSessionResponse(const std::string& jsonBody) {
  SessionInfo info;
  bool auth = false;
  bool local = false;
  bool gateway = false;
  std::string state;

  const bool hasAuth = extractJsonBool(jsonBody, "authenticated", auth);
  const bool hasLocal = extractJsonBool(jsonBody, "localAccess", local);
  const bool hasState = extractJsonString(jsonBody, "state", state);
  extractJsonBool(jsonBody, "gatewayAccess", gateway);

  // Require both `authenticated` and (`localAccess` or `state`) so we never mistake
  // a random HTTP server on port 8082 for StarPilot Galaxy.
  if (hasAuth && (hasLocal || hasState)) {
    info.isGalaxyServer = true;
    info.authenticated = auth;
    info.localAccess = local;
    info.gatewayAccess = gateway;
    info.state = state;
  }
  return info;
}

std::string buildLoginPayload(const std::string& password) {
  std::string out = "{\"password\":\"";
  out.reserve(password.size() + 20);
  for (unsigned char c : password) {
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\b': out += "\\b"; break;
      case '\f': out += "\\f"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char hex[7];
          std::snprintf(hex, sizeof(hex), "\\u%04x", c);
          out += hex;
        } else {
          out.push_back(static_cast<char>(c));
        }
        break;
    }
  }
  out += "\"}";
  return out;
}

std::vector<uint32_t> buildSubnetCandidates(uint32_t localIp,
                                            uint32_t subnetMask,
                                            uint32_t gatewayIp) {
  std::vector<uint32_t> candidates;
  if (localIp == 0 || subnetMask == 0) {
    return candidates;
  }

  // Clamp wide subnets (e.g., /16 or /20) to the local /24 around localIp so a scan
  // finishes in a few seconds instead of probing thousands of hosts.
  constexpr uint32_t kSlash24Mask = 0xFFFFFF00u;
  uint32_t effectiveMask = (subnetMask < kSlash24Mask) ? kSlash24Mask : subnetMask;
  uint32_t network = localIp & effectiveMask;
  uint32_t broadcast = network | (~effectiveMask);

  if (broadcast <= network + 1) {
    return candidates;
  }

  auto pushUnique = [&](uint32_t ip) {
    if (ip == 0 || ip == localIp || ip == network || ip == broadcast) {
      return;
    }
    if ((ip & effectiveMask) != network) {
      return;
    }
    if (std::find(candidates.begin(), candidates.end(), ip) == candidates.end()) {
      candidates.push_back(ip);
    }
  };

  // Priority 1: Gateway (on TheGalaxy-XXXX hotspot, the comma itself is the gateway).
  pushUnique(gatewayIp);

  // Priority 2: Known StarPilot Galaxy hotspot IP (172.31.254.1) if in our subnet.
  constexpr uint32_t kGalaxyHotspotIp = (172u << 24) | (31u << 16) | (254u << 8) | 1u;
  pushUnique(kGalaxyHotspotIp);

  // Remaining hosts in the subnet.
  for (uint32_t ip = network + 1; ip < broadcast; ++ip) {
    pushUnique(ip);
  }
  return candidates;
}

}  // namespace starpilot
