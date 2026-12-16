// Run on Quest while the dashboard is visible. Exercises the real capture hook.
#include <X11/Xlib.h>
#include <X11/Xlibint.h>
#include <X11/extensions/XShm.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../linux/share-mirror.h"
extern char* program_invocation_short_name;

static size_t colored_pixels(const XImage* image){
 size_t colored=0;
 for(int y=0;y<image->height;y++){
  const char* row=image->data+(size_t)y*image->bytes_per_line;
  for(int x=0;x<image->width;x++,row+=4)if(row[0]||row[1]||row[2])colored++;
 }
 return colored;
}

static int verify_plain_x11(void* x,void* adapter,Display* display,Window root,struct QuestShareMirror* mirror){
 XImage*(*get_image)(Display*,Drawable,int,int,unsigned,unsigned,unsigned long,int)=dlsym(adapter,"XGetImage");
 void(*read_pixels)(Display*,char*,long)=dlsym(adapter,"_XReadPad");
 void*(*request)(Display*,CARD8,size_t)=dlsym(x,"_XGetRequest");
 Status(*reply)(Display*,xReply*,int,Bool)=dlsym(x,"_XReply");
 if(!get_image||!read_pixels||!request||!reply)return 0;
 XImage* image=get_image(display,root,0,0,QUEST_SHARE_WIDTH,QUEST_SHARE_HEIGHT,AllPlanes,ZPixmap);
 if(!image)return 0;
 uint64_t initial=__atomic_load_n(&mirror->frame,__ATOMIC_ACQUIRE);
 unsigned visible=0;
 for(int attempt=0;attempt<150&&visible<90;attempt++){
  // Match Steam's non-SHM capture. Reuse the image and read the raw reply.
  xGetImageReq* req=request(display,X_GetImage,sizeof(*req));
  if(!req)break;
  req->format=ZPixmap;req->drawable=root;req->x=0;req->y=0;
  req->width=image->width;req->height=image->height;req->planeMask=UINT32_MAX;
  xReply response;
  if(!reply(display,&response,0,False))break;
  long length=(long)response.generic.length*4;
  if(length!=(long)image->bytes_per_line*image->height)break;
  // Count only replies that replace the buffer, even when the scene is static.
  memset(image->data,0,(size_t)length);
  read_pixels(display,image->data,length);
  if(__atomic_load_n(&mirror->frame,__ATOMIC_ACQUIRE)!=initial&&colored_pixels(image)>1000)visible++;
  else usleep(100000);
 }
 image->f.destroy_image(image);
 return visible==90;
}

int main(void){
 void* x=dlopen("/usr/lib/aarch64-linux-gnu/libX11.so.6",RTLD_NOW);
 void* adapter=dlopen("/opt/quest/libquest_socket.so",RTLD_NOW);
 if(!x||!adapter){puts(dlerror());return 1;}
 void* gl=dlopen("/usr/lib/aarch64-linux-gnu/libGL.so.1",RTLD_NOW);if(!gl)return 8;
 void*(*proc)(const unsigned char*)=dlsym(adapter,"glXGetProcAddress");if(!proc)return 9;
 program_invocation_short_name="mirror-probe";
 if(!proc((const unsigned char*)"glXBindTexImageEXT"))return 10;
 program_invocation_short_name="steam";
 if(proc((const unsigned char*)"glXBindTexImageEXT")||!proc((const unsigned char*)"glGetString"))return 11;
 Display*(*open_display)(const char*)=dlsym(x,"XOpenDisplay");
 Window(*root)(Display*)=dlsym(x,"XDefaultRootWindow");
 Bool(*capture)(Display*,Drawable,XImage*,int,int,unsigned long)=dlsym(adapter,"XShmGetImage");
 Display* display=open_display(":0");if(!display||!capture)return 2;
 program_invocation_short_name="steam";
 XImage image={0};image.width=QUEST_SHARE_WIDTH;image.height=QUEST_SHARE_HEIGHT;image.bits_per_pixel=32;
 image.bytes_per_line=QUEST_SHARE_WIDTH*4;image.red_mask=0xff0000;image.green_mask=0xff00;image.blue_mask=0xff;
 image.data=calloc(QUEST_SHARE_HEIGHT,image.bytes_per_line);if(!image.data)return 3;
 struct QuestShareMirror* mirror=quest_share_map(1);if(!mirror)return 4;
 uint64_t initial=__atomic_load_n(&mirror->frame,__ATOMIC_ACQUIRE);
 for(int attempt=0;attempt<20;attempt++){
  if(!capture(display,root(display),&image,0,0,AllPlanes)){usleep(100000);continue;}
  size_t colored=colored_pixels(&image);
  uint64_t frame=__atomic_load_n(&mirror->frame,__ATOMIC_ACQUIRE);
  if(frame&&frame!=initial&&colored>1000){
   FILE* out=fopen("/run/stearlight/quest/share-mirror-test.bgra","wb");if(!out)return 6;
   fwrite(image.data,1,sizeof(mirror->pixels),out);fclose(out);
   printf("QUEST_SHARE_MIRROR_VERIFIED frame=%llu colored=%zu %dx%d\n",(unsigned long long)frame,colored,image.width,image.height);
   free(image.data);
   int fallback=verify_plain_x11(x,adapter,display,root(display),mirror);
   munmap(mirror,sizeof(*mirror));
   if(fallback){puts("QUEST_SHARE_X11_FALLBACK_VERIFIED");return 0;}
   fprintf(stderr,"No live compositor pixels reached the X11 fallback\n");return 12;
  }
  usleep(100000);
 }
 fprintf(stderr,"No live compositor pixels reached the sharing backend\n");return 7;
}
