#pragma once
#include <stdint.h>
#include <string.h>
#include <strings.h>

namespace proof {
// Fixed FastAPI /api/stations response. No response body or headers logged.
struct Reply {
    char line[256];
    unsigned used, headers, length, body, code;
    bool status, cr, data, first;
    char last;
    bool parse() {
        line[used]=0;
        if(!status) {
            if(used<12 || (strncmp(line,"HTTP/1.0 ",9) && strncmp(line,"HTTP/1.1 ",9)) ||
               (used>12 && line[12]!=' ')) return false;
            for(unsigned j=9;j<12;j++){
                if(line[j]<'0'||line[j]>'9') return false;
                code=10*code+line[j]-'0';
            }
            status=true;
            return code==200;
        }
        if(!used) {data=length>0; return data;}
        if(!strncasecmp(line,"transfer-encoding:",18) ||
           !strncasecmp(line,"content-encoding:",17)) return false;
        if(!strncasecmp(line,"content-length:",15)) {
            if(length) return false;
            char *p=line+15;
            while(*p==' '||*p=='\t') ++p;
            for(;*p;++p){
                if(*p<'0'||*p>'9') return false;
                length=length*10+*p-'0';
                if(length>192u*1024) return false;
            }
            if(!length) return false;
        }
        return true;
    }
    bool feed(const uint8_t *p,unsigned n) {
        for(unsigned i=0;i<n;i++) {
            char c=p[i];
            if(!c) return false;
            if(data) {
                if(++body>length) return false;
                if(c!=' ' && c!='\r' && c!='\n' && c!='\t') {
                    if(!first && c!='[') return false;
                    first=true; last=c;
                }
            } else if(++headers>2048) return false;
            else if(cr) {
                if(c!='\n'||!parse()) return false;
                cr=false;used=0;
            } else if(c=='\r') cr=true;
            else if(c=='\n'||used>=sizeof(line)-1) return false;
            else line[used++]=c;
        }
        return true;
    }
    bool ok() const {return data && body==length && last==']' && body>=3;}
};
}
