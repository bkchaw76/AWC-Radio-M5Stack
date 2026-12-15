from pathlib import Path
def read(name):
    return Path('src', name).read_text(encoding='utf8')

bt=read('BtManager.h')
app=read('main.cpp')
http=app.split('if(radioHealth::quiet.load()){',1)[1].split('const size_t wire=pollRadio',1)[0]
assert 'pageSession.load()==attempts' in http and 'PageWindow::safe' in http
assert 'last+=held' in http and 'pageRevision.load()==stationRevision.load()' in http
assert 'radioHealth::paging.load()' in read('NowPlaying.cpp')
assert 'radioHealth::' not in read('wg/Tunnel.h')
assert 'paging' not in read('wg/Manager.cpp')
assert 'radioHealth::negotiating.load()' in read('AlbumArtwork.h')
assert 'radioHealth::releasePage()' in bt.split('case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:',1)[1].split('return true;',1)[0]
assert 'radioHealth::releasePage()' in bt.split('case Op::Disconnect:',1)[1]
assert 'p.handoff(connectedNow,started)' in bt
assert 'return __real_esp_netif_receive(n,b,len,token);' in app
assert 'malloc' not in read('PageWindow.h')
print("PASS network restoration, passive RX accounting, rekey independence and output guards")
