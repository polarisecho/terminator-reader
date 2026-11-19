#pragma once
#include <stddef.h>

class WebServer;
class String;
size_t local_portal_body_limit(const String& uri);
void register_local_portal_routes(WebServer& server);
