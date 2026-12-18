from pathlib import Path

def source(name):
    return Path("src",name).read_text(encoding="utf8")

main=source("main.cpp")
ui=source("CarouselPanel.h")
logo=source("StationLogo.cpp")
assert 'firmwareVersion[]="WG.04.10"' in source("SetupModel.h")
browse=main.split('static void browseStation(')[1].split('static void commitStation(')[0]
assert 'if(nowPlayingPage.load() || !stationCount)' in browse
short=browse.split('if(control.choice.move(')[1]
assert not any(k in short for k in ('changeStation(', 'pausePcm(', 'netWanted=', 'requestedStation.store','saveLastStation'))
assert 'if(radioButtons.BtnA.wasClicked())browseStation(-1,now);' in main
assert 'else if(radioButtons.BtnC.wasClicked())browseStation(1,now);' in main
assert 'const int button=radioButtons.volumeStep(now);' in main
assert main.index('if(radioButtons.BtnB.wasHold())')<main.index('browseStation(-1,now)')
back=main.split('touchTrace.action(nowPlayingPage.load()?')[1].split('const int button=')[0]
assert 'choice.hide()' in back and 'changeStation(' not in back
assert 'nowPlayingPage.store(!nowPlayingPage.load())' in back
commit=main.split('static void commitStation(')[1].split('static void saveVolumeIfIdle')[0]
assert 'sel.confirm(' in commit and commit.count('changeStation(')==1
assert 'commitStation(millis());' in main and 'delay(3000)' not in main+ui
assert 'if(station==savedStation)return;' in main and 'saveLastStation(playing);' in main
assert 'restoreStation();' in main
assert 'control.sdOnly.load()!=station' in main
assert 'if (!localOnly && !hit && !singapore' in logo
assert 'load(urls[next],local,next,singapore[next],true,scratch)' in ui
assert 'MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT' in ui
paint=ui.split('  bool paint(')[1].split('  void preload(')[0]
for word in ('heap_caps_', 'SD.', 'load(', 'decodeLogo(', 'downloadLogo(', 'Serial.', 'new(', 'pushImageDMA'):
    assert word not in paint,word
assert 'sel.moving(now) || !h.loadSafe()' in ui
assert 'panel.leave();' in main and 'if(strip)strip->reset();' in main
print("PASS WG.04.10 page isolation, click and hold routing, delayed commit, startup and SD-only guards")
assert '#define AWC_CAROUSEL_ANIMATION 1' in source('StationCarousel.h')
assert 'displayTheme::colors().bg' in paint and 'palette.secondary' in ui
assert 'vTaskDelay(' not in paint and 'delay(' not in paint
assert paint.index('startWrite()') < paint.index('pushSprite(') < paint.index('waitDMA()') < paint.index('endWrite()')
assert 'control.input.confirm' in main and 'input.resetOut' in main
assert 'stampTime(' not in paint and 'readDisplayCache(' not in paint
assert 'if(wasMoving || (sel.pending && now-sel.last<400))return;' in ui
assert 'if(!room()' in ui and 'headroom=1536*1024' in source('StationCarousel.h')
assert 'if(themeChanged)' in main and main.index('if(strip)strip->reset();') < main.index('strip->paint(')
print("PASS WG.04.10 display ownership, animation isolation, theme and load guards")
