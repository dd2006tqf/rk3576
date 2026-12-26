#include "common/files.hpp"
#include "devices/light/light_protocol.hpp"
#include "devices/config.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <utility>

namespace iv::device {
bool supportedRtuBaud(int baud) {
    constexpr int rates[]={1200,2400,4800,9600,19200,38400,57600,115200};
    return std::find(std::begin(rates),std::end(rates),baud)!=std::end(rates);
}

namespace {
void require(bool valid,const std::string& key) {
    if(!valid) throw std::invalid_argument("照度计档案无效 "+key);
}
double finiteValue(const Json& j,const char* key) {
    require(j.contains(key) && j.at(key).is_number(),key);
    double n=j.at(key).get<double>();
    require(std::isfinite(n),key);
    return n;
}
std::vector<std::string> columns(std::string line) {
    if(!line.empty() && line.back()=='\r') line.pop_back();
    std::vector<std::string> cells(1);
    bool quoted=false,end=false;
    for(size_t i=0;i<line.size();++i) {
        char c=line[i];
        if(quoted) {
            if(c!='"') cells.back()+=c;
            else if(i+1<line.size() && line[i+1]=='"') {cells.back()+=c;++i;}
            else {quoted=false;end=true;}
        } else if(c==',') {
            cells.emplace_back();
            end=false;
        } else if(!end && c=='"' && cells.back().empty()) quoted=true;
        else {
            require(!end && c!='"',"CSV 引号");
            cells.back()+=c;
        }
    }
    require(!quoted && line.find('\0')==std::string::npos,"CSV 列格式");
    return cells;
}

// 采信完整 RTU 帧。地址及寄存器为大端，末尾 CRC 先低字节后高字节。
std::vector<uint8_t> frame(const std::string& text,size_t size,const std::string& field) {
    std::vector<uint8_t> bytes;
    size_t pos=0;
    while((pos=text.find_first_not_of(" \t",pos))!=std::string::npos) {
        if(text.compare(pos,2,"0x")==0 || text.compare(pos,2,"0X")==0) pos+=2;
        require(bytes.size()<size && pos+2<=text.size(),field+" 字节数");
        unsigned n=0;
        auto p=text.data()+pos;
        auto parsed=std::from_chars(p,p+2,n,16);
        require(parsed.ec==std::errc{} && parsed.ptr==p+2,field+" 十六进制");
        bytes.push_back(static_cast<uint8_t>(n));
        pos+=2;
    }
    require(bytes.size()==size,field+" 字节数");
    uint16_t crc=0xffff;
    for(size_t i=0;i<size-2;++i) {
        crc^=bytes[i];
        for(int bit=0;bit<8;++bit) crc=(crc>>1)^((crc&1)?0xa001:0);
    }
    require(bytes[size-2]==(crc&0xff) && bytes[size-1]==(crc>>8),field+" CRC16");
    return bytes;
}
uint16_t word(const std::vector<uint8_t>& bytes,size_t i) {
    return static_cast<uint16_t>((bytes.at(i)<<8)|bytes.at(i+1));
}

int levelIndex(const std::string& level) {
    if(level=="dark" || level=="low" || level=="遮光") return 0;
    if(level=="normal" || level=="正常") return 1;
    if(level=="bright" || level=="high" || level=="较亮") return 2;
    throw std::invalid_argument("level 须为 dark、normal 或 bright");
}

double reading(const std::string& value,const char* key) {
    auto n=Json::parse(value,nullptr,false);
    require(n.is_number() && n>=0 && std::isfinite(n.get<double>()),key);
    return n.get<double>();
}

void evaluateLog(Protocol& p,Json* report) {
    std::ifstream file(p.samples);
    std::string line;
    require(bool(std::getline(file,line)),"缺失 sample_log 表头");
    if(line.compare(0,3,"\xef\xbb\xbf")==0) line.erase(0,3);
    auto header=columns(line);
    std::map<std::string,size_t> index;
    for(size_t i=0;i<header.size();++i)
        require(!header[i].empty() && index.emplace(header[i],i).second,"重复或空表头");
    for(auto name:{"utc_ms","level","request_hex","reply_hex","tool_lx","decoded_lx","revision"})
        require(index.count(name)!=0,std::string("缺少列 ")+name);
    std::array<std::vector<double>,3> levels;
    std::set<int64_t> stamps;
    size_t row=1;
    while(std::getline(file,line)) {
        ++row;
        try {
            auto fields=columns(line);
            require(fields.size()==header.size(),"CSV 字段数量");
            auto get=[&](const char* name)->const std::string& {return fields.at(index.at(name));};
            auto& timestamp=get("utc_ms");
            int64_t utc=0;
            auto end=timestamp.data()+timestamp.size();
            auto result=std::from_chars(timestamp.data(),end,utc);
            require(result.ec==std::errc{} && result.ptr==end && utc>0 &&
                    stamps.insert(utc).second,"utc_ms 无效或重复");
            require(get("revision")==p.source,"revision 与 source_revision 不一致");
            auto level=levelIndex(get("level"));
            auto request=frame(get("request_hex"),8,"request_hex");
            require(request[0]==p.slave && request[1]==p.fc && word(request,2)==p.address &&
                    word(request,4)==p.count,"读请求与登记的站号、功能码或寄存器范围不同");
            auto reply=frame(get("reply_hex"),5+2*p.count,"reply_hex");
            require(reply[0]==p.slave && reply[1]==p.fc && reply[2]==2*p.count,
                    "应答站号、功能码或数据长度不匹配");
            std::vector<uint16_t> words;
            for(int i=0;i<p.count;++i) words.push_back(word(reply,3+2*i));
            const auto lx=p.decode(words);
            const auto decoded=reading(get("decoded_lx"),"decoded_lx");
            const auto tool=reading(get("tool_lx"),"tool_lx");
            // decoded_lx 填复算原值。工具显示允许按记录的小数位四舍五入。
            const double epsilon=1e-6+std::abs(lx)*1e-12;
            require(std::abs(lx-decoded)<=epsilon,"decoded_lx 与原始字复算结果不同");
            const auto& shown=get("tool_lx");
            const auto point=shown.find('.');
            const auto digits=point==std::string::npos?size_t(0):shown.size()-point-1;
            const auto rounding=shown.find_first_of("eE")==std::string::npos?
                0.5*std::pow(10.0,-double(digits)):0.0;
            require(std::abs(lx-tool)<=rounding+epsilon,"tool_lx 与原始字复算结果不同");
            levels.at(level).push_back(lx);
            if(report) (*report)["rows"].push_back({{"utc_ms",utc},{"level",get("level")},
                {"raw",words},{"tool_lx",tool},{"decoded_lx",decoded},{"computed_lx",lx},
                {"tool_difference_lx",lx-tool}});
        } catch(const std::exception& e) {
            throw std::invalid_argument("sample_log 第 "+std::to_string(row)+" 行 "+e.what());
        }
    }
    require(file.eof() && !file.bad(),"sample_log 读取失败");
    const char* names[]={"dark","normal","bright"};
    double previous=-1;
    for(size_t i=0;i<levels.size();++i) {
        auto& values=levels[i];
        require(!values.empty(),std::string("缺少光照档位 ")+names[i]);
        std::sort(values.begin(),values.end());
        const double median=(values[values.size()/2]+values[(values.size()-1)/2])/2;
        require(median>previous,"三档复算照度中位数应依次增加");
        previous=median;
        p.sampleCounts[names[i]]=values.size();
        if(report) (*report)["median_lx"][names[i]]=median;
    }
}

Protocol parseProtocol(const std::string& path,Json* report) {
    Protocol p;
    p.file=path;
    p.digest=fileHash(path);
    auto j=readJson(path);
    require(j.contains("verified") && j.at("verified").is_boolean() &&
            (report!=nullptr || j.at("verified")==true),"verified");
    require(str(j,"model")=="B-RS-L30","model");
    p.source=str(j,"source_revision");
    require(p.source.find_first_not_of(" \r\n\t")!=std::string::npos,"source_revision");
    fs::path sample=str(j,"sample_log");
    if(sample.is_relative()) {
        auto parent=fs::path(path).parent_path();
        auto sibling=parent/sample;
        if(fs::is_regular_file(sibling)) sample=sibling;
        else if(parent.filename()=="config" && sample=="config/light-samples.log")
            sample=parent.parent_path()/sample;
    }
    require(fs::is_regular_file(sample),"sample_log");
    p.samples=sample.string();
    p.samplesDigest=fileHash(sample);
    if(j.contains("sample_log_sha256"))
        require(j.at("sample_log_sha256")==p.samplesDigest,"sample_log_sha256 不符");
    p.baud=number(j,"baud",1200,115200);
    require(supportedRtuBaud(p.baud),"baud");
    std::string parity=str(j,"parity");
    require(parity=="N" || parity=="O" || parity=="E","parity");
    p.parity=parity.front();
    number(j,"data_bits",8,8);
    p.stop=number(j,"stop_bits",1,2);
    p.slave=number(j,"slave_id",1,247);
    p.fc=number(j,"read_fc",3,4);
    p.count=number(j,"count",1,2);
    p.address=number(j,"address_zero_based",0,65536-p.count);
    p.encoding=str(j,"encoding");
    p.order=str(j,"word_order");
    if(p.count==1) {
        require(p.encoding=="uint16" || p.encoding=="int16","encoding (uint16 / int16)");
        require(p.order=="AB","word_order (AB)");
    } else {
        require(p.encoding=="uint32" || p.encoding=="int32" || p.encoding=="float32",
                "encoding (uint32 / int32 / float32)");
        require(p.order=="ABCD" || p.order=="CDAB","word_order (ABCD / CDAB)");
    }
    p.scale=finiteValue(j,"scale_lx");
    require(p.scale!=0,"scale_lx");
    p.offset=finiteValue(j,"offset_lx");
    require(j.contains("invalid_codes") && j.at("invalid_codes").is_array(),"invalid_codes");
    for(const auto& code:j.at("invalid_codes")) {
        require(code.is_number_integer() && code>=0 &&
                code<=(p.count==1?0xffffu:0xffffffffu),"invalid_codes");
        p.invalid.push_back(code.get<uint32_t>());
    }
    require(j.contains("range_lx"),"range_lx");
    const auto& range=j.at("range_lx");
    require(range.is_array() && range.size()==2 && range[0].is_number() &&
            range[1].is_number(),"range_lx");
    p.rangeMin=range[0].get<double>();
    p.rangeMax=range[1].get<double>();
    require(p.rangeMin>=0 && p.rangeMin<p.rangeMax &&
            p.rangeMax<=std::numeric_limits<uint32_t>::max()/100.0,"range_lx");
    evaluateLog(p,report);
    p.requireUnchanged();
    if(report) report->update({{"verified",j.at("verified")},{"source_revision",p.source},
        {"sample_counts",p.sampleCounts},{"protocol_sha256",p.digest},
        {"sample_log_sha256",p.samplesDigest}});
    return p;
}
} // namespace

void Protocol::load(const std::string& path) {
    *this=parseProtocol(path,nullptr);
}
Json lightEvidence(const std::string& path) {
    Json result=Json::object();
    parseProtocol(path,&result);
    return result;
}
void Protocol::requireUnchanged() const {
    if(fileHash(file)!=digest) throw std::runtime_error("LIGHT_PROTOCOL_CHANGED");
    if(fileHash(samples)!=samplesDigest) throw std::runtime_error("LIGHT_EVIDENCE_CHANGED");
}
double Protocol::decode(const std::vector<uint16_t>& w) const {
    if(w.size()!=size_t(count)) throw std::runtime_error("RTU_SHORT_REPLY");
    uint32_t bits=w.at(0);
    if (count==2) {
        unsigned first=order=="ABCD"?0:1;
        bits=(uint32_t(w.at(first))<<16)|w.at(1-first);
    }
    if (std::find(invalid.begin(),invalid.end(),bits)!=invalid.end())
        throw std::runtime_error("LIGHT_INVALID_CODE");
    double value=bits;
    if (encoding=="int16" && bits>=0x8000u) value-=65536.0;
    if (encoding=="int32" && bits>=0x80000000u) value-=4294967296.0;
    if (encoding=="float32") {
        float x=0;
        static_assert(sizeof x==sizeof bits && std::numeric_limits<float>::is_iec559);
        std::memcpy(&x,&bits,sizeof x);
        value=x;
    }
    const double lx=value*scale+offset;
    if (!std::isfinite(lx) || lx<rangeMin || lx>rangeMax)
        throw std::runtime_error("LIGHT_SENSOR_RANGE");
    return lx;
}
} // namespace iv::device
