#pragma once

#include <cstdint>
#include <string>

#include "config_store.h"
#include "galaxy_discovery.h"
#include "galaxy_protocol.h"

namespace starpilot {

struct GalaxyResponse {
  int statusCode = 0;         // HTTP status code (e.g., 200, 401, 403), or < 0 on transport error
  std::string body;           // Raw response body (typically JSON)
  std::string error;          // Human-readable error if !ok()
  bool transportError = false;

  bool ok() const { return !transportError && statusCode >= 200 && statusCode < 300; }
};

class GalaxyClient {
 public:
  void configure(const GalaxyAuthConfig& authConfig);
  void setTarget(const GalaxyTarget& target);
  void clearTarget();

  bool hasTarget() const { return target_.valid; }
  const GalaxyTarget& target() const { return target_; }

  bool isAuthenticated() const;
  bool isTargetReachable() const { return target_.valid && targetReachable_; }
  const std::string& lastAuthError() const { return lastAuthError_; }

  // Ensures a valid, non-expired `galaxy_session` cookie (via passwordless LAN session
  // or POST /api/auth/login with configured password).
  bool ensureSession(bool forceRefresh = false);

  // Authenticated API calls with automatic session refresh and single retry on HTTP 401.
  GalaxyResponse get(const std::string& path);
  GalaxyResponse postJson(const std::string& path, const std::string& jsonBody = "{}");
  GalaxyResponse del(const std::string& path);

  // Revoke current session via POST /api/auth/logout and clear local cookie.
  bool logout();

 private:
  GalaxyResponse executeRaw(const char* method,
                            const std::string& path,
                            const std::string& jsonBody,
                            bool isMutation,
                            bool includeCookie,
                            SessionCookie* outSetCookie);

  GalaxyResponse executeWithAuth(const char* method,
                                 const std::string& path,
                                 const std::string& jsonBody,
                                 bool isMutation);

  bool loginWithPassword();
  void applySessionCookie(const SessionCookie& cookie);
  void clearSession();
  bool hasFreshSession() const;

  GalaxyAuthConfig authConfig_;
  GalaxyTarget target_;
  bool targetReachable_ = false;

  std::string sessionToken_;
  uint32_t sessionObtainedMs_ = 0;
  uint32_t sessionRefreshAfterMs_ = 0;
  bool authenticated_ = false;
  std::string lastAuthError_;
};

}  // namespace starpilot
