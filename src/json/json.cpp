#include "json/json.h"
#include "json/detail/value.h"
#include "json/detail/writer.h"

namespace feather::json_detail {
void escape(JsonWriter& out, const string& value) {
    out << '"';
    size_t start = 0;
    for (size_t i = 0; i < value.size(); ++i) {
        const auto c = static_cast<unsigned char>(value[i]);
        if (c >= 0x20 && c != '"' && c != '\\') continue;
        // Pass long runs of ordinary UTF-8 bytes to the stream in one write.
        if (i > start) out << std::string_view(value.data() + start, i - start);
        switch (c) {
        case '"':  out << "\\\""; break;
        case '\\': out << "\\\\"; break;
        case '\b': out << "\\b"; break;
        case '\f': out << "\\f"; break;
        case '\n': out << "\\n"; break;
        case '\r': out << "\\r"; break;
        case '\t': out << "\\t"; break;
        default:   out << "\\u00" << "0123456789abcdef"[c >> 4] << "0123456789abcdef"[c & 15];
        }
        start = i + 1;
    }
    if (start < value.size()) out << std::string_view(value).substr(start);
    out << '"';
}

void writeJson(JsonWriter& out,const Json& value,int indent=0) {
    if(std::holds_alternative<std::nullptr_t>(value.value)){out<<"null";return;}
    if(auto boolean=std::get_if<bool>(&value.value)){out<<(*boolean?"true":"false");return;}
    if(auto number=std::get_if<JsonNumber>(&value.value)){out<<number->token;return;}
    if(auto text=std::get_if<string>(&value.value)){escape(out,*text);return;}
    if(auto array=value.array()){out<<'[';for(size_t i=0;i<array->size();++i){if(i)out<<',';out<<'\n'<<string((size_t)indent+2,' ');writeJson(out,(*array)[i],indent+2);}if(!array->empty())out<<'\n'<<string((size_t)indent,' ');out<<']';return;}
    auto object=value.object();out<<'{';size_t index=0;for(const auto& entry:*object){if(index++)out<<',';out<<'\n'<<string((size_t)indent+2,' ');escape(out,entry.first);out<<": ";writeJson(out,entry.second,indent+2);}if(object&&!object->empty())out<<'\n'<<string((size_t)indent,' ');out<<'}';
}
string jsonText(const Json& value) {
    string text;
    JsonString out(text);
    writeJson(out, value);
    return text;
}

}

using namespace feather::json_detail;
namespace {
// The parser has validated the escape and any surrogate pair. Encode straight
// into the output, without converting each character through a UTF-16 string.
void appendCodePoint(string& result, unsigned code) {
    auto continuation = [&](unsigned part) { result += static_cast<char>(0x80 | (part & 0x3F)); };
    if (code < 0x20) {
        result += "\\u00";
        result += "0123456789ABCDEF"[code >> 4];
        result += "0123456789ABCDEF"[code & 15];
    } else if (code < 0x80) {
        if (code == '"' || code == '\\') result += '\\';
        result += static_cast<char>(code);
    } else if (code < 0x800) {
        result += static_cast<char>(0xC0 | (code >> 6));
        continuation(code);
    } else if (code < 0x10000) {
        result += static_cast<char>(0xE0 | (code >> 12));
        continuation(code >> 6);
        continuation(code);
    } else {
        result += static_cast<char>(0xF0 | (code >> 18));
        continuation(code >> 12);
        continuation(code >> 6);
        continuation(code);
    }
}

void appendNormalizedString(const string& value, size_t& position, string& result) {
    auto codeUnit = [&] {
        unsigned code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = value[position++];
            const unsigned digit = c <= '9' ? c - '0' : c <= 'F' ? c - 'A' + 10 : c - 'a' + 10;
            code = (code << 4) + digit;
        }
        return code;
    };
    // Copy through ordinary escapes, including escaped quotes, in one span.
    size_t start = position++;
    while (position < value.size()) {
        const char c = value[position++];
        if (c == '"') break;
        if (c != '\\') continue;
        const char escaped = value[position++];
        if (escaped != 'u' && escaped != '/') continue;
        result.append(value.data() + start, position - start - 2);
        if (escaped == 'u') {
            unsigned code = codeUnit();
            if (code >= 0xD800 && code <= 0xDBFF) {
                position += 2;
                code = 0x10000 + ((code - 0xD800) << 10) + (codeUnit() - 0xDC00);
            }
            appendCodePoint(result, code);
        } else result += '/';
        start = position;
    }
    result.append(value.data() + start, position - start);
}

// Input is already validated. Preserve key order, duplicate keys and exact
// numeric spelling, which cannot all be recovered from a materialized object.
string formatValidated(const string& value, bool compact, bool windowsLines,
                       const Parser::Layout* response = nullptr) {
    string output;
    size_t limit = JsonExpandedByteLimit;
    if (response) {
        // Existing responses count LF bytes toward the limit, unlike the editor.
        const auto whitespace = response->spaces + response->newlines;
        if (whitespace > limit) return {};
        const auto estimate = response->tokenBytes + whitespace;
        if (estimate > limit && value.find('\\') == string::npos) return {};
        output.reserve(std::min(limit, estimate) + response->newlines);
        limit += response->newlines;
    } else output.reserve(std::min(value.size(), limit));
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
        else if(c>' ')output+=c;
        if(output.size()>limit)return {};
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

string formatJsonResponse(const string& value) {
    Parser::Layout layout;
    if (Parser(value).validate(&layout)) {
        auto formatted = formatValidated(value, false, true, &layout);
        if (!formatted.empty()) return formatted;
    }
    // Invalid or oversized JSON still gets Windows line endings.
    string output;
    size_t start = 0;
    for (size_t pos = value.find('\n'); pos != string::npos; pos = value.find('\n', pos + 1)) {
        if (pos && value[pos - 1] == '\r') continue;
        output.append(value.data() + start, pos - start);
        output += "\r\n";
        start = pos + 1;
    }
    output.append(value.data() + start, value.size() - start);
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
