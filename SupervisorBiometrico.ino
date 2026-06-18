// Farmacia Biometrica - Marco 3 (Oficina de Integracao 1, UTFPR - Equipe 9)
//
// O projeto todo roda num unico ESP32 (largamos a ideia de mestre/escravo e o
// RS-485). A ideia e simples: a pessoa encosta o dedo no leitor, o ESP32 procura
// aquela digital no banco, descobre quantas pilulas a receita pede em cada
// compartimento e gira os discos para soltar. Tudo aparece numa pagina web
// (servida pelo proprio ESP32) e tambem num OLED.
//
// Bibliotecas:
//   Adafruit Fingerprint Sensor Library
//   Adafruit GFX Library
//   Adafruit SSD1306
//   ESPAsyncWebServer (org. ESP32Async)
//   AsyncTCP (org. ESP32Async)
//   ArduinoJson (v7)

#include <WiFi.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include <Adafruit_Fingerprint.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Wire.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include "webpage.h"

// Rede. Em modo AP o ESP32 cria a propria rede WiFi; em modo STA ele entra numa
// rede existente. Deixei em AP para nao depender de roteador na hora da demo.
const bool USE_AP_MODE = true;
const char* AP_SSID = "SupervisorBio";
const char* AP_PASS = "biometria123";
const char* WIFI_SSID = "SUA_REDE_WIFI";
const char* WIFI_PASS = "SUA_SENHA_WIFI";

// Sensor biometrico AS608, ligado na UART2 do ESP32.
#define FINGER_RX 16          // RX do ESP32 vai no TX do AS608
#define FINGER_TX 17          // TX do ESP32 vai no RX do AS608
#define FINGER_BAUD 57600

// Display OLED. Usa o I2C padrao do ESP32 (SDA 21, SCL 22).
#define SCREEN_W 128
#define SCREEN_H 64
#define OLED_ADDR 0x3C
#define OLED_RESET -1

// Motores de passo 28BYJ-48, um por compartimento. Cada motor usa 4 pinos
// ligados nas entradas IN1..IN4 do seu driver ULN2003.
const int MOTOR_PINS[2][4] = {
  {32, 33, 25, 26},   // Motor 1 (compartimento 1): IN1, IN2, IN3, IN4
  {18, 19, 23,  4}    // Motor 2 (compartimento 2): IN1, IN2, IN3, IN4
};

// Quantos meios-passos giram o disco uma volta inteira (= 1 pilula). O catalogo
// do 28BYJ-48 da por volta do eixo, mas isso varia de motor para motor, entao o
// numero certo e o que voce achar testando com o botao "Girar disco" no site.
const long STEPS_PER_PILL = 4096;
const unsigned int STEP_DELAY_US = 1200;   // tempo entre cada meio-passo; menor = mais rapido

// Sequencia de meio-passo do 28BYJ-48 (ordem IN1, IN2, IN3, IN4).
const uint8_t HALFSTEP[8][4] = {
  {1,0,0,0},
  {1,1,0,0},
  {0,1,0,0},
  {0,1,1,0},
  {0,0,1,0},
  {0,0,1,1},
  {0,0,0,1},
  {1,0,0,1}
};

// Arquivos no LittleFS e tempo maximo esperando o dedo.
#define DB_FILE     "/db.json"
#define OLD_FILE    "/names.json"
#define CAP_TIMEOUT 12000

HardwareSerial fingerSerial(2);
Adafruit_Fingerprint finger(&fingerSerial);
Adafruit_SSD1306 display(SCREEN_W, SCREEN_H, &Wire, OLED_RESET);
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");

// Banco de prescricoes em memoria: cada id guarda nome e quantas pilulas por
// compartimento. Ex.: { "1": { "name": "Joao", "c1": 2, "c2": 1 } }.
JsonDocument db;
uint16_t sensorCapacity = 127;
bool hasOLED = false;

// O loop nao pode travar dentro do callback do WebSocket, entao quando chega um
// comando a gente so anota o que fazer aqui e executa no loop().
enum Action { ACT_NONE, ACT_ENROLL, ACT_IDENTIFY, ACT_DELETE, ACT_CLEAR, ACT_JOG, ACT_DISPENSE_ID };
volatile Action pendingAction = ACT_NONE;
int    pendingId = 0;
int    pendingC1 = 0, pendingC2 = 0;
int    pendingMotor = 0;
String pendingName = "";
bool   busy = false;

// Declaro estas aqui porque sao usadas antes de serem definidas la embaixo.
bool waitFinger(bool present);
void rotateDisc(int m, long steps);
void dispenseCompartment(int comp, int count);
void dispenseForId(int id, bool fromFinger, uint16_t confidence);

// Escreve ate tres linhas no OLED. Se nao tiver display, simplesmente ignora.
void oled(const String& l1, const String& l2 = "", const String& l3 = "") {
  if (!hasOLED) return;
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);  display.println(l1);
  if (l2.length()) { display.setCursor(0, 22); display.println(l2); }
  if (l3.length()) { display.setCursor(0, 40); display.println(l3); }
  display.display();
}

// Carrega o banco do arquivo. 
void loadDB() {
  if (LittleFS.exists(DB_FILE)) {
    File f = LittleFS.open(DB_FILE, "r");
    if (f) { deserializeJson(db, f); f.close(); }
  } else if (LittleFS.exists(OLD_FILE)) {
    JsonDocument old;
    File f = LittleFS.open(OLD_FILE, "r");
    if (f) { deserializeJson(old, f); f.close(); }
    for (JsonPair kv : old.as<JsonObject>()) {
      JsonObject o = db[kv.key().c_str()].to<JsonObject>();
      o["name"] = kv.value().as<const char*>();
      o["c1"] = 1; o["c2"] = 0;
    }
  }
  if (db.isNull()) db.to<JsonObject>();
}

void saveDB() {
  File f = LittleFS.open(DB_FILE, "w");
  if (f) { serializeJson(db, f); f.close(); }
}

// Atalhos para ler os campos de um id sem ficar repetindo a indexacao do JSON.
bool hasRec(int id)      { return db[String(id)].is<JsonObject>(); }
String nameOf(int id)    { const char* n = db[String(id)]["name"]; return n ? String(n) : String(""); }
int c1Of(int id)         { return db[String(id)]["c1"] | 0; }
int c2Of(int id)         { return db[String(id)]["c2"] | 0; }

// Daqui para baixo: tudo que manda mensagem para o site pelo WebSocket.

void wsSend(const JsonDocument& doc) {
  String out; serializeJson(doc, out); ws.textAll(out);
}

// Mensagem de status (a tarja la em cima do site) e a mesma frase no OLED.
void pushStatus(const char* state, const String& msg) {
  JsonDocument d; d["type"] = "status"; d["state"] = state; d["msg"] = msg;
  wsSend(d);
  oled("FARMACIA BIO", msg);
}

// Avisa o site para travar/destravar os botoes enquanto algo esta rodando.
void pushBusy(bool b) {
  JsonDocument d; d["type"] = "busy"; d["busy"] = b; wsSend(d);
}

// Manda a lista de prescricoes e quantas digitais estao gravadas no sensor.
void pushList() {
  finger.getTemplateCount();
  JsonDocument d;
  d["type"] = "list";
  d["count"] = finger.templateCount;
  d["capacity"] = sensorCapacity;
  JsonArray arr = d["items"].to<JsonArray>();
  for (JsonPair kv : db.as<JsonObject>()) {
    JsonObject o = arr.add<JsonObject>();
    o["id"]   = atoi(kv.key().c_str());
    o["name"] = kv.value()["name"].as<const char*>();
    o["c1"]   = kv.value()["c1"] | 0;
    o["c2"]   = kv.value()["c2"] | 0;
  }
  wsSend(d);
}

// Atualiza o registro de dispensacao no site (cada pilula, e o resumo final).
void pushDispense(const char* state, int comp, int pill, int total) {
  JsonDocument d;
  d["type"] = "dispense"; d["state"] = state;
  d["comp"] = comp; d["pill"] = pill; d["total"] = total;
  wsSend(d);
}

// Liga as 4 bobinas do motor conforme a fase atual da sequencia.
void motorWrite(int m, int phase) {
  for (int k = 0; k < 4; k++) digitalWrite(MOTOR_PINS[m][k], HALFSTEP[phase][k]);
}

// Desliga todas as bobinas. Importante chamar no fim para o motor nao ficar
// segurando corrente parado (esquenta a toa).
void motorOff(int m) {
  for (int k = 0; k < 4; k++) digitalWrite(MOTOR_PINS[m][k], LOW);
}

// Gira o motor 'm' por 'steps' meios-passos no sentido anti-horario. O sentido
// vem de andar para tras na sequencia de fases: somar 7 (mod 8) e o mesmo que
// recuar um passo. Para girar horario, era +1; trocamos para +7.
void rotateDisc(int m, long steps) {
  static int phase[2] = {0, 0};   // guarda a fase de cada motor entre chamadas
  for (long i = 0; i < steps; i++) {
    phase[m] = (phase[m] + 7) & 7;
    motorWrite(m, phase[m]);
    delayMicroseconds(STEP_DELAY_US);
    // De vez em quando da uma folga para o WiFi/WebSocket respirarem.
    if ((i & 127) == 0) delay(1);
  }
  motorOff(m);
}

// Dispensa 'count' pilulas do compartimento 'comp', girando uma volta por pilula.
void dispenseCompartment(int comp, int count) {
  int m = comp - 1;
  for (int p = 1; p <= count; p++) {
    pushStatus("busy", "Dispensando comp." + String(comp) + " (" + String(p) + "/" + String(count) + ")");
    pushDispense("start", comp, p, count);

    rotateDisc(m, STEPS_PER_PILL);

    String prog = "Comp." + String(comp) + "  " + String(p) + "/" + String(count);
    pushDispense("ok", comp, p, count);
    oled("PILULA LIBERADA", prog, "Dispensada");
    delay(600);   // segura a mensagem no OLED por um instante antes da proxima
  }
}

// Cadastra uma digital nova. Pede o dedo duas vezes (padrao do AS608) e, dando
// certo, guarda nome e quantidade de pilulas no banco.
void doEnroll(int id, const String& name, int c1, int c2) {
  if (id < 1 || id > sensorCapacity) { pushStatus("err", "ID fora do limite (1.." + String(sensorCapacity) + ")."); return; }

  pushStatus("busy", "Encoste o dedo no leitor...");
  if (!waitFinger(true)) { pushStatus("err", "Tempo esgotado. Tente de novo."); return; }
  if (finger.image2Tz(1) != FINGERPRINT_OK) { pushStatus("err", "Falha ao ler a imagem. Tente de novo."); return; }

  pushStatus("busy", "Agora retire o dedo.");
  waitFinger(false);
  delay(500);

  pushStatus("busy", "Encoste o MESMO dedo de novo...");
  if (!waitFinger(true)) { pushStatus("err", "Tempo esgotado. Tente de novo."); return; }
  if (finger.image2Tz(2) != FINGERPRINT_OK) { pushStatus("err", "Falha na segunda leitura."); return; }

  if (finger.createModel() != FINGERPRINT_OK) { pushStatus("err", "As duas leituras nao bateram. Repita."); return; }
  if (finger.storeModel(id) != FINGERPRINT_OK) { pushStatus("err", "Falha ao salvar no sensor."); return; }

  JsonObject o = db[String(id)].to<JsonObject>();
  o["name"] = name; o["c1"] = c1; o["c2"] = c2;
  saveDB();
  pushStatus("ok", "Cadastrado ID " + String(id) + " (" + name + ") C1=" + String(c1) + " C2=" + String(c2));
  pushList();
}

// Coracao do sistema: dado um id ja conhecido, mostra quem e e dispensa a receita
// dele compartimento por compartimento. Serve tanto para a digital quanto para o
// botao "Dispensar" da tabela.
void dispenseForId(int id, bool fromFinger, uint16_t confidence) {
  JsonDocument d; d["type"] = "result";
  d["ok"] = true; d["id"] = id; d["name"] = nameOf(id);
  d["confidence"] = confidence; d["c1"] = c1Of(id); d["c2"] = c2Of(id);
  wsSend(d);
  oled("AUTORIZADO", "ID " + String(id), nameOf(id));

  int c1 = c1Of(id), c2 = c2Of(id);
  int total = c1 + c2;
  if (total <= 0) {
    pushDispense("empty", 0, 0, 0);
    pushStatus("ok", "Paciente sem prescricao (0 pilulas).");
    return;
  }

  dispenseCompartment(1, c1);
  dispenseCompartment(2, c2);

  pushDispense("done", 0, 0, total);
  pushStatus("ok", "Dispensacao concluida: " + String(total) + " pilula(s).");
  oled("FARMACIA BIO", "Entregue " + String(total), "Concluido");
}

// Le a digital encostada e, se reconhecer, chama a dispensacao daquela pessoa.
void doIdentify() {
  pushStatus("busy", "Encoste o dedo para dispensar...");
  if (!waitFinger(true)) { pushStatus("err", "Nenhum dedo detectado."); return; }
  if (finger.image2Tz() != FINGERPRINT_OK) { pushStatus("err", "Falha ao ler. Tente de novo."); return; }

  uint8_t r = finger.fingerSearch();
  if (r == FINGERPRINT_OK) {
    dispenseForId(finger.fingerID, true, finger.confidence);
  } else {
    JsonDocument d; d["type"] = "result"; d["ok"] = false; wsSend(d);
    pushStatus("err", "Digital nao reconhecida.");
    oled("FARMACIA BIO", "Nao reconhecido");
  }
}

// Dispensa direto por id (botao da tabela), sem precisar do dedo.
void doDispenseId(int id) {
  if (!hasRec(id)) { pushStatus("err", "ID " + String(id) + " sem cadastro."); return; }
  dispenseForId(id, false, 0);
}

// Gira um disco uma volta so, para teste de bancada e calibracao.
void doJog(int motor) {
  int m = motor - 1;
  if (m < 0 || m > 1) return;
  pushStatus("busy", "Girando disco " + String(motor) + "...");
  rotateDisc(m, STEPS_PER_PILL);
  pushStatus("ok", "Disco " + String(motor) + ": volta concluida.");
}

// Apaga uma digital do sensor e a prescricao do banco.
void doDelete(int id) {
  if (finger.deleteModel(id) == FINGERPRINT_OK) {
    db.as<JsonObject>().remove(String(id));
    saveDB();
    pushStatus("ok", "Prescricao ID " + String(id) + " apagada.");
  } else {
    pushStatus("err", "Falha ao apagar ID " + String(id) + ".");
  }
  pushList();
}

// Limpa tudo: zera o sensor e o banco.
void doClear() {
  finger.emptyDatabase();
  db.to<JsonObject>();
  saveDB();
  pushStatus("ok", "Todas as prescricoes foram apagadas.");
  pushList();
}

// Espera o dedo ser encostado (present = true) ou retirado (present = false),
// ate dar o tempo limite. Retorna false se estourar o tempo.
bool waitFinger(bool present) {
  uint32_t t0 = millis();
  while (millis() - t0 < CAP_TIMEOUT) {
    uint8_t p = finger.getImage();
    if (present  && p == FINGERPRINT_OK)       return true;
    if (!present && p == FINGERPRINT_NOFINGER)  return true;
    delay(60);
  }
  return false;
}

// Chega um comando do site. Os comandos que mexem em hardware viram uma acao
// pendente para o loop executar fora deste callback.
void onWsEvent(AsyncWebSocket* s, AsyncWebSocketClient* c, AwsEventType type,
               void* arg, uint8_t* data, size_t len) {
  if (type == WS_EVT_CONNECT) { pushList(); return; }
  if (type != WS_EVT_DATA) return;

  JsonDocument cmd;
  if (deserializeJson(cmd, data, len)) return;
  const char* action = cmd["cmd"];
  if (!action) return;

  if (busy) { pushStatus("busy", "Sistema ocupado, aguarde..."); return; }

  if (!strcmp(action, "enroll")) {
    pendingId = cmd["id"]; pendingName = String((const char*)cmd["name"]);
    pendingC1 = cmd["c1"] | 0; pendingC2 = cmd["c2"] | 0;
    pendingAction = ACT_ENROLL;
  }
  else if (!strcmp(action, "identify"))   { pendingAction = ACT_IDENTIFY; }
  else if (!strcmp(action, "dispenseId")) { pendingId = cmd["id"]; pendingAction = ACT_DISPENSE_ID; }
  else if (!strcmp(action, "delete"))     { pendingId = cmd["id"]; pendingAction = ACT_DELETE; }
  else if (!strcmp(action, "clear"))      { pendingAction = ACT_CLEAR; }
  else if (!strcmp(action, "jog"))        { pendingMotor = cmd["motor"]; pendingAction = ACT_JOG; }
}

void setup() {
  Serial.begin(115200);
  delay(200);

  // Prepara os pinos dos motores como saida e ja deixa as bobinas desligadas.
  for (int m = 0; m < 2; m++) {
    for (int k = 0; k < 4; k++) pinMode(MOTOR_PINS[m][k], OUTPUT);
    motorOff(m);
  }

  Wire.begin();
  hasOLED = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR);
  if (hasOLED) oled("FARMACIA BIO", "Iniciando...");
  else Serial.println("OLED nao encontrado (segue sem display).");

  if (!LittleFS.begin(true)) Serial.println("Falha no LittleFS.");
  loadDB();

  // Inicia a conversa com o sensor biometrico e confirma que ele respondeu.
  fingerSerial.begin(FINGER_BAUD, SERIAL_8N1, FINGER_RX, FINGER_TX);
  finger.begin(FINGER_BAUD);
  delay(100);
  if (finger.verifyPassword()) {
    Serial.println("AS608 OK.");
    if (finger.getParameters() == FINGERPRINT_OK && finger.capacity > 0)
      sensorCapacity = finger.capacity;
    finger.getTemplateCount();
    Serial.printf("Templates: %u / %u\n", finger.templateCount, sensorCapacity);
  } else {
    Serial.println("AS608 NAO encontrado! Verifique a fiacao/baud.");
    oled("ERRO", "Sensor AS608", "nao encontrado");
  }

  // Sobe a rede: cria o proprio AP ou entra numa rede existente.
  if (USE_AP_MODE) {
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    IPAddress ip = WiFi.softAPIP();
    Serial.printf("AP no ar. Rede: %s | IP: %s\n", AP_SSID, ip.toString().c_str());
    oled("Rede: " + String(AP_SSID), "http://" + ip.toString());
  } else {
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    oled("Conectando WiFi", WIFI_SSID);
    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - t0 < 20000) { delay(300); Serial.print("."); }
    Serial.println();
    if (WiFi.status() == WL_CONNECTED) {
      Serial.print("IP: "); Serial.println(WiFi.localIP());
      oled("PRONTO", "http://" + WiFi.localIP().toString());
    } else {
      oled("FALHA WiFi", "Verifique SSID/senha");
      Serial.println("Sem WiFi.");
    }
  }

  // Liga o WebSocket e serve a pagina web.
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* req) {
    req->send_P(200, "text/html", index_html);
  });
  server.begin();
}

void loop() {
  ws.cleanupClients();

  // Se tem uma acao pendente e o sistema esta livre, executa agora. Tudo que
  // bloqueia (leitura de digital, giro dos motores) acontece aqui, fora do
  // callback do WebSocket.
  if (pendingAction != ACT_NONE && !busy) {
    busy = true;
    Action a = pendingAction; pendingAction = ACT_NONE;
    pushBusy(true);

    switch (a) {
      case ACT_ENROLL:      doEnroll(pendingId, pendingName, pendingC1, pendingC2); break;
      case ACT_IDENTIFY:    doIdentify(); break;
      case ACT_DISPENSE_ID: doDispenseId(pendingId); break;
      case ACT_DELETE:      doDelete(pendingId); break;
      case ACT_CLEAR:       doClear(); break;
      case ACT_JOG:         doJog(pendingMotor); break;
      default: break;
    }

    pushBusy(false);
    busy = false;
  }

  delay(10);
}
