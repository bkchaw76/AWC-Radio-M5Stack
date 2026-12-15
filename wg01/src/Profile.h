#pragma once
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>
#include "Protocol.h"

namespace proof {
constexpr size_t limit=4096, wifiBytes=97;
inline uint32_t crc(const void *p,size_t n) {
    auto b=static_cast<const uint8_t*>(p);
    uint32_t v=0xffffffff;
    while(n--) {
        v^=*b++;
        for(int i=0;i<8;++i) v=(v>>1)^(0xedb88320u&uint32_t(-int(v&1)));
    }
    return ~v;
}
inline bool number(const char *s,unsigned maxValue,unsigned& n) {
    if(!s || !*s) return false;
    n=0;
    while(*s) {
        if(*s<'0'||*s>'9') return false;
        n=n*10+(*s++-'0');
        if(n>maxValue) return false;
    }
    return true;
}
inline bool key(const char *s,uint8_t *out) {
    static const char alphabet[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if(strlen(s)!=44 || s[43]!='=') return false;
    uint32_t bits=0;
    unsigned count=0,used=0;
    uint8_t any=0;
    for(int i=0;i<43;++i) {
        const char *p=strchr(alphabet,s[i]);
        if(!p) return false;
        bits=bits*64+unsigned(p-alphabet);count+=6;
        if(count>=8) {count-=8;any|=out[used++]=uint8_t(bits>>count);}
    }
    return used==32 && any && !(bits&3);
}
inline bool ipv4(char *s,uint8_t *out) {
    for(int i=0;i<4;++i) {
        char *dot=strchr(s,'.');
        if((i<3)!=(dot!=nullptr)) return false;
        if(dot) *dot=0;
        unsigned n;
        if((*s=='0' && s[1]) || !number(s,255,n)) return false;
        out[i]=n;
        if(dot) s=dot+1;
    }
    return true;
}
inline bool hostname(const char *s) {
    if(!*s || strlen(s)>127) return false;
    unsigned label=0;bool numeric=true;
    const char *start=s;
    for(;*s;++s) {
        if(*s=='.') {
            if(!label || s[-1]=='-') return false;
            label=0;
        } else {
            if(!isdigit((unsigned char)*s)) numeric=false;
            if(!(isalnum((unsigned char)*s)||(*s=='-'&&label)) || ++label>63) return false;
        }
    }
    if(!label || s[-1]=='-') return false;
    if(!numeric) return true;
    char buf[16];uint8_t a[4];
    if(strlen(start)>=sizeof(buf)) return false;
    strcpy(buf,start);
    return ipv4(buf,a) && a[0] && a[0]<224 && a[0]!=127;
}
inline char *trim(char *p) {
    while(*p==' '||*p=='\t') ++p;
    char *end=p+strlen(p);
    while(end>p && (end[-1]==' '||end[-1]=='\t'||end[-1]=='\r')) *--end=0;
    return p;
}
struct Settings {
    char version[4],ssid[33],password[64],endpoint[128];
    uint8_t port[2],local[4],priv[32],pub[32],psk[32],prefix,keep[2],checksum[4];
    unsigned remotePort() const {return unsigned(port[0])*256+port[1];}
    unsigned interval() const {return unsigned(keep[0])*256+keep[1];}
    bool valid() const {
        uint32_t check=crc(this,sizeof(*this)-4);
        static const uint8_t zero[32]={};
        return !memcmp(&check,checksum,4) && !memcmp(version,"WG01",4) && ssid[0] && !ssid[32] &&
               !password[63] && (!password[0]||strlen(password)>=8) && !endpoint[127] &&
               hostname(endpoint) && remotePort() && local[0] && local[0]<224 && local[0]!=127 &&
               !home(local) && prefix>=24 && prefix<=32 && memcmp(priv,zero,32) && memcmp(pub,zero,32);
    }
    // Parse in place. All error strings are constants, never submitted values.
    const char *parse(uint8_t *payload,size_t size) {
        crypto_zero(this,sizeof(*this));
        if(size<=wifiBytes || size>wifiBytes+limit) return "Profile must be 1 to 4096 bytes";
        memcpy(version,"WG01",4);
        memcpy(ssid,payload,33);memcpy(password,payload+33,64);
        if(!ssid[0] || ssid[32] || password[63] || (password[0] && strlen(password)<8))
            return "Check Wi-Fi credentials";
        char *text=reinterpret_cast<char*>(payload+wifiBytes);
        size-=wifiBytes;
        for(unsigned i=0;i<size;++i) {
            const unsigned char c=text[i];
            if(c==0 || (c<32 && c!='\r' && c!='\n' && c!='\t')) return "Invalid profile encoding";
        }
        text[size]=0; // Caller reserves one extra byte.
        if(size>=3 && !memcmp(text,"\xef\xbb\xbf",3)) text+=3;
        unsigned section=0,seen=0;
        while(text) {
            char *row=text;
            text=strchr(text,'\n');
            if(text) *text++=0;
            char *comment=strchr(row,'#');
            if(comment) *comment=0;
            row=trim(row);
            if(!*row) continue;
            if(*row=='[') {
                if(!section && !strcasecmp(row,"[Interface]")) section=1;
                else if(section==1 && !strcasecmp(row,"[Peer]")) section=2;
                else return "Require one Interface followed by one Peer";
                continue;
            }
            char *v=strchr(row,'=');
            if(!v || !section) return "Malformed profile";
            *v++=0; v=trim(v);row=trim(row);
            const char *fields[]={"PrivateKey","Address","PublicKey","PresharedKey","Endpoint","AllowedIPs","PersistentKeepalive"};
            unsigned i=0;
            while(i<7 && strcasecmp(fields[i],row)) ++i;
            if(i==7) return "Unsupported directive. Use only the listed fields";
            if(section!=(i<2?1u:2u) || (seen&(1u<<i)) || !*v) return "Duplicate, misplaced or empty field";
            seen|=1u<<i;
            unsigned n=0;
            if(i==0 || i==2 || i==3) {
                if(!key(v,i==0?priv:i==2?pub:psk)) return "Invalid 32-byte key";
            } else if(i==1 || i==5) {
                if(strchr(v,',')||strchr(v,':')) return "One IPv4 address and one IPv4 route only";
                char *slash=strchr(v,'/');
                if(slash) *slash++=0;
                n=32;
                if(slash && !number(slash,32,n)) return "Invalid IPv4 prefix";
                if(i==1) {
                    if(!n || !ipv4(v,local)) return "Invalid tunnel IPv4 address";
                } else {
                    uint8_t net[4];
                    if(n<24 || !ipv4(v,net) || net[0]!=192 || net[1]!=168 || net[2]!=8 ||
                       net[3]!=(8u&(255u<<(32-n)))) return "AllowedIPs must be 192.168.8.0/24 or a narrower route containing 192.168.8.8";
                    prefix=n;
                }
            } else if(i==4) {
                char *portText=strchr(v,':');
                if(!portText) return "Endpoint requires host and port";
                *portText++=0;
                if(!number(portText,65535,n)||!n||!hostname(v)) return "Invalid endpoint. Use IPv4 or DNS and port";
                strcpy(endpoint,v);port[0]=n>>8;port[1]=n;
            } else {
                if(strcasecmp(v,"off") && !number(v,65535,n)) return "Invalid PersistentKeepalive";
                keep[0]=n>>8;keep[1]=n;
            }
        }
        if((seen&0x37)!=0x37) return "Missing required Interface or Peer field";
        uint32_t check=crc(this,sizeof(*this)-4);
        memcpy(checksum,&check,4);
        if(!valid()) return "Invalid settings or overlapping tunnel address";
        return nullptr;
    }
};
static_assert(sizeof(Settings)==338,"NVS layout");
}
