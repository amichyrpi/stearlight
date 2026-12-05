// OpenVR devices backed by real Quest OpenXR poses and Android device state.
#include <openvr_driver.h>
#include "quest_bridge.h"
#include "quest_motion.h"
#include "tracker_protocol.h"
#include "controller_pose.h"
#include "eye_projection.h"
#include "headset_profile.h"
#include "controller_input.h"
#include "gamepad_state.h"
#include "hand_skeleton.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <fcntl.h>
#include <unistd.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <array>
#include <memory>
#include <chrono>
#include <time.h>

namespace {
quest::Headset headset=quest::Headset::Quest2;std::string hmdSerial;
QuestTracking state{};const QuestTracking* shared=nullptr;
const QuestMotion* sharedMotion=nullptr;
const QuestMotion* controllerMotion=nullptr;
void openControllerMotion(){
 int fd=open("/run/stearlight/quest/controller-motion",O_RDONLY|O_CLOEXEC);if(fd<0)return;
 struct stat info{};constexpr size_t bytes=sizeof(QuestMotion)*QUEST_CONTROLLER_MOTION_COUNT;
 if(!fstat(fd,&info)&&info.st_size==bytes){void* p=mmap(nullptr,bytes,PROT_READ,MAP_SHARED,fd,0);if(p!=MAP_FAILED)controllerMotion=static_cast<QuestMotion*>(p);}close(fd);
}
void openMotion(){
 int fd=open("/run/stearlight/quest/tracking-motion",O_RDONLY|O_CLOEXEC);if(fd<0)return;
 struct stat info{};if(!fstat(fd,&info)&&info.st_size==sizeof(QuestMotion)){
  void* mapping=mmap(nullptr,sizeof(QuestMotion),PROT_READ,MAP_SHARED,fd,0);if(mapping!=MAP_FAILED)sharedMotion=static_cast<QuestMotion*>(mapping);
 }close(fd);
}
QuestHands handState{};const QuestHands* sharedHands=nullptr;
void openHands(){
 int fd=open("/run/stearlight/quest/hands",O_RDONLY|O_CLOEXEC);if(fd<0)return;
 struct stat info{};if(!fstat(fd,&info)&&info.st_size==sizeof(QuestHands)){
  void* mapping=mmap(nullptr,sizeof(QuestHands),PROT_READ,MAP_SHARED,fd,0);if(mapping!=MAP_FAILED)sharedHands=static_cast<QuestHands*>(mapping);
 }close(fd);
}
bool readTracking(){if(!shared)return false;for(int attempt=0;attempt<8;attempt++){uint32_t before=__atomic_load_n(&shared->sequence,__ATOMIC_ACQUIRE);if(before&1)continue;memcpy(&state,shared,sizeof(state));uint32_t after=__atomic_load_n(&shared->sequence,__ATOMIC_ACQUIRE);if(before==after)return state.magic==QUEST_BRIDGE_MAGIC&&state.version==QUEST_BRIDGE_VERSION;}return false;}
vr::DriverPose_t trackedPose(const QuestPose& source){vr::DriverPose_t p{};p.qWorldFromDriverRotation.w=p.qDriverFromHeadRotation.w=1;p.qRotation={source.orientation[3],source.orientation[0],source.orientation[1],source.orientation[2]};for(int i=0;i<3;i++)p.vecPosition[i]=source.position[i];if(state.predicted_monotonic_ns){timespec now{};clock_gettime(CLOCK_MONOTONIC,&now);double seconds=static_cast<double>(now.tv_sec)+now.tv_nsec*1e-9;p.poseTimeOffset=static_cast<double>(state.predicted_monotonic_ns)*1e-9-seconds;}p.poseIsValid=(source.flags&3)==3;p.deviceIsConnected=state.session_visible&&source.flags!=0;p.result=p.poseIsValid?vr::TrackingResult_Running_OK:vr::TrackingResult_Running_OutOfRange;return p;}
vr::HmdQuaternion_t multiply(vr::HmdQuaternion_t a,vr::HmdQuaternion_t b){return {a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z,a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y,a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x,a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w};}
vr::HmdMatrix34_t eyeToHead(int eye){const auto& h=state.headset;const auto& e=state.eyes[eye];vr::HmdQuaternion_t inverse{h.orientation[3],-h.orientation[0],-h.orientation[1],-h.orientation[2]},eq{e.orientation[3],e.orientation[0],e.orientation[1],e.orientation[2]},q=multiply(inverse,eq);vr::HmdQuaternion_t delta{0,e.position[0]-h.position[0],e.position[1]-h.position[1],e.position[2]-h.position[2]},normal{h.orientation[3],h.orientation[0],h.orientation[1],h.orientation[2]},p=multiply(multiply(inverse,delta),normal);vr::HmdMatrix34_t matrix{};matrix.m[0][0]=1-2*(q.y*q.y+q.z*q.z);matrix.m[0][1]=2*(q.x*q.y-q.z*q.w);matrix.m[0][2]=2*(q.x*q.z+q.y*q.w);matrix.m[1][0]=2*(q.x*q.y+q.z*q.w);matrix.m[1][1]=1-2*(q.x*q.x+q.z*q.z);matrix.m[1][2]=2*(q.y*q.z-q.x*q.w);matrix.m[2][0]=2*(q.x*q.z-q.y*q.w);matrix.m[2][1]=2*(q.y*q.z+q.x*q.w);matrix.m[2][2]=1-2*(q.x*q.x+q.y*q.y);matrix.m[0][3]=p.x;matrix.m[1][3]=p.y;matrix.m[2][3]=p.z;return matrix;}

class Device:public vr::ITrackedDeviceServerDriver {
protected:vr::TrackedDeviceIndex_t index=vr::k_unTrackedDeviceIndexInvalid;vr::PropertyContainerHandle_t properties=0;
public:
 void Deactivate()override{index=vr::k_unTrackedDeviceIndexInvalid;}
 void EnterStandby()override{}
 void* GetComponent(const char*)override{return nullptr;}
 void DebugRequest(const char*,char* response,uint32_t size)override{if(response&&size)*response=0;}
 void base(uint32_t id,const char* serial,const char* model){index=id;properties=vr::VRProperties()->TrackedDeviceToPropertyContainer(id);auto* p=vr::VRProperties();p->SetStringProperty(properties,vr::Prop_TrackingSystemName_String,"stearlight-quest");p->SetStringProperty(properties,vr::Prop_ModelNumber_String,model);p->SetStringProperty(properties,vr::Prop_ManufacturerName_String,"Meta");p->SetStringProperty(properties,vr::Prop_SerialNumber_String,serial);p->SetUint64Property(properties,vr::Prop_CurrentUniverseId_Uint64,2);p->SetBoolProperty(properties,vr::Prop_DeviceIsWireless_Bool,true);p->SetBoolProperty(properties,vr::Prop_DeviceCanPowerOff_Bool,false);}
 virtual void frame()=0;
};
class Headset final:public Device,public vr::IVRDisplayComponent {
 // SteamVR 2.19's Frame settings use this HMD capability to expose the
 // per-application haptics switch and strength slider. SteamVR owns the
 // settings and supplies the resulting amplitude in its haptic events.
 static constexpr auto supportsHapticsSettings = static_cast<vr::ETrackedDeviceProperty>(2136);
 // Prop_Hmd_AppPreferencesSectionName_String is newer than our OpenVR SDK.
 // SteamVR uses it to select a section in vrpreferences.json.
 static constexpr auto appPreferencesSection = static_cast<vr::ETrackedDeviceProperty>(2120);
 vr::VRInputComponentHandle_t proximity=0;std::chrono::steady_clock::time_point lastBattery{};int lastBatteryPercent=-2;bool lastCharging=false;
 bool haveProximity=false,lastProximity=false,haveEyes=false,haveProjection=false,havePlaySpace=false;float lastRate=0,lastIpd=-1;vr::HmdMatrix34_t lastEyes[2]{};float lastFov[2][4]{};
public:
 vr::EVRInitError Activate(uint32_t id)override{
  haveProximity=haveEyes=haveProjection=false;lastRate=0;lastIpd=-1;lastBattery={};lastBatteryPercent=-2;
  havePlaySpace=false;
  base(id,hmdSerial.c_str(),quest::headsetName(headset));auto* p=vr::VRProperties();bool camera=access("/run/stearlight/quest/passthrough.supported",F_OK)==0;p->SetBoolProperty(properties,vr::Prop_Hmd_SupportsRoomViewDirect_Bool,camera);p->SetBoolProperty(properties,vr::Prop_HasCamera_Bool,camera);p->SetInt32Property(properties,vr::Prop_NumCameras_Int32,camera?1:0);p->SetStringProperty(properties,vr::Prop_RenderModelName_String,"generic_hmd");p->SetStringProperty(properties,vr::Prop_ResourceRoot_String,"stearlight-quest");p->SetStringProperty(properties,vr::Prop_AdditionalDeviceSettingsPath_String,"{stearlight-quest}/frame_hmd_additional.vrsettings");p->SetStringProperty(properties,vr::Prop_RegisteredDeviceType_String,(std::string("stearlight-quest/")+quest::headsetId(headset)).c_str());p->SetInt32Property(properties,vr::Prop_HmdTrackingStyle_Int32,vr::HmdTrackingStyle_InsideOutCameras);p->SetFloatProperty(properties,vr::Prop_DisplayFrequency_Float,state.refresh_hz);p->SetFloatProperty(properties,vr::Prop_SecondsFromVsyncToPhotons_Float,0);p->SetBoolProperty(properties,vr::Prop_IsOnDesktop_Bool,true);p->SetBoolProperty(properties,vr::Prop_HasDisplayComponent_Bool,true);p->SetBoolProperty(properties,vr::Prop_HasDriverDirectModeComponent_Bool,false);p->SetBoolProperty(properties,vr::Prop_HasVirtualDisplayComponent_Bool,false);p->SetBoolProperty(properties,vr::Prop_ContainsProximitySensor_Bool,true);p->SetInt32Property(properties,vr::Prop_ExpectedControllerCount_Int32,2);vr::VRDriverInput()->CreateBooleanComponent(properties,"/proximity",&proximity);
  p->SetBoolProperty(properties,supportsHapticsSettings,true);
  p->SetStringProperty(properties,appPreferencesSection,"stearlight_quest");
  frame();return vr::VRInitError_None;
 }
 void* GetComponent(const char* version)override{return version&&!strcmp(version,vr::IVRDisplayComponent_Version)?static_cast<vr::IVRDisplayComponent*>(this):nullptr;}
 void GetWindowBounds(int32_t* x,int32_t* y,uint32_t* w,uint32_t* h)override{*x=*y=0;*w=state.width*2;*h=state.height;}
 bool IsDisplayOnDesktop()override{return true;}bool IsDisplayRealDisplay()override{return false;}
 void GetRecommendedRenderTargetSize(uint32_t* w,uint32_t* h)override{*w=state.width;*h=state.height;}
 void GetEyeOutputViewport(vr::EVREye eye,uint32_t* x,uint32_t* y,uint32_t* w,uint32_t* h)override{*x=eye==vr::Eye_Left?0:state.width;*y=0;*w=state.width;*h=state.height;}
 void GetProjectionRaw(vr::EVREye eye,float* left,float* right,float* top,float* bottom)override{auto p=quest::eyeProjection(state.fov[eye==vr::Eye_Left?0:1]);*left=p.left;*right=p.right;*top=p.top;*bottom=p.bottom;}
 vr::DistortionCoordinates_t ComputeDistortion(vr::EVREye,float u,float v)override{vr::DistortionCoordinates_t result{};result.rfRed[0]=result.rfGreen[0]=result.rfBlue[0]=u;result.rfRed[1]=result.rfGreen[1]=result.rfBlue[1]=v;return result;}
 bool ComputeInverseDistortion(vr::HmdVector2_t* out,vr::EVREye,uint32_t,float u,float v)override{if(!out)return false;out->v[0]=u;out->v[1]=v;return true;}
 vr::DriverPose_t GetPose()override{auto p=trackedPose(state.headset);p.deviceIsConnected=true;questMotionVelocity(sharedMotion,state.predicted_time_ns,p.poseIsValid&&state.session_visible,p.vecVelocity,p.vecAngularVelocity);return p;}
 void frame()override{
  if(index==vr::k_unTrackedDeviceIndexInvalid)return;
  if(!havePlaySpace&&access("/run/stearlight/quest/play-space.vrchap",R_OK)==0){
   vr::VRProperties()->SetStringProperty(properties,vr::Prop_DriverProvidedChaperonePath_String,"/run/stearlight/quest/play-space.vrchap");havePlaySpace=true;
   vr::VRDriverLog()->Log("stearlight-quest: OpenXR seated/standing calibration registered");
  }
  bool focused=state.session_focused!=0;
  if(!haveProximity||focused!=lastProximity){vr::VRDriverInput()->UpdateBooleanComponent(proximity,focused,0);lastProximity=focused;haveProximity=true;}
  vr::VRServerDriverHost()->TrackedDevicePoseUpdated(index,GetPose(),sizeof(vr::DriverPose_t));
  if(quest::validEyeFov(state.fov[0])&&quest::validEyeFov(state.fov[1])){
   bool changed=!haveProjection;
   for(int eye=0;eye<2;eye++)for(int edge=0;edge<4;edge++)changed=changed||std::fabs(state.fov[eye][edge]-lastFov[eye][edge])>1e-5f;
   if(changed){
    vr::HmdRect2_t rects[2];
    for(int eye=0;eye<2;eye++){auto p=quest::eyeProjection(state.fov[eye]);rects[eye]={{{p.left,p.top}},{{p.right,p.bottom}}};}
    vr::VRServerDriverHost()->SetDisplayProjectionRaw(index,rects[0],rects[1]);
    memcpy(lastFov,state.fov,sizeof(lastFov));haveProjection=true;
   }
  }
  if((state.headset.flags&3)==3){
   vr::HmdMatrix34_t eyes[]={eyeToHead(0),eyeToHead(1)};bool changed=!haveEyes;
   for(int eye=0;eye<2;eye++)for(int row=0;row<3;row++)for(int column=0;column<4;column++)changed=changed||std::fabs(eyes[eye].m[row][column]-lastEyes[eye].m[row][column])>1e-5f;
   if(changed){vr::VRServerDriverHost()->SetDisplayEyeToHead(index,eyes[0],eyes[1]);memcpy(lastEyes,eyes,sizeof(eyes));haveEyes=true;}
   float ipd=std::fabs(eyes[1].m[0][3]-eyes[0].m[0][3]);
   if(std::fabs(ipd-lastIpd)>1e-5f){vr::VRProperties()->SetFloatProperty(properties,vr::Prop_UserIpdMeters_Float,ipd);lastIpd=ipd;}
  }
  if(state.refresh_hz>0&&state.refresh_hz!=lastRate){
   auto* p=vr::VRProperties();p->SetFloatProperty(properties,vr::Prop_DisplayFrequency_Float,state.refresh_hz);
   // vrlink requires a nonempty frequency list before activating the remote
   // HMD. Advertise the actual active OpenXR rate; runtime switching is not
   // exposed by this driver yet.
   p->SetProperty(properties,vr::Prop_DisplayAvailableFrameRates_Float_Array,&state.refresh_hz,sizeof(state.refresh_hz),vr::k_unFloatPropertyTag);
   p->SetBoolProperty(properties,vr::Prop_DisplaySupportsMultipleFramerates_Bool,false);
   p->SetBoolProperty(properties,vr::Prop_DisplaySupportsRuntimeFramerateChange_Bool,false);lastRate=state.refresh_hz;
  }
  auto now=std::chrono::steady_clock::now();if(now-lastBattery<std::chrono::seconds(1))return;lastBattery=now;
  std::ifstream file("/run/stearlight/quest/device.json");std::string json((std::istreambuf_iterator<char>(file)),{});
  auto key=json.find("\"battery_percent\":");if(key==std::string::npos)return;
  int value=std::atoi(json.c_str()+key+18);bool present=value>=0&&value<=100;
  key=json.find("\"charging\":");bool charging=key!=std::string::npos&&json.compare(key+11,4,"true")==0;
  if(value==lastBatteryPercent&&charging==lastCharging)return;
  float fraction=present?value/100.f:0;
  // Publish related properties together. Never expose an absent percentage as -1
  // or notify consumers that a battery exists before its percentage is ready.
  vr::PropertyWrite_t writes[3]{};
  writes[0]={vr::Prop_DeviceBatteryPercentage_Float,present?vr::PropertyWrite_Set:vr::PropertyWrite_Erase,vr::TrackedProp_Success,&fraction,sizeof(fraction),vr::k_unFloatPropertyTag,vr::TrackedProp_Success};
  writes[1]={vr::Prop_DeviceIsCharging_Bool,vr::PropertyWrite_Set,vr::TrackedProp_Success,&charging,sizeof(charging),vr::k_unBoolPropertyTag,vr::TrackedProp_Success};
  writes[2]={vr::Prop_DeviceProvidesBatteryStatus_Bool,vr::PropertyWrite_Set,vr::TrackedProp_Success,&present,sizeof(present),vr::k_unBoolPropertyTag,vr::TrackedProp_Success};
  if(vr::VRPropertiesRaw()->WritePropertyBatch(properties,writes,3)==vr::TrackedProp_Success){lastBatteryPercent=value;lastCharging=charging;}

 }
};
class Controller final:public Device {
 int hand;std::string identifier;bool plusMode=false;std::array<vr::VRInputComponentHandle_t,7> clicks{};vr::VRInputComponentHandle_t trigger=0,squeeze=0,x=0,y=0,touch=0,haptic=0;
 vr::VRInputComponentHandle_t skeleton=0;bool skeletonReported=false;
 bool haveInputs=false,gripped=false,handMode=false;vr::VRInputComponentHandle_t gripClick=0,bumper=0,menu=0;bool previousMenu=false;std::array<bool,8> previousClicks{};std::array<float,4> previousScalars{};
public:
 explicit Controller(int value):hand(value){}
 const char* serial(){identifier=quest::headsetSerial(headset,hand?"RIGHT":"LEFT");return identifier.c_str();}
 bool acceptsHaptic(const vr::VREvent_HapticVibration_t& event)const{return haptic&&event.componentHandle==haptic&&event.containerHandle==properties;}
 vr::EVRInitError Activate(uint32_t id)override{
  haveInputs=false;gripped=false;previousMenu=false;handMode=false;
  skeleton=0;skeletonReported=false;
  plusMode=quest::touchPlus(headset);
  base(id,serial(),plusMode?(hand?"Meta Quest Touch Plus (Right Controller)":"Meta Quest Touch Plus (Left Controller)"):(hand?"Oculus Quest2 (Right Controller)":"Oculus Quest2 (Left Controller)"));auto* p=vr::VRProperties();p->SetStringProperty(properties,vr::Prop_RenderModelName_String,quest::controllerModel(plusMode,hand));p->SetStringProperty(properties,vr::Prop_ResourceRoot_String,"frame_controller");p->SetStringProperty(properties,vr::Prop_InputProfilePath_String,"{frame_controller}/input/frame_controller_profile.json");p->SetStringProperty(properties,vr::Prop_ControllerType_String,"frame_controller");p->SetInt32Property(properties,vr::Prop_ControllerRoleHint_Int32,hand?vr::TrackedControllerRole_RightHand:vr::TrackedControllerRole_LeftHand);p->SetBoolProperty(properties,vr::Prop_DeviceProvidesBatteryStatus_Bool,false);
  // SteamVR 2.18's Frame profile gates its gamepad mode on property 2117.
  // This property is present in Valve's runtime, ahead of our public SDK.
  p->SetBoolProperty(properties,static_cast<vr::ETrackedDeviceProperty>(2117),true);
  auto error=sharedHands?vr::VRDriverInput()->CreateSkeletonComponent(properties,hand?"/input/skeleton/right":"/input/skeleton/left",hand?"/skeleton/hand/right":"/skeleton/hand/left","/pose/raw",vr::VRSkeletalTracking_Full,nullptr,0,&skeleton):vr::VRInputError_None;
  if(error!=vr::VRInputError_None)skeleton=0;
  vr::VRDriverInput()->CreateBooleanComponent(properties,"/input/bumper/click",&bumper);
  vr::VRDriverInput()->CreateBooleanComponent(properties,hand?"/input/menu/click":"/input/view/click",&menu);
  const char* paths[]={"/input/a/click","/input/b/click","/input/x/click","/input/y/click","/input/thumbstick/click","/input/system/click","/input/trigger/click"};for(int i=0;i<7;i++)vr::VRDriverInput()->CreateBooleanComponent(properties,paths[i],&clicks[i]);vr::VRDriverInput()->CreateBooleanComponent(properties,"/input/grip/click",&gripClick);vr::VRDriverInput()->CreateBooleanComponent(properties,"/input/trigger/touch",&touch);vr::VRDriverInput()->CreateScalarComponent(properties,"/input/trigger/value",&trigger,vr::VRScalarType_Absolute,vr::VRScalarUnits_NormalizedOneSided);vr::VRDriverInput()->CreateScalarComponent(properties,"/input/grip/value",&squeeze,vr::VRScalarType_Absolute,vr::VRScalarUnits_NormalizedOneSided);vr::VRDriverInput()->CreateScalarComponent(properties,"/input/thumbstick/x",&x,vr::VRScalarType_Absolute,vr::VRScalarUnits_NormalizedTwoSided);vr::VRDriverInput()->CreateScalarComponent(properties,"/input/thumbstick/y",&y,vr::VRScalarType_Absolute,vr::VRScalarUnits_NormalizedTwoSided);vr::VRDriverInput()->CreateHapticComponent(properties,"/output/haptic",&haptic);return vr::VRInitError_None;
 }
 vr::DriverPose_t GetPose()override{
  auto model=quest::controllerModelPose(state.grip[hand],state.aim[hand],hand);auto p=trackedPose(model);
  bool aim=quest::controllerUsesAim(state.grip[hand],state.aim[hand]);
  auto* motion=controllerMotion?controllerMotion+hand+(aim?2:0):nullptr;
  quest::controllerModelVelocity(motion,state.predicted_time_ns,aim?state.aim[hand]:state.grip[hand],model,state.session_visible,p.vecVelocity,p.vecAngularVelocity);return p;
 }
 void frame()override{
  if(index==vr::k_unTrackedDeviceIndexInvalid)return;
  bool nextHand=state.grip[hand].flags?(state.grip[hand].flags&QUEST_POSE_HAND)!=0:handMode;
  bool nextPlus=state.grip[hand].flags&&!nextHand?(state.grip[hand].flags&QUEST_POSE_TOUCH_PLUS)!=0:plusMode;
  if(nextHand!=handMode||nextPlus!=plusMode){
   plusMode=nextPlus;
   vr::VRProperties()->SetStringProperty(properties,vr::Prop_RenderModelName_String,nextHand?"{stearlight-quest}quest_hand_pointer":quest::controllerModel(plusMode,hand));
   vr::VRProperties()->SetBoolProperty(properties,static_cast<vr::ETrackedDeviceProperty>(2117),!nextHand);
   handMode=nextHand;
  }
  vr::VRServerDriverHost()->TrackedDevicePoseUpdated(index,GetPose(),sizeof(vr::DriverPose_t));
  if(handMode&&skeleton){
   vr::VRBoneTransform_t bones[31];
   if(quest::handSkeleton(handState.hands[hand],state.grip[hand],hand,bones)){
    auto* input=vr::VRDriverInput();
    auto result=input->UpdateSkeletonComponent(skeleton,vr::VRSkeletalMotionRange_WithoutController,bones,31);
    input->UpdateSkeletonComponent(skeleton,vr::VRSkeletalMotionRange_WithController,bones,31);
    if(result==vr::VRInputError_None&&!skeletonReported){vr::VRDriverLog()->Log(hand?"Quest right hand: real 31-bone skeleton active":"Quest left hand: real 31-bone skeleton active");skeletonReported=true;}
   }
  }
  const auto input=quest::controllerInput(state,hand),left=quest::controllerInput(state,0);
  uint32_t mapped=quest::frameButtons(input,left,hand);
  std::array<bool,8> buttons{};for(int i=0;i<6;i++)buttons[i]=(mapped&(1u<<i))!=0;
  buttons[6]=input.trigger>.75f;buttons[7]=input.touches!=0;
  for(int i=0;i<8;i++)if(!haveInputs||buttons[i]!=previousClicks[i])vr::VRDriverInput()->UpdateBooleanComponent(i<7?clicks[i]:touch,buttons[i],0);
  bool nextGrip=input.squeeze>(gripped?.7f:.8f);if(!haveInputs||nextGrip!=gripped){vr::VRDriverInput()->UpdateBooleanComponent(gripClick,nextGrip,0);vr::VRDriverInput()->UpdateBooleanComponent(bumper,nextGrip,0);}gripped=nextGrip;
  // Touch has no separate View/Menu keys. Grip + stick click supplies them
  // without taking over the left system button or the existing VR paths.
  bool nextMenu=gripped&&(input.buttons&QUEST_THUMBSTICK);
  if(!haveInputs||nextMenu!=previousMenu)vr::VRDriverInput()->UpdateBooleanComponent(menu,nextMenu,0);
  previousMenu=nextMenu;
  std::array<float,4> scalars={input.trigger,input.squeeze,input.x,input.y};
  vr::VRInputComponentHandle_t handles[]={trigger,squeeze,x,y};
  // Compare with the last value actually sent. Ignore sub-per-mille sensor
  // noise without losing slow accumulated motion or exact release/endpoints.
  for(int i=0;i<4;i++)if(!haveInputs||std::fabs(scalars[i]-previousScalars[i])>=.001f||
      (scalars[i]!=previousScalars[i]&&(scalars[i]==0||std::fabs(scalars[i])==1))){
   vr::VRDriverInput()->UpdateScalarComponent(handles[i],scalars[i],0);previousScalars[i]=scalars[i];
  }
  previousClicks=buttons;haveInputs=true;
 }
};
// Extra devices have stable identities, independent of the two hand controllers.
// An untracked/occluded physical controller is disconnected, never frozen.
class ControllerTrackers {
 class Tracker final:public Device {
  QuestPose source{};bool connected=false;uint64_t timestamp=0;std::string id;
 public:
  const char* serial(int hand){id=quest::headsetSerial(headset,hand?"TRACKER-RIGHT":"TRACKER-LEFT");return id.c_str();}
  vr::EVRInitError Activate(uint32_t value)override{
   base(value,id.c_str(),"Quest controller tracker (Vive-compatible)");
   auto* p=vr::VRProperties();
   p->SetStringProperty(properties,vr::Prop_ControllerType_String,"vive_tracker");
   p->SetStringProperty(properties,vr::Prop_RenderModelName_String,"{htc}vr_tracker_vive_3_0");
   p->SetStringProperty(properties,vr::Prop_InputProfilePath_String,"{htc}/input/vive_tracker_profile.json");
   p->SetStringProperty(properties,vr::Prop_ResourceRoot_String,"htc");
   p->SetStringProperty(properties,vr::Prop_RegisteredDeviceType_String,id.c_str());
   p->SetInt32Property(properties,vr::Prop_ControllerRoleHint_Int32,vr::TrackedControllerRole_Invalid);
   return vr::VRInitError_None;
  }
  void update(const QuestPose& pose,uint64_t time,bool enabled){source=pose;timestamp=time;connected=enabled;frame();}
  vr::DriverPose_t GetPose()override{
   auto p=trackedPose(source);timespec now{};clock_gettime(CLOCK_MONOTONIC,&now);
   uint64_t ns=uint64_t(now.tv_sec)*1000000000+now.tv_nsec;
   bool valid=connected&&questTrackerPoseValid(source,timestamp,ns);
   if(!valid){QuestPose safe{};safe.orientation[3]=1;p=trackedPose(safe);}
   p.poseTimeOffset=valid?(static_cast<double>(timestamp)-static_cast<double>(ns))*1e-9:0;
   p.deviceIsConnected=p.poseIsValid=valid;p.result=valid?vr::TrackingResult_Running_OK:vr::TrackingResult_Running_OutOfRange;
   return p;
  }
  void frame()override{if(index!=vr::k_unTrackedDeviceIndexInvalid)vr::VRServerDriverHost()->TrackedDevicePoseUpdated(index,GetPose(),sizeof(vr::DriverPose_t));}
 } devices[2];
 const QuestTrackers* shared=nullptr;bool registered[2]{};std::chrono::steady_clock::time_point checked{};
public:
 void frame(){
  if(!shared){auto now=std::chrono::steady_clock::now();if(now-checked<std::chrono::seconds(1))return;checked=now;int fd=open("/run/stearlight/quest/controller-trackers",O_RDONLY|O_CLOEXEC);if(fd>=0){struct stat st{};
   if(!fstat(fd,&st)&&st.st_size==sizeof(QuestTrackers)){auto p=mmap(nullptr,sizeof(QuestTrackers),PROT_READ,MAP_SHARED,fd,0);if(p!=MAP_FAILED)shared=static_cast<const QuestTrackers*>(p);}close(fd);}}
  QuestTrackers sample;if(!questReadTrackers(shared,sample))sample.enabled=0;
  for(int i=0;i<2;i++){
   if(sample.enabled&&!registered[i])registered[i]=vr::VRServerDriverHost()->TrackedDeviceAdded(devices[i].serial(i),vr::TrackedDeviceClass_GenericTracker,&devices[i]);
   if(registered[i])devices[i].update(sample.poses[i],sample.predicted_monotonic_ns,sample.enabled&&state.session_visible);
  }
 }
 void shutdown(){for(auto& device:devices)device.Deactivate();if(shared)munmap(const_cast<QuestTrackers*>(shared),sizeof(QuestTrackers));shared=nullptr;registered[0]=registered[1]=false;}
};
class Provider final:public vr::IServerTrackedDeviceProvider {
 Headset head;Controller left{0},right{1};ControllerTrackers trackers;
 int hapticSocket=-1;
 QuestGamepadState* gamepad=nullptr;
 bool leftGamepad=false,rightGamepad=false;
 std::chrono::steady_clock::time_point gamepadModeRead{};
 uint32_t measuredSequence=0,measuredCalls=0,measuredSamples=0;
 bool havePublished=false;uint32_t publishedSequence=0;
 std::chrono::steady_clock::time_point measuredSince=std::chrono::steady_clock::now();
public:
 vr::EVRInitError Init(vr::IVRDriverContext* context)override{VR_INIT_SERVER_DRIVER_CONTEXT(context);int fd=open("/run/stearlight/quest/tracking",O_RDONLY|O_CLOEXEC);if(fd<0)return vr::VRInitError_Driver_Failed;struct stat info{};if(fstat(fd,&info)||info.st_size!=sizeof(QuestTracking)){close(fd);return vr::VRInitError_Driver_Failed;}shared=static_cast<QuestTracking*>(mmap(nullptr,sizeof(QuestTracking),PROT_READ,MAP_SHARED,fd,0));close(fd);if(shared==MAP_FAILED){shared=nullptr;return vr::VRInitError_Driver_Failed;}if(!readTracking()||!state.width||!state.height)return vr::VRInitError_Driver_Failed;openHands();openMotion();openControllerMotion();headset=quest::readHeadsetProfile();hmdSerial=quest::headsetSerial(headset,"HMD");if(!vr::VRServerDriverHost()->TrackedDeviceAdded(hmdSerial.c_str(),vr::TrackedDeviceClass_HMD,&head)||!vr::VRServerDriverHost()->TrackedDeviceAdded(left.serial(),vr::TrackedDeviceClass_Controller,&left)||!vr::VRServerDriverHost()->TrackedDeviceAdded(right.serial(),vr::TrackedDeviceClass_Controller,&right))return vr::VRInitError_Driver_Failed;vr::VRDriverLog()->Log("stearlight-quest: real OpenXR headset/controllers registered");return vr::VRInitError_None;}
 void Cleanup()override{trackers.shutdown();head.Deactivate();left.Deactivate();right.Deactivate();if(gamepad){quest::publishGamepad(gamepad,QuestGamepadState{});munmap(gamepad,sizeof(*gamepad));gamepad=nullptr;}if(hapticSocket>=0)close(hapticSocket);hapticSocket=-1;if(shared)munmap(const_cast<QuestTracking*>(shared),sizeof(QuestTracking));shared=nullptr;if(sharedMotion)munmap(const_cast<QuestMotion*>(sharedMotion),sizeof(QuestMotion));sharedMotion=nullptr;if(controllerMotion)munmap(const_cast<QuestMotion*>(controllerMotion),sizeof(QuestMotion)*QUEST_CONTROLLER_MOTION_COUNT);controllerMotion=nullptr;if(sharedHands)munmap(const_cast<QuestHands*>(sharedHands),sizeof(QuestHands));sharedHands=nullptr;handState={};VR_CLEANUP_SERVER_DRIVER_CONTEXT();}
 const char* const* GetInterfaceVersions()override{return vr::k_InterfaceVersions;}
 void RunFrame()override{
  ++measuredCalls;
  if(readTracking()){
   if(!gamepad){
    int fd=open("/run/stearlight/quest/gamepad",O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    if(fd>=0){if(ftruncate(fd,sizeof(QuestGamepadState))==0){void* mapping=mmap(nullptr,sizeof(QuestGamepadState),PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);if(mapping!=MAP_FAILED){gamepad=static_cast<QuestGamepadState*>(mapping);*gamepad=QuestGamepadState{};}}close(fd);}
   }
   auto now=std::chrono::steady_clock::now();
   if(now-gamepadModeRead>=std::chrono::milliseconds(100)){
    vr::EVRSettingsError error;
    leftGamepad=vr::VRSettings()->GetBool("stearlight_quest","gamepad_left",&error)&&error==vr::VRSettingsError_None;
    rightGamepad=vr::VRSettings()->GetBool("stearlight_quest","gamepad_right",&error)&&error==vr::VRSettingsError_None;
    gamepadModeRead=now;
   }
   if(state.sequence!=measuredSequence){measuredSequence=state.sequence;++measuredSamples;}
   // OpenXR writes at the headset rate. Re-reading a sample must not repeat
   // SteamVR property/input work, but haptics below are polled on every call.
   if(!havePublished||publishedSequence!=state.sequence){
    if(!questReadHands(sharedHands,handState))handState={};
    uint64_t ns=std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    if(handState.predicted_monotonic_ns>ns+100000000||ns>handState.predicted_monotonic_ns+250000000)handState={};
    head.frame();left.frame();right.frame();trackers.frame();
    if(gamepad)quest::publishGamepad(gamepad,quest::gamepadState(state,leftGamepad,rightGamepad,std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count()));
    // Publish poses before waking the compositor. Waking it first races its
    // render-pose lookup against this sample and intermittently renders the
    // preceding head pose while Android already has the new OpenXR sample.
    if(state.session_visible&&state.predicted_monotonic_ns&&state.refresh_hz>0)
     vr::VRServerDriverHost()->VsyncEvent(0);
    publishedSequence=state.sequence;havePublished=true;
   }
  }
  auto measuredNow=std::chrono::steady_clock::now();double measuredSeconds=std::chrono::duration<double>(measuredNow-measuredSince).count();
  if(measuredSeconds>=10){char message[160];snprintf(message,sizeof(message),"Quest tracking: %.1f calls/s, %.1f new samples/s",measuredCalls/measuredSeconds,measuredSamples/measuredSeconds);vr::VRDriverLog()->Log(message);measuredCalls=measuredSamples=0;measuredSince=measuredNow;}
  vr::VREvent_t event;
  while(vr::VRServerDriverHost()->PollNextEvent(&event,sizeof(event))){
   if(event.eventType!=vr::VREvent_Input_HapticVibration)continue;
   const auto& vibration=event.data.hapticVibration;
   int hand=left.acceptsHaptic(vibration)?0:right.acceptsHaptic(vibration)?1:-1;
   if(hand<0)continue;
   if(hapticSocket<0){
    hapticSocket=socket(AF_UNIX,SOCK_DGRAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
    if(hapticSocket<0)continue;
    // PRoot translates the guest socket path in connect(). A destination
    // passed directly to sendto() never reaches Android's haptics bridge.
    sockaddr_un address{};
    address.sun_family=AF_UNIX;
    strcpy(address.sun_path,"/run/stearlight/quest/haptics.sock");
    if(connect(hapticSocket,reinterpret_cast<sockaddr*>(&address),sizeof(address))<0){
     close(hapticSocket);
     hapticSocket=-1;
     continue;
    }
   }
   QuestHaptic packet{QUEST_BRIDGE_MAGIC,static_cast<uint32_t>(hand),vibration.fDurationSeconds,vibration.fFrequency,vibration.fAmplitude};
   // SteamVR emits zero-duration overlay ticks with positive amplitude.
   // Give those ticks a short Touch pulse at the runtime's default frequency.
   // Zero-amplitude stops and timed haptics keep their original parameters.
   if(packet.duration_seconds==0.f&&packet.amplitude>0.f){
    packet.duration_seconds=.020f;
    packet.frequency=0.f;
   }
   if(send(hapticSocket,&packet,sizeof(packet),MSG_NOSIGNAL)<0){
    close(hapticSocket);
    hapticSocket=-1;
   }
  }
 }
 bool ShouldBlockStandbyMode()override{return false;}void EnterStandby()override{}void LeaveStandby()override{}
};
Provider provider;
}
extern "C" __attribute__((visibility("default"))) void* HmdDriverFactory(const char* name,int* result){if(name&&!strcmp(name,vr::IServerTrackedDeviceProvider_Version))return &provider;if(result)*result=vr::VRInitError_Init_InterfaceNotFound;return nullptr;}
