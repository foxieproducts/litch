#include <algorithm>
#include <array>
#include <ArduinoJson.h>
#include "modules/ble_json_text.hpp"
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "modules/ble_ota_transaction.hpp"
#include "modules/ota_platform_adapter.hpp"
#include "modules/ota_boot_policy.hpp"
#include "modules/sha256.hpp"
#include "fxc/checksum.hpp"

using namespace modules;
namespace {
int checks = 0;
#define CHECK(x) do { ++checks; if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return false; } } while (0)
std::vector<uint8_t> Image(size_t size = 8544U) {
    if (size < 8544U || (size % 16U) != 0U) return {};
    const size_t checksum = size - 33U, digest = size - 32U;
    const size_t secondSegmentEnd = checksum - 7U;
    std::vector<uint8_t> v(size, 0);
    v[0]=0xe9; v[1]=2; v[12]=9; v[23]=1;
    v[24]=0x20; v[27]=0x3c; v[28]=0x10; v[29]=1;
    v[32]=0x32; v[33]=0x54; v[34]=0xcd; v[35]=0xab;
    for (size_t i=0;i<32;i++) v[176+i]=static_cast<uint8_t>(0x40+i);
    const auto policy=EncodeOtaBootPolicyDescriptor(OTA_BOOT_POLICY_SDK_EPOCH);
    std::memcpy(v.data()+288,policy.data(),policy.size());
    v[305]=0x80; v[306]=0xc8; v[307]=0x3f;
    const uint32_t secondSegmentLength = static_cast<uint32_t>(secondSegmentEnd - 312U);
    v[308]=static_cast<uint8_t>(secondSegmentLength);
    v[309]=static_cast<uint8_t>(secondSegmentLength >> 8U);
    v[310]=static_cast<uint8_t>(secondSegmentLength >> 16U);
    v[311]=static_cast<uint8_t>(secondSegmentLength >> 24U);
    for (size_t i=312;i<secondSegmentEnd;i++) v[i]=static_cast<uint8_t>(i*37U);
    uint8_t sum=0xef;
    for(size_t i=32;i<304;i++) sum^=v[i];
    for(size_t i=312;i<secondSegmentEnd;i++) sum^=v[i];
    v[checksum]=sum;
    Sha256 sha; sha.Update(v.data(),digest); const auto h=sha.Finish();
    std::memcpy(v.data()+digest,h.data(),h.size());
    return v;
}
OtaResumeOffer Offer(const std::vector<uint8_t>& image, uint32_t offset) {
    OtaResumeOffer o; o.offset=offset;
    std::memcpy(o.header.data(),image.data(),16);
    Sha256 sha; sha.Update(image.data(),offset); o.prefixSha256=sha.Finish();
    return o;
}
std::string Hex(const OtaResumeOffer& o) {
    char b[105]; std::snprintf(b,9,"%08x",o.offset);
    size_t pos=8;
    for(auto x:o.header) { std::snprintf(b+pos,3,"%02x",x); pos+=2; }
    for(auto x:o.prefixSha256) { std::snprintf(b+pos,3,"%02x",x); pos+=2; }
    return b;
}
struct Fake {
    explicit Fake(size_t flashBytes = 16384U) : flash(flashBytes, 0xff) {}
    std::vector<uint8_t> flash;
    size_t cursor=0, resumes=0, begins=0, ends=0, aborts=0, reads=0;
    bool lease=false, source=true, readOk=true, resumeOk=true, admit=true;
    static Fake& S(void* c) { return *static_cast<Fake*>(c); }
    static bool Acquire(void* c) { auto& s=S(c); if(s.lease)return false; s.lease=true; return true; }
    static void Release(void* c) { S(c).lease=false; }
    static bool Source(void* c) { return S(c).source; }
    static bool Capture(void* c,uint32_t size,OtaPostBootSlotIdentity& target) {
        if(!S(c).lease || size>S(c).flash.size())return false;
        target.address=0x340000; target.subtype=0x11; return true;
    }
    static bool Begin(void* c,uint32_t) {
        auto& s=S(c); if(!s.lease)return false; ++s.begins; s.cursor=0;
        std::fill(s.flash.begin(),s.flash.end(),0xff); return true;
    }
    static size_t Write(void* c,const uint8_t* data,size_t len) {
        auto& s=S(c); if(!s.lease || len>s.flash.size()-s.cursor)return 0;
        for(size_t i=0;i<len;i++) if(s.cursor+i>=16) s.flash[s.cursor+i]=data[i];
        s.cursor+=len; return len;
    }
    static bool Admit(void* c,const OtaPostBootSlotIdentity& t,const OtaImageIdentity& i) {
        return S(c).lease && S(c).admit && t.address==0x340000 && i.buildIdLength==32;
    }
    static bool End(void* c) { auto& s=S(c); if(!s.lease)return false; ++s.ends; return true; }
    static void Abort(void* c) { ++S(c).aborts; }
    static bool Read(void* c,const OtaPostBootSlotIdentity& t,uint32_t off,uint8_t* out,size_t len,bool) {
        auto& s=S(c); ++s.reads;
        if(!s.lease || !s.readOk || t.address!=0x340000 || off>s.flash.size() || len>s.flash.size()-off)return false;
        std::memcpy(out,s.flash.data()+off,len); return true;
    }
    static bool Resume(void* c,const OtaPostBootSlotIdentity& t,const OtaResumeOffer& o) {
        auto& s=S(c); if(!s.lease || !s.resumeOk || t.address!=0x340000)return false;
        ++s.resumes; s.cursor=o.offset; return true;
    }
    OtaPlatformTransaction Tx() {
        return OtaPlatformTransaction({this,9,&Acquire,&Release,&Source,&Capture,&Begin,&Write,&Admit,&End,&Abort,&Read,&Resume});
    }
    void Seed(const std::vector<uint8_t>& image,size_t offset) {
        std::copy(image.begin()+16,image.begin()+offset,flash.begin()+16);
    }
};
bool Test() {
    const auto image=Image();
    OtaImageIdentityCollector identity; OtaImageIdentity result;
    CHECK(identity.Begin(image.size(),9)); CHECK(identity.Append(image.data(),image.size())); CHECK(identity.Finish(result));
    const auto offer=Offer(image,4096);
    OtaResumeOffer parsed;
    CHECK(ParseOtaResumeOffer(Hex(offer),parsed)); CHECK(parsed.offset==4096 && parsed.header==offer.header && parsed.prefixSha256==offer.prefixSha256);
    // Exercise actual ArduinoJson deserialization with the offer in both orders.
    for (int order=0; order<2; ++order) {
        const std::string json = order ?
            "{\"r\":\"" + Hex(offer) + "\",\"window\":4096,\"burst\":8,\"chunk\":180,\"size\":8544,\"cmd\":\"ota_begin\"}" :
            "{\"cmd\":\"ota_begin\",\"size\":8544,\"chunk\":180,\"burst\":8,\"window\":4096,\"r\":\"" + Hex(offer) + "\"}";
        CHECK(json.size() <= 191);
        StaticJsonDocument<384> doc;
        CHECK(!deserializeJson(doc,json.c_str(),json.size()));
        CHECK(HasSafeBleJsonText(doc.as<JsonVariantConst>()));
        CHECK(ParseOtaResumeOffer(doc["r"].as<const char*>(),parsed) && parsed.offset==4096);
    }
    char response[208];
    CHECK(FormatOtaBeginStatus(response,sizeof(response),false,4096,image.size(),180,8,4096,true));
    StaticJsonDocument<384> reply;
    CHECK(!deserializeJson(reply,response));
    CHECK(reply["resumed"]==1 && reply["rx"]==4096 && reply["st"]=="begin" && !reply.containsKey("r"));
    CHECK(FormatOtaBeginStatus(response,sizeof(response),false,0,image.size(),180,8,4096,false));
    reply.clear(); CHECK(!deserializeJson(reply,response)); CHECK(!reply.containsKey("resumed") && reply["rx"]==0);
    CHECK(!FormatOtaBeginStatus(response,4,false,0,image.size(),180,8,4096,false));
    auto bad=Hex(offer); bad[12]='A'; CHECK(!ParseOtaResumeOffer(bad,parsed));
    CHECK(!ParseOtaResumeOffer(Hex(offer).substr(1),parsed));
    bad=Hex(offer); bad[7]='1'; CHECK(!ParseOtaResumeOffer(bad,parsed));
    CHECK(!offer.ValidFor(4096)); CHECK(!offer.ValidFor(4095));

    constexpr uint32_t largeOffset=1748992U;
    const auto largeImage=Image(1806224U);
    const auto largeOffer=Offer(largeImage,largeOffset);
    Fake large(largeImage.size()); large.Seed(largeImage,largeOffset);
    auto largeTx=large.Tx(); uint32_t largeCrc=0U;
    std::array<uint8_t,4096U> scratch{};
    CHECK(largeTx.ResumeWithScratch(largeImage.size(),largeOffer,largeCrc,
                                    scratch.data(),scratch.size()));
    CHECK(large.reads==1U+largeOffset/4096U);
    CHECK(largeCrc==fxc::UpdateCrc32(0xffffffffU,largeImage.data(),largeOffset));
    CHECK(largeTx.Write(largeImage.data()+largeOffset,largeImage.size()-largeOffset));
    CHECK(largeTx.End() && large.ends==1U);
    Fake brokenLarge(largeImage.size()); brokenLarge.Seed(largeImage,largeOffset);
    brokenLarge.flash[100000U]^=1U;
    auto brokenLargeTx=brokenLarge.Tx(); largeCrc=123U;
    CHECK(!brokenLargeTx.ResumeWithScratch(largeImage.size(),largeOffer,largeCrc,
                                            scratch.data(),scratch.size()));
    CHECK(largeCrc==0U && brokenLarge.resumes==0U && !brokenLarge.lease);

    Fake f; f.Seed(image,4096); auto tx=f.Tx(); uint32_t crc=0;
    CHECK(tx.Resume(image.size(),offer,crc)); CHECK(f.resumes==1 && f.begins==0 && !f.lease);
    CHECK(crc==fxc::UpdateCrc32(0xffffffff,image.data(),4096));
    CHECK(tx.Write(image.data()+4096,100)); CHECK(tx.Write(image.data()+4196,image.size()-4196)); CHECK(tx.End()); CHECK(f.ends==1);
    for(int fault=0;fault<5;fault++) {
        Fake broken; broken.Seed(image,4096);
        if(fault==0) broken.flash[2000]^=1;
        if(fault==1) broken.flash[0]=0xe9;
        if(fault==2) broken.readOk=false;
        if(fault==3) broken.source=false;
        if(fault==4) broken.resumeOk=false;
        auto t=broken.Tx(); uint32_t state=123;
        CHECK(!t.Resume(image.size(),offer,state)); CHECK(state==0 && !t.IsActive() && !broken.lease && broken.resumes==0);
        if(fault!=4) CHECK(broken.resumes==0);
    }
    Fake fallback; fallback.Seed(image,4096); fallback.flash[2048]^=1;
    auto platform=fallback.Tx();
    BleOtaTransactionOps ops{
        &platform,
        [](void* c,uint32_t n){return static_cast<OtaPlatformTransaction*>(c)->Begin(n);},
        [](void* c,const uint8_t* p,size_t n){return static_cast<OtaPlatformTransaction*>(c)->Write(p,n);},
        [](void*){return true;},
        [](void* c,bool){return static_cast<OtaPlatformTransaction*>(c)->End();},
        [](void* c){static_cast<OtaPlatformTransaction*>(c)->Abort();},
        [](void* c,uint32_t n,const OtaResumeOffer& o,uint32_t& crc){return static_cast<OtaPlatformTransaction*>(c)->Resume(n,o,crc);}
    };
    BleOtaBeginRequest req{static_cast<uint32_t>(image.size()),20,7,100,true,offer};
    BleOtaTransaction ble;
    CHECK(ble.Begin(req,ops)==BleOtaTransactionResult::Accepted);
    CHECK(!ble.ResumeAccepted() && ble.ReceivedSize()==0 && fallback.begins==1);
    ble.Abort(ops);
    fallback.Seed(image,4096);
    CHECK(ble.Begin(req,ops)==BleOtaTransactionResult::Accepted);
    CHECK(ble.ResumeAccepted() && ble.ReceivedSize()==4096);
    CHECK(ble.ValidateEnd({true,static_cast<uint32_t>(image.size()),"00000000"})==BleOtaTransactionResult::Incomplete);
    for(size_t p=4096;p<image.size();) {
        size_t n=std::min<size_t>(20,image.size()-p);
        CHECK(ble.WriteChunk(7,image.data()+p,n,101,ops)==BleOtaTransactionResult::Accepted); p+=n;
    }
    const uint32_t expected=fxc::UpdateCrc32(0xffffffff,image.data(),image.size())^0xffffffff;
    CHECK(ble.ComputedCrc32()==expected);
    char crcHex[9]; std::snprintf(crcHex,sizeof(crcHex),"%08x",expected);
    CHECK(ble.End({true,static_cast<uint32_t>(image.size()),crcHex},ops)==BleOtaTransactionResult::Accepted);
    CHECK(fallback.ends==1 && fallback.resumes==1);
    return true;
}
}
int main() {
    if (!Test()) return 1;
    std::printf("PASS: %d resume contract checks\n", checks);
    // The aggregate renames main, so it needs an explicit success status.
    return 0;
}
