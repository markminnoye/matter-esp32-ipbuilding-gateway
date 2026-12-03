#include "device_info_provider.h"

#include "esp_log.h"
#include "esp_matter_providers.h"
#include "sdkconfig.h"

#include <platform/ESP32/ConfigurationManagerImpl.h>
#include <platform/ESP32/ESP32Config.h>
#include <platform/internal/GenericDeviceInstanceInfoProvider.ipp>

#include <cstring>

#if !CONFIG_CUSTOM_DEVICE_INSTANCE_INFO_PROVIDER
#error "Set CONFIG_CUSTOM_DEVICE_INSTANCE_INFO_PROVIDER=y (see sdkconfig.defaults)"
#endif

namespace ipbuilding::matter::device_info {

namespace {

constexpr const char *TAG = "device_info";

using chip::DeviceLayer::ConfigurationManagerImpl;
using chip::DeviceLayer::Internal::ESP32Config;
using chip::DeviceLayer::Internal::GenericDeviceInstanceInfoProvider;

CHIP_ERROR copy_string(const char *value, char *buf, size_t buf_size)
{
    const size_t len = strlen(value);
    if (len >= buf_size) {
        return CHIP_ERROR_BUFFER_TOO_SMALL;
    }
    memcpy(buf, value, len + 1);
    return CHIP_NO_ERROR;
}

class IpbDeviceInstanceInfoProvider : public GenericDeviceInstanceInfoProvider<ESP32Config> {
public:
    IpbDeviceInstanceInfoProvider() : GenericDeviceInstanceInfoProvider(ConfigurationManagerImpl::GetDefaultInstance())
    {
    }

    CHIP_ERROR GetVendorName(char *buf, size_t buf_size) override
    {
        return copy_string(CONFIG_MATTER_VENDOR_NAME, buf, buf_size);
    }

    CHIP_ERROR GetProductName(char *buf, size_t buf_size) override
    {
        return copy_string(CONFIG_MATTER_PRODUCT_NAME, buf, buf_size);
    }
};

IpbDeviceInstanceInfoProvider s_provider;

}  // namespace

esp_err_t install()
{
    esp_matter::set_custom_device_instance_info_provider(&s_provider);
    ESP_LOGI(TAG, "Basic Information: VendorName=\"%s\" ProductName=\"%s\"", CONFIG_MATTER_VENDOR_NAME,
             CONFIG_MATTER_PRODUCT_NAME);
    return ESP_OK;
}

}  // namespace ipbuilding::matter::device_info
