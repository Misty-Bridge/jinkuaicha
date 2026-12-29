#include "jkc/http.hpp"

namespace jkc {
void send_json(httplib::Response& response, const Json& body, int status) {
    response.status = status;
    response.set_content(body.dump(), "application/json; charset=utf-8");
}
void send_error(httplib::Response& response, int status, std::string_view message) {
    send_json(response, {{"code", status}, {"message", message}, {"detail", message}}, status);
}
} // namespace jkc
