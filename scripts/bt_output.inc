// Injected into the pinned ESP32-A2DP source. No controller shutdown or new task.
static constexpr uint16_t awcOutputEvent=0xff01;
void awcWakeSource() {
  if(actual_bluetooth_a2dp_source) actual_bluetooth_a2dp_source->awcWake();
}

void BluetoothA2DPSource::awcWake() {
  if(!app_task_queue || !awcOutput.needsWake() || awcOutput.queued.exchange(true)) return;
  bt_app_msg_t msg{BT_APP_SIG_WORK_DISPATCH,awcOutputEvent,ccall_bt_app_av_sm_hdlr,nullptr};
  // The next loop iteration retries a full queue. No callback waits for space.
  if(xQueueSend(app_task_queue,&msg,0)!=pdTRUE) awcOutput.queued=false;
}

bool BluetoothA2DPSource::awcHandle(uint16_t event,void* param) {
  using P=BtOutputPolicy;
  P::Event e=P::Other;
  auto* data=static_cast<esp_a2d_cb_param_t*>(param);
  if(event==awcOutputEvent) e=P::Wake;
  else if(event==BT_APP_HEART_BEAT_EVT) e=P::Beat;
  else if(event==0xff02) e=P::Boot;
  else if(event==ESP_A2D_CONNECTION_STATE_EVT && data) {
    if(data->conn_stat.state==ESP_A2D_CONNECTION_STATE_CONNECTED) e=P::Up;
    if(data->conn_stat.state==ESP_A2D_CONNECTION_STATE_DISCONNECTED) e=P::Down;
  }
  auto action=awcOutput.handle(e,has_last_connection());
  if(action==P::Pass) return true;
  if(e==P::Down) {
    // Keep AudioTools' cached link in sync, including during retirement.
    process_user_state_callbacks(event,param);
    s_a2d_state=APP_AV_STATE_UNCONNECTED;
  }
  if(!awcOutput.live()) {
    is_target_status_active=false;
    is_autoreconnect_allowed=false;
  }
  switch(action) {
    case P::CancelScan:
      esp_bt_gap_cancel_discovery();
      break;
    case P::DropLink:
      is_target_status_active=false;
      is_autoreconnect_allowed=false;
      if(e==P::Up) esp_a2d_disconnect(data->conn_stat.remote_bda);
      else if(has_last_connection()) disconnect();
      else esp_a2d_disconnect(peer_bd_addr);
      break;
    case P::Remember:
    case P::ConnectSaved:
    case P::Discover:
      if(!awcOutput.live()) {
        // A new request won the race after selection but before starting GAP.
        awcOutput.scanning=awcOutput.running=false;
        break;
      }
      is_target_status_active=true;
      is_autoreconnect_allowed=true;
      s_connecting_heatbeat_count=0;
      s_media_state=APP_AV_MEDIA_STATE_IDLE;
      if(action==P::Discover) {
        s_a2d_state=APP_AV_STATE_DISCOVERING;
        if(esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY,10,0)!=ESP_OK) {
          awcOutput.scanning=awcOutput.running=false; // retry on heartbeat
        }
      } else {
        if(action==P::Remember) set_last_connection(peer_bd_addr);
        memcpy(peer_bd_addr,last_connection,ESP_BD_ADDR_LEN);
        if(!connect_to(last_connection)) s_a2d_state=APP_AV_STATE_UNCONNECTED;
      }
      break;
    default: break;
  }
  return false;
}
