#include "config.h"

// Single definition site for the credential list. The initializer lives in
// secrets.h as a macro so no credential-bearing header has to be included by
// every translation unit.
const WifiCredential WIFI_APS[] = {WIFI_APS_INIT};
const size_t WIFI_AP_COUNT = sizeof(WIFI_APS) / sizeof(WIFI_APS[0]);

// WifiLink tracks which candidates a round has tried in an 8-bit mask.
static_assert(sizeof(WIFI_APS) / sizeof(WIFI_APS[0]) >= 1,
              "at least one Wi-Fi candidate is required");
static_assert(sizeof(WIFI_APS) / sizeof(WIFI_APS[0]) <= 8,
              "at most 8 Wi-Fi candidates are supported");
