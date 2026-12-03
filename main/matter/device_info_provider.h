#pragma once

#include "esp_err.h"

namespace ipbuilding::matter::device_info {

// Registers a Device Instance Info provider that reports
// CONFIG_MATTER_VENDOR_NAME / CONFIG_MATTER_PRODUCT_NAME as Basic Information
// VendorName / ProductName (default CHIP: "TEST_VENDOR" / "TEST_PRODUCT", which
// Apple Home shows as a nameless "Matter Accessory"). Every other field is
// unchanged from CHIP's generic provider (VID/PID, serial, hardware version).
// Call before esp_matter::start().
esp_err_t install();

}  // namespace ipbuilding::matter::device_info
