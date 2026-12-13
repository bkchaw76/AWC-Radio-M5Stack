#pragma once
// Keep the mock return codes in one enum for mixed scan/NVS test builds.
enum { ESP_OK=0, ESP_ERR_NVS_NOT_FOUND=1, Failure=2, ESP_ERR_NVS_INVALID_LENGTH=3 };
