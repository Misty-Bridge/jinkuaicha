#pragma once
#include "model.hpp"
#include <algorithm>
#include <iomanip>
#include <sys/wait.h>

#include <chrono>
#include <cmath>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <nlohmann/json.hpp>
#include <openssl/sha.h>
#include <set>
#include <source_location>
#include <sstream>
#include <sys/file.h>
#include <sys/resource.h>
#include <unistd.h>
using namespace std;
using namespace chrono;
using J = nlohmann::json;
namespace fs = filesystem;
using F = vector<string>;
using ml08::V;
using I = int64_t;
void check(bool v, source_location where = source_location::current()) {
  if (!v) {
    cerr << "rejected line " << where.line() << '\n';
    throw runtime_error("invalid");
  }
}
I ms() {
  return duration_cast<milliseconds>(system_clock::now().time_since_epoch())
      .count();
}
string bj(I at) {
  time_t t = at / 1000 + 28800;
  char s[24];
  strftime(s, sizeof(s), "%Y%m%d%H%M%S", gmtime(&t));
  return s;
}
I utc(string s) {
  check(s.size() == 20 && s.back() == 'Z');
  tm x{};
  istringstream in(s);
  in >> get_time(&x, "%Y-%m-%dT%H:%M:%SZ");
  check(!in.fail());
  auto t = timegm(&x);
  char buf[24];
  strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", gmtime(&t));
  check(s == buf);
  return t * 1000;
}
string hash256(string_view s) {
  unsigned char d[32];
  SHA256(reinterpret_cast<const unsigned char *>(s.data()), s.size(), d);
  ostringstream o;
  for (auto c : d)
    o << hex << setw(2) << setfill('0') << int(c);
  return o.str();
}
string readFile(fs::path file) {
  check(fs::is_regular_file(file) && fs::file_size(file) <= 64000000);
  ifstream in(file, ios::binary);
  check(in.good());
  return {istreambuf_iterator<char>(in), {}};
}
void put(fs::path p, J value) {
  check(!exists(p));
  auto tmp = p.string() + ".tmp";
  ofstream file(tmp);
  file << value.dump();
  file.close();
  check(file.good());
  fs::rename(tmp, p);
}
I seq(fs::path dir) {
  fs::create_directories(dir);
  I last = 0;
  for (auto &e : fs::directory_iterator(dir))
    if (e.path().extension() == ".json") {
      auto n = e.path().stem().string();
      check(n.size() == 13 && n.find_first_not_of("0123456789") == n.npos);
      last = max<I>(last, stoll(n));
    }
  return max(last + 1, ms());
}
