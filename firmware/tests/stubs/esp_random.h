#pragma once
#include <cstddef>
#include <cstdint>
uint32_t esp_random();
void esp_fill_random(void* data, size_t size);
