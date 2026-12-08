#include <M5Unified.h>
#include <esp_bt.h>
#include <esp_bt_main.h>
#include <esp_gap_bt_api.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <WiFi.h>
#include <atomic>
std::atomic<int> found{0};
std::atomic<bool> scanning{false};
bool ready=false;
void mem(const char* stage){
 Serial.printf("%s: free=%u largest=%u\n",stage,(unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),(unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));Serial.flush();
}
bool check(const char* stage,esp_err_t e){Serial.printf("%s: %s\n",stage,esp_err_to_name(e));Serial.flush();return e==ESP_OK;}
void gap(esp_bt_gap_cb_event_t event,esp_bt_gap_cb_param_t* p){
 if(event==ESP_BT_GAP_DISC_RES_EVT){found++;auto a=p->disc_res.bda;Serial.printf("Device %02x:%02x:%02x:%02x:%02x:%02x\n",a[0],a[1],a[2],a[3],a[4],a[5]);}
 if(event==ESP_BT_GAP_DISC_STATE_CHANGED_EVT)scanning=p->disc_st_chg.state==ESP_BT_GAP_DISCOVERY_STARTED;
}
void setup(){
 Serial.begin(115200);
 auto cfg=M5.config();cfg.internal_spk=false;M5.begin(cfg);
 M5.Display.setTextSize(2);M5.Display.println("BT test 0.2");
 M5.Display.println("A: Init  B: Scan");
 M5.Display.println("C: WiFi on");
 Serial.printf("Reset reason %d\n",(int)esp_reset_reason());mem("Boot");
}
void loop(){
 M5.update();
 if(M5.BtnA.wasClicked()&&!ready){
  mem("Before BT");
  esp_bt_controller_config_t c=BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  c.mode=ESP_BT_MODE_CLASSIC_BT;
  auto status=esp_bt_controller_get_status();
  Serial.printf("Controller status: %d\n",(int)status);
  bool ok=true;
  if(status==ESP_BT_CONTROLLER_STATUS_IDLE){
   esp_err_t e=esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
   check("Release BLE",e);
   ok=check("Controller init",esp_bt_controller_init(&c));
  }
  if(ok&&esp_bt_controller_get_status()==ESP_BT_CONTROLLER_STATUS_INITED)ok=check("Controller enable",esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT));
  if(ok)ok=esp_bt_controller_get_status()==ESP_BT_CONTROLLER_STATUS_ENABLED;
  if(ok&&esp_bluedroid_get_status()==ESP_BLUEDROID_STATUS_UNINITIALIZED)ok=check("Bluedroid init",esp_bluedroid_init());
  if(ok&&esp_bluedroid_get_status()==ESP_BLUEDROID_STATUS_INITIALIZED)ok=check("Bluedroid enable",esp_bluedroid_enable());
  if(ok)ok=check("GAP callback",esp_bt_gap_register_callback(gap));
  ready=ok;mem("After BT");M5.Display.println(ok?"BT ready":"BT failed; reset");
 }
 if(M5.BtnB.wasClicked()&&ready&&!scanning){found=0;check("Inquiry",esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY,10,0));}
 if(M5.BtnC.wasClicked()){WiFi.mode(WIFI_STA);mem("WiFi enabled");M5.Display.println("WiFi enabled");}
 static int last=-1;if(last!=found.load()){last=found.load();M5.Display.fillRect(0,180,320,40,0);M5.Display.setCursor(0,180);M5.Display.printf("Devices: %d",last);}
 delay(10);
}
