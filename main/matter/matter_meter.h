/*
 * Matter (over Wi-Fi) Electrical Sensor endpoint (device type 0x0510):
 *   - Electrical Power Measurement: ActivePower (mW) = average power between the last two
 *     meter reads, null until there are two;
 *   - Electrical Energy Measurement (Imported + Cumulative): CumulativeEnergyImported (mWh) =
 *     the meter's own register, so it never goes backwards;
 *   - Power Topology (node topology: the sensor measures the whole home).
 * The same endpoint also carries the Electrical Meter device type (0x0514). A second endpoint
 * is an Electrical Energy Tariff (0x0513) with a Commodity Price cluster (TARIFF_* in app_config.h).
 * Commissioning (Apple Home) goes over BLE; the Home app sends the Wi-Fi network then.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Creates the data model and starts the Matter stack (also starts Wi-Fi). */
bool matter_meter_start(void);

/* True once added to at least one Matter fabric (Apple Home). */
bool matter_meter_commissioned(void);

/* True while a commissioner is connected and pairing is in progress. */
bool matter_meter_pairing_active(void);

/* Onboarding payload ("MT:...") and the 11-digit manual code formatted "XXXX-XXX-XXXX". */
bool matter_meter_onboarding(char *qr, size_t qr_len, char *manual, size_t manual_len);

/* Opens the pairing window for `seconds` (BLE + Wi-Fi when unpaired; Wi-Fi only once paired,
 * since BLE is released after pairing, which lets another home or app add the device).
 * No-op if a window is already open or a pairing is in progress. */
bool matter_meter_open_pairing(unsigned seconds);

/* Closes a window opened by matter_meter_open_pairing() while paired (unpaired: stays open). */
void matter_meter_close_pairing(void);

/* Values pushed to the clusters (thread-safe; take the Matter stack lock internally). */
void matter_meter_set_power_w(bool valid, int watts);
void matter_meter_set_energy_kwh(double kwh);

/* Call once the wall clock is valid (SNTP): publishes the configured price. */
void matter_meter_clock_ready(void);

#ifdef __cplusplus
}
#endif
