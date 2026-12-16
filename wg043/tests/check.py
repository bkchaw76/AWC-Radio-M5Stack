from pathlib import Path
import re

def read(name):
    return Path('src',name).read_text(encoding='utf8')

bt=read('BtManager.h')
app=read('main.cpp')
# All terminal paths preserve the original power saving / RF policy by
# construction. No setter on entry, no asynchronous restore race on exit.
for source in (bt,app,read('BtDevices.h'),read('PageWindow.h')):
    assert not re.search(r'esp_wifi_set_ps|WiFi\.setSleep|esp_coex_\w*set',source)
assert 'power!=WIFI_PS_NONE' in bt and 'ps==WIFI_PS_NONE' in bt
assert 'esp_wifi_get_ps(&mode)' in bt
for when in ('before','during','after'):
    assert when+'Ps=powerMode()' in bt
assert 'rf=default' in bt and 'priority=%s' in bt
assert 'sig.aclPending && sig.peer==address(c.bda)' in bt
assert 'sig.handle==c.handle' in bt
assert 'sig.expected==id && !sig.closing && sig.linked' in bt
assert 'sig.aclPending=false;sig.aclChanged=true' in bt
assert 'r.drain=PageWindow::draining(now,r.dialAt,' in bt
assert 'if(r.deferredEnd)return;' in bt and 'p.poll(now,!r.drain,' in bt
assert 'p.gone(now,e.detail.acl,esp_random())' in bt
assert bt.index('stat==ESP_BT_STATUS_RMT_DEV_DOWN)return true') < bt.index('nameFromPeer(data->auth_cmpl')
callbacks=bt.split('bool awcGap(',1)[1].split('static void launch(',1)[0]
assert not re.search(r'powerMode\(|\bSerial\b|printf|malloc|delay\(',callbacks)
assert len(re.findall(r'awc_pcm_pause\(\);\s*resetReaderClock\(\);',app))==2
assert 'awc_pcm.last_call=0' in app and 'awc_pacing.interrupt()' in app
print("PASS WG.04.3 power/coexistence invariants, GAP guards and reader clock reset")
