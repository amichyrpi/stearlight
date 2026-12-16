// Keep SteamVR connected while Steam installs its first-launch update.
#include <openvr.h>
#include <cerrno>
#include <csignal>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <sys/wait.h>
#include <pthread.h>
#include <unistd.h>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <map>
#include <set>
#include <sys/stat.h>
#include <fcntl.h>
#include <thread>
#include "share-mirror.h"
#include "performance-boost.h"
#include "standable-window.h"
#include "standing_origin.h"
extern "C" int quest_services_run();
extern "C" void quest_services_stop();
class QuestStandingOrigin {
    quest::StandingOriginState* shared = nullptr;
public:
    ~QuestStandingOrigin() { if (shared) munmap(shared,sizeof(*shared)); }
    void update(vr::IVRSystem* system) {
        if (!shared) shared=quest::mapStandingOrigin(true);
        if (!shared) return;
        auto raw=system->GetRawZeroPoseToStandingAbsoluteTrackingPose();
        quest::StandingOrigin origin;
        if (!quest::standingToStage(raw.m,origin)) return;
        uint32_t sequence=__atomic_load_n(&shared->sequence,__ATOMIC_RELAXED);
        if (sequence && !(sequence&1) && !memcmp(&shared->transform,&origin,sizeof(origin))) return;
        sequence &= ~1u;
        __atomic_exchange_n(&shared->sequence,sequence+1,__ATOMIC_ACQ_REL);
        shared->transform=origin;
        __atomic_store_n(&shared->sequence,sequence+2,__ATOMIC_RELEASE);
    }
};
class QuestServices {
    std::thread worker;
public:
    explicit QuestServices(bool enabled) {
        if (enabled) worker = std::thread([] { quest_services_run(); });
    }
    ~QuestServices() {
        quest_services_stop();
        if (worker.joinable()) worker.join();
    }
};
class QuestShareStatus {
    QuestShareMirror* mirror=nullptr;
    uint64_t checked=0;
public:
    ~QuestShareStatus(){if(mirror)munmap(mirror,sizeof(*mirror));}
    void poll(){
        uint64_t now=quest_share_now();
        if(!mirror){if(now-checked<1000000000)return;checked=now;mirror=quest_share_map(0);if(!mirror)return;}
        uint64_t request=__atomic_load_n(&mirror->requested_ns,__ATOMIC_ACQUIRE);
        if(!request||now<request||now-request>2000000000ull)return;
        auto* overlays=vr::VROverlay();
        __atomic_store_n(&mirror->reserved,overlays&&overlays->IsDashboardVisible()?QUEST_SHARE_DASHBOARD:0,__ATOMIC_RELEASE);
    }
};
#define QUEST_WATCH_EMBEDDED
#include "store-browser-watch.c"
#include "local-vr-audio.h"
#include "login-power.h"

static volatile sig_atomic_t stopping = 0;
static void stop(int) { stopping = 1; }

static bool sendSteamCommand(const std::string& request) {
    // A nonblocking write-only open fails until Steam is listening.
    int pipe = open("/home/stearlight/.steam/steam.pipe", O_WRONLY|O_NONBLOCK|O_CLOEXEC|O_NOFOLLOW);
    if (pipe < 0) return false;
    struct stat info{};
    bool sent = false;
    sigset_t brokenPipe, previous;
    sigemptyset(&brokenPipe);
    sigaddset(&brokenPipe, SIGPIPE);
    if (fstat(pipe, &info) == 0 && S_ISFIFO(info.st_mode) &&
        pthread_sigmask(SIG_BLOCK, &brokenPipe, &previous) == 0) {
        // Steam can still close its reader between open and write.
        sigset_t pending;
        if (sigpending(&pending) == 0) {
            ssize_t written = write(pipe, request.data(), request.size());
            sent = written == static_cast<ssize_t>(request.size());
            if (written < 0 && errno == EPIPE && !sigismember(&pending, SIGPIPE)) {
                timespec noWait{};
                sigtimedwait(&brokenPipe, nullptr, &noWait);
            }
        }
        pthread_sigmask(SIG_SETMASK, &previous, nullptr);
    }
    close(pipe);
    return sent;
}

// Own Steam's launcher directly: shell polling otherwise forks transient
// helpers on every check, exceeding Android's process budget during games.
class Session {
    bool desktopMode = false;
    void stopClient() {
        if (client <= 0) return;
        // PRoot can resume traced SIGSTOP targets. Close the owned Steam
        // launcher so its watchdog cannot recreate CEF during desktop mode.
        std::set<pid_t> clients{client};
        std::set<pid_t> browsers;
        DIR* directory=opendir("/proc");
        if(directory){
            while(auto* entry=readdir(directory)){
                pid_t pid=atoi(entry->d_name);if(pid<=0)continue;
                std::string path=std::string("/proc/")+entry->d_name;
                // Android hides proc inode ownership from app processes.
                // Read the real UID from status instead of stat(2).
                std::ifstream status(path+"/status");std::string line;bool ours=false;
                while(std::getline(status,line))if(line.rfind("Uid:",0)==0){ours=atoi(line.c_str()+4)==getuid();break;}
                if(!ours)continue;
                std::ifstream command(path+"/comm");std::string name;std::getline(command,name);
                if (name == "steam") clients.insert(pid);
                if (name == "steamwebhelper") browsers.insert(pid);
            }
            closedir(directory);
        }
        for (pid_t pid : clients) kill(pid, SIGKILL);
        kill(-client, SIGKILL);
        for (pid_t pid : browsers) kill(pid, SIGKILL);
        std::printf("QUEST_DESKTOP_PROCESS_BUDGET clients=%zu browsers=%zu uid=%u\n",clients.size(),browsers.size(),getuid());
        std::fflush(stdout);
        int status;waitpid(client,&status,0);client=-1;
    }
public:
    pid_t client = -1, startup = -1;
    unsigned restarts = 0;
    std::chrono::steady_clock::time_point started;
    bool enabled;
    explicit Session(bool own) : enabled(own) {}
    void stopVR() {
        // Remote Desktop does not need the headset compositor or its browser.
        // Marked descendants include Chromium helpers with generic names.
        DIR* directory=opendir("/proc");
        if(directory){
            while(auto* entry=readdir(directory)){
                pid_t pid=atoi(entry->d_name);if(pid<=0)continue;
                std::string path=std::string("/proc/")+entry->d_name;
                std::ifstream status(path+"/status");std::string line;bool ours=false;
                while(std::getline(status,line))if(line.rfind("Uid:",0)==0){ours=atoi(line.c_str()+4)==getuid();break;}
                if(!ours)continue;
                std::ifstream environment(path+"/environ",std::ios::binary);
                while(std::getline(environment,line,'\0'))if(line=="STEARLIGHT_DESKTOP_VR_RUNTIME=1"){
                    kill(pid,SIGKILL);break;
                }
            }
            closedir(directory);
        }
        if(startup>0){int status;waitpid(startup,&status,0);startup=-1;}
    }
    ~Session() {
        if (client > 0) kill(client, SIGTERM);
        if (startup > 0) kill(startup, SIGTERM);
    }
    bool startVR() {
        if (!enabled) return true;
        startup = fork();
        if (startup < 0) return false;
        if (!startup) {
            if (!std::freopen("/tmp/stearlight-steamvr-native.log", "w", stdout)) _exit(127);
            dup2(STDOUT_FILENO, STDERR_FILENO);
            setenv("STEARLIGHT_NATIVE_STEAMVR_WAIT_FOR_STEAM", "0", 1);
            setenv("STEARLIGHT_DESKTOP_VR_RUNTIME", "1", 1);
            setenv("NODEVICE_SELECT", "1", 1);
            setenv("ENABLE_GAMESCOPE_WSI", "", 1);
            setenv("DISABLE_GAMESCOPE_WSI", "1", 1);
            setenv("VK_ICD_FILENAMES", "/opt/quest/turnip_icd.json", 1);
            execl("/usr/local/bin/stearlight-steamvr-native", "stearlight-steamvr-native", "startup", nullptr);
            _exit(127);
        }
        return true;
    }
    bool startClient() {
        if (!enabled) return true;
        std::fflush(nullptr);
        started = std::chrono::steady_clock::now();
        client = fork();
        if (client < 0) return false;
        if (!client) {
            // Give the desktop handover ownership of the complete launcher,
            // including FEX's helper processes.
            setpgid(0, 0);
            if (!std::freopen("/home/stearlight/.local/share/Steam/logs/steam_output.log", "a", stdout)) _exit(127);
            dup2(STDOUT_FILENO, STDERR_FILENO);
            setenv("VK_ICD_FILENAMES", "/opt/quest/quest_icd.json", 1);
            if (chdir("/opt/steam") != 0) _exit(127);
            execl("/usr/bin/bash", "bash", "/opt/steam/RUNSTEAM.sh", nullptr);
            _exit(127);
        }
        return true;
    }
    void finishClientForRestart() {
        if (client <= 0 || !sendSteamCommand("steam -shutdown\n")) return;
        // Give Steam a chance to save its state before Android replaces the Linux session.
        for (unsigned attempt = 0; attempt < 30 && !stopping; ++attempt) {
            if (waitpid(client, nullptr, WNOHANG) == client) {
                client = -1;
                return;
            }
            usleep(100000);
        }
    }
    bool poll(bool desktopAudioReady = true) {
        if (!enabled) return true;
        bool requested=access("/run/stearlight/quest/desktop-mode.active",F_OK)==0;
        if(requested){
            if(!desktopMode){
                desktopMode=true;
                std::ifstream mode("/run/stearlight/quest/desktop-mode.active");
                std::string kind;std::getline(mode,kind);
                if(kind=="remote")stopClient();
                std::puts("QUEST_DESKTOP_MODE_READY");
            }
            if(desktopAudioReady){FILE* ready=std::fopen("/run/stearlight/quest/desktop-mode.ready","w");if(ready)std::fclose(ready);}
            return true;
        }
        if(desktopMode){
            desktopMode=false;unlink("/run/stearlight/quest/desktop-mode.ready");
            std::puts("QUEST_DESKTOP_MODE_RETURN_TO_STEAM");
            int status;
            if(client>0 && waitpid(client,&status,WNOHANG)==client)client=-1;
            if(client<=0)return startClient();
        }
        int status;
        if (startup > 0 && waitpid(startup, &status, WNOHANG) == startup) startup = -1;
        if (client <= 0 || waitpid(client, &status, WNOHANG) != client) return true;
        client = -1;
        if (std::chrono::steady_clock::now() - started >= std::chrono::seconds(60)) restarts = 0;
        if (WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 42) && restarts++ < 5) {
            std::printf("QUEST_STEAM_CLIENT_RESTART %u\n", restarts);
            std::fflush(stdout);
            if (system("/bin/sh /opt/quest/prepare-steam-client.sh") == 0) return startClient();
        }
        std::fprintf(stderr, "Quest Steam client exited: %d\n", status);
        return false;
    }
};

int main(int argc, char** argv) {
    // OpenVR and the settings presenter can access Xlib from worker threads.
    // This must precede every display connection and service thread.
    if (!XInitThreads()) return 1;
    std::signal(SIGTERM, stop);
    std::signal(SIGINT, stop);
    Session session(argc == 2 && !std::strcmp(argv[1], "--launch-session"));
    LocalVRAudio audio(session.enabled);
    QuestServices services(session.enabled);
    QuestShareStatus share;
    if (!session.startVR()) return 1;
    vr::EVRInitError error = vr::VRInitError_Unknown;
    vr::IVRSystem* system = nullptr;
    for (unsigned attempt = 0; attempt < (session.enabled ? 120u : 1u) && !stopping; ++attempt) {
        system = vr::VR_Init(&error, vr::VRApplication_VRMonitor);
        if (error == vr::VRInitError_None) break;
        usleep(250000);
    }
    if (error != vr::VRInitError_None) {
        std::fprintf(stderr, "Quest runtime monitor: %s\n",
                     vr::VR_GetVRInitErrorAsEnglishDescription(error));
        return 1;
    }
    std::puts("QUEST_RUNTIME_MONITOR_CONNECTED");
    std::fflush(stdout);
    if (!session.startClient()) { vr::VR_Shutdown(); return 1; }
    bool passthroughRequested = false;
    bool passthroughApplied = false;
    const char* passthrough = "/run/stearlight/quest/passthrough.enabled";
    const char* streamRoomView = "/run/stearlight/quest/passthrough.stream-keyed";
    unlink(passthrough);
    unlink(streamRoomView);
    auto* settings = vr::VRSettings();
    const bool rooted = session.enabled && questLoginPower::rooted();
    const bool headsetPower = session.enabled && questLoginPower::available();
    settings->SetBool("dashboard", "expectSteam", true);
    if (session.enabled) {
        settings->SetBool("dashboard", "allowSystemSleep", headsetPower);
        settings->SetBool("dashboard", "allowSystemShutdown", headsetPower);
        settings->SetBool("dashboard", "allowSystemRestart", headsetPower);
    }
    settings->SetBool("stearlight_quest", "passthrough_enabled", false);
    if (access("/run/stearlight/quest/passthrough.supported", F_OK) == 0) {
        settings->SetBool("camera", "enableCamera", true);
        settings->SetInt32("camera", "roomView", 2);
    }
    const char* ready = "/run/stearlight/quest/dashboard.ready";
    const char* bootstrapperReady = "/run/stearlight/quest/bootstrapper.ready";
    unlink(ready);
    unlink(bootstrapperReady);
    bool dashboardRequested = false, dashboardReady = false, steamRequested = false;
    bool standableStartupChecked = false;
    StandableWindow standableWindow;
    bool bootstrapperShown = false;
    bool failed = false, desktopShown = false, desktopWasActive = false, remoteMode = false;
    bool restartRuntime = false;
    constexpr auto desktopGame = "/run/stearlight/quest/desktop-game.request";
    std::string previousCameraStyle;
    std::chrono::steady_clock::time_point cameraPollAt{};
    QuestStandingOrigin standingOrigin;
    while (!stopping) {
        std::ifstream desktopRequest("/run/stearlight/quest/desktop-mode.active");
        std::string desktopKind;std::getline(desktopRequest,desktopKind);
        if(desktopKind=="remote"){
            if(!remoteMode){
                remoteMode=true;standableWindow.close();vr::VR_Shutdown();session.stopVR();
                unlink(ready);unlink(bootstrapperReady);std::puts("QUEST_REMOTE_DESKTOP_VR_RELEASED");
            }
            audio.poll(true);
            if(!session.poll(access("/run/stearlight/quest/local-vr-audio.paused",F_OK)==0)){failed=true;break;}
            usleep(200000);continue;
        }
        if(remoteMode){
            // Valve's bootstrap IPC cannot be reused after this handover.
            // Ask the Android owner to start a fresh Linux session and IPC
            // directory, without adding a permanent supervisor process.
            std::puts("QUEST_REMOTE_DESKTOP_VR_RESTARTING");std::fflush(nullptr);
            return 75;
        }
        audio.poll(!desktopKind.empty());
        share.poll();
        bool desktopAudioReady=desktopKind.empty() || access("/run/stearlight/quest/local-vr-audio.paused",F_OK)==0;
        pid_t previousClient = session.client;
        if (!session.poll(desktopAudioReady) || quest_watch_step() < 0) { failed = true; break; }
        if (dashboardReady && desktopKind.empty() &&
            previousClient > 0 && session.client != previousClient) {
            // Steam's native StartRestart creates a new main overlay. Wait
            // for that texture and bring the new dashboard back into view.
            steamRequested = false;
            dashboardRequested = true;
        }
        vr::VREvent_t event;
        vr::VROverlayHandle_t eventOverlay=vr::k_ulOverlayHandleInvalid;
        while (system->PollNextEventWithPoseAndOverlays(vr::TrackingUniverseStanding,
                &event, sizeof(event), nullptr, &eventOverlay)) {
            if(standableWindow.handleEvent(eventOverlay,event))continue;
            if (event.eventType == vr::VREvent_ProcessConnected) quest_request_loading_boost();
            if (event.eventType == vr::VREvent_CameraSettingsHaveChanged ||
                event.eventType == vr::VREvent_OtherSectionSettingChanged) cameraPollAt = {};
            if (event.eventType == vr::VREvent_StandingZeroPoseReset ||
                event.eventType == vr::VREvent_ChaperoneUniverseHasChanged ||
                event.eventType == vr::VREvent_ChaperoneRoomSetupCommitted)
                standingOrigin.update(system);
            if (event.eventType == vr::VREvent_Quit) {
                system->AcknowledgeQuit_Exiting();
                // Frame's Restart SteamVR button calls QuitAllVR and expects
                // the OS supervisor to bring the VR stack back.
                restartRuntime = rooted && dashboardReady && desktopKind.empty();
                if (!restartRuntime) stopping = 1;
                break;
            }
        }
        if (stopping || restartRuntime) break;
        // Settings events retain the existing 200 ms response to camera/UI
        // changes. A one-second fallback also covers clients without events.
        auto now = std::chrono::steady_clock::now();
        if (now >= cameraPollAt) {
            cameraPollAt = now + std::chrono::seconds(1);
            if (desktopKind.empty() && !desktopWasActive && steamRequested) {
                std::ifstream launch(desktopGame);
                std::string id;
                if (std::getline(launch, id)) {
                    if (id.empty() || id.size() > 10 || id.find_first_not_of("0123456789") != std::string::npos ||
                        sendSteamCommand("steam -applaunch " + id + "\n"))
                        unlink(desktopGame);
                }
            }
            standingOrigin.update(system);
            vr::EVRSettingsError settingError;
            bool keyed = settings->GetBool("stearlight_quest", "streamed_chroma_key", &settingError);
            if (keyed && settingError == vr::VRSettingsError_None) {
                if (access(streamRoomView, F_OK) != 0)
                    if (FILE* marker = std::fopen(streamRoomView, "w")) std::fclose(marker);
            } else {
                unlink(streamRoomView);
            }
            auto cameraValue=[&](const char* name,float fallback){vr::EVRSettingsError error;float value=settings->GetFloat("camera",name,&error);return error==vr::VRSettingsError_None?value:fallback;};
            auto cameraInteger=[&](const char* name,int fallback){vr::EVRSettingsError error;int value=settings->GetInt32("camera",name,&error);return error==vr::VRSettingsError_None?value:fallback;};
            std::ostringstream cameraStyle;
            cameraStyle<<1<<' '<<cameraInteger("roomViewStyle",0)<<' '<<cameraValue("monochromeTintHue",.67f)<<' '
                       <<cameraInteger("cameraBoundsColorGammaR",0)/255.f<<' '<<cameraInteger("cameraBoundsColorGammaG",255)/255.f<<' '
                       <<cameraInteger("cameraBoundsColorGammaB",255)/255.f<<' '<<cameraInteger("cameraBoundsColorGammaA",153)/255.f<<' '
                       <<cameraInteger("cameraBoundsStrength",78)/100.f;
            if(cameraStyle.str()!=previousCameraStyle){
                const char* next="/run/stearlight/quest/passthrough-style.tsv.next";
                std::ofstream file(next);file<<cameraStyle.str()<<'\n';file.close();
                if(file&&rename(next,"/run/stearlight/quest/passthrough-style.tsv")==0)previousCameraStyle=cameraStyle.str();
            }
            bool requested = settings->GetBool("stearlight_quest", "passthrough_enabled", &settingError);
            if (settingError == vr::VRSettingsError_None && requested != passthroughRequested) {
                passthroughRequested = requested;
                std::printf("QUEST_NATIVE_ROOMVIEW_REQUESTED %d\n", requested);
                std::fflush(stdout);
            }
        }
        vr::VROverlayHandle_t overlay;
        auto* overlays = vr::VROverlay();
        vr::VROverlayHandle_t bootstrapper;
        bool nativeStartup = !dashboardReady && overlays &&
            overlays->FindOverlay("valve.steam.gamepadui.bootstrapper", &bootstrapper) == vr::VROverlayError_None;
        if (nativeStartup && !bootstrapperShown) {
            overlays->ShowDashboard("valve.steam.gamepadui.bootstrapper");
            bootstrapperShown = true;
            dashboardRequested = true;
        }
        // Show Valve's real startup surface over the room. This temporary
        // camera request does not change the user's room-view preference.
        bool cameraRequested = (passthroughRequested || nativeStartup) &&
            access("/run/stearlight/quest/passthrough.supported", F_OK) == 0;
        if (cameraRequested != passthroughApplied) {
            if (cameraRequested) {
                if (FILE* marker = std::fopen(passthrough, "w")) std::fclose(marker);
            } else unlink(passthrough);
            passthroughApplied = cameraRequested;
        }
        uint32_t startupWidth = 0, startupHeight = 0;
        vr::VROverlayHandle_t startupSystem;
        if (nativeStartup && access("/run/stearlight/quest/passthrough.composition-ready", F_OK) == 0 &&
            overlays->FindOverlay("system.systemui", &startupSystem) == vr::VROverlayError_None &&
            overlays->GetOverlayTextureSize(startupSystem, &startupWidth, &startupHeight) == vr::VROverlayError_None &&
            startupWidth && startupHeight) {
            if (access(bootstrapperReady, F_OK) != 0) {
                if (FILE* marker = std::fopen(bootstrapperReady, "w")) std::fclose(marker);
                std::puts("QUEST_NATIVE_BOOTSTRAPPER_READY");
            }
        } else unlink(bootstrapperReady);
        bool desktopMode = access("/run/stearlight/quest/desktop-mode.active", F_OK) == 0;
        if (!desktopMode && desktopWasActive) { desktopShown = false; steamRequested = false; }
        desktopWasActive = desktopMode;
        const char* desktopFocus = "/run/stearlight/quest/desktop-focus.request";
        if (desktopMode && (!desktopShown || access(desktopFocus, F_OK) == 0) && overlays) {
            vr::VROverlayHandle_t desktop;
            // Gamescope's master dashboard overlay owns connector surfaces;
            // the master itself need not have a texture size.
            if (overlays->FindOverlay("stearlight.desktop.app.2000000000", &desktop) == vr::VROverlayError_None) {
                overlays->SetOverlayName(desktop, "Desktop");
                overlays->ShowDashboard("stearlight.desktop.app.2000000000");
                desktopShown = true;
                unlink(desktopFocus);
            }
        }
        vr::VROverlayHandle_t steamOverlay;
        bool steamAvailable = false;
        // Texture readiness is a startup/desktop-return check. Repeating its
        // OpenVR calls throughout gameplay needlessly allocates IPC messages.
        bool needSteamTexture = !dashboardReady || (!desktopMode && !steamRequested && dashboardRequested);
        if (needSteamTexture && overlays && overlays->FindOverlay("valve.steam.gamepadui.main", &steamOverlay) == vr::VROverlayError_None) {
            uint32_t width = 0, height = 0;
            bool hasTexture = overlays->GetOverlayTextureSize(steamOverlay, &width, &height) == vr::VROverlayError_None && width && height;
            if (!desktopMode && !steamRequested && dashboardRequested && hasTexture) {
                overlays->ShowDashboard("valve.steam.gamepadui.main");
                steamRequested = true;
                std::puts("QUEST_NATIVE_STEAM_DASHBOARD_REQUESTED");
                std::fflush(stdout);
            }
            vr::VROverlayHandle_t bar;
            uint32_t barWidth = 0, barHeight = 0;
            steamAvailable = !dashboardReady && hasTexture &&
                overlays->FindOverlay("valve.steam.gamepadui.bar", &bar) == vr::VROverlayError_None &&
                overlays->GetOverlayTextureSize(bar, &barWidth, &barHeight) == vr::VROverlayError_None &&
                barWidth && barHeight;
        }
        if (!dashboardReady && overlays && overlays->FindOverlay("system.systemui", &overlay) == vr::VROverlayError_None) {
            if (!dashboardRequested) {
                overlays->ShowDashboard("");
                dashboardRequested = true;
                std::puts("QUEST_NATIVE_DASHBOARD_REQUESTED");
                std::fflush(stdout);
            }
            uint32_t width = 0, height = 0;
            // Frame embeds the Steam textures in its scene graph. Their direct
            // overlay visibility can be false while the panels are rendered.
            // Readiness tracks available textures so hiding the dashboard
            // during startup cannot leave Android's loading loop on top.
            if (!dashboardReady && steamAvailable &&
                overlays->GetOverlayTextureSize(overlay, &width, &height) == vr::VROverlayError_None && width && height) {
                if (FILE* marker = std::fopen(ready, "w")) {
                    std::fclose(marker);
                    dashboardReady = true;
                    // Confirm only after the compositor and both Steam
                    // panels have textures, so failed updates can recover.
                    const char* activated = "/home/stearlight/.cache/stearlight/os-update/activated.json";
                    const char* installed = "/home/stearlight/.cache/stearlight/os-update/installed.json";
                    if (access(activated, F_OK) == 0 && rename(activated, installed) != 0)
                        std::perror("Quest OS update confirmation");
                    std::printf("QUEST_NATIVE_DASHBOARD_TEXTURE %ux%u\n", width, height);
                    std::fflush(stdout);
                }
            }
        }
        // Frame starts Steam after vrserver. Its initial overlay autolaunch
        // can time out before Steam accepts application requests. Retry once
        // after dashboard readiness, preserving the native startup preference.
        if (dashboardReady && !standableStartupChecked) {
            standableStartupChecked = true;
            constexpr auto key = "steam.overlay.2370570";
            auto* apps = vr::VRApplications();
            if (access("/opt/quest/standable/driver_standable.so", F_OK) == 0 && apps &&
                apps->IsApplicationInstalled(key) && apps->GetApplicationAutoLaunch(key) &&
                !apps->GetApplicationProcessId(key) && !apps->GetApplicationProcessId("steam.app.2370570")) {
                // Preserve Steam's overlay launch type. rungameid marks this
                // utility as a VR game and changes Frame's dock context.
                bool sent = sendSteamCommand("steam steam://launch/2370570/openvroverlay\n");
                std::printf("QUEST_STANDABLE_STARTUP_PIPE %s\n", sent ? "sent" : "unavailable");
                std::fflush(stdout);
            }
        }
        if(dashboardReady && access("/opt/quest/standable/driver_standable.so",F_OK)==0) {
            standableWindow.poll();
            std::fflush(stdout);
        }
        // Readiness belongs to this VR session, not a browser page. Valve
        // recreates overlays during navigation and handles client errors in
        // its own dashboard. Re-requesting Home here interrupts navigation;
        // removing readiness would also replay Android's startup animation.
        usleep(200000);
    }
    standableWindow.close();
    vr::VR_Shutdown();
    unlink(passthrough);
    unlink(streamRoomView);
    unlink(bootstrapperReady);
    unlink(ready);
    if (restartRuntime) {
        session.finishClientForRestart();
        return 75;
    }
    return failed ? 1 : 0;
}
