#include <android_native_app_glue.h>
#include <android/log.h>
#include <android/bitmap.h>
#define XR_USE_TIMESPEC
#include <openxr/openxr.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <openxr/openxr_platform.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>
#include <algorithm>
#include <iterator>
#include <cmath>
#include <stdexcept>
#include <ctime>
#include <chrono>
#include <fstream>
#include "quest_bridge.h"
#include "quest_motion.h"
#include "play_space.h"
#include "gpu_bridge.h"
#include "video_bridge.h"
#include "passthrough.h"
#include "loading_boost.h"
#include "hand_tracking.h"
#include "multimodal.h"
#include "device_profile.h"
#include <sys/system_properties.h>
#include "hand_render.h"
#include "android_gamepad.h"
#include "fixed_foveation.h"
#include "angular_foveation.h"

#define LOG(...) __android_log_print(ANDROID_LOG_INFO,"StearlightXR",__VA_ARGS__)
static void check(XrResult result,const char* name){if(XR_FAILED(result)){LOG("%s failed: %d",name,result);throw std::runtime_error(name);}}
#define XR(call) check((call),#call)
template<class T> static T function(XrInstance instance,const char* name){PFN_xrVoidFunction p=nullptr;XR(xrGetInstanceProcAddr(instance,name,&p));return reinterpret_cast<T>(p);}
static XrPosef identity(){XrPosef p{};p.orientation.w=1;return p;}
static QuestPose pose(XrPosef p,XrSpaceLocationFlags flags){return {{p.position.x,p.position.y,p.position.z},{p.orientation.x,p.orientation.y,p.orientation.z,p.orientation.w},static_cast<uint32_t>(flags)};}

struct Eye {
 XrSwapchain chain=XR_NULL_HANDLE;uint32_t width=0,height=0;
 std::vector<XrSwapchainImageOpenGLESKHR> images;
};
struct Runtime {
 android_app* app=nullptr;std::string directory;
 EGLDisplay display=EGL_NO_DISPLAY;EGLConfig config=nullptr;EGLContext context=EGL_NO_CONTEXT;EGLSurface surface=EGL_NO_SURFACE;
 XrInstance instance=XR_NULL_HANDLE;XrSystemId system=XR_NULL_SYSTEM_ID;XrSession session=XR_NULL_HANDLE;
 XrSpace stage=XR_NULL_HANDLE,head=XR_NULL_HANDLE,grip[2]{},aim[2]{};
 XrActionSet actions=XR_NULL_HANDLE;XrAction gripAction=XR_NULL_HANDLE,aimAction=XR_NULL_HANDLE,triggerAction=XR_NULL_HANDLE,squeezeAction=XR_NULL_HANDLE,stickAction=XR_NULL_HANDLE;
 XrAction buttonActions[6]{};XrAction touchAction=XR_NULL_HANDLE,hapticAction=XR_NULL_HANDLE,selectAction=XR_NULL_HANDLE;
 XrPath hands[2]{};Eye eyes[2],statusEye;XrTime statusUpdated=0;bool running=false,visible=false,focused=false;
 FixedFoveation foveation;
 QuestTracking* tracking=nullptr;QuestMotion* motion=nullptr;QuestMotion* controllerMotion=nullptr;GLuint framebuffer=0;GpuBridge gpu;VideoBridge video;
 XrView frameViews[2]={{XR_TYPE_VIEW},{XR_TYPE_VIEW}};bool haveFrameViews=false;
 bool eyesDirty=true,lastLoading=true,lastPassthrough=false,lastInset=false,angularFoveation=false;
 bool haveStage=false,playSpacePublished=false;
 std::chrono::steady_clock::time_point eyeReport{};double eyeMs=0;unsigned eyeFrames=0;
 PFN_xrConvertTimeToTimespecTimeKHR timeToMonotonic=nullptr;
 PFN_xrGetDisplayRefreshRateFB getRate=nullptr;PFN_xrRequestDisplayRefreshRateFB requestRate=nullptr;
 PFN_xrPerfSettingsSetPerformanceLevelEXT setPerformance=nullptr;
 LoadingBoost loadingBoost;
 bool cpuBoosted=false;
 bool powersave=false;
 XrPerfSettingsLevelEXT cpuLevel=XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
 XrPerfSettingsLevelEXT gpuLevel=XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
 double profilePollAt=0;
 bool timingGraph=false,foveationStatusDirty=true;
 int focusDensity=0;
 timespec timingSettingsStamp{};
 bool cpuThermalLimited=false;
 double boostPollAt=0,boostRetryAt=0;
 timespec boostStamp[2]{};uint32_t boostMenu=0;
 float requestedRate=72;
 bool bootFinished=false;
 int hapticSocket=-1;
 Passthrough camera;
 HandTracking handTracking;HandRender handRender;Multimodal multimodal;
 bool simultaneousExtension=false,detachedExtension=false,handInteractionSupported=false,proControllers[2]{};
 XrPath controllerPaths[4]{};XrSpace detachedGrip[2]{},detachedAim[2]{};
 AndroidGamepad physicalGamepad;
 bool controllerProfile[2]{true,true},plusProfile[2]{},lastHands=false;XrPath touchProfile=XR_NULL_PATH,touchPlusProfile=XR_NULL_PATH,touchProProfile=XR_NULL_PATH;
 quest::Headset device=quest::Headset::Unknown;bool touchPlusSupported=false,touchProSupported=false;
 bool has(const std::vector<XrExtensionProperties>& e,const char* name){for(const auto& p:e)if(!strcmp(p.extensionName,name))return true;return false;}
 void updateTimingGraph(){
  const std::string path=directory+"/../rootfs/opt/steam/config/steamvr.vrsettings";
  struct stat settings{};
  if(stat(path.c_str(),&settings)||
     (settings.st_mtim.tv_sec==timingSettingsStamp.tv_sec&&
      settings.st_mtim.tv_nsec==timingSettingsStamp.tv_nsec))return;
  std::ifstream input(path);
  if(!input)return;
  timingSettingsStamp=settings.st_mtim;
  const std::string data{std::istreambuf_iterator<char>(input),{}};
  const size_t key=data.find("\"perfGraphInHMD\"");
  const size_t colon=key==std::string::npos?key:data.find(':',key);
  const size_t value=colon==std::string::npos?colon:data.find_first_not_of(" \t\r\n",colon+1);
  const bool active=value!=std::string::npos&&data.compare(value,4,"true")==0;
  if(active!=timingGraph){
   timingGraph=active;
   foveationStatusDirty=true;
   eyesDirty=true;
   LOG("SteamVR timing graph source resolution: %s",active?"enabled":"disabled");
  }
 }
 void publishFoveationStatus(bool active){
  const std::string path=directory+"/foveation.status";
  const std::string temporary=path+".next";
  FILE* output=fopen(temporary.c_str(),"w");
  if(!output)return;
  const int written=active?fprintf(output,"angular %d %d %d %d\n",focusDensity,
                   quest::focusDegrees,quest::focusPixels,timingGraph):fputs("inactive\n",output);
  const int closed=fclose(output);
  if(written>=0&&closed==0&&rename(temporary.c_str(),path.c_str())==0)foveationStatusDirty=false;
 }
 XrPath path(const char* s){XrPath p;XR(xrStringToPath(instance,s,&p));return p;}
 void egl(){
  display=eglGetDisplay(EGL_DEFAULT_DISPLAY);if(!eglInitialize(display,nullptr,nullptr))throw std::runtime_error("eglInitialize");
  const EGLint attributes[]={EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};EGLint count=0;
  if(!eglChooseConfig(display,attributes,&config,1,&count)||!count)throw std::runtime_error("eglChooseConfig");
  const EGLint contextAttributes[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE},surfaceAttributes[]={EGL_WIDTH,16,EGL_HEIGHT,16,EGL_NONE};
  context=eglCreateContext(display,config,EGL_NO_CONTEXT,contextAttributes);surface=eglCreatePbufferSurface(display,config,surfaceAttributes);
  if(!eglMakeCurrent(display,surface,surface,context))throw std::runtime_error("eglMakeCurrent");
  LOG("Android GLES renderer: %s",glGetString(GL_RENDERER));
 }
 bool supportsScaledBinFoveation(){
  GLint count=0;
  glGetIntegerv(GL_NUM_EXTENSIONS,&count);
  for(GLint i=0;i<count;i++){
   const auto* name=reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS,i));
   if(name&&!strcmp(name,"GL_QCOM_texture_foveated"))return true;
  }
  return false;
 }
 void initialize(android_app* value){
  app=value;JNIEnv* env;app->activity->vm->AttachCurrentThread(&env,nullptr);
  jclass activityClass=env->GetObjectClass(app->activity->clazz);jmethodID getDirectory=env->GetMethodID(activityClass,"getStateDirectory","()Ljava/lang/String;");
  auto str=static_cast<jstring>(env->CallObjectMethod(app->activity->clazz,getDirectory));const char* chars=env->GetStringUTFChars(str,nullptr);directory=chars;env->ReleaseStringUTFChars(str,chars);env->DeleteLocalRef(str);env->DeleteLocalRef(activityClass);
  unlink((directory+"/bootstrapper.ready").c_str());
  physicalGamepad.initialize(env,directory);
  app->userData=this;app->onInputEvent=[](android_app* app,AInputEvent* event)->int32_t{return static_cast<Runtime*>(app->userData)->physicalGamepad.handle(event);};
  int fd=open((directory+"/tracking").c_str(),O_CREAT|O_RDWR|O_CLOEXEC,0600);if(fd<0||ftruncate(fd,sizeof(QuestTracking)))throw std::runtime_error("tracking file");
  tracking=static_cast<QuestTracking*>(mmap(nullptr,sizeof(QuestTracking),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0));close(fd);if(tracking==MAP_FAILED)throw std::runtime_error("tracking mmap");
  unlink((directory+"/dashboard.ready").c_str());
  unlink((directory+"/play-space.vrchap").c_str());
  memset(tracking,0,sizeof(*tracking));tracking->magic=QUEST_BRIDGE_MAGIC;tracking->version=QUEST_BRIDGE_VERSION;for(float& b:tracking->battery)b=-1;
  int motionFd=open((directory+"/tracking-motion").c_str(),O_CREAT|O_RDWR|O_CLOEXEC,0600);
  if(motionFd>=0){
   if(!ftruncate(motionFd,sizeof(QuestMotion))){
    void* mapping=mmap(nullptr,sizeof(QuestMotion),PROT_READ|PROT_WRITE,MAP_SHARED,motionFd,0);
    if(mapping!=MAP_FAILED){motion=static_cast<QuestMotion*>(mapping);memset(motion,0,sizeof(*motion));motion->magic=QUEST_MOTION_MAGIC;motion->version=QUEST_MOTION_VERSION;}
   }close(motionFd);
  }
  if(!motion)LOG("Headset velocity bridge unavailable");
  int controllersFd=open((directory+"/controller-motion").c_str(),O_CREAT|O_RDWR|O_CLOEXEC,0600);
  constexpr size_t controllerBytes=sizeof(QuestMotion)*QUEST_CONTROLLER_MOTION_COUNT;
  if(controllersFd>=0){
   if(!ftruncate(controllersFd,controllerBytes)){
    void* mapping=mmap(nullptr,controllerBytes,PROT_READ|PROT_WRITE,MAP_SHARED,controllersFd,0);
    if(mapping!=MAP_FAILED){controllerMotion=static_cast<QuestMotion*>(mapping);memset(controllerMotion,0,controllerBytes);for(unsigned i=0;i<QUEST_CONTROLLER_MOTION_COUNT;i++){controllerMotion[i].magic=QUEST_MOTION_MAGIC;controllerMotion[i].version=QUEST_MOTION_VERSION;}}
   }close(controllersFd);
  }
  if(!controllerMotion)LOG("Controller velocity bridge unavailable");
  auto loader=function<PFN_xrInitializeLoaderKHR>(XR_NULL_HANDLE,"xrInitializeLoaderKHR");XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};loaderInfo.applicationVM=app->activity->vm;loaderInfo.applicationContext=app->activity->clazz;XR(loader(reinterpret_cast<XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)));
  uint32_t n=0;XR(xrEnumerateInstanceExtensionProperties(nullptr,0,&n,nullptr));std::vector<XrExtensionProperties> extensions(n,{XR_TYPE_EXTENSION_PROPERTIES});XR(xrEnumerateInstanceExtensionProperties(nullptr,n,&n,extensions.data()));
  std::vector<const char*> enabled={XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME};
  const bool useFoveation=access((directory+"/foveation.disabled").c_str(),F_OK)!=0;
  bool fixedFoveation=useFoveation &&
   std::all_of(std::begin(FixedFoveation::extensions),std::end(FixedFoveation::extensions),
               [&](const char* name){return has(extensions,name);});
  if(fixedFoveation)
   enabled.insert(enabled.end(),std::begin(FixedFoveation::extensions),std::end(FixedFoveation::extensions));
  for(const auto& extension:extensions)LOG("OpenXR extension %s",extension.extensionName);
  simultaneousExtension=has(extensions,"XR_META_simultaneous_hands_and_controllers");
  detachedExtension=simultaneousExtension&&has(extensions,"XR_META_detached_controllers");
  if(simultaneousExtension)enabled.push_back("XR_META_simultaneous_hands_and_controllers");
  if(detachedExtension)enabled.push_back("XR_META_detached_controllers");
  touchPlusSupported=has(extensions,XR_META_TOUCH_CONTROLLER_PLUS_EXTENSION_NAME);
  if(touchPlusSupported)enabled.push_back(XR_META_TOUCH_CONTROLLER_PLUS_EXTENSION_NAME);
  touchProSupported=has(extensions,"XR_FB_touch_controller_pro");if(touchProSupported)enabled.push_back("XR_FB_touch_controller_pro");
  bool handSupport=has(extensions,XR_EXT_HAND_TRACKING_EXTENSION_NAME)&&has(extensions,XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME);
  bool handMesh=handSupport&&has(extensions,XR_FB_HAND_TRACKING_MESH_EXTENSION_NAME);
  handInteractionSupported=handSupport&&has(extensions,"XR_EXT_hand_interaction");
  if(handInteractionSupported)enabled.push_back("XR_EXT_hand_interaction");
  if(handSupport){enabled.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);enabled.push_back(XR_FB_HAND_TRACKING_AIM_EXTENSION_NAME);if(handMesh)enabled.push_back(XR_FB_HAND_TRACKING_MESH_EXTENSION_NAME);}
  for(const char* name:{XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME,XR_FB_PASSTHROUGH_EXTENSION_NAME,XR_FB_RENDER_MODEL_EXTENSION_NAME,XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME,XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME,XR_FB_COLOR_SPACE_EXTENSION_NAME})if(has(extensions,name))enabled.push_back(name);
  XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};androidInfo.applicationVM=app->activity->vm;androidInfo.applicationActivity=app->activity->clazz;
  XrInstanceCreateInfo create{XR_TYPE_INSTANCE_CREATE_INFO};create.next=&androidInfo;strcpy(create.applicationInfo.applicationName,"Stearlight OS");create.applicationInfo.applicationVersion=2;strcpy(create.applicationInfo.engineName,"Stearlight Quest bridge");create.applicationInfo.apiVersion=XR_CURRENT_API_VERSION;create.enabledExtensionCount=enabled.size();create.enabledExtensionNames=enabled.data();XR(xrCreateInstance(&create,&instance));
  XrInstanceProperties properties{XR_TYPE_INSTANCE_PROPERTIES};XR(xrGetInstanceProperties(instance,&properties));LOG("OpenXR runtime %s",properties.runtimeName);
  if(has(extensions,XR_KHR_CONVERT_TIMESPEC_TIME_EXTENSION_NAME))timeToMonotonic=function<PFN_xrConvertTimeToTimespecTimeKHR>(instance,"xrConvertTimeToTimespecTimeKHR");
  XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};systemInfo.formFactor=XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;XR(xrGetSystem(instance,&systemInfo,&system));
  XrSystemProperties headset{XR_TYPE_SYSTEM_PROPERTIES};XR(xrGetSystemProperties(instance,system,&headset));
  device=quest::headsetFromName(headset.systemName);
  char androidModel[PROP_VALUE_MAX]{};__system_property_get("ro.product.model",androidModel);
  if(device==quest::Headset::Unknown)device=quest::headsetFromName(androidModel);
  auto profile=directory+"/headset-profile",next=profile+".next";
  {std::ofstream output(next);output<<1<<' '<<quest::headsetId(device)<<'\n';output.close();if(!output||rename(next.c_str(),profile.c_str()))throw std::runtime_error("Headset profile publication");}
  LOG("Headset %s; runtime %s; Android %s",quest::headsetId(device),headset.systemName,androidModel);
  egl();auto requirements=function<PFN_xrGetOpenGLESGraphicsRequirementsKHR>(instance,"xrGetOpenGLESGraphicsRequirementsKHR");XrGraphicsRequirementsOpenGLESKHR graphicsRequirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};XR(requirements(instance,system,&graphicsRequirements));
  XrGraphicsBindingOpenGLESAndroidKHR binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};binding.display=display;binding.config=config;binding.context=context;
  XrSessionCreateInfo sessionInfo{XR_TYPE_SESSION_CREATE_INFO};sessionInfo.next=&binding;sessionInfo.systemId=system;XR(xrCreateSession(instance,&sessionInfo,&session));
  if(has(extensions,XR_FB_COLOR_SPACE_EXTENSION_NAME)){
   auto enumerate=function<PFN_xrEnumerateColorSpacesFB>(instance,"xrEnumerateColorSpacesFB");auto setColor=function<PFN_xrSetColorSpaceFB>(instance,"xrSetColorSpaceFB");uint32_t count=0;XR(enumerate(session,0,&count,nullptr));std::vector<XrColorSpaceFB> spaces(count);XR(enumerate(session,count,&count,spaces.data()));if(std::find(spaces.begin(),spaces.end(),XR_COLOR_SPACE_REC709_FB)!=spaces.end()){XR(setColor(session,XR_COLOR_SPACE_REC709_FB));LOG("OpenXR color space REC709");}
  }
  if(has(extensions,XR_EXT_PERFORMANCE_SETTINGS_EXTENSION_NAME))setPerformance=function<PFN_xrPerfSettingsSetPerformanceLevelEXT>(instance,"xrPerfSettingsSetPerformanceLevelEXT");
  hapticSocket=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
  sockaddr_un hapticAddress{};hapticAddress.sun_family=AF_UNIX;auto hapticPath=directory+"/haptics.sock";
  if(hapticSocket<0||hapticPath.size()>=sizeof(hapticAddress.sun_path))throw std::runtime_error("Quest haptic socket");
  strcpy(hapticAddress.sun_path,hapticPath.c_str());unlink(hapticPath.c_str());
  if(bind(hapticSocket,reinterpret_cast<sockaddr*>(&hapticAddress),sizeof(hapticAddress)))throw std::runtime_error("Quest haptic bind");
  chmod(hapticPath.c_str(),0600);
  uint32_t spacesCount=0;XR(xrEnumerateReferenceSpaces(session,0,&spacesCount,nullptr));std::vector<XrReferenceSpaceType> spaces(spacesCount);XR(xrEnumerateReferenceSpaces(session,spacesCount,&spacesCount,spaces.data()));
  haveStage=std::find(spaces.begin(),spaces.end(),XR_REFERENCE_SPACE_TYPE_STAGE)!=spaces.end();
  XrReferenceSpaceCreateInfo reference{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};reference.poseInReferenceSpace=identity();reference.referenceSpaceType=haveStage?XR_REFERENCE_SPACE_TYPE_STAGE:XR_REFERENCE_SPACE_TYPE_LOCAL;XR(xrCreateReferenceSpace(session,&reference,&stage));reference.referenceSpaceType=XR_REFERENCE_SPACE_TYPE_VIEW;XR(xrCreateReferenceSpace(session,&reference,&head));
  actionsSetup();
  handTracking.initialize(instance,system,session,handSupport,handMesh,directory);handRender.initialize(handTracking);
  multimodal.initialize(instance,system,session,directory,simultaneousExtension&&timeToMonotonic,detachedExtension,handTracking.available());
  multimodal.controllerCompatibility(device!=quest::Headset::Quest2);
  uint32_t viewsCount=0;XR(xrEnumerateViewConfigurationViews(instance,system,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,0,&viewsCount,nullptr));if(viewsCount!=2)throw std::runtime_error("Expected stereo view configuration");
  std::vector<XrViewConfigurationView> views(viewsCount,{XR_TYPE_VIEW_CONFIGURATION_VIEW});XR(xrEnumerateViewConfigurationViews(instance,system,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,viewsCount,&viewsCount,views.data()));
  uint32_t formatCount;XR(xrEnumerateSwapchainFormats(session,0,&formatCount,nullptr));std::vector<int64_t> formats(formatCount);XR(xrEnumerateSwapchainFormats(session,formatCount,&formatCount,formats.data()));int64_t format=GL_SRGB8_ALPHA8;if(std::find(formats.begin(),formats.end(),format)==formats.end())format=GL_RGBA8;
  XrSwapchainCreateInfo eyeSwaps[2]={{XR_TYPE_SWAPCHAIN_CREATE_INFO},{XR_TYPE_SWAPCHAIN_CREATE_INFO}};
  for(int i=0;i<2;i++){
   // Preserve each headset's display detail, within the runtime's limits.
   auto size=quest::eyeSize(device,views[i].recommendedImageRectWidth,views[i].recommendedImageRectHeight,views[i].maxImageRectWidth,views[i].maxImageRectHeight);
   Eye& eye=eyes[i];eye.width=size.width;eye.height=size.height;
   LOG("Eye %d requested %ux%u; recommended %ux%u; maximum %ux%u",i,eye.width,eye.height,views[i].recommendedImageRectWidth,views[i].recommendedImageRectHeight,views[i].maxImageRectWidth,views[i].maxImageRectHeight);
   auto& swap=eyeSwaps[i];
   swap.usageFlags=XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT|XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
   swap.format=format;swap.sampleCount=1;swap.width=eye.width;swap.height=eye.height;
   swap.faceCount=swap.arraySize=swap.mipCount=1;
  }
  angularFoveation=useFoveation&&
   std::all_of(std::begin(eyes),std::end(eyes),[](const Eye& eye){
    return eye.width>=quest::focusPixels&&eye.height>=quest::focusPixels;
   });
  if(fixedFoveation&&!angularFoveation&&supportsScaledBinFoveation()){
   XrResult result=foveation.initialize(instance,session);
   for(int i=0;i<2&&XR_SUCCEEDED(result);i++)
    result=foveation.createEye(session,eyeSwaps[i],eyes[i].chain);
   if(XR_FAILED(result)){
    LOG("Fixed foveation unavailable: %d; using standard stereo swapchains",result);
    for(auto& eye:eyes)if(eye.chain){xrDestroySwapchain(eye.chain);eye.chain=XR_NULL_HANDLE;}
    foveation.shutdown();
   }else LOG("Fixed foveation active on both OpenXR eyes (high)");
  }
  for(int i=0;i<2;i++){
   auto& eye=eyes[i];
   if(!eye.chain)XR(xrCreateSwapchain(session,&eyeSwaps[i],&eye.chain));
   uint32_t count=0;
   XR(xrEnumerateSwapchainImages(eye.chain,0,&count,nullptr));
   eye.images.resize(count,{XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});
   XR(xrEnumerateSwapchainImages(eye.chain,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(eye.images.data())));
  }
  tracking->width=eyes[0].width;tracking->height=eyes[0].height;glGenFramebuffers(1,&framebuffer);
  XrSwapchainCreateInfo statusSwap{XR_TYPE_SWAPCHAIN_CREATE_INFO};statusSwap.usageFlags=XR_SWAPCHAIN_USAGE_SAMPLED_BIT|XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;statusSwap.format=GL_SRGB8_ALPHA8;statusSwap.sampleCount=1;statusSwap.width=450;statusSwap.height=450;statusSwap.faceCount=statusSwap.arraySize=statusSwap.mipCount=1;XR(xrCreateSwapchain(session,&statusSwap,&statusEye.chain));uint32_t statusCount=0;XR(xrEnumerateSwapchainImages(statusEye.chain,0,&statusCount,nullptr));statusEye.images.resize(statusCount,{XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_ES_KHR});XR(xrEnumerateSwapchainImages(statusEye.chain,statusCount,&statusCount,reinterpret_cast<XrSwapchainImageBaseHeader*>(statusEye.images.data())));
  gpu.initialize(display,directory,eyes[0].width*2,eyes[0].height);
  if(angularFoveation)
   angularFoveation=gpu.initializeFoveation(eyes[0].width,eyes[0].height,quest::focusPixels,format);
  video.initialize(directory);
  if(has(extensions,XR_FB_DISPLAY_REFRESH_RATE_EXTENSION_NAME)){
   getRate=function<PFN_xrGetDisplayRefreshRateFB>(instance,"xrGetDisplayRefreshRateFB");requestRate=function<PFN_xrRequestDisplayRefreshRateFB>(instance,"xrRequestDisplayRefreshRateFB");auto enumerate=function<PFN_xrEnumerateDisplayRefreshRatesFB>(instance,"xrEnumerateDisplayRefreshRatesFB");uint32_t count=0;XR(enumerate(session,0,&count,nullptr));std::vector<float> rates(count);XR(enumerate(session,count,&count,rates.data()));for(float rate:rates)LOG("Supported display refresh %.0f Hz",rate);XR(getRate(session,&tracking->refresh_hz));if(std::find(rates.begin(),rates.end(),requestedRate)==rates.end())requestedRate=tracking->refresh_hz;XR(requestRate(session,requestedRate));LOG("Current display refresh %.0f Hz; requested %.0f Hz",tracking->refresh_hz,requestedRate);
  }
  bool passthroughCapabilities2=false;for(const auto& e:extensions)if(!strcmp(e.extensionName,XR_FB_PASSTHROUGH_EXTENSION_NAME))passthroughCapabilities2=e.extensionVersion>=3;
  camera.initialize(instance,system,session,directory,has(extensions,XR_FB_PASSTHROUGH_EXTENSION_NAME),passthroughCapabilities2);
  if(has(extensions,XR_FB_RENDER_MODEL_EXTENSION_NAME))saveModels();
  LOG("OPENXR_READY");
 }
 XrAction action(const char* name,XrActionType type,bool sub=true){XrActionCreateInfo create{XR_TYPE_ACTION_CREATE_INFO};strncpy(create.actionName,name,sizeof(create.actionName)-1);strncpy(create.localizedActionName,name,sizeof(create.localizedActionName)-1);create.actionType=type;if(sub){create.countSubactionPaths=detachedExtension?4:2;create.subactionPaths=controllerPaths;}XrAction a;XR(xrCreateAction(actions,&create,&a));return a;}
 void actionsSetup(){
  touchProfile=path("/interaction_profiles/oculus/touch_controller");
  hands[0]=path("/user/hand/left");hands[1]=path("/user/hand/right");controllerPaths[0]=hands[0];controllerPaths[1]=hands[1];
  if(detachedExtension){controllerPaths[2]=path("/user/detached_controller_meta/left");controllerPaths[3]=path("/user/detached_controller_meta/right");}
  XrActionSetCreateInfo create{XR_TYPE_ACTION_SET_CREATE_INFO};strcpy(create.actionSetName,"quest");strcpy(create.localizedActionSetName,"Quest controllers");XR(xrCreateActionSet(instance,&create,&actions));
  gripAction=action("grip_pose",XR_ACTION_TYPE_POSE_INPUT);aimAction=action("aim_pose",XR_ACTION_TYPE_POSE_INPUT);triggerAction=action("trigger",XR_ACTION_TYPE_FLOAT_INPUT);squeezeAction=action("squeeze",XR_ACTION_TYPE_FLOAT_INPUT);stickAction=action("thumbstick",XR_ACTION_TYPE_VECTOR2F_INPUT);touchAction=action("trigger_touch",XR_ACTION_TYPE_BOOLEAN_INPUT);hapticAction=action("haptic",XR_ACTION_TYPE_VIBRATION_OUTPUT);
  const char* names[]={"a","b","x","y","stick_click","menu"};for(int i=0;i<6;i++)buttonActions[i]=action(names[i],XR_ACTION_TYPE_BOOLEAN_INPUT);
  selectAction=action("select",XR_ACTION_TYPE_BOOLEAN_INPUT);
  std::vector<XrActionSuggestedBinding> simple;for(int hand=0;hand<2;hand++){std::string base=hand?"/user/hand/right":"/user/hand/left";for(auto binding:std::vector<std::pair<XrAction,const char*>>{{gripAction,"/input/grip/pose"},{aimAction,"/input/aim/pose"},{selectAction,"/input/select/click"},{hapticAction,"/output/haptic"}})simple.push_back({binding.first,path((base+binding.second).c_str())});}
  XrInteractionProfileSuggestedBinding fallback{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};fallback.interactionProfile=path("/interaction_profiles/khr/simple_controller");fallback.countSuggestedBindings=simple.size();fallback.suggestedBindings=simple.data();XR(xrSuggestInteractionProfileBindings(instance,&fallback));
  std::vector<XrActionSuggestedBinding> bindings;for(int hand=0;hand<2;hand++){
   std::string base=hand?"/user/hand/right":"/user/hand/left";auto bind=[&](XrAction a,const char* suffix){bindings.push_back({a,path((base+suffix).c_str())});};
   bind(gripAction,"/input/grip/pose");bind(aimAction,"/input/aim/pose");bind(triggerAction,"/input/trigger/value");bind(selectAction,"/input/trigger/value");bind(squeezeAction,"/input/squeeze/value");bind(stickAction,"/input/thumbstick");bind(buttonActions[4],"/input/thumbstick/click");bind(touchAction,"/input/trigger/touch");bind(hapticAction,"/output/haptic");
   if(hand){bind(buttonActions[0],"/input/a/click");bind(buttonActions[1],"/input/b/click");}else{bind(buttonActions[2],"/input/x/click");bind(buttonActions[3],"/input/y/click");bind(buttonActions[5],"/input/menu/click");}
  }
  if(detachedExtension){auto held=bindings;for(auto b:held){char name[XR_MAX_PATH_LENGTH]{};uint32_t length=0;XR(xrPathToString(instance,b.binding,sizeof(name),&length,name));std::string detached=name;detached.replace(0,10,"/user/detached_controller_meta");bindings.push_back({b.action,path(detached.c_str())});}}
  XrInteractionProfileSuggestedBinding suggested{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};suggested.interactionProfile=path("/interaction_profiles/oculus/touch_controller");suggested.countSuggestedBindings=bindings.size();suggested.suggestedBindings=bindings.data();XR(xrSuggestInteractionProfileBindings(instance,&suggested));
  if(touchPlusSupported){
   touchPlusProfile=path("/interaction_profiles/meta/touch_controller_plus");suggested.interactionProfile=touchPlusProfile;
   XrResult result=xrSuggestInteractionProfileBindings(instance,&suggested);
   if(XR_FAILED(result)){LOG("Touch Plus bindings unavailable: %d; retaining Touch fallback",result);touchPlusProfile=XR_NULL_PATH;}
  }
  if(touchProSupported){touchProProfile=path("/interaction_profiles/facebook/touch_controller_pro");suggested.interactionProfile=touchProProfile;auto result=xrSuggestInteractionProfileBindings(instance,&suggested);if(XR_FAILED(result)){LOG("Touch Pro bindings unavailable: %d",result);touchProProfile=XR_NULL_PATH;}}
  // Separate hand actions let the runtime switch a free hand's interaction
  // profile without ever interpreting a hand pose as a physical tracker.
  if(handInteractionSupported){
   XrAction handGrip=action("hand_grip_pose",XR_ACTION_TYPE_POSE_INPUT),handAim=action("hand_aim_pose",XR_ACTION_TYPE_POSE_INPUT);
   std::vector<XrActionSuggestedBinding> handBindings;
   for(int i=0;i<2;i++){std::string base=i?"/user/hand/right":"/user/hand/left";
    handBindings.push_back({handGrip,path((base+"/input/grip/pose").c_str())});
    handBindings.push_back({handAim,path((base+"/input/aim/pose").c_str())});
   }
   XrInteractionProfileSuggestedBinding handProfile{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
   handProfile.interactionProfile=path("/interaction_profiles/ext/hand_interaction_ext");handProfile.countSuggestedBindings=handBindings.size();handProfile.suggestedBindings=handBindings.data();
   auto result=xrSuggestInteractionProfileBindings(instance,&handProfile);if(XR_FAILED(result))LOG("Hand interaction bindings unavailable: %d",result);
  }
  XrSessionActionSetsAttachInfo attach{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};attach.countActionSets=1;attach.actionSets=&actions;XR(xrAttachSessionActionSets(session,&attach));
  for(int i=0;i<2;i++){XrActionSpaceCreateInfo space{XR_TYPE_ACTION_SPACE_CREATE_INFO};space.poseInActionSpace=identity();space.subactionPath=hands[i];space.action=gripAction;XR(xrCreateActionSpace(session,&space,&grip[i]));space.action=aimAction;XR(xrCreateActionSpace(session,&space,&aim[i]));
   if(detachedExtension){space.subactionPath=controllerPaths[i+2];space.action=gripAction;XR(xrCreateActionSpace(session,&space,&detachedGrip[i]));space.action=aimAction;XR(xrCreateActionSpace(session,&space,&detachedAim[i]));}}
 }
 void saveModels(){
  auto enumerate=function<PFN_xrEnumerateRenderModelPathsFB>(instance,"xrEnumerateRenderModelPathsFB");auto properties=function<PFN_xrGetRenderModelPropertiesFB>(instance,"xrGetRenderModelPropertiesFB");auto load=function<PFN_xrLoadRenderModelFB>(instance,"xrLoadRenderModelFB");uint32_t count=0;XrResult result=enumerate(session,0,&count,nullptr);if(XR_FAILED(result))return;std::vector<XrRenderModelPathInfoFB> paths(count,{XR_TYPE_RENDER_MODEL_PATH_INFO_FB});XR(enumerate(session,count,&count,paths.data()));
  for(auto p:paths){char name[XR_MAX_PATH_LENGTH];uint32_t length;XR(xrPathToString(instance,p.path,sizeof(name),&length,name));XrRenderModelPropertiesFB props{XR_TYPE_RENDER_MODEL_PROPERTIES_FB};result=properties(session,p.path,&props);if(XR_FAILED(result)||props.modelKey==XR_NULL_RENDER_MODEL_KEY_FB)continue;XrRenderModelLoadInfoFB info{XR_TYPE_RENDER_MODEL_LOAD_INFO_FB};info.modelKey=props.modelKey;XrRenderModelBufferFB buffer{XR_TYPE_RENDER_MODEL_BUFFER_FB};result=load(session,&info,&buffer);if(XR_FAILED(result))continue;std::vector<uint8_t> bytes(buffer.bufferCountOutput);buffer.bufferCapacityInput=bytes.size();buffer.buffer=bytes.data();result=load(session,&info,&buffer);if(XR_FAILED(result))continue;
   std::string file=directory+"/model-"+(strstr(name,"left")?std::string("left"):strstr(name,"right")?std::string("right"):std::to_string(p.path))+".glb";FILE* output=fopen(file.c_str(),"wb");if(output){fwrite(bytes.data(),1,bytes.size(),output);fclose(output);LOG("Runtime render model %s saved: %zu bytes, model %s",name,bytes.size(),props.modelName);}
  }
 }
 void audioFocus(bool focused){JNIEnv* env;app->activity->vm->GetEnv(reinterpret_cast<void**>(&env),JNI_VERSION_1_6);jclass type=env->GetObjectClass(app->activity->clazz);jmethodID method=env->GetMethodID(type,"onXrAudioFocus","(Z)V");env->CallVoidMethod(app->activity->clazz,method,focused);if(env->ExceptionCheck()){env->ExceptionDescribe();env->ExceptionClear();}env->DeleteLocalRef(type);}
 bool events(){
  XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};while(xrPollEvent(instance,&event)==XR_SUCCESS){if(event.type==XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED){auto& state=*reinterpret_cast<XrEventDataSessionStateChanged*>(&event);LOG("Session state %d",state.state);visible=state.state==XR_SESSION_STATE_VISIBLE||state.state==XR_SESSION_STATE_FOCUSED;focused=state.state==XR_SESSION_STATE_FOCUSED;
   audioFocus(focused);
   if(state.state==XR_SESSION_STATE_READY&&!running){XrSessionBeginInfo begin{XR_TYPE_SESSION_BEGIN_INFO};begin.primaryViewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;XR(xrBeginSession(session,&begin));running=true;multimodal.begin();if(setPerformance){XR(setPerformance(session,XR_PERF_SETTINGS_DOMAIN_CPU_EXT,XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT));cpuLevel=XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;cpuBoosted=false;XR(setPerformance(session,XR_PERF_SETTINGS_DOMAIN_GPU_EXT,XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT));gpuLevel=XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;}if(requestRate)XR(requestRate(session,requestedRate));}
   if(state.state==XR_SESSION_STATE_FOCUSED&&requestRate){XR(requestRate(session,requestedRate));XR(getRate(session,&tracking->refresh_hz));LOG("Focused display refresh %.0f Hz",tracking->refresh_hz);}
   if(state.state==XR_SESSION_STATE_STOPPING&&running){multimodal.end();camera.suspend();XR(xrEndSession(session));running=false;}
   __atomic_add_fetch(&tracking->sequence,1,__ATOMIC_ACQ_REL);
   tracking->session_visible=visible;tracking->session_focused=focused;
   __atomic_add_fetch(&tracking->sequence,1,__ATOMIC_RELEASE);
   if(state.state==XR_SESSION_STATE_EXITING||state.state==XR_SESSION_STATE_LOSS_PENDING)return false;
  }else if(event.type==XR_TYPE_EVENT_DATA_PERF_SETTINGS_EXT){
   auto& performance=*reinterpret_cast<XrEventDataPerfSettingsEXT*>(&event);
   if(performance.domain==XR_PERF_SETTINGS_DOMAIN_CPU_EXT&&performance.subDomain==XR_PERF_SETTINGS_SUB_DOMAIN_THERMAL_EXT){
    cpuThermalLimited=performance.toLevel!=XR_PERF_SETTINGS_NOTIF_LEVEL_NORMAL_EXT;
    LOG("CPU thermal boost limit %d",cpuThermalLimited);
   }
  }else if(event.type==XR_TYPE_EVENT_DATA_DISPLAY_REFRESH_RATE_CHANGED_FB){auto& rate=*reinterpret_cast<XrEventDataDisplayRefreshRateChangedFB*>(&event);tracking->refresh_hz=rate.toDisplayRefreshRate;LOG("Display refresh changed to %.0f Hz",rate.toDisplayRefreshRate);}else if(event.type==XR_TYPE_EVENT_DATA_INTERACTION_PROFILE_CHANGED){for(int i=0;i<2;i++){XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};XR(xrGetCurrentInteractionProfile(session,hands[i],&profile));plusProfile[i]=touchPlusProfile!=XR_NULL_PATH&&profile.interactionProfile==touchPlusProfile;controllerProfile[i]=profile.interactionProfile==touchProfile||plusProfile[i]||(touchProProfile!=XR_NULL_PATH&&profile.interactionProfile==touchProProfile);if(controllerProfile[i])proControllers[i]=touchProProfile!=XR_NULL_PATH&&profile.interactionProfile==touchProProfile;else if(detachedExtension&&touchProProfile!=XR_NULL_PATH){XrInteractionProfileState detachedProfile{XR_TYPE_INTERACTION_PROFILE_STATE};if(XR_SUCCEEDED(xrGetCurrentInteractionProfile(session,controllerPaths[i+2],&detachedProfile))&&detachedProfile.interactionProfile==touchProProfile)proControllers[i]=true;}char name[XR_MAX_PATH_LENGTH]="none";uint32_t size=0;if(profile.interactionProfile)XR(xrPathToString(instance,profile.interactionProfile,sizeof(name),&size,name));LOG("Hand %d interaction profile %s",i,name);}}event={XR_TYPE_EVENT_DATA_BUFFER};}return true;
 }
 float value(XrAction action,int i){XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};info.action=action;info.subactionPath=hands[i];XrActionStateFloat state{XR_TYPE_ACTION_STATE_FLOAT};XR(xrGetActionStateFloat(session,&info,&state));return state.isActive?state.currentState:0;}
 bool button(XrAction action,int i){XrActionStateGetInfo info{XR_TYPE_ACTION_STATE_GET_INFO};info.action=action;info.subactionPath=hands[i];XrActionStateBoolean state{XR_TYPE_ACTION_STATE_BOOLEAN};XR(xrGetActionStateBoolean(session,&info,&state));return state.isActive&&state.currentState;}
 void haptics(){
  for(int count=0;count<64;count++){
   QuestHaptic packet{};auto size=recv(hapticSocket,&packet,sizeof(packet),MSG_TRUNC);
   if(size<0)break;
   if(size!=sizeof(packet)||packet.magic!=QUEST_BRIDGE_MAGIC||packet.hand>1||!focused||!std::isfinite(packet.duration_seconds)||!std::isfinite(packet.frequency)||!std::isfinite(packet.amplitude))continue;
   if(tracking->grip[packet.hand].flags&QUEST_POSE_HAND)continue;
   XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};info.action=hapticAction;info.subactionPath=hands[packet.hand];
   XrResult result;
   if(packet.duration_seconds<=0||packet.amplitude<=0)result=xrStopHapticFeedback(session,&info);
   else{XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};vibration.duration=static_cast<XrDuration>(std::min(packet.duration_seconds,5.f)*1000000000.0);vibration.frequency=std::max(packet.frequency,0.f);vibration.amplitude=std::min(packet.amplitude,1.f);result=xrApplyHapticFeedback(session,&info,reinterpret_cast<const XrHapticBaseHeader*>(&vibration));}
   if(XR_FAILED(result))LOG("Controller %u haptic result=%d",packet.hand,result);
  }
 }
 void updateStatus(XrTime time){if(statusUpdated&&time-statusUpdated<16000000)return;statusUpdated=time;JNIEnv* env;app->activity->vm->GetEnv(reinterpret_cast<void**>(&env),JNI_VERSION_1_6);jclass type=env->GetObjectClass(app->activity->clazz);jmethodID method=env->GetMethodID(type,"getBootBitmap","()Landroid/graphics/Bitmap;");jobject bitmap=env->CallObjectMethod(app->activity->clazz,method);if(env->ExceptionCheck()){env->ExceptionDescribe();env->ExceptionClear();env->DeleteLocalRef(type);return;}AndroidBitmapInfo info{};void* pixels=nullptr;if(AndroidBitmap_getInfo(env,bitmap,&info)==ANDROID_BITMAP_RESULT_SUCCESS&&AndroidBitmap_lockPixels(env,bitmap,&pixels)==ANDROID_BITMAP_RESULT_SUCCESS){uint32_t index;XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};XR(xrAcquireSwapchainImage(statusEye.chain,&acquire,&index));XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};wait.timeout=XR_INFINITE_DURATION;XR(xrWaitSwapchainImage(statusEye.chain,&wait));glBindTexture(GL_TEXTURE_2D,statusEye.images[index].image);glPixelStorei(GL_UNPACK_ROW_LENGTH,info.stride/4);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,info.width,info.height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);glPixelStorei(GL_UNPACK_ROW_LENGTH,0);AndroidBitmap_unlockPixels(env,bitmap);glFlush();XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};XR(xrReleaseSwapchainImage(statusEye.chain,&release));}env->DeleteLocalRef(bitmap);env->DeleteLocalRef(type);}
 bool bootComplete(){JNIEnv* env;app->activity->vm->GetEnv(reinterpret_cast<void**>(&env),JNI_VERSION_1_6);jclass type=env->GetObjectClass(app->activity->clazz);jmethodID method=env->GetMethodID(type,"bootComplete","()Z");bool complete=env->CallBooleanMethod(app->activity->clazz,method);if(env->ExceptionCheck()){env->ExceptionDescribe();env->ExceptionClear();complete=false;}env->DeleteLocalRef(type);return complete;}
 void publishPlaySpace(){
  if(playSpacePublished||!haveStage)return;
  XrExtent2Df bounds{};
  if(xrGetReferenceSpaceBoundsRect(session,XR_REFERENCE_SPACE_TYPE_STAGE,&bounds)!=XR_SUCCESS)bounds={};
  std::time_t now=std::time(nullptr);std::tm utc{};gmtime_r(&now,&utc);
  char timestamp[32];std::strftime(timestamp,sizeof(timestamp),"%Y-%m-%dT%H:%M:%SZ",&utc);
  auto json=questPlaySpace(tracking->headset,bounds.width,bounds.height,timestamp);
  if(json.empty())return;
  auto target=directory+"/play-space.vrchap",temporary=target+".next";
  FILE* file=fopen(temporary.c_str(),"w");if(!file)return;
  bool written=fwrite(json.data(),1,json.size(),file)==json.size();
  if(fclose(file)||!written){unlink(temporary.c_str());return;}
  if(rename(temporary.c_str(),target.c_str())){unlink(temporary.c_str());return;}
  playSpacePublished=true;LOG("Quest seated/standing tracking origins published; stage rectangle %.2fx%.2f",bounds.width,bounds.height);
 }
 void frame(){
  physicalGamepad.tick(focused&&app->activityState==APP_CMD_RESUME);
  XrFrameWaitInfo wait{XR_TYPE_FRAME_WAIT_INFO};XrFrameState state{XR_TYPE_FRAME_STATE};XR(xrWaitFrame(session,&wait,&state));XrFrameBeginInfo begin{XR_TYPE_FRAME_BEGIN_INFO};XR(xrBeginFrame(session,&begin));
  XrActiveActionSet active{actions,XR_NULL_PATH};XrActionsSyncInfo sync{XR_TYPE_ACTIONS_SYNC_INFO};sync.countActiveActionSets=1;sync.activeActionSets=&active;XrResult syncResult=xrSyncActions(session,&sync);if(syncResult!=XR_SESSION_NOT_FOCUSED)check(syncResult,"xrSyncActions");
  haptics();
  XrViewLocateInfo locate{XR_TYPE_VIEW_LOCATE_INFO};locate.viewConfigurationType=XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;locate.displayTime=state.predictedDisplayTime;locate.space=stage;XrViewState viewState{XR_TYPE_VIEW_STATE};XrView views[2]={{XR_TYPE_VIEW},{XR_TYPE_VIEW}};uint32_t count;XR(xrLocateViews(session,&locate,&viewState,2,&count,views));
  QuestTracking sample=*tracking;sample.predicted_time_ns=state.predictedDisplayTime;if(timeToMonotonic){timespec predicted{};XR(timeToMonotonic(instance,state.predictedDisplayTime,&predicted));sample.predicted_monotonic_ns=static_cast<uint64_t>(predicted.tv_sec)*1000000000+predicted.tv_nsec;}sample.session_visible=visible;sample.session_focused=focused;
  XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
  XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};location.next=&velocity;
  XR(xrLocateSpace(head,stage,state.predictedDisplayTime,&location));sample.headset=pose(location.pose,location.locationFlags);
  QuestMotion motionSample{};motionSample.predicted_time_ns=sample.predicted_time_ns;
  if(velocity.velocityFlags&XR_SPACE_VELOCITY_LINEAR_VALID_BIT){motionSample.flags|=QUEST_LINEAR_VELOCITY_VALID;motionSample.linear[0]=velocity.linearVelocity.x;motionSample.linear[1]=velocity.linearVelocity.y;motionSample.linear[2]=velocity.linearVelocity.z;}
  if(velocity.velocityFlags&XR_SPACE_VELOCITY_ANGULAR_VALID_BIT){motionSample.flags|=QUEST_ANGULAR_VELOCITY_VALID;motionSample.angular[0]=velocity.angularVelocity.x;motionSample.angular[1]=velocity.angularVelocity.y;motionSample.angular[2]=velocity.angularVelocity.z;}
  location.next=nullptr;
  QuestPose controllers[2]{};QuestMotion controllerSamples[QUEST_CONTROLLER_MOTION_COUNT]{};bool modeChanged=false;
  auto captureControllerVelocity=[&](unsigned index){
   auto& sample=controllerSamples[index];sample.predicted_time_ns=motionSample.predicted_time_ns;
   if(velocity.velocityFlags&XR_SPACE_VELOCITY_LINEAR_VALID_BIT){sample.flags|=QUEST_LINEAR_VELOCITY_VALID;sample.linear[0]=velocity.linearVelocity.x;sample.linear[1]=velocity.linearVelocity.y;sample.linear[2]=velocity.linearVelocity.z;}
   if(velocity.velocityFlags&XR_SPACE_VELOCITY_ANGULAR_VALID_BIT){sample.flags|=QUEST_ANGULAR_VELOCITY_VALID;sample.angular[0]=velocity.angularVelocity.x;sample.angular[1]=velocity.angularVelocity.y;sample.angular[2]=velocity.angularVelocity.z;}
  };
  for(int i=0;i<2;i++){
   XrActionStateGetInfo poseGet{XR_TYPE_ACTION_STATE_GET_INFO};poseGet.action=gripAction;poseGet.subactionPath=hands[i];XrActionStatePose poseState{XR_TYPE_ACTION_STATE_POSE};XR(xrGetActionStatePose(session,&poseGet,&poseState));
   if(poseState.isActive){
    location.next=&velocity;velocity.velocityFlags=0;
    XR(xrLocateSpace(grip[i],stage,state.predictedDisplayTime,&location));sample.grip[i]=pose(location.pose,location.locationFlags);captureControllerVelocity(i);
    velocity.velocityFlags=0;
    XR(xrLocateSpace(aim[i],stage,state.predictedDisplayTime,&location));sample.aim[i]=pose(location.pose,location.locationFlags);captureControllerVelocity(i+2);location.next=nullptr;
   }else{
    // Preserve the last pose but publish disconnection immediately. Inactive
    // action spaces cannot supply a tracked pose; hand input is applied below.
    sample.grip[i].flags=sample.aim[i].flags=0;
   }
   controllers[i]=controllerProfile[i]?sample.grip[i]:QuestPose{};
   if(detachedExtension&&multimodal.active&&multimodal.detached&&!poseState.isActive){
    poseGet.subactionPath=controllerPaths[i+2];XrActionStatePose detached{XR_TYPE_ACTION_STATE_POSE};
    XR(xrGetActionStatePose(session,&poseGet,&detached));
    if(detached.isActive){XR(xrLocateSpace(detachedGrip[i],stage,state.predictedDisplayTime,&location));controllers[i]=pose(location.pose,location.locationFlags);}
   }
   sample.eyes[i]=pose(views[i].pose,viewState.viewStateFlags);sample.fov[i][0]=views[i].fov.angleLeft;sample.fov[i][1]=views[i].fov.angleRight;sample.fov[i][2]=views[i].fov.angleUp;sample.fov[i][3]=views[i].fov.angleDown;
   // Query only bindings present on this hand. Keep zero inputs for sleeping
   // controllers, so wake/disconnect still publishes a complete new sample.
   sample.trigger[i]=sample.squeeze[i]=0;sample.buttons[i]=sample.touches[i]=0;
   sample.thumbstick[i][0]=sample.thumbstick[i][1]=0;
   bool physical=poseState.isActive&&(controllerProfile[i]||!handTracking.available());
   if(physical){
   sample.trigger[i]=value(triggerAction,i);if(!sample.trigger[i]&&button(selectAction,i))sample.trigger[i]=1;sample.squeeze[i]=value(squeezeAction,i);
   for(int b=i?0:2;b<(i?2:4);b++)if(button(buttonActions[b],i))sample.buttons[i]|=1u<<b;
   if(button(buttonActions[4],i))sample.buttons[i]|=QUEST_THUMBSTICK;
   if(!i&&button(buttonActions[5],i))sample.buttons[i]|=QUEST_MENU;
   sample.touches[i]=button(touchAction,i)?1:0;
   XrActionStateGetInfo get{XR_TYPE_ACTION_STATE_GET_INFO};get.action=stickAction;get.subactionPath=hands[i];XrActionStateVector2f stick{XR_TYPE_ACTION_STATE_VECTOR2F};XR(xrGetActionStateVector2f(session,&get,&stick));sample.thumbstick[i][0]=stick.isActive?stick.currentState.x:0;sample.thumbstick[i][1]=stick.isActive?stick.currentState.y:0;
   }
   if(i==1){timespec now{};clock_gettime(CLOCK_MONOTONIC,&now);
    modeChanged=multimodal.input(sample.thumbstick[1][0],sample.thumbstick[1][1],(sample.buttons[1]&QUEST_A)!=0,(sample.buttons[1]&QUEST_B)!=0,focused&&syncResult==XR_SUCCESS,uint64_t(now.tv_sec)*1000000000+now.tv_nsec);
    if(modeChanged)handTracking.resetInput();
    if(multimodal.attempted){
     XrHapticActionInfo feedback{XR_TYPE_HAPTIC_ACTION_INFO};feedback.action=hapticAction;feedback.subactionPath=hands[1];
     XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};vibration.duration=modeChanged?50000000:200000000;vibration.amplitude=modeChanged?(multimodal.active?.7f:.35f):.15f;
     xrApplyHapticFeedback(session,&feedback,reinterpret_cast<const XrHapticBaseHeader*>(&vibration));
     LOG("Multimodal toggle: supported=%d active=%d detached=%d saved=%d",multimodal.supported,multimodal.active,multimodal.detached,modeChanged);
    }
   }
   handTracking.update(sample,i,physical&&!multimodal.handsAreControllers(),stage,state.predictedDisplayTime,multimodal.active);
   if(physical&&!(sample.grip[i].flags&QUEST_POSE_HAND)&&(plusProfile[i]||quest::touchPlus(device))){if(sample.grip[i].flags)sample.grip[i].flags|=QUEST_POSE_TOUCH_PLUS;if(sample.aim[i].flags)sample.aim[i].flags|=QUEST_POSE_TOUCH_PLUS;}
  }
  if(modeChanged)for(int i=0;i<2;i++){sample.buttons[i]=sample.touches[i]=0;sample.trigger[i]=sample.squeeze[i]=0;sample.thumbstick[i][0]=sample.thumbstick[i][1]=0;}
  multimodal.controllerCompatibility(device!=quest::Headset::Quest2||proControllers[0]||proControllers[1]);
  multimodal.publish(sample,controllers);handTracking.publish(sample);questPublishMotion(motion,motionSample);
  if(controllerMotion)for(unsigned i=0;i<QUEST_CONTROLLER_MOTION_COUNT;i++)questPublishMotion(controllerMotion+i,controllerSamples[i]);
  questPublishTracking(tracking,sample);
  publishPlaySpace();
  // Passthrough is a compositor layer; camera pixels never enter Linux.
  if(!bootFinished)bootFinished=bootComplete();
  bool loading=access((directory+"/dashboard.ready").c_str(),F_OK)!=0||!bootFinished;
  bool nativeStartup=loading&&bootFinished&&access((directory+"/bootstrapper.ready").c_str(),F_OK)==0;
  bool loadingMovie=loading&&!nativeStartup;
  double boostNow=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if(boostNow>=profilePollAt){
   profilePollAt=boostNow+1;std::string profile;std::ifstream input(directory+"/performance-profile");input>>profile;
   if(profile=="Performance"||profile=="Powersave")powersave=profile=="Powersave";
   if(angularFoveation)updateTimingGraph();
  }
  uint32_t menu=sample.buttons[0]&QUEST_MENU;
  if(menu&&!boostMenu)loadingBoost.request(boostNow,2);
  boostMenu=menu;
  if(boostNow>=boostPollAt){
   boostPollAt=boostNow+.1;
   const char* signals[]={"/performance-boost.request","/interaction-boost.request"};
   for(int i=0;i<2;i++){
    std::string path=directory+signals[i];struct stat request{};
    if(stat(path.c_str(),&request)||
       (request.st_mtim.tv_sec==boostStamp[i].tv_sec&&request.st_mtim.tv_nsec==boostStamp[i].tv_nsec))continue;
    boostStamp[i]=request.st_mtim;double deadline=0;std::ifstream input(path);input>>deadline;
    if(std::isfinite(deadline)&&deadline>boostNow)loadingBoost.request(boostNow,deadline-boostNow);
   }
  }
  bool boost=loadingBoost.update(boostNow,loading,focused&&!cpuThermalLimited&&!powersave);
  auto targetCPU=powersave?XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT:boost?XR_PERF_SETTINGS_LEVEL_BOOST_EXT:XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
  auto targetGPU=powersave?XR_PERF_SETTINGS_LEVEL_SUSTAINED_LOW_EXT:XR_PERF_SETTINGS_LEVEL_SUSTAINED_HIGH_EXT;
  if(setPerformance&&targetCPU!=cpuLevel&&boostNow>=boostRetryAt){
   XrResult result=setPerformance(session,XR_PERF_SETTINGS_DOMAIN_CPU_EXT,targetCPU);
   LOG("Activity CPU boost %d result %d",boost,result);
   if(XR_SUCCEEDED(result)){cpuBoosted=boost;cpuLevel=targetCPU;}
   boostRetryAt=XR_SUCCEEDED(result)?boostNow:boostNow+2;
  }
  if(setPerformance&&targetGPU!=gpuLevel&&boostNow>=boostRetryAt){
   XrResult result=setPerformance(session,XR_PERF_SETTINGS_DOMAIN_GPU_EXT,targetGPU);
   LOG("Frame power profile %s GPU result %d",powersave?"Powersave":"Performance",result);
   if(XR_SUCCEEDED(result))gpuLevel=targetGPU;
   else boostRetryAt=boostNow+2;
  }
  bool compositionReady=access((directory+"/passthrough.composition-ready").c_str(),F_OK)==0;
  if(!loadingMovie&&visible&&compositionReady)camera.update();else camera.suspend();
  bool passthroughActive=camera.active;
  XrCompositionLayerProjectionView projectionViews[2]={{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
  gpu.poll();
  bool showHands=!loading&&handTracking.visible();
  eyesDirty=eyesDirty||loadingMovie!=lastLoading||passthroughActive!=lastPassthrough||(!loadingMovie&&gpu.ready())||showHands||lastHands;
  lastHands=showHands;
  lastLoading=loadingMovie;lastPassthrough=passthroughActive;
  // Repeated submissions of the same pixels must keep the same layer pose.
  // Updating it every xrWaitFrame incorrectly head-locks a stalled Linux image.
  if(gpu.ready()||!haveFrameViews){
   const auto& input=gpu.inputPose();bool valid=gpu.ready()&&input.pose_sequence;
   for(const auto& eye:input.views){
    for(float value:eye.position)valid=valid&&std::isfinite(value);
    float norm=0;for(float value:eye.orientation){valid=valid&&std::isfinite(value);norm+=value*value;}
    valid=valid&&norm>.9f&&norm<1.1f;
    for(float value:eye.fov)valid=valid&&std::isfinite(value);
    valid=valid&&eye.fov[0]<eye.fov[1]&&eye.fov[3]<eye.fov[2];
   }
   for(int eye=0;eye<2;eye++){
    frameViews[eye]=views[eye];
    if(valid){const auto& sampled=input.views[eye];
     frameViews[eye].pose.position={sampled.position[0],sampled.position[1],sampled.position[2]};
     frameViews[eye].pose.orientation={sampled.orientation[0],sampled.orientation[1],sampled.orientation[2],sampled.orientation[3]};
     frameViews[eye].fov={sampled.fov[0],sampled.fov[1],sampled.fov[2],sampled.fov[3]};
    }
   }haveFrameViews=true;
  }
  quest::FocusView focus[2];
  const bool inset=angularFoveation&&!loadingMovie&&gpu.hasImage()&&
                   focus[0].fit(frameViews[0].fov)&&focus[1].fit(frameViews[1].fov);
  const int density=inset?std::min(focus[0].pixelsPerDegree(eyes[0].width,eyes[0].height),
                                  focus[1].pixelsPerDegree(eyes[1].width,eyes[1].height)):0;
  if(density!=focusDensity){focusDensity=density;foveationStatusDirty=true;}
  if(inset!=lastInset){
   eyesDirty=true;lastInset=inset;foveationStatusDirty=true;
   if(inset)LOG("Angular foveation active: %d px/deg over %d degrees (%d pixels per eye)",
                focusDensity,quest::focusDegrees,quest::focusPixels);
  }
  if(foveationStatusDirty)publishFoveationStatus(inset);
  // Keep the imported image leased through both stereo draws. The next adoption
  // retires it only after this iteration's glFinish. Clearing freshness here
  // does not return the allocation to Linux.
  gpu.finish();
  bool drewEyes=state.shouldRender&&eyesDirty;
  auto eyeStart=std::chrono::steady_clock::now();
  // OpenXR reuses the most recently released image. Reproject repeated Linux
  // frames without redrawing the same pixels at every headset tick.
  if(state.shouldRender&&eyesDirty&&showHands)handRender.update(handTracking);
  if(state.shouldRender)for(int i=0;i<2;i++){
   Eye& eye=eyes[i];
   const auto width=static_cast<int32_t>(eye.width),height=static_cast<int32_t>(eye.height);
   if(eyesDirty){
    uint32_t imageIndex=0;
    XrSwapchainImageAcquireInfo acquire{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    XR(xrAcquireSwapchainImage(eye.chain,&acquire,&imageIndex));
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout=XR_INFINITE_DURATION;XR(xrWaitSwapchainImage(eye.chain,&wait));
    glBindFramebuffer(GL_FRAMEBUFFER,framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,eye.images[imageIndex].image,0);
    glViewport(0,0,width,height);glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glClearColor(0,0,0,passthroughActive?0:1);glClear(GL_COLOR_BUFFER_BIT);
    if(!loadingMovie){
     gpu.draw(i,passthroughActive,inset?focus[i].crop:nullptr,timingGraph);
     if(showHands)handRender.draw(handTracking,frameViews[i],width,height);
    }
    glBindFramebuffer(GL_FRAMEBUFFER,0);glFlush();
    XrSwapchainImageReleaseInfo release{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
    XR(xrReleaseSwapchainImage(eye.chain,&release));
   }
   projectionViews[i].pose=frameViews[i].pose;
   projectionViews[i].fov=frameViews[i].fov;
   projectionViews[i].subImage={eye.chain,{{0,0},{width,height}},0};
  }
  if(state.shouldRender)eyesDirty=false;
  XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};projection.space=stage;projection.layerFlags=passthroughActive?XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT:0;projection.viewCount=2;projection.views=projectionViews;
  XrCompositionLayerPassthroughFB pass{XR_TYPE_COMPOSITION_LAYER_PASSTHROUGH_FB};pass.layerHandle=camera.layer;XrCompositionLayerQuad status{XR_TYPE_COMPOSITION_LAYER_QUAD};status.space=head;status.eyeVisibility=XR_EYE_VISIBILITY_BOTH;status.subImage={statusEye.chain,{{0,0},{450,450}},0};status.pose=identity();status.pose.position.z=-1.7f;status.size={.8f,.8f};const XrCompositionLayerBaseHeader* layers[3];uint32_t layerCount=0;if(state.shouldRender){if(passthroughActive)layers[layerCount++]=reinterpret_cast<XrCompositionLayerBaseHeader*>(&pass);layers[layerCount++]=reinterpret_cast<XrCompositionLayerBaseHeader*>(&projection);if(loadingMovie){updateStatus(state.predictedDisplayTime);layers[layerCount++]=reinterpret_cast<XrCompositionLayerBaseHeader*>(&status);}}
  XrFrameEndInfo end{XR_TYPE_FRAME_END_INFO};end.displayTime=state.predictedDisplayTime;end.environmentBlendMode=XR_ENVIRONMENT_BLEND_MODE_OPAQUE;end.layerCount=layerCount;end.layers=layers;XR(xrEndFrame(session,&end));
  // Preserve completion of each newly drawn stereo image, independently of
  // the already completed DMA-BUF copy. Repeated images need no extra wait.
  if(drewEyes)glFinish();
  if(drewEyes){
   auto done=std::chrono::steady_clock::now();eyeMs+=std::chrono::duration<double,std::milli>(done-eyeStart).count();++eyeFrames;
   if(eyeReport.time_since_epoch().count()==0)eyeReport=done;
   if(std::chrono::duration<double>(done-eyeReport).count()>=5){LOG("Stereo eye draw/submit %.2f ms/frame",eyeMs/eyeFrames);eyeMs=0;eyeFrames=0;eyeReport=done;}
  }
  static uint32_t frames=0;if(++frames%1200==0){if(getRate)XR(getRate(session,&tracking->refresh_hz));LOG("Tracking frames %u, rate=%.0f focused=%d sync=%d HMD=(%.3f %.3f %.3f) hand flags=(%u %u)",frames,tracking->refresh_hz,focused,syncResult,tracking->headset.position[0],tracking->headset.position[1],tracking->headset.position[2],tracking->grip[0].flags,tracking->grip[1].flags);for(int i=0;i<2;i++){XrInteractionProfileState profile{XR_TYPE_INTERACTION_PROFILE_STATE};XR(xrGetCurrentInteractionProfile(session,hands[i],&profile));plusProfile[i]=touchPlusProfile!=XR_NULL_PATH&&profile.interactionProfile==touchPlusProfile;controllerProfile[i]=profile.interactionProfile==touchProfile||plusProfile[i]||(touchProProfile!=XR_NULL_PATH&&profile.interactionProfile==touchProProfile);if(controllerProfile[i])proControllers[i]=touchProProfile!=XR_NULL_PATH&&profile.interactionProfile==touchProProfile;else if(detachedExtension&&touchProProfile!=XR_NULL_PATH){XrInteractionProfileState detachedProfile{XR_TYPE_INTERACTION_PROFILE_STATE};if(XR_SUCCEEDED(xrGetCurrentInteractionProfile(session,controllerPaths[i+2],&detachedProfile))&&detachedProfile.interactionProfile==touchProProfile)proControllers[i]=true;}char name[XR_MAX_PATH_LENGTH]="none";uint32_t size;if(profile.interactionProfile)XR(xrPathToString(instance,profile.interactionProfile,sizeof(name),&size,name));LOG("Hand %d current profile %s",i,name);}}
 }
 void idle(){physicalGamepad.tick(false);gpu.poll();gpu.finish();}
 void shutdown(){multimodal.shutdown();physicalGamepad.shutdown();handRender.shutdown();handTracking.shutdown();video.shutdown();camera.shutdown();gpu.shutdown();if(hapticSocket>=0){close(hapticSocket);unlink((directory+"/haptics.sock").c_str());}if(motion)munmap(motion,sizeof(*motion));if(controllerMotion)munmap(controllerMotion,sizeof(QuestMotion)*QUEST_CONTROLLER_MOTION_COUNT);if(tracking&&tracking!=MAP_FAILED)munmap(tracking,sizeof(*tracking));foveation.shutdown();if(session)xrDestroySession(session);if(instance)xrDestroyInstance(instance);if(display!=EGL_NO_DISPLAY){eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);if(surface!=EGL_NO_SURFACE)eglDestroySurface(display,surface);if(context!=EGL_NO_CONTEXT)eglDestroyContext(display,context);eglTerminate(display);}app->activity->vm->DetachCurrentThread();}
};
extern "C" void android_main(android_app* app){Runtime runtime;runtime.app=app;try{while(!app->destroyRequested&&(!app->window||app->activityState!=APP_CMD_RESUME)){int events;android_poll_source* source;if(ALooper_pollOnce(50,nullptr,&events,reinterpret_cast<void**>(&source))>=0&&source)source->process(app,source);}if(app->destroyRequested)return;LOG("Android VR activity resumed with a native window");runtime.initialize(app);while(!app->destroyRequested){int events;android_poll_source* source;while(ALooper_pollOnce(runtime.running?0:50,nullptr,&events,reinterpret_cast<void**>(&source))>=0){if(source)source->process(app,source);if(app->destroyRequested)break;}if(app->destroyRequested||!runtime.events())break;if(runtime.running)runtime.frame();else runtime.idle();}}catch(const std::exception& e){LOG("Native runtime stopped: %s",e.what());}runtime.shutdown();}
