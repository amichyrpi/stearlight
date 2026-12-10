#pragma once
#include "render_view.h"
#include <algorithm>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

namespace quest {
inline constexpr char standingOriginPath[]="/run/stearlight/quest/standing-origin";
struct StandingOrigin {
 float rotation[3][3]={{1,0,0},{0,1,0},{0,0,1}};
 float translation[3]={};
 float orientation[4]={0,0,0,1};
};
struct StandingOriginState {
 uint32_t sequence;
 StandingOrigin transform;
};

inline StandingOriginState* mapStandingOrigin(bool writable) {
 int fd=open(standingOriginPath,(writable?(O_RDWR|O_CREAT):O_RDONLY)|O_CLOEXEC,0600);
 if(fd<0)return nullptr;
 struct stat data{};
 bool valid=writable?ftruncate(fd,sizeof(StandingOriginState))==0:
                      fstat(fd,&data)==0&&data.st_size==sizeof(StandingOriginState);
 void* mapped=valid?mmap(nullptr,sizeof(StandingOriginState),writable?(PROT_READ|PROT_WRITE):PROT_READ,
                         MAP_SHARED,fd,0):MAP_FAILED;
 close(fd);
 return mapped==MAP_FAILED?nullptr:static_cast<StandingOriginState*>(mapped);
}

// Invert SteamVR's raw-to-standing transform. Android's XR space is raw.
inline bool standingToStage(const float (&fromRaw)[3][4],StandingOrigin& result) {
 for(const auto& row:fromRaw)for(float v:row)if(!std::isfinite(v))return false;
 for(int i=0;i<3;i++)for(int j=0;j<3;j++){
  float dot=0;
  for(int k=0;k<3;k++)dot+=fromRaw[i][k]*fromRaw[j][k];
  if(std::fabs(dot-(i==j?1.f:0.f))>.001f)return false;
 }
 const auto& a=fromRaw[0];const auto& b=fromRaw[1];const auto& c=fromRaw[2];
 float det=a[0]*(b[1]*c[2]-b[2]*c[1])-a[1]*(b[0]*c[2]-b[2]*c[0])+a[2]*(b[0]*c[1]-b[1]*c[0]);
 if(std::fabs(det-1)>.001f)return false;
 for(int i=0;i<3;i++){
  result.translation[i]=0;
  for(int j=0;j<3;j++){
   result.rotation[i][j]=fromRaw[j][i];
   result.translation[i]-=result.rotation[i][j]*fromRaw[j][3];
  }
 }
 rotationQuaternion(result.rotation,result.orientation);
 return true;
}

inline QuestGpuView viewInStage(const StandingOrigin& origin,const QuestGpuView& view) {
 QuestGpuView result=view;
 for(int i=0;i<3;i++){
  result.position[i]=origin.translation[i];
  for(int j=0;j<3;j++)result.position[i]+=origin.rotation[i][j]*view.position[j];
 }
 const float* a=origin.orientation;const float* b=view.orientation;float* q=result.orientation;
 q[0]=a[3]*b[0]+a[0]*b[3]+a[1]*b[2]-a[2]*b[1];
 q[1]=a[3]*b[1]-a[0]*b[2]+a[1]*b[3]+a[2]*b[0];
 q[2]=a[3]*b[2]+a[0]*b[1]-a[1]*b[0]+a[2]*b[3];
 q[3]=a[3]*b[3]-a[0]*b[0]-a[1]*b[1]-a[2]*b[2];
 return result;
}

inline float viewDistance(const QuestGpuView& a,const QuestGpuView& b) {
 float distance=0,dot=0;
 for(int i=0;i<3;i++){float d=a.position[i]-b.position[i];distance+=d*d;}
 for(int i=0;i<4;i++)dot+=a.orientation[i]*b.orientation[i];
 return distance+2.f*(1.f-std::min(1.f,std::fabs(dot)));
}

// A frame already in flight can use the previous origin. Compare both
// interpretations against the raw poses sampled when this image was acquired.
enum class StageViews { Raw, Converted, Fallback };
inline StageViews inStage(const StandingOrigin& origin,const QuestGpuView (&views)[2],QuestGpuPresent& present,
                          bool originChanged) {
 QuestGpuView corrected[]={viewInStage(origin,views[0]),viewInStage(origin,views[1])};
 StageViews source=StageViews::Converted;
 if(present.pose_sequence){
  float raw=viewDistance(views[0],present.views[0])+viewDistance(views[1],present.views[1]);
  float stage=viewDistance(corrected[0],present.views[0])+viewDistance(corrected[1],present.views[1]);
  if(raw<=stage){corrected[0]=views[0];corrected[1]=views[1];stage=raw;source=StageViews::Raw;}
  // Only a frame spanning an origin change can need the acquisition fallback.
  // A fast turn with a stable origin must retain the actual rendered camera.
  if(originChanged&&stage>.12f)return StageViews::Fallback;
 }
 memcpy(present.views,corrected,sizeof(present.views));
 if(!present.pose_sequence)present.pose_sequence=1;
 return source;
}
}
