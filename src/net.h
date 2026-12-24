#pragma once
#include <string>
// HTTPS GET via libcurl loaded with dlopen (no link-time dependency; falls back to curl(1))
bool httpGet(const std::string& url, const std::string& token, std::string& body, long& code, long& latencyMs, std::string& err);
std::string urlEncode(const std::string& s);
void netShutdown();