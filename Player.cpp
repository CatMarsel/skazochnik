#include "Player.h"
#include "Config.h"
#include "Screen.h"
#include <SPI.h>
#include <SD.h>
#include <driver/i2s_std.h>
#include <algorithm>
#include <cstring>
#include <esp_rom_crc.h>
#if SD_PROFILE != 2
static SPIClass card(HSPI);
#endif
static SemaphoreHandle_t sdMu=nullptr,doneSem=nullptr;
const char* lastError="";
constexpr uint32_t RATE=24000,FPS=30,MAX_FRAMES=FPS*180;
static uint32_t indexOf[MAX_FRAMES+1];
struct Header{uint32_t n,samples,pcm,video,total,crc;};
static Header playingH{};
static File vf,af;
static bool running=false;
static volatile bool finishAudio=false, audioFault=false;
static volatile uint32_t framesOut=0;
static uint32_t lastFrame=UINT32_MAX;
static i2s_chan_handle_t tx=nullptr;
static TaskHandle_t aTask=nullptr;
static bool txOn=false;
static uint32_t samplesQueued=0;
constexpr unsigned CHUNK=256,DMA_N=8;
static int16_t mono[CHUNK],lr[CHUNK*2];
static uint8_t ioBuf[4096];
static uint16_t le16(const uint8_t* b){return b[0]|uint16_t(b[1])<<8;}
static uint32_t le32(const uint8_t* b){return le16(b)|uint32_t(le16(b+2))<<16;}
uint32_t skCRC(uint32_t c,const uint8_t* p,size_t n){return esp_rom_crc32_le(c,p,n);}
bool cardInit(){
 #if SD_PROFILE == 2
 sdMu=panelBusMutex();
#else
 sdMu=xSemaphoreCreateMutex();
#endif
 doneSem=xSemaphoreCreateBinary();
 if(!sdMu||!doneSem)return false;pinMode(CARD_CS,OUTPUT);digitalWrite(CARD_CS,HIGH);
 #if SD_PROFILE == 2
 return SD.begin(CARD_CS,panelBus(),CARD_HZ);
#else
 card.begin(CARD_SCK,CARD_MISO,CARD_MOSI,CARD_CS);return SD.begin(CARD_CS,card,CARD_HZ);
#endif
}
static bool packetInfo(const uint8_t* p,uint32_t size,Box& b,uint32_t& jpegSize){
 b={le16(p),le16(p+2),le16(p+4),le16(p+6)};jpegSize=le32(p+8);
 if(size<12||jpegSize!=size-12||b.x+b.w>MOVW||b.y+b.h>MOVH)return false;
 return jpegSize?(b.w&&b.h):(!b.x&&!b.y&&!b.w&&!b.h);
}
static bool inspect(File& f,Header& h,bool full){
 uint8_t b[48];if(!f||f.size()>MAX_STORY||!f.seek(0)||f.read(b,sizeof b)!=sizeof b||
 memcmp(b,"SKV2",4)||le16(b+4)!=MOVW||le16(b+6)!=MOVH||le16(b+8)!=FPS||le16(b+10)!=1||
 le32(b+16)!=RATE||le32(b+24)!=48||le32(b+44)!=1)return false;
 h={le32(b+12),le32(b+20),le32(b+28),le32(b+32),le32(b+36),le32(b+40)};
 if(!h.n||h.n>MAX_FRAMES||h.samples!=h.n*(RATE/FPS)||h.pcm!=48+4*(h.n+1)||
 h.video!=h.pcm+2*h.samples||h.total!=f.size()||h.video>=h.total)return false;
 const size_t isz=4*(h.n+1);if(f.read((uint8_t*)indexOf,isz)!=isz||indexOf[0]!=h.video||indexOf[h.n]!=h.total)return false;
 for(uint32_t i=0;i<h.n;i++)if(indexOf[i+1]<=indexOf[i]||indexOf[i+1]-indexOf[i]<12)return false;
 if(full){
  uint32_t sum=skCRC(0,(uint8_t*)indexOf,isz),count=0;
  auto checkBytes=[&](uint32_t remaining)->bool{
   while(remaining){size_t k=std::min(sizeof(ioBuf),size_t(remaining));if(f.read(ioBuf,k)!=k)return false;
    sum=skCRC(sum,ioBuf,k);remaining-=k;if((++count&31)==0)delay(1);}
   return true;
  };
  if(!checkBytes(2*h.samples))return false;
  for(unsigned i=0;i<h.n;i++){uint8_t packet[12];Box b{};uint32_t bytes=0;
   if(f.read(packet,12)!=12||!packetInfo(packet,indexOf[i+1]-indexOf[i],b,bytes))return false;
   sum=skCRC(sum,packet,12);if(!checkBytes(bytes))return false;
  }
  if(sum!=h.crc)return false;
 }
 return true;
}
// Called only when playback is stopped; ESP32 is little-endian.
bool inspectStory(const char* path,bool fullCRC,uint32_t* storedCRC){File f=SD.open(path,FILE_READ);Header h{};bool ok=inspect(f,h,fullCRC);f.close();if(ok&&storedCRC)*storedCRC=h.crc;return ok;}
static bool IRAM_ATTR sent(i2s_chan_handle_t,i2s_event_data_t* e,void*){framesOut+=e->size/4;return false;}
static bool getBlock(){
 size_t amt=std::min(uint32_t(CHUNK),playingH.samples-samplesQueued);
 if(amt){xSemaphoreTake(sdMu,portMAX_DELAY);size_t got=af.read((uint8_t*)mono,amt*2);xSemaphoreGive(sdMu);if(got!=amt*2)return false;}
 for(unsigned i=0;i<CHUNK;i++){int16_t s=i<amt?mono[i]:0;lr[i*2]=lr[i*2+1]=s;}samplesQueued+=amt;return true;
}
static void soundTask(void*){
 while(!finishAudio&&samplesQueued<playingH.samples){if(!getBlock()){audioFault=true;break;}size_t pos=0;
  while(pos<sizeof(lr)&&!finishAudio){size_t wrote=0;esp_err_t e=i2s_channel_write(tx,(const uint8_t*)lr+pos,sizeof(lr)-pos,&wrote,70);pos+=wrote;
   if((e!=ESP_OK&&e!=ESP_ERR_TIMEOUT)||(!wrote&&e==ESP_OK)){audioFault=true;break;}}
  if(audioFault)break;
 }
 xSemaphoreGive(doneSem);vTaskDelete(nullptr);
}
static void closeAudio(){
 finishAudio=true;if(aTask){xSemaphoreTake(doneSem,portMAX_DELAY);aTask=nullptr;}
 if(tx){if(txOn)i2s_channel_disable(tx);txOn=false;i2s_del_channel(tx);tx=nullptr;}
}
static bool startAudio(){
 i2s_chan_config_t cc=I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0,I2S_ROLE_MASTER);
 cc.dma_desc_num=DMA_N;cc.dma_frame_num=CHUNK;cc.auto_clear_after_cb=true;
 if(i2s_new_channel(&cc,&tx,nullptr)!=ESP_OK)return false;
 i2s_std_config_t cfg={};cfg.clk_cfg=I2S_STD_CLK_DEFAULT_CONFIG(RATE);
 cfg.slot_cfg=I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,I2S_SLOT_MODE_STEREO);
 cfg.gpio_cfg.mclk=I2S_GPIO_UNUSED;cfg.gpio_cfg.bclk=(gpio_num_t)AMP_BCLK;cfg.gpio_cfg.ws=(gpio_num_t)AMP_WS;
 cfg.gpio_cfg.dout=(gpio_num_t)AMP_DIN;cfg.gpio_cfg.din=I2S_GPIO_UNUSED;
 if(i2s_channel_init_std_mode(tx,&cfg)!=ESP_OK)return false;
 i2s_event_callbacks_t cb={};cb.on_sent=sent;if(i2s_channel_register_event_callback(tx,&cb,nullptr)!=ESP_OK)return false;
 framesOut=0;samplesQueued=0;finishAudio=false;audioFault=false;
 for(unsigned i=0;i<DMA_N;i++){size_t wrote=0;if(!getBlock()||i2s_channel_preload_data(tx,lr,sizeof lr,&wrote)!=ESP_OK||wrote!=sizeof lr)return false;}
 if(i2s_channel_enable(tx)!=ESP_OK)return false;txOn=true;
 return xTaskCreatePinnedToCore(soundTask,"sk-sound",4096,nullptr,4,&aTask,0)==pdPASS;
}
// JPEG reads are buffered. Never assert the TFT CS while accessing SD, even when
// the two devices are on different buses. Profile 2 also serializes PCM reads on the shared bus.
static uint8_t jpegBuf[4096];
struct Source{uint32_t remaining;size_t at=0,used=0;};
static size_t videoRead(void* opaque,uint8_t* dst,size_t n){
 auto& a=*static_cast<Source*>(opaque);size_t total=0;
 while(total<n){
  if(a.at==a.used){size_t want=std::min(size_t(a.remaining),sizeof jpegBuf);if(!want)break;
   xSemaphoreTake(sdMu,portMAX_DELAY);size_t got=vf.read(jpegBuf,want);xSemaphoreGive(sdMu);
   if(got!=want)break;a.at=0;a.used=got;a.remaining-=got;
  }
  size_t take=std::min(n-total,a.used-a.at);if(dst)memcpy(dst+total,jpegBuf+a.at,take);a.at+=take;total+=take;
 }return total;
}
static bool drawFrame(uint32_t frame){
 uint32_t pos=indexOf[frame],end=indexOf[frame+1];uint8_t b[12];
 xSemaphoreTake(sdMu,portMAX_DELAY);bool ok=(vf.position()==pos||vf.seek(pos))&&vf.read(b,sizeof b)==sizeof b;xSemaphoreGive(sdMu);
 Box rect{};uint32_t bytes=0;if(!ok||!packetInfo(b,end-pos,rect,bytes))return false;
 Source source{bytes};return panelDraw(rect,bytes,videoRead,&source);
}
void stopStory(bool clear){bool was=running;closeAudio();vf.close();af.close();running=false;if(clear&&was)panelClear();}
bool playStory(const char* path){
 stopStory();lastError="";vf=SD.open(path,FILE_READ);if(!vf){lastError="NO_FILE";return false;}
 if(!inspect(vf,playingH,false)){lastError="BAD_FILE";stopStory();return false;}
 af=SD.open(path,FILE_READ);if(!af||!af.seek(playingH.pcm)){lastError="READ";stopStory();return false;}
 panelClear();if(!drawFrame(0)){lastError="READ";stopStory();panelClear();return false;}
 lastFrame=0;if(!startAudio()){lastError="AUDIO";stopStory();panelClear();return false;}running=true;return true;
}
bool isPlaying(){return running;}
uint32_t playSeconds(){return running?framesOut/RATE:0;}
void tickStory(){if(!running)return;if(audioFault){lastError="READ";stopStory();return;}
 uint32_t at=framesOut;if(at>=playingH.samples){stopStory(false);return;}
 uint32_t target=at/(RATE/FPS);if(target!=lastFrame){if(!drawFrame(target)){lastError="READ";stopStory();}lastFrame=target;}
}
