#include "sb_common.h"
#include "port.h"

const char *sb_err_str(int err)
{
    switch (err) {
    case SB_OK:              return "OK";
    case SB_ERR_ARG:         return "ARG";
    case SB_ERR_FLASH:       return "FLASH";
    case SB_ERR_NO_META:     return "NO_META";
    case SB_ERR_MAGIC:       return "MAGIC";
    case SB_ERR_HDR_VERSION: return "HDR_VERSION";
    case SB_ERR_LOAD_ADDR:   return "LOAD_ADDR";
    case SB_ERR_SIZE:        return "SIZE";
    case SB_ERR_SIGNATURE:   return "SIGNATURE";
    case SB_ERR_HASH:        return "HASH";
    case SB_ERR_ROLLBACK:    return "ROLLBACK";
    case SB_ERR_STATE:       return "STATE";
    case SB_ERR_BUSY:        return "BUSY";
    default:                 return "UNKNOWN";
    }
}

/* Several reset flags can be set at once (a power-on also sets PIN and BOR on
 * STM32). Report the most specific cause first. */
const char *sb_reset_reason_str(uint32_t r)
{
    if (r & PORT_RESET_IWDG)     return "IWDG";
    if (r & PORT_RESET_WWDG)     return "WWDG";
    if (r & PORT_RESET_SOFTWARE) return "SOFTWARE";
    if (r & PORT_RESET_LOWPOWER) return "LOWPOWER";
    if (r & PORT_RESET_POWER_ON) return "POWER_ON";
    if (r & PORT_RESET_BROWNOUT) return "BROWNOUT";
    if (r & PORT_RESET_PIN)      return "PIN";
    return "UNKNOWN";
}
