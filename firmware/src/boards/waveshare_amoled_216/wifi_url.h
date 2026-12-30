#pragma once
// What voice_net.cpp shares with wifi_source.cpp.
class NetworkClient;

const char*    wifi_source_url(void);      // the usage URL, key included: never print it. Constant after setup()
bool           wifi_source_online(void);
NetworkClient* wifi_client_for(const char* url);   // TLS for https://; nullptr for anything but http(s). The caller's
