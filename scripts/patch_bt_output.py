"""Keep the pinned v1.8.7 A2DP state machine and serialize output changes on BtAppT."""
from pathlib import Path


def patch(source):
    header = source.with_suffix(".h")
    policy = Path("src/BtOutputPolicy.h").read_text()
    # The library build does not rely on the application include search path.
    (source.parent / "BtOutputPolicy.h").write_text(policy)
    impl = Path("scripts/bt_output.inc").read_text()
    h = header.read_text()
    s = source.read_text()
    if 'void BluetoothA2DPSource::awcWake()' in s:
        assert impl in s and 'awcOutput.attempt()' in h
        return

    def once(data, old, new):
        if data.count(old) != 1:
            raise RuntimeError("Unexpected ESP32-A2DP v1.8.7 source: " + old)
        return data.replace(old, new)

    h = once(h, '  BluetoothA2DPSource();', '''  BluetoothA2DPSource();
  void awcWake();
  bool awcHandle(uint16_t event,void* param);''')
    h = once(h, '  return esp_a2d_source_connect(peer);',
             '  return awcOutput.attempt() ? esp_a2d_source_connect(peer) : ESP_FAIL;')
    h = '#include "BtOutputPolicy.h"\n' + h
    s = once(s, '      filter_inquiry_scan_result(param);',
             '      if (awcOutput.live() && !awcOutput.found.load()) filter_inquiry_scan_result(param);')
    s = once(s, '    if (found) {', '    if (found && awcOutput.live()) {')
    s = once(s, '      s_a2d_state = APP_AV_STATE_DISCOVERED;', '      // Published to BtAppT by GAP STOPPED.')
    s = once(s, '      set_last_connection(peer_bd_addr);',
             '      awcOutput.found.store(true);')
    a = s.index('        if (s_a2d_state == APP_AV_STATE_DISCOVERED) {')
    b = s.index('      } else if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STARTED)', a)
    s = s[:a] + '''        awcOutput.stopped.store(true);
        awcWake();
''' + s[b:]
    s = once(s, '        discovery_active = true;', '''        discovery_active = true;
        if (!awcOutput.live()) esp_bt_gap_cancel_discovery();''')
    a = s.index('      if (reconnect_status == AutoReconnect && has_last_connection()) {')
    b = s.index('      // create and start heart beat timer', a)
    s = s[:a] + '      awcHandle(0xff02,nullptr);\n' + s[b:]
    s = once(s, '  process_user_state_callbacks(event, param);',
             '  if (!awcHandle(event,param)) return;\n  process_user_state_callbacks(event, param);')
    s = once(s, '      if (is_target_status_active) {',
             '      if (is_target_status_active && awcOutput.live() && has_last_connection()) {')
    header.write_text(h)
    source.write_text(s + '\n' + impl)
