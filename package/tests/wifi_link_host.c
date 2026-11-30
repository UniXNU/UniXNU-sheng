// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host tests for package/WifiLink.h (Apple80211 PHY mode, channel width, and supported channel table).
#include <assert.h>
#include <stdio.h>
#include "../WifiLink.h"

int main(void)
{
    /* PHY mode mapping */
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11AX, 5745) == SHENG_APPLE80211_MODE_11AX);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11BE, 5745) == SHENG_APPLE80211_MODE_11AX);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11AC, 5180) == SHENG_APPLE80211_MODE_11AC);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11N, 2437) == SHENG_APPLE80211_MODE_11N);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11G, 2412) == SHENG_APPLE80211_MODE_11G);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11B, 2412) == SHENG_APPLE80211_MODE_11B);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_11A, 5180) == SHENG_APPLE80211_MODE_11A);
    /* Fallback when negotiated PHY mode is not yet populated */
    assert(sheng_wifi_apple_phy_mode(NW_PHY_NONE, 5745) == SHENG_APPLE80211_MODE_11A);
    assert(sheng_wifi_apple_phy_mode(NW_PHY_NONE, 2427) == SHENG_APPLE80211_MODE_11G);

    /* Channel number conversion */
    assert(sheng_wifi_channel_number(2412) == 1);
    assert(sheng_wifi_channel_number(2472) == 13);
    assert(sheng_wifi_channel_number(2484) == 14);
    assert(sheng_wifi_channel_number(5180) == 36);
    assert(sheng_wifi_channel_number(5745) == 149);
    assert(sheng_wifi_channel_number(5955) == 1);
    assert(sheng_wifi_channel_number(5935) == 2);

    /* Channel flags with band and negotiated width */
    assert(sheng_wifi_channel_flags(2427, NW_BW_20) == (SHENG_APPLE80211_C_FLAG_2GHZ | SHENG_APPLE80211_C_FLAG_20MHZ));
    assert(sheng_wifi_channel_flags(2427, NW_BW_40) == (SHENG_APPLE80211_C_FLAG_2GHZ | SHENG_APPLE80211_C_FLAG_40MHZ));
    assert(sheng_wifi_channel_flags(5180, NW_BW_80) == (SHENG_APPLE80211_C_FLAG_5GHZ | SHENG_APPLE80211_C_FLAG_80MHZ));
    assert(sheng_wifi_channel_flags(5745, NW_BW_160) == (SHENG_APPLE80211_C_FLAG_5GHZ | SHENG_APPLE80211_C_FLAG_160MHZ));
    assert(sheng_wifi_channel_flags(5955, NW_BW_160) == (SHENG_APPLE80211_C_FLAG_6GHZ | SHENG_APPLE80211_C_FLAG_160MHZ));
    assert(sheng_wifi_channel_flags(5745, NW_BW_UNKNOWN) == (SHENG_APPLE80211_C_FLAG_5GHZ | SHENG_APPLE80211_C_FLAG_20MHZ));

    /* Supported channel table includes 2.4G ch 12-13, 5G UNII-1/2A/2C/3 */
    const uint16_t *freqs = NULL;
    size_t count = sheng_wifi_supported_frequencies(&freqs);
    assert(count == 38);
    int has_13 = 0, has_52 = 0, has_100 = 0, has_149 = 0;
    for (size_t i = 0; i < count; ++i) {
        if (freqs[i] == 2472) has_13 = 1;
        if (freqs[i] == 5260) has_52 = 1;
        if (freqs[i] == 5500) has_100 = 1;
        if (freqs[i] == 5745) has_149 = 1;
    }
    assert(has_13 && has_52 && has_100 && has_149);

    printf("wifi link host tests: PHY mode, channel width, and %zu supported channels verified\n", count);
    return 0;
}
