#pragma once
#include "Manager.h"
#include <Preferences.h>
#include <ArduinoJson.h>

namespace wg02 {
// Compact list of GTA names only. The public routes are compiled in.
// No profile keys or station credentials. Best effort, written only on change.
struct Names {
    char data[1536]{};
    bool pack(JsonArray rows) {
        size_t used=0;
        for(JsonObject row:rows) {
            if(row["native_stream"]==true) continue;
            const char* name=row["name"];
            if(!name || !*name || strlen(name)>127 || used+strlen(name)+2>sizeof(data)) return false;
            size_t n=strlen(name)+1;
            memcpy(data+used,name,n);
            used+=n;
        }
        return used!=0;
    }
    void remember(JsonArray rows,Names& old) {
        if(!pack(rows)) return;
        Preferences prefs;
        if(!prefs.begin("wg02",false)) return;
        if(prefs.getBytes("names",old.data,sizeof(data))!=sizeof(data) || memcmp(data,old.data,sizeof(data)))
            prefs.putBytes("names",data,sizeof(data));
        prefs.end();
    }
    void restore(JsonArray rows) {
        Preferences prefs;
        if(prefs.begin("wg02",true)) {
            if(prefs.getBytes("names",data,sizeof(data))!=sizeof(data)) data[0]=0;
            prefs.end();
        }
        for(size_t pos=0;pos<sizeof(data) && data[pos] && rows.size()<121;) {
            size_t n=strnlen(data+pos,sizeof(data)-pos);
            if(n>127 || n==sizeof(data)-pos) break;
            rows.add<JsonObject>()["name"]=static_cast<const char*>(data+pos);
            pos+=n+1;
        }
        if(!rows.size()) rows.add<JsonObject>()["name"]="Emotion 98.3";
        for(const auto& entry:publicStations) {
            auto row=rows.add<JsonObject>();
            row["name"]=entry.name;
            row["category"]="Singapore Radio";
            row["native_stream"]=true;
        }
    }
};
} // wg02
