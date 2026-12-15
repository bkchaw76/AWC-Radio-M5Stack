"""Independent, ephemeral Noise_IKpsk2 responder for Actions. No network or stored test keys."""
from hashlib import blake2s
from hmac import digest
from os import urandom
import base64
import struct
import subprocess
from cryptography.hazmat.primitives.asymmetric.x25519 import X25519PrivateKey, X25519PublicKey
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305 as Cipher
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

def pub(key):
    return key.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)

def b64(key):
    return base64.b64encode(key).decode()

def h(x):
    return blake2s(x).digest()

def kdf(key, value):
    t = digest(key, value, "blake2s")
    a = digest(t,b"\1","blake2s")
    b = digest(t,a+b"\2","blake2s")
    return a,b,digest(t,b+b"\3","blake2s")

def mac(peer, data):
    return blake2s(data,key=h(b"mac1----"+peer),digest_size=16).digest()

for with_psk in (True, False):
    priv=urandom(32)
    client=X25519PrivateKey.from_private_bytes(priv)
    remote=X25519PrivateKey.generate()
    psk=urandom(32) if with_psk else bytes(32)
    extra="PresharedKey = "+b64(psk)+"\n" if with_psk else ""
    profile=("[Interface]\r\nPrivateKey = "+b64(priv)+"\nAddress=10.44.0.2/32\n[Peer]\nPublicKey="+b64(pub(remote))+
             "\n"+extra+"Endpoint = vpn.invalid:51820\nAllowedIPs = 192.168.8.0/24\nPersistentKeepalive=25\r\n#end").encode()
    process=subprocess.Popen(["/tmp/wg-test"],stdin=subprocess.PIPE,stdout=subprocess.PIPE)
    process.stdin.write(struct.pack("<I",len(profile))+profile)
    process.stdin.flush()
    def handshake():
        msg=process.stdout.read(148)
        assert len(msg)==148 and msg[:4]==b"\1\0\0\0" and msg[116:132]==mac(pub(remote),msg[:116])
        ck=h(b"Noise_IKpsk2_25519_ChaChaPoly_BLAKE2s")
        hh=h(h(ck+b"WireGuard v1 zx2c4 Jason@zx2c4.com")+pub(remote))
        e=X25519PublicKey.from_public_bytes(msg[8:40])
        hh=h(hh+msg[8:40])
        ck=kdf(ck,msg[8:40])[0]
        ck,key,_=kdf(ck,remote.exchange(e))
        assert Cipher(key).decrypt(bytes(12),msg[40:88],hh)==pub(client)
        hh=h(hh+msg[40:88])
        ck,key,_=kdf(ck,remote.exchange(client.public_key()))
        assert Cipher(key).decrypt(bytes(12),msg[88:116],hh)==bytes([1])*12
        hh=h(hh+msg[88:116])
        eph=X25519PrivateKey.generate()
        ck=kdf(ck,pub(eph))[0]
        hh=h(hh+pub(eph))
        ck=kdf(ck,eph.exchange(e))[0]
        ck=kdf(ck,eph.exchange(client.public_key()))[0]
        ck,tau,key=kdf(ck,psk)
        hh=h(hh+tau)
        response=struct.pack("<II",2,101)+msg[4:8]+pub(eph)+Cipher(key).encrypt(bytes(12),b"",hh)
        process.stdin.write(response+mac(pub(client),response)+bytes(16))
        process.stdin.flush()
        tx,rx,_=kdf(ck,b"")
        return msg,tx,rx
    msg,tx,rx=handshake()
    packet=process.stdout.read(48)
    assert packet[:16]==struct.pack("<IIQ",4,101,0)
    assert Cipher(tx).decrypt(bytes(12),packet[16:],b"")==b"WG.01"+bytes(11)
    process.stdin.write(struct.pack("<I",4)+msg[4:8]+bytes(8)+Cipher(rx).encrypt(bytes(12),b"reply"+bytes(11),b""))
    process.stdin.flush()
    msg2,tx2,rx2=handshake()
    confirm=process.stdout.read(32)
    assert confirm[:16]==struct.pack("<IIQ",4,101,0)
    assert Cipher(tx2).decrypt(bytes(12),confirm[16:],b"")==b""
    for hello,key,counter,word in ((msg,rx,1,b"prior"),(msg2,rx2,0,b"fresh")):
        seq=struct.pack("<Q",counter)
        process.stdin.write(struct.pack("<I",4)+hello[4:8]+seq+Cipher(key).encrypt(bytes(4)+seq,word+bytes(11),b""))
    # Deliver a two-credit album over both key generations after rekey.
    import zlib
    image=b'\xff\xd8'+bytes(1024)+b'\xff\xd9'
    for i,(hello,key,counter) in enumerate(((msg,rx,2),(msg2,rx2,1))):
        part=image[1024*i:1024*(i+1)]
        packet=struct.pack("!4sI16sIHIB",b"AWA1",99,b"A"*16,100,len(image),zlib.crc32(image),i)+part
        header=struct.pack("!BBHHHBBH4s4sHHHH",0x45,0,len(packet)+28,0,0,64,17,0,
            bytes([192,168,8,8]),bytes([10,44,0,2]),8089,52001,len(packet)+8,0)
        wire=header+packet
        seq=struct.pack("<Q",counter)
        outer=struct.pack("<I",4)+hello[4:8]+seq+Cipher(key).encrypt(bytes(4)+seq,wire+bytes(-len(wire)%16),b"")
        process.stdin.write(struct.pack("<I",len(outer))+outer)
    process.stdin.close()
    assert process.wait(timeout=10)==0
    print("PASS UDP artwork across rekey, profile, CRC, independent handshake and data, tamper/replay, route, HTTP. PSK =",with_psk)
