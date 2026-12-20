#include "matter_meter.h"

#include <atomic>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <esp_log.h>
#include <esp_system.h>
#include <esp_wifi.h>

#include <esp_matter.h>
#include <clusters/electrical_energy_measurement/integration.h>

#include <app/clusters/commodity-price-server/commodity-price-server.h>
#include <app/clusters/electrical-power-measurement-server/ElectricalPowerMeasurementCluster.h>
#include <app/clusters/electrical-power-measurement-server/ElectricalPowerMeasurementDelegate.h>
#include <app/clusters/power-topology-server/PowerTopologyDelegate.h>
#include <app/reporting/reporting.h>
#include <app/server/Server.h>
#include <data_model_provider/esp_matter_data_model_provider.h>
#include <platform/CHIPDeviceLayer.h>
#include <setup_payload/OnboardingCodesUtil.h>

#include "app_config.h"

#ifdef HAVE_WIFI_SECRETS
#include "wifi_secrets.h"
#endif

static const char *TAG = "matter";

using namespace esp_matter;
using namespace esp_matter::endpoint;
using namespace chip::app::Clusters;

static uint16_t s_ep;              /* Electrical Sensor + Electrical Meter */
static uint16_t s_tariff_ep;       /* Electrical Energy Tariff */
static std::atomic<bool> s_price_set{ false };
static std::atomic<bool> s_started{ false };
static std::atomic<bool> s_pairing{ false };
static std::atomic<int64_t> s_power_mw{ 0 };
static std::atomic<bool> s_power_valid{ false };

/* ---------------- Electrical Power Measurement delegate ---------------- */

namespace {

using namespace chip::app::Clusters::ElectricalPowerMeasurement;
using chip::app::DataModel::Nullable;

/* Accuracy: the value is an average derived from two utility meter reads (kWh register with
 * 0.001 kWh resolution), so it is reported as calculated, not measured, +-5 %. */
const Structs::MeasurementAccuracyRangeStruct::Type kPowerRanges[] = {
    { .rangeMin = 0, .rangeMax = 100'000'000, .percentMax = chip::MakeOptional(static_cast<chip::Percent100ths>(500)),
      .percentMin = chip::MakeOptional(static_cast<chip::Percent100ths>(0)),
      .percentTypical = chip::MakeOptional(static_cast<chip::Percent100ths>(100)) },
};

class PowerDelegate : public Delegate {
public:
    PowerModeEnum GetPowerMode() override { return PowerModeEnum::kAc; }
    uint8_t GetNumberOfMeasurementTypes() override { return 1; }

    CHIP_ERROR StartAccuracyRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetAccuracyByIndex(uint8_t i, Structs::MeasurementAccuracyStruct::Type &out) override
    {
        if (i > 0) return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
        out.measurementType = MeasurementTypeEnum::kActivePower;
        out.measured = false;
        out.minMeasuredValue = 0;
        out.maxMeasuredValue = 100'000'000;                  /* 100 kW in mW */
        out.accuracyRanges = chip::app::DataModel::List<const Structs::MeasurementAccuracyRangeStruct::Type>(kPowerRanges);
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR EndAccuracyRead() override { return CHIP_NO_ERROR; }

    CHIP_ERROR StartRangesRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetRangeByIndex(uint8_t, Structs::MeasurementRangeStruct::Type &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR EndRangesRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartHarmonicCurrentsRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetHarmonicCurrentsByIndex(uint8_t, Structs::HarmonicMeasurementStruct::Type &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR EndHarmonicCurrentsRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartHarmonicPhasesRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetHarmonicPhasesByIndex(uint8_t, Structs::HarmonicMeasurementStruct::Type &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR EndHarmonicPhasesRead() override { return CHIP_NO_ERROR; }

    Nullable<int64_t> GetActivePower() override
    {
        if (!s_power_valid.load()) return Nullable<int64_t>();
        return Nullable<int64_t>(s_power_mw.load());
    }
    Nullable<int64_t> GetVoltage() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetActiveCurrent() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetReactiveCurrent() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetApparentCurrent() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetReactivePower() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetApparentPower() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetRMSVoltage() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetRMSCurrent() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetRMSPower() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetFrequency() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetPowerFactor() override { return Nullable<int64_t>(); }
    Nullable<int64_t> GetNeutralCurrent() override { return Nullable<int64_t>(); }
};

/* Node topology: the sensor measures the whole node (home), no endpoint lists. */
class TopologyDelegate : public PowerTopology::Delegate {
public:
    CHIP_ERROR GetAvailableEndpointAtIndex(size_t, chip::EndpointId &) override { return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED; }
    CHIP_ERROR GetActiveEndpointAtIndex(size_t, chip::EndpointId &) override { return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED; }
};

PowerDelegate s_power_delegate;
TopologyDelegate s_topology_delegate;

/* Commodity Price has no delegated methods; the Instance holds the values. */
class PriceDelegate : public CommodityPrice::Delegate {};
PriceDelegate s_price_delegate;
CommodityPrice::Instance *s_price;

const ElectricalEnergyMeasurement::Structs::MeasurementAccuracyRangeStruct::Type kEnergyRanges[] = {
    { .rangeMin = 0, .rangeMax = 1'000'000'000'000'000LL,
      .percentMax = chip::MakeOptional(static_cast<chip::Percent100ths>(50)),
      .percentMin = chip::MakeOptional(static_cast<chip::Percent100ths>(0)),
      .percentTypical = chip::MakeOptional(static_cast<chip::Percent100ths>(20)) },
};

} // namespace

/* ---------------- events ---------------- */

static void on_event(const ChipDeviceEvent *event, intptr_t)
{
    using namespace chip::DeviceLayer;
    switch (event->Type) {
    case DeviceEventType::kCommissioningSessionStarted:
        ESP_LOGI(TAG, "pairing started");
        s_pairing = true;
        break;
    case DeviceEventType::kCommissioningSessionStopped:
    case DeviceEventType::kFailSafeTimerExpired:
        s_pairing = false;
        break;
    case DeviceEventType::kCommissioningComplete:
        ESP_LOGI(TAG, "added to a Matter fabric (Apple Home)");
        s_pairing = false;
        break;
    case DeviceEventType::kFabricRemoved:
        ESP_LOGI(TAG, "fabric removed (%u left)", (unsigned)chip::Server::GetInstance().GetFabricTable().FabricCount());
        if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) {
            /* Removed from the last home. BLE was shut down after the original pairing
             * (CONFIG_USE_BLE_ONLY_FOR_COMMISSIONING) and cannot be brought back without a
             * restart, so restart: an unpaired boot advertises over BLE and Wi-Fi, and
             * keep_pairing_open() keeps it that way. The short delay lets the response go out. */
            ESP_LOGW(TAG, "removed from the last home: restarting to open pairing over BLE");
            chip::DeviceLayer::SystemLayer().StartTimer(
                chip::System::Clock::Milliseconds32(3000), [](chip::System::Layer *, void *) { esp_restart(); }, nullptr);
        }
        break;
    case DeviceEventType::kBLEDeinitialized:
        ESP_LOGI(TAG, "BLE released after pairing");
        break;
    default:
        break;
    }
}

/* While the device is in no home, keep the pairing window open so the QR code on the display
 * always works (a window otherwise closes after CONFIG_CHIP_DISCOVERY_TIMEOUT_SECS). Runs on
 * the CHIP thread every 30 s; leaves an in-progress pairing alone. */
static void keep_pairing_open(chip::System::Layer *layer, void *)
{
    auto &srv = chip::Server::GetInstance();
    auto &cwm = srv.GetCommissioningWindowManager();
    if (srv.GetFabricTable().FabricCount() == 0 && !cwm.IsCommissioningWindowOpen() && !s_pairing.load() &&
        !srv.GetFailSafeContext().IsFailSafeArmed()) {
        CHIP_ERROR e = cwm.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(CONFIG_CHIP_DISCOVERY_TIMEOUT_SECS),
                                                        chip::CommissioningWindowAdvertisement::kAllSupported);
        if (e != CHIP_NO_ERROR) {
            ESP_LOGW(TAG, "reopen pairing (BLE + Wi-Fi): %" CHIP_ERROR_FORMAT ", trying Wi-Fi only", e.Format());
            e = cwm.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(CONFIG_CHIP_DISCOVERY_TIMEOUT_SECS),
                                                 chip::CommissioningWindowAdvertisement::kDnssdOnly);
        }
        if (e == CHIP_NO_ERROR) ESP_LOGI(TAG, "not in a home: pairing window reopened");
        else ESP_LOGW(TAG, "reopen pairing: %" CHIP_ERROR_FORMAT, e.Format());
    }
    (void)layer->StartTimer(chip::System::Clock::Seconds32(30), keep_pairing_open, nullptr);
}

static esp_err_t on_attribute(attribute::callback_type_t, uint16_t, uint32_t, uint32_t, esp_matter_attr_val_t *, void *)
{
    return ESP_OK;   /* nothing is writable */
}

static esp_err_t on_identify(identification::callback_type_t type, uint16_t, uint8_t, uint8_t, void *)
{
    ESP_LOGI(TAG, "identify request (type %d)", (int)type);
    return ESP_OK;
}

/* Optional development Wi-Fi (main/config/wifi_secrets.h): join before the device is paired. */
static void dev_wifi_if_configured(void)
{
#if defined(HAVE_WIFI_SECRETS) && defined(WIFI_SSID)
    if (chip::DeviceLayer::ConnectivityMgr().IsWiFiStationProvisioned()) return;
    if (!strlen(WIFI_SSID) || !strcmp(WIFI_SSID, "your-network-name")) return;
    wifi_config_t cfg = {};
    snprintf((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), "%s", WIFI_SSID);
    snprintf((char *)cfg.sta.password, sizeof(cfg.sta.password), "%s", WIFI_PASSWORD);
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) == ESP_OK && esp_wifi_connect() == ESP_OK) {
        ESP_LOGI(TAG, "not paired yet: joining the development Wi-Fi from wifi_secrets.h");
    }
#endif
}

bool matter_meter_start(void)
{
    node::config_t node_cfg;
    /* NodeLabel: user-visible name some controllers use as the default accessory name. */
    snprintf(node_cfg.root_node.basic_information.node_label, sizeof(node_cfg.root_node.basic_information.node_label),
             "%s", MATTER_NODE_LABEL);
    node_t *node = node::create(&node_cfg, on_attribute, on_identify);
    if (!node) { ESP_LOGE(TAG, "node create failed"); return false; }

    electrical_sensor::config_t cfg;
    cfg.power_topology.feature_flags = cluster::power_topology::feature::node_topology::get_id();
    cfg.power_topology.delegate = &s_topology_delegate;
    auto &epm = cfg.with_electrical_power_measurement();
    epm.feature_flags = cluster::electrical_power_measurement::feature::alternating_current::get_id();
    epm.delegate = &s_power_delegate;
    auto &eem = cfg.with_electrical_energy_measurement();
    eem.feature_flags = cluster::electrical_energy_measurement::feature::imported_energy::get_id() |
                        cluster::electrical_energy_measurement::feature::cumulative_energy::get_id();
    endpoint_t *ep = electrical_sensor::create(node, &cfg, ENDPOINT_FLAG_NONE, nullptr);
    if (!ep) { ESP_LOGE(TAG, "electrical sensor endpoint create failed"); return false; }
    s_ep = endpoint::get_id(ep);
    /* Same endpoint is also an Electrical Meter (0x0514): it requires exactly the power and
     * energy measurement clusters created above, so only the device type is added. */
    if (add_device_type(ep, ESP_MATTER_ELECTRICAL_METER_DEVICE_TYPE_ID, ESP_MATTER_ELECTRICAL_METER_DEVICE_TYPE_VERSION) != ESP_OK) {
        ESP_LOGE(TAG, "could not add the Electrical Meter device type");
    }

    /* Electrical Energy Tariff (0x0513) on its own endpoint, with a Commodity Price cluster.
     * The server Instance is created after start (below), so no delegate is passed here. */
    electrical_energy_tariff::config_t tcfg;
    tcfg.with_commodity_price();
    endpoint_t *tep = electrical_energy_tariff::create(node, &tcfg, ENDPOINT_FLAG_NONE, nullptr);
    if (!tep) { ESP_LOGE(TAG, "energy tariff endpoint create failed"); return false; }
    s_tariff_ep = endpoint::get_id(tep);

    if (MATTER_TEST_POWER_W > 0) {
        ESP_LOGW(TAG, "TEST MODE: reporting a fixed %d W as ActivePower (MATTER_TEST_POWER_W)", MATTER_TEST_POWER_W);
        s_power_mw = (int64_t)MATTER_TEST_POWER_W * 1000;
        s_power_valid = true;
    }
    esp_err_t err = esp_matter::start(on_event);
    if (err != ESP_OK) { ESP_LOGE(TAG, "Matter start failed: %s", esp_err_to_name(err)); return false; }
    s_started = true;

    {
        lock::ScopedChipStackLock lk(portMAX_DELAY);
        ElectricalEnergyMeasurement::Structs::MeasurementAccuracyStruct::Type acc;
        acc.measurementType = ElectricalEnergyMeasurement::MeasurementTypeEnum::kElectricalEnergy;
        acc.measured = true;                                  /* utility revenue meter register */
        acc.minMeasuredValue = 0;
        acc.maxMeasuredValue = 1'000'000'000'000'000LL;
        acc.accuracyRanges = chip::app::DataModel::List<const ElectricalEnergyMeasurement::Structs::MeasurementAccuracyRangeStruct::Type>(kEnergyRanges);
        CHIP_ERROR e = ElectricalEnergyMeasurement::SetMeasurementAccuracy(s_ep, acc);
        if (e != CHIP_NO_ERROR) ESP_LOGW(TAG, "energy accuracy: %" CHIP_ERROR_FORMAT, e.Format());
        s_price = new CommodityPrice::Instance(s_tariff_ep, s_price_delegate, static_cast<CommodityPrice::Feature>(0));
        e = s_price->Init();
        if (e != CHIP_NO_ERROR) ESP_LOGW(TAG, "commodity price init: %" CHIP_ERROR_FORMAT, e.Format());
        (void)s_price->SetTariffUnit(chip::app::Clusters::Globals::TariffUnitEnum::kKWh);
        chip::app::Clusters::Globals::Structs::CurrencyStruct::Type cur;
        cur.currency = TARIFF_CURRENCY_ISO4217;
        cur.decimalPoints = TARIFF_DECIMALS;
        (void)s_price->SetCurrency(cur);
        if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) dev_wifi_if_configured();
        (void)chip::DeviceLayer::SystemLayer().StartTimer(chip::System::Clock::Seconds32(30), keep_pairing_open, nullptr);
    }
    ESP_LOGI(TAG, "electrical sensor + meter on endpoint %u, energy tariff on endpoint %u; %s", s_ep, s_tariff_ep,
             matter_meter_commissioned() ? "paired" : "not paired yet (scan the QR code on the display)");
    return true;
}

bool matter_meter_commissioned(void)
{
    if (!s_started) return false;
    lock::ScopedChipStackLock lk(portMAX_DELAY);
    return chip::Server::GetInstance().GetFabricTable().FabricCount() > 0;
}

bool matter_meter_pairing_active(void)
{
    return s_pairing;
}

bool matter_meter_open_pairing(unsigned seconds)
{
    if (!s_started) return false;
    lock::ScopedChipStackLock lk(portMAX_DELAY);
    auto &srv = chip::Server::GetInstance();
    auto &cwm = srv.GetCommissioningWindowManager();
    if (cwm.IsCommissioningWindowOpen()) return true;
    if (s_pairing.load() || srv.GetFailSafeContext().IsFailSafeArmed()) return false;
    bool paired = srv.GetFabricTable().FabricCount() > 0;
    CHIP_ERROR e = cwm.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(seconds),
                                                    paired ? chip::CommissioningWindowAdvertisement::kDnssdOnly
                                                           : chip::CommissioningWindowAdvertisement::kAllSupported);
    if (e != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "open pairing: %" CHIP_ERROR_FORMAT, e.Format());
        return false;
    }
    ESP_LOGI(TAG, "pairing window open for %u s (%s)", seconds, paired ? "Wi-Fi, already in a home" : "BLE + Wi-Fi");
    return true;
}

void matter_meter_close_pairing(void)
{
    if (!s_started) return;
    lock::ScopedChipStackLock lk(portMAX_DELAY);
    auto &srv = chip::Server::GetInstance();
    auto &cwm = srv.GetCommissioningWindowManager();
    /* only when paired: an unpaired device keeps its window open (keep_pairing_open) */
    if (srv.GetFabricTable().FabricCount() > 0 && cwm.IsCommissioningWindowOpen() && !s_pairing.load()) {
        cwm.CloseCommissioningWindow();
        ESP_LOGI(TAG, "pairing window closed");
    }
}

bool matter_meter_onboarding(char *qr, size_t qr_len, char *manual, size_t manual_len)
{
    if (!s_started) return false;
    char qbuf[128], mbuf[32];
    chip::MutableCharSpan qspan(qbuf), mspan(mbuf);
    /* BLE and on-network: if BLE is unavailable the device is still found over Wi-Fi */
    chip::RendezvousInformationFlags flags(chip::RendezvousInformationFlag::kBLE, chip::RendezvousInformationFlag::kOnNetwork);
    {
        lock::ScopedChipStackLock lk(portMAX_DELAY);
        if (GetQRCode(qspan, flags) != CHIP_NO_ERROR || GetManualPairingCode(mspan, flags) != CHIP_NO_ERROR) return false;
    }
    snprintf(qr, qr_len, "%.*s", (int)qspan.size(), qspan.data());
    /* 11 digits -> "XXXX-XXX-XXXX" as printed on Matter devices */
    char digits[24];
    snprintf(digits, sizeof(digits), "%.*s", (int)mspan.size(), mspan.data());
    if (strlen(digits) == 11) snprintf(manual, manual_len, "%.4s-%.3s-%.4s", digits, digits + 4, digits + 7);
    else snprintf(manual, manual_len, "%s", digits);
    return true;
}

/* Exposes DefaultServerCluster's protected NotifyAttributeChanged (never instantiated). */
struct ClusterChangeAccess : chip::app::DefaultServerCluster {
    using chip::app::DefaultServerCluster::NotifyAttributeChanged;
};

/* ActivePower is read from the delegate, so the cluster doesn't see it change. Notify through
 * the cluster itself: that bumps its data version as well as marking the attribute dirty.
 * MatterReportingAttributeChangeCallback() only marks it dirty, so the data version stayed
 * the same and Apple Home (which re-subscribes/reads with data-version filters) skipped the
 * cluster and kept showing its cached power. Call with the Matter stack lock held. */
static void notify_active_power_changed(void)
{
    chip::app::ServerClusterInterface *iface = esp_matter::data_model::provider::get_instance().registry().Get(
        { s_ep, ElectricalPowerMeasurement::Id });
    if (!iface) {
        ESP_LOGW(TAG, "power measurement cluster not registered");
        MatterReportingAttributeChangeCallback(s_ep, ElectricalPowerMeasurement::Id, ElectricalPowerMeasurement::Attributes::ActivePower::Id);
        return;
    }
    auto *cluster = static_cast<ElectricalPowerMeasurement::ElectricalPowerMeasurementCluster *>(iface);
    void (chip::app::DefaultServerCluster::*notify)(chip::AttributeId, chip::app::DataModel::AttributeChangeType) =
        &ClusterChangeAccess::NotifyAttributeChanged;
    (cluster->*notify)(ElectricalPowerMeasurement::Attributes::ActivePower::Id, chip::app::DataModel::AttributeChangeType::kReportable);
}

void matter_meter_set_power_w(bool valid, int watts)
{
    if (MATTER_TEST_POWER_W > 0) {                     /* test mode: fixed value (see app_config.h) */
        valid = true;
        watts = MATTER_TEST_POWER_W;
    }
    int64_t mw = (int64_t)watts * 1000;
    bool changed = valid != s_power_valid.load() || mw != s_power_mw.load();
    s_power_mw = mw;
    s_power_valid = valid;
    if (!s_started || !changed) return;
    lock::ScopedChipStackLock lk(portMAX_DELAY);
    notify_active_power_changed();
}

void matter_meter_set_energy_kwh(double kwh)
{
    if (!s_started || kwh <= 0) return;
    ElectricalEnergyMeasurement::Structs::EnergyMeasurementStruct::Type e;
    e.energy = (int64_t)(kwh * 1e6 + 0.5);                    /* kWh -> mWh */
    time_t now = time(nullptr);
    if (now > 946684800) e.endTimestamp.SetValue((uint32_t)(now - 946684800));   /* Matter epoch: 2000-01-01 */
    chip::app::DataModel::Nullable<ElectricalEnergyMeasurement::Structs::EnergyMeasurementStruct::Type> imported(e), exported;
    lock::ScopedChipStackLock lk(portMAX_DELAY);
    if (!ElectricalEnergyMeasurement::NotifyCumulativeEnergyMeasured(s_ep, imported, exported)) {
        ESP_LOGW(TAG, "cumulative energy update rejected");
    }
}

void matter_meter_clock_ready(void)
{
    /* CommodityPriceStruct.periodStart is a Matter-epoch time, so the price is published once
     * the clock is set. periodEnd null = valid until further notice. */
    if (!s_started || !s_price || s_price_set.exchange(true)) return;
    if (TARIFF_PRICE_PER_KWH <= 0) {
        ESP_LOGI(TAG, "energy tariff: no price configured (TARIFF_PRICE_PER_KWH), CurrentPrice stays null");
        return;
    }
    time_t now = time(nullptr);
    CommodityPrice::Structs::CommodityPriceStruct::Type p;
    p.periodStart = (uint32_t)(now - 946684800);
    p.periodEnd.SetNull();
    p.price.SetValue((int64_t)TARIFF_PRICE_PER_KWH);
    lock::ScopedChipStackLock lk(portMAX_DELAY);
    CHIP_ERROR e = s_price->SetCurrentPrice(chip::app::DataModel::MakeNullable(p));
    if (e != CHIP_NO_ERROR) ESP_LOGW(TAG, "set price: %" CHIP_ERROR_FORMAT, e.Format());
    else ESP_LOGI(TAG, "energy tariff: %ld per kWh, %d decimal places (USD)", (long)TARIFF_PRICE_PER_KWH, TARIFF_DECIMALS);
}
