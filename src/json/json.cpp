#include "json/json.h"
#include "json/detail/value.h"
#include <iomanip>

namespace feather::json_detail {
void escape(std::ostream& out, const string& value) {
    out.put('"');
    size_t start = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        // Pass long runs of ordinary UTF-8 bytes to the stream in one write.
        if (i > start) out.write(value.data() + start, static_cast<std::streamsize>(i - start));
        switch (c) {
        case '"':  out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:   out << "\\u" << std::hex << std::setw(4) << std::setfill('0') << (int)c << std::dec;
        }
        start = i + 1;
    }
    if (start < value.size())
        out.write(value.data() + start, static_cast<std::streamsize>(value.size() - start));
    out.put('"');
}

void writeJson(std::ostream& out,const Json& value,int indent=0) {
    if(std::holds_alternative<std::nullptr_t>(value.value)){out<<"null";return;}
    if(auto boolean=std::get_if<bool>(&value.value)){out<<(*boolean?"true":"false");return;}
    if(auto number=std::get_if<JsonNumber>(&value.value)){out<<number->token;return;}
    if(auto text=std::get_if<string>(&value.value)){escape(out,*text);return;}
    if(auto array=value.array()){out<<'[';for(size_t i=0;i<array->size();++i){if(i)out<<',';out<<'\n'<<string((size_t)indent+2,' ');writeJson(out,(*array)[i],indent+2);}if(!array->empty())out<<'\n'<<string((size_t)indent,' ');out<<']';return;}
    auto object=value.object();out<<'{';size_t index=0;for(const auto& entry:*object){if(index++)out<<',';out<<'\n'<<string((size_t)indent+2,' ');escape(out,entry.first);out<<": ";writeJson(out,entry.second,indent+2);}if(object&&!object->empty())out<<'\n'<<string((size_t)indent,' ');out<<'}';
}
string jsonText(const Json& value){std::ostringstream out;writeJson(out,value);return out.str();}

}

using namespace feather::json_detail;
namespace {
void appendNormalizedString(const string& value,size_t& position,string& result) {
    result+='"';++position;
    auto appendCodePoint=[&](unsigned code){
        if(code=='"'){result+="\\\"";return;}if(code=='\\'){result+="\\\\";return;}
        if(code<0x20){char escaped[7]{};snprintf(escaped,sizeof(escaped),"\\u%04X",code);result+=escaped;return;}
        wstring wide;if(code<=0xFFFF)wide+=(wchar_t)code;else{code-=0x10000;wide+=(wchar_t)(0xD800+(code>>10));wide+=(wchar_t)(0xDC00+(code&0x3FF));}result+=toUtf8(wide);
    };
    auto hex=[](char c)->unsigned{return c>='0'&&c<='9'?(unsigned)(c-'0'):c>='a'&&c<='f'?(unsigned)(c-'a'+10):(unsigned)(c-'A'+10);};
    while(position<value.size()){
        char c=value[position++];if(c=='"'){result+='"';break;}if(c!='\\'){result+=c;continue;}
        char escaped=value[position++];if(escaped=='u'){
            unsigned code=0;for(int i=0;i<4;++i)code=(code<<4)+hex(value[position++]);
            if(code>=0xD800&&code<=0xDBFF){position+=2;unsigned low=0;for(int i=0;i<4;++i)low=(low<<4)+hex(value[position++]);code=0x10000+((code-0xD800)<<10)+(low-0xDC00);}
            appendCodePoint(code);
        }else if(escaped=='/'){result+='/';}
        else{result+='\\';result+=escaped;}
    }
}

// Input is already validated. Preserve key order, duplicate keys and exact
// numeric spelling, which cannot all be recovered from a materialized object.
string formatValidated(const string& value, bool compact, bool windowsLines) {
    string output;
    output.reserve(std::min(value.size(), JsonExpandedByteLimit));
    size_t indent=0;
    auto newline=[&](){
        if(compact)return;
        if(windowsLines)output+='\r';
        output+='\n';
        output.append(indent*2,' ');
    };
    for(size_t position=0;position<value.size();) {
        char c=value[position++];
        if(c=='"'){--position;appendNormalizedString(value,position,output);}
        else if(c=='{'||c=='['){size_t next=position;while(next<value.size()&&std::isspace((unsigned char)value[next]))++next;char close=c=='{'?'}':']';if(next<value.size()&&value[next]==close){output+=c;output+=close;position=next+1;}else{output+=c;++indent;newline();}}
        else if(c=='}'||c==']'){--indent;newline();output+=c;}
        else if(c==','){output+=c;newline();}
        else if(c==':'){output+=c;if(!compact)output+=' ';}
        else if(!std::isspace((unsigned char)c))output+=c;
        if(output.size()>JsonExpandedByteLimit)return {};
    }
    return output;
}
}

wstring formatJsonForEditor(const string& value, bool compact, string& formatted, size_t* errorOffset) {
    if(auto error=jsonValidationMessage(value,true,errorOffset);!error.empty())return error;
    formatted=formatValidated(value,compact,true);
    if(formatted.empty())return L"格式化后的 JSON 超过 8 MB，已保留原文。";
    return {};
}

string prettyJson(const string& value, bool compact) {
    if(!isValidJson(value))return value;
    auto output=formatValidated(value,compact,false);
    if(output.empty())return value;
    return output;
}

bool isValidJson(const string& value) {
    return Parser(value).validate();
}

wstring jsonValidationMessage(const string& value,bool includeColumn,size_t* errorOffset) {
    Parser parser(value);if(parser.validate())return {};
    size_t position=std::min(parser.errorPosition(),value.size()),line=1,lineStart=0;
    while(position<value.size()&&position>0&&((unsigned char)value[position]&0xC0)==0x80)--position;
    if(errorOffset)*errorOffset=position;
    for(size_t i=0;i<position;++i){
        if(value[i]=='\r'||(value[i]=='\n'&&(i==0||value[i-1]!='\r')))++line;
        if(value[i]=='\r'||value[i]=='\n')lineStart=i+1;
    }
    size_t column=1;
    for(size_t i=lineStart;i<position;++i)if(((unsigned char)value[i]&0xC0)!=0x80)++column;
    if(includeColumn)return L"JSON 格式不正确：第 "+std::to_wstring(line)+L" 行，第 "+std::to_wstring(column)+L" 个字符附近。";
    return L"JSON 格式不正确：第 "+std::to_wstring(line)+L" 行附近。";
}
