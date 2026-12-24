/*
 * Testdrive words of the Twitch request core (PC build only, reg.h): tapi_401.
 */
#include "reg.h"
#include "testdrive.h"
#include "twitch.h"

/* "tapi_401": the Helix answers with status 401 so far as the metric helix_401, and the Helix requests asked for
 * without a token so far as helix_no_token (tapi.c answers those with 401 itself). Signed out the
 * app asks no Helix endpoint at all (`assert helix_no_token = 0`,
 * tests/drive/P26/switcher_signed_out.td): helix_401 alone can not catch that in a net replay,
 * where a request without a recording gets status 0, not 401. */
REGISTER_TD("tapi_401", td_tapi_401);
int td_tapi_401(const char *td_args_)
{
    (void)td_args_;
    td_metric("helix_401", (double)tapi__helix_401());
    td_metric("helix_no_token", (double)tapi__helix_no_token());
    return 0;
}
