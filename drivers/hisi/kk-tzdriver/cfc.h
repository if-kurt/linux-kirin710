/* SPDX-License-Identifier: GPL-2.0 */
/*
 * Control-flow tracing hooks of the vendor driver (CoreSight data sent to the
 * TEE). Not used in this port: every hook is a no-op and the feature is
 * reported as disabled. The structure layout flag CONFIG_TEE_CFC_ABI is kept
 * separately in kk-tz-kopru.h.
 */
#ifndef TZDRIVER_CFC_H
#define TZDRIVER_CFC_H

#define cfc_is_enabled			false
#define cfc_prepare_clk_pm()		do { } while (0)
#define cfc_unprepare_pm_clk()		do { } while (0)

#define CFC_SEND_DATA(name, data)	do { } while (0)
#define CFC_FUNC_ENTRY(func)		do { } while (0)
#define CFC_RETURN_SUCC(func, extra, val)	return val
#define CFC_RETURN_FAIL(func, extra, val)	return val
#define CFC_RETURN(func, extra, val)		return val
#define CFC_RETURN_PMCLK(func, extra, val)	return val
#define CFC_RETURN_PMCLK_ON_COND(func, extra, val, cond)	return val

#endif
