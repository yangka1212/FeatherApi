#include "platform/identity.h"
#include "platform/windows.h"
#include <objbase.h>

using std::string;

string newId() {
    GUID guid{};
    CoCreateGuid(&guid);
    string text;
    text.reserve(32);
    auto appendHex = [&](unsigned long value, int digits) {
        while (digits) text += "0123456789abcdef"[(value >> (4 * --digits)) & 15];
    };
    appendHex(guid.Data1, 8);
    appendHex(guid.Data2, 4);
    appendHex(guid.Data3, 4);
    for (auto byte : guid.Data4) appendHex(byte, 2);
    return text;
}
