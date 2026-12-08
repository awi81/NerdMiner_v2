#include <Arduino.h>
#include <WiFi.h>
#include "mbedtls/md.h"
#include "HTTPClient.h"
#include <NTPClient.h>
#include <WiFiUdp.h>
#include <list>
#include "mining.h"
#include "utils.h"
#include "monitor.h"
#include "drivers/storage/storage.h"
#include "drivers/devices/device.h"

extern uint32_t templates;
extern uint32_t hashes;
extern uint32_t Mhashes;
extern uint32_t totalKHashes;
extern uint32_t elapsedKHs;
extern uint64_t upTime;

extern uint32_t shares; // increase if blockhash has 32 bits of zeroes
extern uint32_t valids; // increased if blockhash <= targethalfshares

extern double best_diff; // track best diff

extern monitor_data mMonitor;

//from saved config
extern TSettings Settings; 
bool invertColors = false;

WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "europe.pool.ntp.org", 3600, 60000);
unsigned int bitcoin_price=0;
String current_block = "793261";
global_data gData;
pool_data pData;
String poolAPIUrl;

// HTTPS-Abrufe zählen (/info): TLS rechnet SHA in Hardware und teilt sich SHA_TEXT mit dem HW-Miner
uint32_t apiCalls = 0;
uint32_t apiLastMs = 0;  // millis() am Ende des letzten Abrufs
static int apiGet(HTTPClient& http)
{
  apiCalls++;
  int code = http.GET();
  apiLastMs = millis();
  return code;
}


void setup_monitor(void){
    /******** TIME ZONE SETTING *****/

    timeClient.begin();
    
    // Adjust offset depending on your zone
    // GMT +2 in seconds (zona horaria de Europa Central)
    timeClient.setTimeOffset(3600 * Settings.Timezone);

    Serial.println("TimeClient setup done");
#ifdef SCREEN_WORKERS_ENABLE
    poolAPIUrl = getPoolAPIUrl();
    Serial.println("poolAPIUrl: " + poolAPIUrl);
#endif
}

// false, wenn der letzte Versuch weniger als API_RETRY_ms zurückliegt; sonst Versuch vermerken.
// Verhindert, dass ein fehlschlagender Abruf jede Sekunde wiederholt wird.
static bool apiAttemptDue(unsigned long &lastAttempt){
    unsigned long now = millis();
    if (lastAttempt != 0 && now - lastAttempt < API_RETRY_ms) return false;
    lastAttempt = now;
    return true;
}

unsigned long mGlobalUpdate =0;
static unsigned long mGlobalAttempt = 0;

void updateGlobalData(void){
    
    if((mGlobalUpdate == 0) || (millis() - mGlobalUpdate > UPDATE_Global_min * 60 * 1000)){
    
        if (WiFi.status() != WL_CONNECTED) return;
        if (!apiAttemptDue(mGlobalAttempt)) return;
            
        //Make first API call to get global hash and current difficulty
        HTTPClient http;
        http.setTimeout(10000);
        try {
        http.begin(getGlobalHash);
        int httpCode = apiGet(http);

        if (httpCode == HTTP_CODE_OK) {
            String payload = http.getString();
            
            StaticJsonDocument<1024> doc;
            deserializeJson(doc, payload);
            String temp = "";
            if (doc.containsKey("currentHashrate")) temp = String(doc["currentHashrate"].as<float>());
            if(temp.length()>18 + 3) //Exahashes more than 18 digits + 3 digits decimals
              gData.globalHash = temp.substring(0,temp.length()-18 - 3);
            if (doc.containsKey("currentDifficulty")) temp = String(doc["currentDifficulty"].as<float>());
            if(temp.length()>10 + 3){ //Terahash more than 10 digits + 3 digit decimals
              temp = temp.substring(0,temp.length()-10 - 3);
              gData.difficulty = temp.substring(0,temp.length()-2) + "." + temp.substring(temp.length()-2,temp.length()) + "T";
            }
            doc.clear();

            mGlobalUpdate = millis();
        }
        http.end();

      
        //Make third API call to get fees
        http.begin(getFees);
        httpCode = apiGet(http);

        if (httpCode == HTTP_CODE_OK) {
            String payload = http.getString();
            
            StaticJsonDocument<1024> doc;
            deserializeJson(doc, payload);
            String temp = "";
            if (doc.containsKey("halfHourFee")) gData.halfHourFee = doc["halfHourFee"].as<int>();
#ifdef SCREEN_FEES_ENABLE
            if (doc.containsKey("fastestFee"))  gData.fastestFee = doc["fastestFee"].as<int>();
            if (doc.containsKey("hourFee"))     gData.hourFee = doc["hourFee"].as<int>();
            if (doc.containsKey("economyFee"))  gData.economyFee = doc["economyFee"].as<int>();
            if (doc.containsKey("minimumFee"))  gData.minimumFee = doc["minimumFee"].as<int>();
#endif
            doc.clear();

            mGlobalUpdate = millis();
        }
        
        http.end();
        } catch(...) {
          Serial.println("Global data HTTP error caught");
          http.end();
        }
    }
}

unsigned long mHeightUpdate = 0;
static unsigned long mHeightAttempt = 0;

String getBlockHeight(void){
    
    if((mHeightUpdate == 0) || (millis() - mHeightUpdate > UPDATE_Height_min * 60 * 1000)){
    
        if (WiFi.status() != WL_CONNECTED) return current_block;
        if (!apiAttemptDue(mHeightAttempt)) return current_block;
            
        HTTPClient http;
        http.setTimeout(10000);
        try {
        http.begin(getHeightAPI);
        int httpCode = apiGet(http);

        if (httpCode == HTTP_CODE_OK) {
            String payload = http.getString();
            payload.trim();

            current_block = payload;

            mHeightUpdate = millis();
        }        
        http.end();
        } catch(...) {
          Serial.println("Height HTTP error caught");
          http.end();
        }
    }
  
  return current_block;
}

unsigned long mBTCUpdate = 0;
static unsigned long mBTCAttempt = 0;

String getBTCprice(void){
    
    if((mBTCUpdate == 0) || (millis() - mBTCUpdate > UPDATE_BTC_min * 60 * 1000)){
    
        if (WiFi.status() != WL_CONNECTED || !apiAttemptDue(mBTCAttempt)) {
            static char price_buffer[16];
            snprintf(price_buffer, sizeof(price_buffer), "$%u", bitcoin_price);
            return String(price_buffer);
        }
        
        HTTPClient http;
        http.setTimeout(10000);
        bool priceUpdated = false;

        try {
        http.begin(getBTCAPI);
        int httpCode = apiGet(http);

        if (httpCode == HTTP_CODE_OK) {
            String payload = http.getString();

            StaticJsonDocument<1024> doc;
            deserializeJson(doc, payload);
          
            if (doc.containsKey("bitcoin") && doc["bitcoin"].containsKey("usd")) {
                bitcoin_price = doc["bitcoin"]["usd"];
            }

            doc.clear();

            mBTCUpdate = millis();
        }
        
        http.end();
        } catch(...) {
          Serial.println("BTC price HTTP error caught");
          http.end();
        }
    }  
  
  static char price_buffer[16];
  snprintf(price_buffer, sizeof(price_buffer), "$%u", bitcoin_price);
  return String(price_buffer);
}

unsigned long mTriggerUpdate = 0;
unsigned long initialMillis = millis();
unsigned long initialTime = 0;
unsigned long mPoolUpdate = 0;

void getTime(unsigned long* currentHours, unsigned long* currentMinutes, unsigned long* currentSeconds){
  
  //Check if need an NTP call to check current time
  if((mTriggerUpdate == 0) || (millis() - mTriggerUpdate > UPDATE_PERIOD_h * 60 * 60 * 1000)){ //60 sec. * 60 min * 1000ms
    if(WiFi.status() == WL_CONNECTED) {
        if(timeClient.update()) mTriggerUpdate = millis(); //NTP call to get current time
        initialTime = timeClient.getEpochTime(); // Guarda la hora inicial (en segundos desde 1970)
        Serial.print("TimeClient NTPupdateTime ");
    }
  }

  unsigned long elapsedTime = (millis() - mTriggerUpdate) / 1000; // Tiempo transcurrido en segundos
  unsigned long currentTime = initialTime + elapsedTime; // La hora actual

  // convierte la hora actual en horas, minutos y segundos
  *currentHours = currentTime % 86400 / 3600;
  *currentMinutes = currentTime % 3600 / 60;
  *currentSeconds = currentTime % 60;
}

String getDate(){
  
  unsigned long elapsedTime = (millis() - mTriggerUpdate) / 1000; // Tiempo transcurrido en segundos
  unsigned long currentTime = initialTime + elapsedTime; // La hora actual

  // Convierte la hora actual (epoch time) en una estructura tm
  struct tm *tm = localtime((time_t *)&currentTime);

  int year = tm->tm_year + 1900; // tm_year es el número de años desde 1900
  int month = tm->tm_mon + 1;    // tm_mon es el mes del año desde 0 (enero) hasta 11 (diciembre)
  int day = tm->tm_mday;         // tm_mday es el día del mes

  char currentDate[20];
  sprintf(currentDate, "%02d/%02d/%04d", tm->tm_mday, tm->tm_mon + 1, tm->tm_year + 1900);

  return String(currentDate);
}

String getTime(void){
  unsigned long currentHours, currentMinutes, currentSeconds;
  getTime(&currentHours, &currentMinutes, &currentSeconds);

  char LocalHour[10];
  sprintf(LocalHour, "%02d:%02d", currentHours, currentMinutes);
  
  String mystring(LocalHour);
  return LocalHour;
}

enum EHashRateScale
{
  HashRateScale_99KH,
  HashRateScale_999KH,
  HashRateScale_9MH
};

static EHashRateScale s_hashrate_scale = HashRateScale_99KH;
static uint32_t s_skip_first = 3;
static double s_top_hashrate = 0.0;
static double s_last_avg_khs = 0.0; // letzte gemittelte Hashrate in KH/s (Ersatz für Pool-Statistik)

static std::list<double> s_hashrate_avg_list;
static double s_hashrate_summ = 0.0;
static uint8_t s_hashrate_recalc = 0;

String getCurrentHashRate(unsigned long mElapsed)
{
  double hashrate = (double)elapsedKHs * 1000.0 / (double)mElapsed;

  s_hashrate_summ += hashrate;
  s_hashrate_avg_list.push_back(hashrate);
  if (s_hashrate_avg_list.size() > 10)
  {
    s_hashrate_summ -= s_hashrate_avg_list.front();
    s_hashrate_avg_list.pop_front();
  }

  ++s_hashrate_recalc;
  if (s_hashrate_recalc == 0)
  {
    s_hashrate_summ = 0.0;
    for (auto itt = s_hashrate_avg_list.begin(); itt != s_hashrate_avg_list.end(); ++itt)
      s_hashrate_summ += *itt;
  }

  double avg_hashrate = s_hashrate_summ / (double)s_hashrate_avg_list.size();
  if (avg_hashrate < 0.0)
    avg_hashrate = 0.0;
  s_last_avg_khs = avg_hashrate;

  if (s_skip_first > 0)
  {
    s_skip_first--;
  } else
  {
    if (avg_hashrate > s_top_hashrate)
    {
      s_top_hashrate = avg_hashrate;
      if (avg_hashrate > 999.9)
        s_hashrate_scale = HashRateScale_9MH;
      else if (avg_hashrate > 99.9)
        s_hashrate_scale = HashRateScale_999KH;
    }
  }

  switch (s_hashrate_scale)
  {
    case HashRateScale_99KH:
      return String(avg_hashrate, 2);
    case HashRateScale_999KH:
      return String(avg_hashrate, 1);
    default:
      return String((int)avg_hashrate );
  }
}

mining_data getMiningData(unsigned long mElapsed)
{
  mining_data data;

  char best_diff_string[16] = {0};
  suffix_string(best_diff, best_diff_string, 16, 0);

  char timeMining[15] = {0};
  uint64_t tm = upTime;
  int secs = tm % 60;
  tm /= 60;
  int mins = tm % 60;
  tm /= 60;
  int hours = tm % 24;
  int days = tm / 24;
  sprintf(timeMining, "%01d  %02d:%02d:%02d", days, hours, mins, secs);

  data.completedShares = shares;
  data.totalMHashes = Mhashes;
  data.totalKHashes = totalKHashes;
  data.currentHashRate = getCurrentHashRate(mElapsed);
  data.templates = templates;
  data.bestDiff = best_diff_string;
  data.timeMining = timeMining;
  data.valids = valids;
  data.temp = String(temperatureRead(), 0);
  data.currentTime = getTime();

  return data;
}

clock_data getClockData(unsigned long mElapsed)
{
  clock_data data;

  data.completedShares = shares;
  data.totalKHashes = totalKHashes;
  data.currentHashRate = getCurrentHashRate(mElapsed);
  data.btcPrice = getBTCprice();
  data.blockHeight = getBlockHeight();
  data.currentTime = getTime();
  data.currentDate = getDate();

  return data;
}

clock_data_t getClockData_t(unsigned long mElapsed)
{
  clock_data_t data;

  data.valids = valids;
  data.currentHashRate = getCurrentHashRate(mElapsed);
  getTime(&data.currentHours, &data.currentMinutes, &data.currentSeconds);

  return data;
}

coin_data getCoinData(unsigned long mElapsed)
{
  coin_data data;

  updateGlobalData(); // Update gData vars asking mempool APIs

  data.completedShares = shares;
  data.totalKHashes = totalKHashes;
  data.currentHashRate = getCurrentHashRate(mElapsed);
  data.btcPrice = getBTCprice();
  data.currentTime = getTime();
#ifdef SCREEN_FEES_ENABLE
  data.hourFee = String(gData.hourFee);
  data.fastestFee = String(gData.fastestFee);
  data.economyFee = String(gData.economyFee);
  data.minimumFee = String(gData.minimumFee);
#endif
  data.halfHourFee = String(gData.halfHourFee) + " sat/vB";
  data.netwrokDifficulty = gData.difficulty;
  data.globalHashRate = gData.globalHash;
  data.blockHeight = getBlockHeight();

  unsigned long currentBlock = data.blockHeight.toInt();
  unsigned long remainingBlocks = (((currentBlock / HALVING_BLOCKS) + 1) * HALVING_BLOCKS) - currentBlock;
  data.progressPercent = (HALVING_BLOCKS - remainingBlocks) * 100 / HALVING_BLOCKS;
  data.remainingBlocks = String(remainingBlocks) + " BLOCKS";

  return data;
}

String getPoolAPIUrl(void) {
    poolAPIUrl = String(getPublicPool);
    if (Settings.PoolAddress == "public-pool.io") {
        poolAPIUrl = "https://public-pool.io:40557/api/client/";
    } 
    else {
        if (Settings.PoolAddress == "pool.nerdminers.org") {
            poolAPIUrl = "https://pool.nerdminers.org/users/";
        }
        else {
            switch (Settings.PoolPort) {
                case 3333:
                    if (Settings.PoolAddress == "pool.sethforprivacy.com")
                        poolAPIUrl = "https://pool.sethforprivacy.com/api/client/";
                    if (Settings.PoolAddress == "pool.solomining.de")
                        poolAPIUrl = "https://pool.solomining.de/api/client/";
                    // Add more cases for other addresses with port 3333 if needed
                    break;
                case 2018:
                    // Local instance of public-pool.io on Umbrel or Start9
                    poolAPIUrl = "http://" + Settings.PoolAddress + ":2019/api/client/";
                    break;
                default:
                    poolAPIUrl = String(getPublicPool);
                    break;
            }
        }
    }
    return poolAPIUrl;
}

static unsigned long mPoolAttempt = 0;
static bool s_poolOwn = false;

// Pool-API nicht erreichbar (z. B. public-pool.io nur noch TLS 1.3): eigene Werte statt "P / 0 / E" zeigen.
static void fillOwnPoolData(){
    char buf[16] = {0};
    suffix_string(s_last_avg_khs * 1000.0, buf, 16, 0);
    pData.workersHash = String(buf);
    memset(buf, 0, sizeof(buf));
    suffix_string(best_diff, buf, 16, 0);
    pData.bestDifficulty = String(buf);
    pData.workersCount = 1;
    s_poolOwn = true;
}

double getAvgHashRateKHs() { return s_last_avg_khs; }

#ifdef LAN_STATS_ENABLE
// Statistik aus dem eigenen Netz statt von der Pool-API: andere NerdMiner (/info) und Bitaxe
// (/api/system/info) per mDNS finden und nur lesend abfragen. Je Aufruf höchstens ein Schritt
// (mDNS-Suche oder ein Gerät), damit die Anzeige nicht lange steht.
#include <ESPmDNS.h>
#include <ArduinoJson.h>

#define LAN_POLL_ms (5 * 60 * 1000)
#define LAN_MAX_DEVS 16
#define LAN_MAX_MISS 3

struct LanDev { IPAddress ip; bool axe; bool ok; uint8_t miss; double hs; double best; };
static LanDev s_lanDevs[LAN_MAX_DEVS];
static uint8_t s_lanN = 0;
static int s_lanStep = -1;          // -1: mDNS-Suche fällig, sonst Index des nächsten Geräts
static unsigned long s_lanLast = 0;
uint8_t lanNerd = 1, lanAxe = 0;    // für /info
double lanHashHs = 0.0, lanBest = 0.0;

static void lanDiscover(){
    int n = MDNS.queryService("http", "tcp");
    IPAddress self = WiFi.localIP();
    for (int i = 0; i < n; i++) {
        IPAddress ip = MDNS.IP(i);
        if (ip == self || ip == IPAddress(0, 0, 0, 0)) continue;
        String host = MDNS.hostname(i);
        bool nerd = host.startsWith("nerd");
        bool axe = host.startsWith("bitaxe") || MDNS.hasTxt(i, "fw_version");
        if (!nerd && !axe) continue;
        bool known = false;
        for (uint8_t d = 0; d < s_lanN; d++) if (s_lanDevs[d].ip == ip) { known = true; break; }
        if (known || s_lanN >= LAN_MAX_DEVS) continue;
        s_lanDevs[s_lanN++] = { ip, !nerd, false, 0, 0.0, 0.0 };
    }
    Serial.printf("[LAN] mDNS: %d Dienste, %u Miner bekannt\n", n, s_lanN);
}

static void lanPollDev(LanDev &d){
    HTTPClient http;
    http.useHTTP10(true);
    http.setConnectTimeout(1500);
    http.setTimeout(2000);
    String url = "http://" + d.ip.toString() + (d.axe ? "/api/system/info" : "/info");
    bool ok = false;
    if (http.begin(url) && http.GET() == HTTP_CODE_OK) {
        StaticJsonDocument<128> filter;
        if (d.axe) { filter["hashRate"] = true; filter["bestDiff"] = true; }
        else { filter["khs"] = true; filter["khs_avg"] = true; filter["best_diff"] = true; }
        StaticJsonDocument<256> doc;
        if (!deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter))) {
            if (d.axe && doc.containsKey("hashRate")) {
                d.hs = doc["hashRate"].as<double>() * 1e9;        // GH/s
                d.best = doc["bestDiff"].as<double>();
                ok = true;
            } else if (!d.axe && doc.containsKey("khs")) {
                d.hs = (doc.containsKey("khs_avg") ? doc["khs_avg"] : doc["khs"]).as<double>() * 1e3;
                d.best = doc["best_diff"] | 0.0;                  // ältere Firmware liefert das nicht
                ok = true;
            }
        }
    }
    http.end();
    if (ok) { d.ok = true; d.miss = 0; }
    else if (++d.miss >= LAN_MAX_MISS) d.ok = false;
}

static void lanFinishRound(){
    uint8_t keep = 0;
    for (uint8_t i = 0; i < s_lanN; i++)
        if (s_lanDevs[i].miss < LAN_MAX_MISS) s_lanDevs[keep++] = s_lanDevs[i];
    s_lanN = keep;
}

static pool_data getLanPoolData(){
    if (WiFi.status() == WL_CONNECTED) {
        if (s_lanStep < 0) {
            if (s_lanLast == 0 || millis() - s_lanLast >= LAN_POLL_ms) {
                s_lanLast = millis();
                lanDiscover();
                s_lanStep = 0;
            }
        } else if (s_lanStep < s_lanN) {
            lanPollDev(s_lanDevs[s_lanStep++]);
        } else {
            lanFinishRound();
            s_lanStep = -1;
        }
    }
    uint8_t nerd = 1, axe = 0;
    double hs = s_last_avg_khs * 1e3, best = best_diff;
    for (uint8_t i = 0; i < s_lanN; i++) {
        const LanDev &d = s_lanDevs[i];
        if (!d.ok) continue;
        if (d.axe) axe++; else nerd++;
        hs += d.hs;
        if (d.best > best) best = d.best;
    }
    lanNerd = nerd; lanAxe = axe; lanHashHs = hs; lanBest = best;
    char buf[16] = {0};
    suffix_string(hs, buf, 16, 0);
    pData.workersHash = String(buf);
    memset(buf, 0, sizeof(buf));
    suffix_string(best, buf, 16, 0);
    pData.bestDifficulty = String(buf);
    pData.workersCount = nerd + axe;
    pData.workersText = axe ? String(nerd) + "+" + String(axe) : String(nerd);
    return pData;
}
#endif

pool_data getPoolData(void){
    //pool_data pData;
#ifdef LAN_STATS_ENABLE
    return getLanPoolData();
#endif
    if (s_poolOwn) fillOwnPoolData();
    if((mPoolUpdate == 0) || (millis() - mPoolUpdate > UPDATE_POOL_min * 60 * 1000)){      
        if (WiFi.status() != WL_CONNECTED) return pData;            
        if (!apiAttemptDue(mPoolAttempt)) return pData;
        //Make first API call to get global hash and current difficulty
        HTTPClient http;
        http.setTimeout(10000);        
        try {          
          String btcWallet = Settings.BtcWallet;
          // Serial.println(btcWallet);
          if (btcWallet.indexOf(".")>0) btcWallet = btcWallet.substring(0,btcWallet.indexOf("."));
#ifdef SCREEN_WORKERS_ENABLE
          Serial.println("Pool API : " + poolAPIUrl+btcWallet);
          http.begin(poolAPIUrl+btcWallet);
#else
          http.begin(String(getPublicPool)+btcWallet);
#endif
          int httpCode = apiGet(http);
          if (httpCode == HTTP_CODE_OK) {
              String payload = http.getString();
              // Serial.println(payload);
              StaticJsonDocument<300> filter;
              filter["bestDifficulty"] = true;
              filter["workersCount"] = true;
              filter["workers"][0]["sessionId"] = true;
              filter["workers"][0]["hashRate"] = true;
              StaticJsonDocument<2048> doc;
              deserializeJson(doc, payload, DeserializationOption::Filter(filter));
              //Serial.println(serializeJsonPretty(doc, Serial));
              if (doc.containsKey("workersCount")) pData.workersCount = doc["workersCount"].as<int>();
              const JsonArray& workers = doc["workers"].as<JsonArray>();
              float totalhashs = 0;
              for (const JsonObject& worker : workers) {
                totalhashs += worker["hashRate"].as<double>();
                /* Serial.print(worker["sessionId"].as<String>()+": ");
                Serial.print(" - "+worker["hashRate"].as<String>()+": ");
                Serial.println(totalhashs); */
              }
              char totalhashs_s[16] = {0};
              suffix_string(totalhashs, totalhashs_s, 16, 0);
              pData.workersHash = String(totalhashs_s);

              double temp;
              if (doc.containsKey("bestDifficulty")) {
              temp = doc["bestDifficulty"].as<double>();            
              char best_diff_string[16] = {0};
              suffix_string(temp, best_diff_string, 16, 0);
              pData.bestDifficulty = String(best_diff_string);
              }
              doc.clear();
              mPoolUpdate = millis();
              s_poolOwn = false;
              Serial.println("\n####### Pool Data OK!");               
          } else {
              Serial.println("\n####### Pool Data HTTP Error!");    
              /* Serial.println(httpCode);
              String payload = http.getString();
              Serial.println(payload); */
              // mPoolUpdate = millis();
              fillOwnPoolData();
              http.end();
              return pData; 
          }
          http.end();
        } catch(...) {
          Serial.println("####### Pool Error!");          
          // mPoolUpdate = millis();
          fillOwnPoolData();
          http.end();
          return pData;
        } 
    }
    return pData;
}
