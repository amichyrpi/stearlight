// Steam's GLX pixmap capture disconnects from Xvfb on this Zink runtime.
// Select Valve's X11 capture backend, supplying the actual compositor mirror.
#include <X11/Xlib.h>
#include <X11/extensions/XShm.h>
#include <pthread.h>
#include "share-mirror.h"
extern char* program_invocation_short_name;
static int quest_steam_capture(void){return program_invocation_short_name&&!strcmp(program_invocation_short_name,"steam");}
static void* quest_gl_proc(const unsigned char* name){
 typedef void*(*function)(const unsigned char*);static _Atomic(function) cached;
 function real=atomic_load(&cached);
 if(!real){void* lib=dlopen("libGL.so.1",RTLD_NOW|RTLD_NOLOAD);if(lib)real=(function)dlsym(lib,"glXGetProcAddress");if(real)atomic_store(&cached,real);}
 return real?real(name):NULL;
}
void* glXGetProcAddress(const unsigned char* name){
 if(quest_steam_capture()&&!strcmp((const char*)name,"glXBindTexImageEXT"))return NULL;
 return quest_gl_proc(name);
}
static int quest_capture_image(Display* display,Drawable drawable,const XImage* image){
 if(!quest_steam_capture()||!image||!image->data||image->width!=QUEST_SHARE_WIDTH||image->height!=QUEST_SHARE_HEIGHT||
    image->bits_per_pixel!=32||image->byte_order!=LSBFirst||image->red_mask!=0xff0000||image->blue_mask!=0xff||
    image->bytes_per_line<QUEST_SHARE_WIDTH*4)return 0;
 typedef Window(*root_function)(Display*);static root_function root;
 if(!root){void* lib=dlopen("libX11.so.6",RTLD_NOW|RTLD_NOLOAD);if(lib)root=(root_function)dlsym(lib,"XDefaultRootWindow");}
 return root&&drawable==root(display);
}
static int quest_copy_share_pixels(char* pixels){
 static struct QuestShareMirror* mirror;
 if(!mirror){mirror=quest_share_map(1);if(!mirror)return 0;}
 __atomic_store_n(&mirror->requested_ns,quest_share_now(),__ATOMIC_RELEASE);
 // Pace capture to fresh compositor frames instead of converting/encoding
 // the same image at the PC monitor's (often much higher) refresh rate.
 static _Thread_local uint64_t last_frame;
 uint32_t wait_sequence=__atomic_load_n(&mirror->sequence,__ATOMIC_ACQUIRE);
 if(__atomic_load_n(&mirror->frame,__ATOMIC_RELAXED)==last_frame){
  struct timespec timeout={0,50000000};
  syscall(SYS_futex,&mirror->sequence,FUTEX_WAIT,wait_sequence,&timeout,NULL,0);
 }
 for(int attempt=0;attempt<3;attempt++){
  uint32_t sequence=__atomic_load_n(&mirror->sequence,__ATOMIC_ACQUIRE);if(sequence&1)continue;
  uint64_t captured=__atomic_load_n(&mirror->frame,__ATOMIC_RELAXED);
  if(!captured)return 0;
  memcpy(pixels,mirror->pixels,sizeof(mirror->pixels));
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  if(sequence==__atomic_load_n(&mirror->sequence,__ATOMIC_ACQUIRE)){last_frame=captured;return 1;}
 }
 return 0;
}
// Keep an incomplete mirror read out of Steam's reusable XImage. Allocate
// one staging frame per capture thread and release it when the thread exits.
struct QuestRootCapture {
 Display* display;
 char* pixels;
 char staging[QUEST_SHARE_WIDTH*QUEST_SHARE_HEIGHT*4];
};
static _Thread_local struct QuestRootCapture* quest_root_capture;
static pthread_once_t quest_capture_key_once=PTHREAD_ONCE_INIT;
static pthread_key_t quest_capture_key;
static int quest_capture_key_ready;
static void quest_create_capture_key(void){quest_capture_key_ready=!pthread_key_create(&quest_capture_key,free);}

static struct QuestRootCapture* quest_capture_state(void){
 if(quest_root_capture)return quest_root_capture;
 pthread_once(&quest_capture_key_once,quest_create_capture_key);
 if(!quest_capture_key_ready)return NULL;
 struct QuestRootCapture* capture=malloc(sizeof(*capture));
 if(!capture)return NULL;
 if(pthread_setspecific(quest_capture_key,capture)){free(capture);return NULL;}
 capture->display=NULL;
 capture->pixels=NULL;
 quest_root_capture=capture;
 return capture;
}

static int quest_refresh_capture(struct QuestRootCapture* capture,XImage* image){
 if(!capture||!quest_copy_share_pixels(capture->staging))return 0;
 for(unsigned row=0;row<QUEST_SHARE_HEIGHT;row++)
  memcpy(image->data+(size_t)row*image->bytes_per_line,capture->staging+(size_t)row*QUEST_SHARE_WIDTH*4,QUEST_SHARE_WIDTH*4);
 return 1;
}
Bool XShmGetImage(Display* display,Drawable drawable,XImage* image,int x,int y,unsigned long mask){
 if(x==0&&y==0&&quest_capture_image(display,drawable,image)&&quest_refresh_capture(quest_capture_state(),image))return True;
 typedef Bool(*function)(Display*,Drawable,XImage*,int,int,unsigned long);static function real;
 if(!real){void* lib=dlopen("libXext.so.6",RTLD_NOW|RTLD_NOLOAD);if(lib)real=(function)dlsym(lib,"XShmGetImage");}
 return real?real(display,drawable,image,x,y,mask):False;
}
// With MIT-SHM unavailable, Steam allocates one root image through XGetImage.
// Subsequent captures refill that same buffer directly from X11 replies.
XImage* XGetImage(Display* display,Drawable drawable,int x,int y,unsigned width,unsigned height,unsigned long mask,int format){
 typedef XImage*(*function)(Display*,Drawable,int,int,unsigned,unsigned,unsigned long,int);static function real;
 if(!real){void* lib=dlopen("libX11.so.6",RTLD_NOW|RTLD_NOLOAD);if(lib)real=(function)dlsym(lib,"XGetImage");}
 XImage* image=real?real(display,drawable,x,y,width,height,mask,format):NULL;
 if(x==0&&y==0&&quest_capture_image(display,drawable,image)){
  struct QuestRootCapture* capture=quest_capture_state();
  if(capture&&image->bytes_per_line==QUEST_SHARE_WIDTH*4){
   capture->display=display;
   capture->pixels=image->data;
  }
  quest_refresh_capture(capture,image);
 }
 return image;
}
void _XReadPad(Display* display,char* pixels,long length){
 typedef void(*function)(Display*,char*,long);static _Atomic(function) cached;
 function real=atomic_load(&cached);
 if(!real){
  // Steam loads libX11 as a local dependency of steamui.so.
  void* lib=dlopen("libX11.so.6",RTLD_NOW|RTLD_NOLOAD);
  if(lib){real=(function)dlsym(lib,"_XReadPad");dlclose(lib);}
  if(!real)real=(function)dlsym(RTLD_NEXT,"_XReadPad");
  if(!real)return;
  atomic_store(&cached,real);
 }
 struct QuestRootCapture* capture=quest_root_capture;
 if(!capture||display!=capture->display||pixels!=capture->pixels||length!=(long)sizeof(capture->staging)){
  real(display,pixels,length);
  return;
 }
 // Consume the reply without replacing the last good picture with Xvfb's
 // black framebuffer when the compositor hasn't published a complete frame.
 real(display,capture->staging,length);
 if(quest_copy_share_pixels(capture->staging))memcpy(pixels,capture->staging,sizeof(capture->staging));
}
