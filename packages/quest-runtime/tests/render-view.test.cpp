#include "../linux/render_view.h"
#include "../linux/standing_origin.h"
#include <cassert>
#include <cstdio>
#include <limits>
static void near(float a,float b){assert(std::fabs(a-b)<1e-5f);}
int main(){
 for(int axis=0;axis<3;axis++)for(float angle:{0.f,.7f,3.14159265f})for(int eye=0;eye<2;eye++){
  float c=std::cos(angle),s=std::sin(angle),r[3][3]{};for(int i=0;i<3;i++)r[i][i]=1;
  int a=(axis+1)%3,b=(axis+2)%3;r[a][a]=r[b][b]=c;r[a][b]=-s;r[b][a]=s;
  float data[48]{};for(int i=0;i<4;i++)data[i*5]=1;
  auto* v=data+16;auto* p=data+32;float pos[]={eye?.23f:.17f,1.6f,-.8f};
  for(int i=0;i<3;i++){for(int j=0;j<3;j++)v[i*4+j]=r[j][i];for(int j=0;j<3;j++)v[i*4+3]-=v[i*4+j]*pos[j];}v[15]=1;
  float l=eye?-1.f:-1.15f,rr=eye?1.15f:1.f,u=1.11f,d=-1.19f;
  p[0]=2/(rr-l);p[2]=(rr+l)/(rr-l);p[5]=2/(u-d);p[6]=(u+d)/(u-d);p[10]=-1.001f;p[11]=-.1f;p[14]=-1;
  QuestGpuView out{};assert(quest::renderView(data,out));
  for(int i=0;i<3;i++)near(out.position[i],pos[i]);
  near(std::fabs(out.orientation[axis]),std::fabs(std::sin(angle/2)));near(std::fabs(out.orientation[3]),std::fabs(std::cos(angle/2)));
  near(std::tan(out.fov[0]),l);near(std::tan(out.fov[1]),rr);near(std::tan(out.fov[2]),u);near(std::tan(out.fov[3]),d);
  auto original=out;data[16]=std::numeric_limits<float>::quiet_NaN();assert(!quest::renderView(data,out));assert(!memcmp(&out,&original,sizeof(out)));
 }
 // A standing reset moves the virtual origin to a headset off-center in
 // Guardian. Reprojection must still use that headset's physical eye poses.
 float rawToStanding[3][4]={{0,0,1,-2},{0,1,0,0},{-1,0,0,1}};
 quest::StandingOrigin origin;
 assert(quest::standingToStage(rawToStanding,origin));
 QuestGpuView standing[2]={{{-.032f,1.6f,0},{0,0,0,1},{-1,1,1,-1}},
                            {{.032f,1.6f,0},{0,0,0,1},{-1,1,1,-1}}};
 QuestGpuPresent raw{};
 raw.pose_sequence=2;
 for(int i=0;i<2;i++){
  raw.views[i]=standing[i];
  raw.views[i].position[0]=1;
  raw.views[i].position[2]=2+standing[i].position[0];
  raw.views[i].orientation[1]=-std::sqrt(.5f);
  raw.views[i].orientation[3]=std::sqrt(.5f);
 }
 auto frame=raw;
 assert(quest::inStage(quest::StandingOrigin{},standing,frame,true)==quest::StageViews::Fallback);
 assert(!memcmp(&frame,&raw,sizeof(frame)));
 // The compositor can apply the reset before the monitor publishes it.
 assert(quest::inStage(quest::StandingOrigin{},standing,frame,false)==quest::StageViews::Fallback);
 assert(!memcmp(&frame,&raw,sizeof(frame)));
 // A fast turn about the same physical position must keep the rendered pose.
 QuestGpuView turning[]={raw.views[0],raw.views[1]};
 const float turned=std::atan2(raw.views[0].orientation[1],raw.views[0].orientation[3])+.3f;
 for(auto& eye:turning){eye.orientation[1]=std::sin(turned);eye.orientation[3]=std::cos(turned);}
 assert(quest::inStage(quest::StandingOrigin{},turning,frame,false)==quest::StageViews::Raw);
 assert(!memcmp(frame.views,turning,sizeof(turning)));
 frame=raw;
 assert(quest::inStage(origin,standing,frame,true)==quest::StageViews::Converted);
 for(int i=0;i<2;i++){
  for(int j=0;j<3;j++)near(frame.views[i].position[j],raw.views[i].position[j]);
  for(int j=0;j<4;j++)near(frame.views[i].orientation[j],raw.views[i].orientation[j]);
  assert(!memcmp(frame.views[i].fov,raw.views[i].fov,sizeof(frame.views[i].fov)));
 }
 assert(quest::inStage(origin,raw.views,frame,false)==quest::StageViews::Raw);
 rawToStanding[1][1]=-1;
 assert(!quest::standingToStage(rawToStanding,origin));
 puts("Rendered camera matrices: stereo origins, asymmetric FOV, all quaternion branches and invalid-input preservation pass");
}
