#include <esp_now.h>
#include <WiFi.h>
#include <esp_idf_version.h>

uint8_t mac_placa_custom[] = {0x90, 0xE5, 0xB1, 0xB8, 0x41, 0xF4};

volatile bool slaveConnected = false;
volatile bool hasSendStatus = false;
volatile bool statusChanged = false;

SemaphoreHandle_t serialMutex = NULL;

unsigned long lastEspNowTxMs = 0;
unsigned long lastStatusReportMs = 0;
bool initialProbePending = true;
const unsigned long PROBE_INTERVAL_MS = 2000;

void serialSendBytes(const uint8_t *data, size_t len) {
  if (serialMutex != NULL) {
    xSemaphoreTake(serialMutex, portMAX_DELAY);
  }
  Serial.write(data, len);
  if (serialMutex != NULL) {
    xSemaphoreGive(serialMutex);
  }
}

void reportSlaveStatus(bool connected) {
  const char *msg = connected ? "[SLAVE:CONNECTED]\n" : "[SLAVE:DISCONNECTED]\n";
  serialSendBytes((const uint8_t *)msg, strlen(msg));
}

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
void OnDataSent(const wifi_tx_info_t *tx_info, esp_now_send_status_t status) {
#else
void OnDataSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
#endif
  bool ok = (status == ESP_NOW_SEND_SUCCESS);
  if (!hasSendStatus || ok != slaveConnected) {
    statusChanged = true;
  }
  slaveConnected = ok;
  hasSendStatus = true;
}

void OnDataRecv(const esp_now_recv_info_t *info, const uint8_t *incomingData, int len) {
  serialSendBytes(incomingData, (size_t)len);
}

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(50);
  serialMutex = xSemaphoreCreateMutex();
  WiFi.mode(WIFI_STA);

  if (esp_now_init() != ESP_OK) {
    Serial.println("Error iniciando ESP-NOW");
    return;
  }

  esp_now_register_send_cb(OnDataSent);
  esp_now_register_recv_cb(OnDataRecv);

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, mac_placa_custom, 6);
  peerInfo.channel = 0;  
  peerInfo.encrypt = false;
  
  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("Error al agregar el dispositivo receptor");
    return;
  }
}

void loop() {
  if (Serial.available()) {
    String comando = Serial.readStringUntil('\n');
    comando.trim();
    if (comando.length() > 0) {
      comando += "\n"; 
      esp_now_send(mac_placa_custom, (uint8_t *)comando.c_str(), comando.length());
      lastEspNowTxMs = millis();
      initialProbePending = false;
    }
  }

  unsigned long now = millis();

  if (statusChanged && hasSendStatus) {
    statusChanged = false;
    lastStatusReportMs = now;
    reportSlaveStatus(slaveConnected);
  }

  if (initialProbePending || (now - lastEspNowTxMs >= PROBE_INTERVAL_MS)) {
    initialProbePending = false;
    lastEspNowTxMs = now;
    const uint8_t ping = '\n';
    esp_now_send(mac_placa_custom, &ping, 1);
  }

  if (hasSendStatus && (now - lastStatusReportMs >= PROBE_INTERVAL_MS)) {
    lastStatusReportMs = now;
    reportSlaveStatus(slaveConnected);
  }
}
