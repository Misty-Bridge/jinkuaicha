#pragma once
#include <string_view>

namespace jkc {
// A canonical HTTPS DNS origin, without userinfo, path, port, wildcards or
// encoded separators. Browser Origin values use lowercase ASCII DNS names.
inline bool https_origin(std::string_view origin) noexcept {
    if (!origin.starts_with("https://")) return false;
    auto host=origin.substr(8);
    if (host.size()>253 || host.find('.')==host.npos) return false;
    auto letter=[](char c){return c>='a' && c<='z';};
    for (;;) {
        const auto dot=host.find('.');
        const auto label=host.substr(0,dot);
        if (label.empty() || label.size()>63 || label.front()=='-' || label.back()=='-') return false;
        for (const char c:label) if (!letter(c) && !(c>='0' && c<='9') && c!='-') return false;
        if (dot==host.npos) return letter(label.front());
        host.remove_prefix(dot+1);
    }
}
} // namespace jkc
