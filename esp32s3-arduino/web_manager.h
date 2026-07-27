#ifndef WEB_MANAGER_H
#define WEB_MANAGER_H

#include <Arduino.h>
#include <WebServer.h>

enum ConnState {
  STATE_IDLE,
  STATE_SCANNING,
  STATE_CONNECTING,
  STATE_CONNECTED,
  STATE_DISCONNECTED
};

const unsigned long RELAY_TIMEOUT = 57000;

extern WebServer server;
extern ConnState connState;

// BMS 电池数据
extern bool bmsDataValid;
extern float bmsCellMax;
extern float bmsCellMin;
extern float bmsCellAvg;
extern float bmsCellDelta;
extern float bmsTotalVoltage;
extern uint8_t bmsSoc;
extern float bmsTemp1;
extern float bmsTemp2;
extern float bmsMosTemp;
extern float bmsCapNominal;
extern String bmsDevicePwd;
extern String bmsSetupPwd;
extern int bmsRssi;
extern int relayRssi;

void setupWebServer();
void handleCaptivePortal();
void handleRoot();
void handleStatus();
void handleConnect();
void handleDisconnect();
void handleRelayStatus();
void handleRelayOn();
void handleRelayOff();
void handleRelayName();
void handleWhitelistToggle();
void handleWhitelistAutoLearn();
void handleWhitelistAdd();
void handleWhitelistRemove();
void handleWhitelistAddCurrent();
void handleApStatus();
void handleApConfig();
void handleBmsSwitch();
void handleBmsRequestDeviceInfo();
void handleAutoBalance();
void handleAutoBalanceVolt();
void requestDeviceInfo();

#endif
