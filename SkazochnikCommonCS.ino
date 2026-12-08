// Сказочник: local web interface, SD, four ILI9488 on one shared CS (D33), MAX98357A.
// Arduino IDE: ESP32 Dev Module, Arduino-ESP32 3.3.12. All dependencies are included.
#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <SD.h>
#include <Preferences.h>
#include "Config.h"
#include "Screen.h"
#include "Player.h"
#include "WebAssets.h"

WebServer web(80);
Preferences prefs;
bool cardOK=false,nvsOK=false,has=false,committed=false,multipart=false,authorized=false;
int active=0;
const char* slots[]={"/one0.skv","/one1.skv"};
const char* const temp="/one-upload.tmp";
const char* uploadError="";
File incoming;
uint32_t received=0,uploadCRC=0;

bool goodRequest(){
 String h=web.hostHeader();
 return (h=="192.168.4.1"||h=="192.168.4.1:80")&&web.header("X-Skazka-Request")=="1";
}
void asset(const char* mime,const uint8_t* p,size_t n){
 web.sendHeader("Cache-Control","no-cache");web.sendHeader("Content-Encoding","gzip");
 web.send_P(200,mime,reinterpret_cast<const char*>(p),n);
}
void response(int code,const char* s){web.sendHeader("Cache-Control","no-store");web.send(code,"text/plain; charset=utf-8",s);}
bool installNew(const char* path){
 if(!nvsOK)return false;int next=active^1;
 if(SD.exists(slots[next])&&!SD.remove(slots[next]))return false;
 if(!SD.rename(path,slots[next]))return false;
 if(prefs.putUChar("slot",next)!=1){// restore a manual import if possible; the old active slot is untouched
   SD.rename(slots[next],path);return false;}
 active=next;has=true;return true;
}
void bootFiles(){
 if(SD.exists(temp))SD.remove(temp);
 int stored=nvsOK?prefs.getUChar("slot",0):0;active=stored==1?1:0;
 if(SD.exists("/story.skv")){
  if(inspectStory("/story.skv",true)&&installNew("/story.skv"))Serial.println("Imported /story.skv");
  else Serial.println("Manual import failed: verify /story.skv or available space.");
 }
 if(!has){has=inspectStory(slots[active],false);if(!has&&inspectStory(slots[active^1],false)){active^=1;has=true;}}
 if(has)playStory(slots[active]);
}
void cleanupUpload(){incoming.close();if(cardOK&&SD.exists(temp))SD.remove(temp);}
void uploadData(){
 HTTPUpload& up=web.upload();
 switch(up.status){
 case UPLOAD_FILE_START:{
  if(!goodRequest()){authorized=false;uploadError="ORIGIN";return;}
  authorized=true;if(multipart){uploadError="REQUEST";cleanupUpload();return;}
  multipart=true;committed=false;uploadError="";received=0;uploadCRC=0;
  if(up.name!="story"){uploadError="REQUEST";return;}if(!cardOK){uploadError="NO_SD";return;}
  stopStory();cleanupUpload();incoming=SD.open(temp,FILE_WRITE);if(!incoming)uploadError="WRITE";break;}
 case UPLOAD_FILE_WRITE:{
  if(!authorized||*uploadError)return;size_t k=up.currentSize;
  if(received>MAX_STORY||k>MAX_STORY-received){uploadError="BAD_FILE";cleanupUpload();return;}
  if(incoming.write(up.buf,k)!=k){uploadError="NO_SPACE";cleanupUpload();return;}
  size_t skip=received<48?std::min(size_t(48-received),k):0;
  if(k>skip)uploadCRC=skCRC(uploadCRC,up.buf+skip,k-skip);received+=k;break;}
 case UPLOAD_FILE_END:{
  if(!authorized||*uploadError)return;incoming.flush();incoming.close();
  uint32_t wanted=0;if(received!=up.totalSize||!inspectStory(temp,true,&wanted)||wanted!=uploadCRC){uploadError="BAD_FILE";cleanupUpload();return;}
  committed=true;break;}
 case UPLOAD_FILE_ABORTED:if(authorized)cleanupUpload();multipart=authorized=committed=false;uploadError="REQUEST";break;
 }
}
void uploadComplete(){
 bool valid=goodRequest()&&authorized;const char* err=uploadError;
 if(!valid)err="ORIGIN";else if(!*err&&(!committed||!multipart))err="REQUEST";
 if(valid&&!*err){int old=active;bool hadOld=has;
  if(!installNew(temp))err="STORE";
  else if(!playStory(slots[active])){err=lastError;
    if(hadOld&&prefs.putUChar("slot",old)==1){active=old;has=true;} }
 }
 if(valid&&*err)cleanupUpload();multipart=authorized=committed=false;uploadError="";
 if(*err)response(!valid?403:400,err);else response(200,"OK");
}
void configureWeb(){
 const char* headers[]={"X-Skazka-Request"};web.collectHeaders(headers,1);
 web.on("/",HTTP_GET,[]{asset("text/html; charset=utf-8",PAGE_INDEX,sizeof PAGE_INDEX);});
 web.on("/app.js",HTTP_GET,[]{asset("application/javascript",PAGE_APP,sizeof PAGE_APP);});
 web.on("/pack.js",HTTP_GET,[]{asset("application/javascript",PAGE_PACK,sizeof PAGE_PACK);});
 web.on("/style.css",HTTP_GET,[]{asset("text/css",PAGE_STYLE,sizeof PAGE_STYLE);});
 web.on("/api/status",HTTP_GET,[]{char b[210];snprintf(b,sizeof b,"{\"sd\":%s,\"file\":%s,\"playing\":%s,\"seconds\":%lu,\"error\":\"%s\"}",cardOK?"true":"false",has?"true":"false",isPlaying()?"true":"false",(unsigned long)playSeconds(),lastError);web.sendHeader("Cache-Control","no-store");web.send(200,"application/json",b);});
 web.on("/api/play",HTTP_POST,[]{if(!goodRequest())return response(403,"ORIGIN");if(!cardOK||!has)return response(400,cardOK?"NO_FILE":"NO_SD");if(!playStory(slots[active]))return response(400,lastError);response(200,"OK");});
 web.on("/api/stop",HTTP_POST,[]{if(!goodRequest())return response(403,"ORIGIN");stopStory();panelClear();lastError="";response(200,"OK");});
 web.on("/api/upload",HTTP_POST,uploadComplete,uploadData);
 web.onNotFound([]{response(404,"Not found");});web.begin();
}
void setup(){
 Serial.begin(115200);delay(150);Serial.printf("SKAZOCHNIK · SKV2 | common TFT CS: GPIO%d | SD CS: GPIO%d | SD profile: %d\n",TFT_CS,CARD_CS,SD_PROFILE);panelInit();cardOK=cardInit();nvsOK=prefs.begin("skazka-one",false);
 WiFi.mode(WIFI_AP);WiFi.softAPConfig(IPAddress(192,168,4,1),IPAddress(192,168,4,1),IPAddress(255,255,255,0));
 bool ap=WiFi.softAP(AP_NAME,AP_PASS);configureWeb();Serial.printf("Wi-Fi %s | http://192.168.4.1/ | SD %s\n",ap?AP_NAME:"FAILED",cardOK?"OK":"NOT FOUND");
 if(cardOK)bootFiles();
}
void loop(){web.handleClient();tickStory();delay(1);}
