// SPDX-License-Identifier: MIT

// These core 1.1 features are optional and have no Vulkan 1.0 provider here.
static void report_unsupported_core11_features(void *next)
{
    for (auto *node = static_cast<VkBaseOutStructure *>(next); node; node = node->pNext) {
        switch (node->sType) {
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES: {
            auto &features = reinterpret_cast<VkPhysicalDevice16BitStorageFeatures &>(*node);
            features.storageBuffer16BitAccess = VK_FALSE;
            features.uniformAndStorageBuffer16BitAccess = VK_FALSE;
            features.storagePushConstant16 = VK_FALSE;
            features.storageInputOutput16 = VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES: {
            auto &features = reinterpret_cast<VkPhysicalDeviceVariablePointersFeatures &>(*node);
            features.variablePointersStorageBuffer = VK_FALSE;
            features.variablePointers = VK_FALSE;
            break;
        }
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
            reinterpret_cast<VkPhysicalDeviceShaderDrawParametersFeatures &>(*node)
                .shaderDrawParameters = VK_FALSE;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES:
            reinterpret_cast<VkPhysicalDeviceProtectedMemoryFeatures &>(*node).protectedMemory =
                VK_FALSE;
            break;
        case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES:
            reinterpret_cast<VkPhysicalDeviceSamplerYcbcrConversionFeatures &>(*node)
                .samplerYcbcrConversion = VK_FALSE;
            break;
        default:
            break;
        }
    }
}

static bool requests_unsupported_core11_features(const VkBaseInStructure &node)
{
    switch (node.sType) {
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES: {
        const auto &features = reinterpret_cast<const VkPhysicalDevice16BitStorageFeatures &>(node);
        return features.storageBuffer16BitAccess || features.uniformAndStorageBuffer16BitAccess ||
            features.storagePushConstant16 || features.storageInputOutput16;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES: {
        const auto &features = reinterpret_cast<const VkPhysicalDeviceVariablePointersFeatures &>(node);
        return features.variablePointersStorageBuffer || features.variablePointers;
    }
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES:
        return reinterpret_cast<const VkPhysicalDeviceShaderDrawParametersFeatures &>(node)
            .shaderDrawParameters;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES:
        return reinterpret_cast<const VkPhysicalDeviceProtectedMemoryFeatures &>(node).protectedMemory;
    case VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES:
        return reinterpret_cast<const VkPhysicalDeviceSamplerYcbcrConversionFeatures &>(node)
            .samplerYcbcrConversion;
    default:
        return false;
    }
}
