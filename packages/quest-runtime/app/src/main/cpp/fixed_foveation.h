#pragma once

#include <openxr/openxr.h>

class FixedFoveation {
public:
    static constexpr const char* extensions[] = {
        XR_FB_SWAPCHAIN_UPDATE_STATE_EXTENSION_NAME,
        XR_FB_FOVEATION_EXTENSION_NAME,
        XR_FB_FOVEATION_CONFIGURATION_EXTENSION_NAME,
    };

    XrResult initialize(XrInstance instance, XrSession session) {
        PFN_xrCreateFoveationProfileFB create = nullptr;
        if (!resolve(instance, "xrCreateFoveationProfileFB", create) ||
            !resolve(instance, "xrDestroyFoveationProfileFB", destroy) ||
            !resolve(instance, "xrUpdateSwapchainFB", update))
            return XR_ERROR_FUNCTION_UNSUPPORTED;

        XrFoveationLevelProfileCreateInfoFB level{XR_TYPE_FOVEATION_LEVEL_PROFILE_CREATE_INFO_FB};
        level.level = XR_FOVEATION_LEVEL_HIGH_FB;
        level.dynamic = XR_FOVEATION_DYNAMIC_DISABLED_FB;
        XrFoveationProfileCreateInfoFB info{XR_TYPE_FOVEATION_PROFILE_CREATE_INFO_FB};
        info.next = &level;
        return create(session, &info, &profile);
    }

    XrResult createEye(XrSession session, const XrSwapchainCreateInfo& info,
                       XrSwapchain& eye) const {
        XrSwapchainCreateInfoFoveationFB foveated{XR_TYPE_SWAPCHAIN_CREATE_INFO_FOVEATION_FB};
        foveated.flags = XR_SWAPCHAIN_CREATE_FOVEATION_SCALED_BIN_BIT_FB;
        foveated.next = const_cast<void*>(info.next);
        auto create = info;
        create.next = &foveated;
        XrResult result = xrCreateSwapchain(session, &create, &eye);
        if (XR_FAILED(result)) return result;

        XrSwapchainStateFoveationFB state{XR_TYPE_SWAPCHAIN_STATE_FOVEATION_FB};
        state.profile = profile;
        result = update(eye, reinterpret_cast<const XrSwapchainStateBaseHeaderFB*>(&state));
        if (XR_FAILED(result)) {
            xrDestroySwapchain(eye);
            eye = XR_NULL_HANDLE;
        }
        return result;
    }

    void shutdown() {
        if (profile != XR_NULL_HANDLE) {
            destroy(profile);
            profile = XR_NULL_HANDLE;
        }
    }

private:
    template <class T>
    static bool resolve(XrInstance instance, const char* name, T& function) {
        PFN_xrVoidFunction address = nullptr;
        if (XR_FAILED(xrGetInstanceProcAddr(instance, name, &address))) return false;
        function = reinterpret_cast<T>(address);
        return function != nullptr;
    }

    XrFoveationProfileFB profile = XR_NULL_HANDLE;
    PFN_xrDestroyFoveationProfileFB destroy = nullptr;
    PFN_xrUpdateSwapchainFB update = nullptr;
};
