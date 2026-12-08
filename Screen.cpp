#include "Screen.h"
#include "Config.h"
#include <algorithm>
#include <cstring>
static SPIClass lcd(VSPI);
static SemaphoreHandle_t sharedMutex=nullptr;
SPIClass& panelBus(){return lcd;}
SemaphoreHandle_t panelBusMutex(){return sharedMutex;}
static Box previous{};
static uint8_t stripe[MOVW*16*3],zeros[960],pool[4096] __attribute__((aligned(4)));

// One assertion of D33 selects ALL four screens. No address or port per display.
// Do not hold this transaction while reading JPEG/PCM from a shared SD bus.
static void selectTFT(unsigned hz=TFT_HZ){
#if SD_PROFILE == 2
 xSemaphoreTake(sharedMutex,portMAX_DELAY);
#endif
 lcd.beginTransaction(SPISettings(hz,MSBFIRST,SPI_MODE0));digitalWrite(TFT_CS,LOW);
}
static void releaseTFT(){
 digitalWrite(TFT_CS,HIGH);lcd.endTransaction();
#if SD_PROFILE == 2
 xSemaphoreGive(sharedMutex);
#endif
}
static void cmd(uint8_t c){digitalWrite(TFT_DC,LOW);lcd.transfer(c);digitalWrite(TFT_DC,HIGH);}
static void reg(uint8_t c,const uint8_t* p,size_t n){cmd(c);if(n)lcd.writeBytes(p,n);}
static void addr(uint8_t c,int lo,int hi){uint8_t b[]={uint8_t(lo>>8),uint8_t(lo),uint8_t(hi>>8),uint8_t(hi)};reg(c,b,4);}
static void windowAt(int x,int y,int w,int h){addr(0x2a,x,x+w-1);addr(0x2b,y,y+h-1);cmd(0x2c);}
static void black(int x,int y,int w,int h){
 if(w<=0||h<=0)return;
 while(h>0){int rows=std::min(16,h);selectTFT();windowAt(x,y,w,rows);size_t total=size_t(w)*rows*3;
  while(total){size_t k=std::min(total,sizeof(zeros));lcd.writeBytes(zeros,k);total-=k;}
  releaseTFT();y+=rows;h-=rows;}
}
void panelClear(){black(0,0,MOVW,MOVH);previous={};}
void panelInit(){
 pinMode(CARD_CS,OUTPUT);digitalWrite(CARD_CS,HIGH);pinMode(TFT_CS,OUTPUT);digitalWrite(TFT_CS,HIGH);
 pinMode(TFT_DC,OUTPUT);digitalWrite(TFT_DC,HIGH);pinMode(TFT_RST,OUTPUT);digitalWrite(TFT_RST,HIGH);
 delay(10);digitalWrite(TFT_RST,LOW);delay(25);digitalWrite(TFT_RST,HIGH);delay(145);
#if SD_PROFILE == 2
 sharedMutex=xSemaphoreCreateMutex();configASSERT(sharedMutex);lcd.begin(TFT_SCK,CARD_MISO,TFT_MOSI,-1);
#else
 lcd.begin(TFT_SCK,-1,TFT_MOSI,-1);
#endif
 selectTFT(10000000);
 // ILI9488 SPI initialization from the original working TFT_eSPI profile; see Notices.
 static const uint8_t seq[]={0xe0,15,0,3,9,8,0x16,0xa,0x3f,0x78,0x4c,9,0xa,8,0x16,0x1a,0xf,
  0xe1,15,0,0x16,0x19,3,0xf,5,0x32,0x45,0x46,4,0xe,0xd,0x35,0x37,0xf,
  0xc0,2,0x17,0x15,0xc1,1,0x41,0xc5,3,0,0x12,0x80,0x3a,1,0x66,0xb0,1,0,0xb1,1,0xa0,
  0xb4,1,2,0xb6,3,2,2,0x3b,0xb7,1,0xc6,0xf7,4,0xa9,0x51,0x2c,0x82};
 for(size_t i=0;i<sizeof(seq);){uint8_t c=seq[i++],n=seq[i++];reg(c,seq+i,n);i+=n;}
 const uint8_t mode[]={0x48,0x08,0x88,0xc8};reg(0x36,&mode[DISPLAY_TRANSFORM],1);
 cmd(0x11);delay(125);cmd(0x29);delay(25);releaseTFT();panelClear();
}
static void clearDifference(Box o,Box n){
 if(!o.w)return;int l=std::max(o.x,n.x),r=std::min(o.x+o.w,n.x+n.w),t=std::max(o.y,n.y),b=std::min(o.y+o.h,n.y+n.h);
 if(r<=l||b<=t){black(o.x,o.y,o.w,o.h);return;}
 black(o.x,o.y,o.w,t-o.y);black(o.x,b,o.w,o.y+o.h-b);black(o.x,t,l-o.x,b-t);black(r,t,o.x+o.w-r,b-t);
}
struct Decode{Box box;uint32_t left;size_t(*rd)(void*,uint8_t*,size_t);void* dev;};
static size_t jpegIn(JDEC* j,uint8_t* dst,size_t n){auto& a=*static_cast<Decode*>(j->device);n=std::min(n,size_t(a.left));size_t got=a.rd(a.dev,dst,n);if(got>n)return 0;a.left-=got;return got;}
static int jpegOut(JDEC* j,void* data,JRECT* r){
 Box b=static_cast<Decode*>(j->device)->box;int l=r->left,t=r->top,w=r->right-l+1,h=r->bottom-t+1;
 if(r->right>=b.w||r->bottom>=b.h||h>16||w<=0||h<=0)return 0;
 auto* c=static_cast<uint8_t*>(data);
 for(int i=0;i<h;++i)memcpy(stripe+(i*b.w+l)*3,c+i*w*3,w*3);
 if(r->right+1==b.w){selectTFT();windowAt(b.x,b.y+t,b.w,h);lcd.writeBytes(stripe,b.w*h*3);releaseTFT();}return 1;
}
bool panelDraw(Box b,uint32_t bytes,size_t(*read)(void*,uint8_t*,size_t),void* dev){
 clearDifference(previous,b);bool ok=true;if(bytes){Decode ctx{b,bytes,read,dev};JDEC jd{};
  ok=jd_prepare(&jd,jpegIn,pool,sizeof(pool),&ctx)==JDR_OK&&jd.width==b.w&&jd.height==b.h&&jd_decomp(&jd,jpegOut,0)==JDR_OK;}
 previous=b;return ok;
}
