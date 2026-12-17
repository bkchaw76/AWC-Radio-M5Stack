"""One owner of Classic inquiry and selection. Keep the pinned media pump."""
from pathlib import Path


def patch(source):
    if 'AWC WG.04 owner' in source:
        return source

    def span(start, end, replacement):
        nonlocal source
        a = source.index(start)
        b = source.index(end, a)
        source = source[:a] + replacement + source[b:]

    def once(old, new):
        nonlocal source
        if source.count(old) != 1:
            raise RuntimeError("Unexpected pinned A2DP hook " + old)
        source = source.replace(old, new)

    once('#include "BluetoothA2DPSource.h"', '''#include "BluetoothA2DPSource.h"
// AWC WG.04 owner
extern bool awcGap(esp_bt_gap_cb_event_t, esp_bt_gap_cb_param_t*);
extern bool awcLink(uint16_t,esp_a2d_cb_param_t*);''')
    span("  switch (event) {\n    case ESP_BT_GAP_DISC_RES_EVT:", "    case ESP_BT_GAP_RMT_SRVCS_EVT:",
         """  if (awcGap(event,param)) return;
  switch (event) {
""")
    # Handle every pairing method in the manager. No library fallback
    # may confirm a number, print a passkey or supply a default PIN.
    span("    case ESP_BT_GAP_AUTH_CMPL_EVT:", "#if ESP_IDF_VERSION > ESP_IDF_VERSION_VAL(4, 4, 4)",
         """    case ESP_BT_GAP_AUTH_CMPL_EVT:
    case ESP_BT_GAP_CFM_REQ_EVT:
    case ESP_BT_GAP_KEY_NOTIF_EVT:
    case ESP_BT_GAP_KEY_REQ_EVT:
    case ESP_BT_GAP_PIN_REQ_EVT:
      return;
""")
    once("    esp_bt_gap_set_security_param(param_type, &iocap, sizeof(uint8_t));",
         "    if (esp_bt_gap_set_security_param(param_type, &iocap, sizeof(uint8_t)) != ESP_OK) return;")
    once("  esp_bt_gap_set_pin(pin_type, 0, pin_code);",
         "  if (esp_bt_gap_set_pin(pin_type, 0, pin_code) != ESP_OK) return;")
    once("  app_task_start_up();","  app_task_start_up();\n  if (!app_task_queue || !app_task_handle) return;")
    # The profile-ready event can run on BTC before source_init returns.
    span("      esp_a2d_source_init();", "      /* Avoid the state error", """      if (esp_a2d_register_callback(&ccall_app_a2d_callback) != ESP_OK ||
          esp_a2d_source_init() != ESP_OK ||
          esp_a2d_source_register_data_callback(&ccall_bt_app_a2d_data_cb) != ESP_OK) break;

""")
    span("      if (reconnect_status == AutoReconnect && has_last_connection())",
         "      // create and start heart beat timer", """      s_a2d_state = APP_AV_STATE_UNCONNECTED;
""")
    span("      // prevent reconnect after disconnect()", "      break;", "      // WG.04 policy owns outbound connections.\n")
    once("      xTimerStart(s_tmr, portMAX_DELAY);","      if (s_tmr) xTimerStart(s_tmr, portMAX_DELAY);")
    once("  process_user_state_callbacks(event, param);", """  auto* awc = static_cast<esp_a2d_cb_param_t*>(param);
  if (!awcLink(event,awc)) return;
  if (event == ESP_A2D_CONNECTION_STATE_EVT) {
    memcpy(peer_bd_addr, awc->conn_stat.remote_bda, ESP_BD_ADDR_LEN);
    s_a2d_state = APP_AV_STATE_CONNECTING;
    s_connecting_heatbeat_count = 0;
  }
  process_user_state_callbacks(event, param);""")
    once("        s_media_state = APP_AV_MEDIA_STATE_IDLE;\n\n      } else if (a2d->conn_stat.state ==",
         """        s_media_state = APP_AV_MEDIA_STATE_IDLE;
        esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);

      } else if (a2d->conn_stat.state ==""")
    if 'esp_bt_gap_start_discovery(' in source or 'esp_a2d_connect(peer_bd_addr)' in source:
        raise RuntimeError("Unexpected second A2DP owner")
    return source


if __name__ == '__main__':
    import sys
    file = Path(sys.argv[1])
    output = patch(file.read_text())
    assert patch(output) == output
    print("PASS pinned GAP, A2DP readiness and single connection owner")
