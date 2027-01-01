# Direct account gateway

Build in this directory with a C++20 compiler, nlohmann-json, zlib and
cpp-httplib. Use the same feature definitions as your httplib library.

    g++ -std=c++20 -Os -fstack-protector-strong -fPIE -pie -D_FORTIFY_SOURCE=2 -DCPPHTTPLIB_ZLIB_SUPPORT -Wl,-z,relro,-z,now,--allow-shlib-undefined edge.cpp -lcpp-httplib -lz -pthread -s -o jkc-account-edge

Install the executable at the ExecStart path in the sample systemd unit.
Install its shared libraries from a compatible build. The gateway listens
on loopback port 18195 and requires an accounts service on loopback port
18193. It has no database access. Start the service before including
location.conf in the API domain's HTTPS server block. Retain existing
locations, validate the configuration and reload Nginx.

This endpoint is restricted to the two HTTPS site origins in edge.cpp.
Use the matching [classic adapter](../classic/README.md). Cookies are
host-only, Secure, HttpOnly and separated by site. Preserve Origin and
the session binding header. Disable request logging and caching. Keep
the same backend for both routes. To retire the endpoint first restore
same-origin access and drain direct sessions, then remove the location
and stop the unit. Do not redirect credential-bearing requests.
