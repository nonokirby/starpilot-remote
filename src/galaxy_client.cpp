#include "galaxy_client.h"

#include <Arduino.h>
#include <HTTPClient.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>

#include <algorithm>
#include <cstring>
#include <memory>

namespace starpilot {

namespace {

constexpr uint32_t kDefaultHttpTimeoutMs = 5000;
constexpr uint32_t kConnectTimeoutMs = 2500;
// Refresh session 5 minutes before StarPilot's 30-minute (1800s) LocalSessions.LIFETIME.
constexpr uint32_t kSessionRefreshMarginS = 300;

}  // namespace

void GalaxyClient::configure(const GalaxyAuthConfig& authConfig) {
  authConfig_ = authConfig;
  if (!authConfig_.gatewayCookie.empty() && sessionToken_.empty()) {
    sessionToken_ = authConfig_.gatewayCookie;
  }
}

void GalaxyClient::setTarget(const GalaxyTarget& target) {
  const bool sameEndpoint =
      target_.valid && target.valid &&
      target_.ip == target.ip &&
      target_.port == target.port &&
      target_.useHttps == target.useHttps;

  target_ = target;
  targetReachable_ = target.valid;
  lastAuthError_.clear();

  if (!sameEndpoint) {
    clearSession();
    if (!authConfig_.gatewayCookie.empty()) {
      sessionToken_ = authConfig_.gatewayCookie;
    }
  }

  // Reuse the session cookie already minted by the discovery probe when present.
  if (target.valid && target.probeSession.authenticated && target.probeCookie.valid) {
    applySessionCookie(target.probeCookie);
    authenticated_ = true;
    Serial.printf("[galaxy] Adopted verified local session for %s:%u\n",
                  target_.ip.c_str(), target_.port);
  }
}

void GalaxyClient::clearTarget() {
  target_ = GalaxyTarget{};
  targetReachable_ = false;
  clearSession();
}

bool GalaxyClient::isAuthenticated() const {
  return target_.valid && authenticated_ && hasFreshSession();
}

bool GalaxyClient::hasFreshSession() const {
  if (!authenticated_ || sessionToken_.empty()) {
    return false;
  }
  const uint32_t elapsed = millis() - sessionObtainedMs_;
  return elapsed < sessionRefreshAfterMs_;
}

void GalaxyClient::applySessionCookie(const SessionCookie& cookie) {
  if (cookie.cleared) {
    clearSession();
    return;
  }
  if (!cookie.valid) {
    return;
  }
  sessionToken_ = cookie.token;
  sessionObtainedMs_ = millis();
  uint32_t refreshS = (cookie.maxAgeSeconds > kSessionRefreshMarginS)
                          ? (cookie.maxAgeSeconds - kSessionRefreshMarginS)
                          : (cookie.maxAgeSeconds / 2);
  if (refreshS < 30) {
    refreshS = 30;
  }
  sessionRefreshAfterMs_ = refreshS * 1000u;
}

void GalaxyClient::clearSession() {
  sessionToken_.clear();
  sessionObtainedMs_ = 0;
  sessionRefreshAfterMs_ = 0;
  authenticated_ = false;
}

bool GalaxyClient::ensureSession(bool forceRefresh) {
  if (!target_.valid) {
    lastAuthError_ = "No StarPilot Galaxy target discovered";
    return false;
  }
  if (!forceRefresh && hasFreshSession()) {
    return true;
  }

  SessionCookie setCookie;
  GalaxyResponse res = executeRaw("GET", "/api/auth/session", "", false, true, &setCookie);
  if (res.transportError) {
    lastAuthError_ = res.error;
    return false;
  }
  if (res.statusCode != 200) {
    lastAuthError_ = "GET /api/auth/session failed with HTTP " + std::to_string(res.statusCode);
    Serial.printf("[galaxy] %s: %s\n", lastAuthError_.c_str(), res.body.c_str());
    return false;
  }

  if (setCookie.valid || setCookie.cleared) {
    applySessionCookie(setCookie);
  }

  SessionInfo info = parseSessionResponse(res.body);
  if (!info.isGalaxyServer) {
    lastAuthError_ = "Endpoint did not return valid StarPilot session JSON";
    return false;
  }

  if (info.authenticated && !sessionToken_.empty()) {
    authenticated_ = true;
    lastAuthError_.clear();
    Serial.printf("[galaxy] Session active (localAccess=%s, state=%s)\n",
                  info.localAccess ? "true" : "false", info.state.c_str());
    return true;
  }

  // Server requires password-backed login (e.g. reverse proxy or non-direct path).
  if (info.state == "setup_required" || info.state == "unavailable") {
    lastAuthError_ = "Galaxy password auth state is '" + info.state + "' on the comma device";
    Serial.printf("[galaxy] %s\n", lastAuthError_.c_str());
    return false;
  }

  return loginWithPassword();
}

bool GalaxyClient::loginWithPassword() {
  if (authConfig_.password.empty()) {
    lastAuthError_ = "Galaxy server requires password login; set galaxy.password in /config.json";
    Serial.printf("[galaxy] %s\n", lastAuthError_.c_str());
    return false;
  }

  Serial.println("[galaxy] Authenticating with POST /api/auth/login...");
  const std::string payload = buildLoginPayload(authConfig_.password);
  SessionCookie setCookie;
  GalaxyResponse res = executeRaw("POST", "/api/auth/login", payload, true, false, &setCookie);
  if (res.transportError) {
    lastAuthError_ = res.error;
    return false;
  }
  if (res.statusCode == 429) {
    lastAuthError_ = "Login throttled by StarPilot (wait 30s before retrying)";
    Serial.printf("[galaxy] %s\n", lastAuthError_.c_str());
    return false;
  }
  if (res.statusCode == 401) {
    lastAuthError_ = "Invalid galaxy.password (HTTP 401)";
    Serial.printf("[galaxy] %s\n", lastAuthError_.c_str());
    return false;
  }
  if (res.statusCode != 200 || !setCookie.valid) {
    lastAuthError_ = "Login failed with HTTP " + std::to_string(res.statusCode);
    Serial.printf("[galaxy] %s: %s\n", lastAuthError_.c_str(), res.body.c_str());
    return false;
  }

  applySessionCookie(setCookie);
  authenticated_ = true;
  lastAuthError_.clear();
  Serial.println("[galaxy] Password login succeeded.");
  return true;
}

bool GalaxyClient::logout() {
  if (!target_.valid || sessionToken_.empty()) {
    clearSession();
    return true;
  }
  SessionCookie setCookie;
  GalaxyResponse res = executeRaw("POST", "/api/auth/logout", "{}", true, true, &setCookie);
  clearSession();
  return res.ok();
}

GalaxyResponse GalaxyClient::get(const std::string& path) {
  return executeWithAuth("GET", path, "", false);
}

GalaxyResponse GalaxyClient::postJson(const std::string& path, const std::string& jsonBody) {
  // StarPilot server.py enforces `0 < Content-Length <= max_size` on JSON POSTs.
  const std::string nonEmpty = jsonBody.empty() ? "{}" : jsonBody;
  return executeWithAuth("POST", path, nonEmpty, true);
}

GalaxyResponse GalaxyClient::del(const std::string& path) {
  return executeWithAuth("DELETE", path, "", true);
}

GalaxyResponse GalaxyClient::executeWithAuth(const char* method,
                                             const std::string& path,
                                             const std::string& jsonBody,
                                             bool isMutation) {
  GalaxyResponse out;
  if (!target_.valid) {
    out.transportError = true;
    out.error = "No StarPilot Galaxy target discovered";
    return out;
  }

  if (!ensureSession(false)) {
    out.statusCode = 401;
    out.error = lastAuthError_.empty() ? "Authentication failed" : lastAuthError_;
    return out;
  }

  SessionCookie setCookie;
  out = executeRaw(method, path, jsonBody, isMutation, true, &setCookie);
  if (setCookie.valid || setCookie.cleared) {
    applySessionCookie(setCookie);
  }

  // If the server rotated/expired our session, refresh once and retry automatically.
  if (!out.transportError && out.statusCode == 401) {
    Serial.println("[galaxy] Received HTTP 401; refreshing session and retrying once...");
    clearSession();
    if (!ensureSession(true)) {
      out.error = lastAuthError_.empty() ? "Session refresh failed" : lastAuthError_;
      return out;
    }
    SessionCookie retryCookie;
    out = executeRaw(method, path, jsonBody, isMutation, true, &retryCookie);
    if (retryCookie.valid || retryCookie.cleared) {
      applySessionCookie(retryCookie);
    }
  }

  return out;
}

GalaxyResponse GalaxyClient::executeRaw(const char* method,
                                        const std::string& path,
                                        const std::string& jsonBody,
                                        bool isMutation,
                                        bool includeCookie,
                                        SessionCookie* outSetCookie) {
  GalaxyResponse out;
  if (outSetCookie != nullptr) {
    *outSetCookie = SessionCookie{};
  }
  if (!target_.valid) {
    out.transportError = true;
    out.error = "No StarPilot target";
    return out;
  }

  std::unique_ptr<WiFiClient> plainClient;
  std::unique_ptr<WiFiClientSecure> tlsClient;
  NetworkClient* netClient = nullptr;

  if (target_.useHttps) {
    tlsClient.reset(new WiFiClientSecure());
    // Reverse proxy setups typically use self-signed/private/Let's Encrypt certs;
    // swap to setCACert(...) if you want strict CA pinning on your proxy.
    tlsClient->setInsecure();
    netClient = tlsClient.get();
  } else {
    plainClient.reset(new WiFiClient());
    netClient = plainClient.get();
  }

  HTTPClient http;
  http.setReuse(false);
  http.setConnectTimeout(kConnectTimeoutMs);
  http.setTimeout(kDefaultHttpTimeoutMs);

  const std::string normalizedPath = (!path.empty() && path[0] == '/') ? path : ("/" + path);
  if (!http.begin(*netClient, target_.ip.c_str(), target_.port, normalizedPath.c_str(),
                  target_.useHttps)) {
    out.transportError = true;
    out.error = "HTTPClient.begin() failed";
    targetReachable_ = false;
    return out;
  }

  const char* collect[] = {"Set-Cookie"};
  http.collectHeaders(collect, 1);

  // IMPORTANT StarPilot server.py requirements:
  //   1. Do NOT add a manual Host header (HTTPClient emits a single Host header automatically;
  //      duplicate Host headers trigger HTTP 403 "Ambiguous request origin").
  //   2. POST and DELETE MUST include Origin matching http(s)://<Host>.
  //   3. JSON POSTs MUST have exact lowercase Content-Type: application/json (no charset suffix)
  //      and explicit Content-Length (no chunked Transfer-Encoding).
  if (isMutation) {
    http.addHeader("Origin", target_.originHeader.c_str());
  }
  if (includeCookie && !sessionToken_.empty()) {
    std::string cookieHeader = "galaxy_session=" + sessionToken_;
    http.addHeader("Cookie", cookieHeader.c_str());
  }
  if (strcmp(method, "POST") == 0 && !jsonBody.empty()) {
    http.addHeader("Content-Type", "application/json");
  }

  int status = 0;
  if (!jsonBody.empty()) {
    status = http.sendRequest(
        method,
        reinterpret_cast<uint8_t*>(const_cast<char*>(jsonBody.data())),
        jsonBody.size());
  } else {
    status = http.sendRequest(method, static_cast<uint8_t*>(nullptr), 0);
  }

  if (status < 0) {
    out.statusCode = status;
    out.transportError = true;
    out.error = std::string("Transport error: ") + HTTPClient::errorToString(status).c_str();
    targetReachable_ = false;
    http.end();
    return out;
  }

  targetReachable_ = true;
  out.statusCode = status;
  out.body = http.getString().c_str();
  const String setCookieHeader = http.header("Set-Cookie");
  http.end();

  if (outSetCookie != nullptr && setCookieHeader.length() > 0) {
    *outSetCookie = parseSessionCookie(setCookieHeader.c_str());
  }

  if (!out.ok()) {
    out.error = "HTTP " + std::to_string(status);
  }
  return out;
}

}  // namespace starpilot
