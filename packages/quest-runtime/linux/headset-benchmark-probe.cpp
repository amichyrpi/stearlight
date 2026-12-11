#include <openvr.h>
#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    vr::EVRInitError error;
    auto* system = vr::VR_Init(&error, vr::VRApplication_Background);
    if (!system || error != vr::VRInitError_None) return 3;
    int result = 0;
    if (!std::strcmp(argv[1], "snapshot") && argc == 2) {
        vr::TrackedDevicePose_t poses[vr::k_unMaxTrackedDeviceCount]{};
        system->GetDeviceToAbsoluteTrackingPose(vr::TrackingUniverseStanding, 0, poses, vr::k_unMaxTrackedDeviceCount);
        unsigned controllers = 0, trackers = 0;
        for (unsigned i = 1; i < vr::k_unMaxTrackedDeviceCount; ++i) {
            if (!poses[i].bDeviceIsConnected || !poses[i].bPoseIsValid) continue;
            auto kind = system->GetTrackedDeviceClass(i);
            controllers += kind == vr::TrackedDeviceClass_Controller;
            trackers += kind == vr::TrackedDeviceClass_GenericTracker;
        }
        auto* apps = vr::VRApplications();
        auto scene = apps->GetCurrentSceneProcessId();
        char key[256]{};
        if (scene) apps->GetApplicationKeyByProcessId(scene, key, sizeof(key));
        std::printf("tracking %d %u %u\nscene %u %s\n", poses[0].bPoseIsValid, controllers, trackers, scene, key);
    } else if (!std::strcmp(argv[1], "overlay") && argc == 3) {
        vr::VROverlayHandle_t handle;
        uint32_t width = 0, height = 0;
        auto* overlays = vr::VROverlay();
        if (overlays->FindOverlay(argv[2], &handle) == vr::VROverlayError_None &&
            overlays->GetOverlayTextureSize(handle, &width, &height) == vr::VROverlayError_None && width && height)
            std::printf("texture %u %u %u\n", width, height, overlays->GetOverlayRenderingPid(handle));
    } else if (!std::strcmp(argv[1], "passthrough") && argc == 2) {
        vr::EVRSettingsError settingsError;
        bool enabled = vr::VRSettings()->GetBool("stearlight_quest", "passthrough_enabled", &settingsError);
        if (settingsError == vr::VRSettingsError_None ||
            settingsError == vr::VRSettingsError_UnsetSettingHasNoDefault)
            std::puts(enabled ? "on" : "off");
        else result = 4;
    } else if (!std::strcmp(argv[1], "passthrough") && argc == 3 &&
               (!std::strcmp(argv[2], "on") || !std::strcmp(argv[2], "off"))) {
        vr::EVRSettingsError settingsError;
        vr::VRSettings()->SetBool("stearlight_quest", "passthrough_enabled", !std::strcmp(argv[2], "on"), &settingsError);
        if (settingsError != vr::VRSettingsError_None) result = 4;
    } else {
        result = 2;
    }
    vr::VR_Shutdown();
    return result;
}
