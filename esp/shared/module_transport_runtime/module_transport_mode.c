#include "module_transport_report.h"

const char *module_transport_mode_name(module_transport_mode_t mode)
{
    switch (mode) {
    case MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN: return "fixed_hotspot_lan";
    case MODULE_TRANSPORT_MODE_FIXED_BLE:         return "fixed_ble";
    case MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST:    return "dual_ble_first";
    case MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST:    return "dual_lan_first";
    default:                                      return NULL;
    }
}

bool module_transport_mode_has_lan(module_transport_mode_t mode)
{
    return mode == MODULE_TRANSPORT_MODE_FIXED_HOTSPOT_LAN ||
           mode == MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST ||
           mode == MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST;
}

bool module_transport_mode_has_ble(module_transport_mode_t mode)
{
    return mode == MODULE_TRANSPORT_MODE_FIXED_BLE ||
           mode == MODULE_TRANSPORT_MODE_DUAL_BLE_FIRST ||
           mode == MODULE_TRANSPORT_MODE_DUAL_LAN_FIRST;
}

bool module_transport_mode_is_ble_only(module_transport_mode_t mode)
{
    return mode == MODULE_TRANSPORT_MODE_FIXED_BLE;
}

const char *module_transport_package_name(module_transport_package_t package)
{
    switch (package) {
    case MODULE_TRANSPORT_PACKAGE_DATA:        return "data";
    case MODULE_TRANSPORT_PACKAGE_HOTSPOT_LAN: return "hotspot_lan";
    default:                                   return NULL;
    }
}
