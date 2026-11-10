/**********************************************************************************
 * PROJETO: CONTROLE DE PASSAGEIROS (ÔNIBUS / VAN)
 * HARDWARE: Placa-Mãe Personalizada + Freenove ESP32-S3 WROOM
 * SENSORES: 2x Infravermelhos E18-D80NK (NPN Coletor Aberto)
 * DISPLAY: OLED 0.96" I2C SSD1306 (128x64)
 * TELEMETRIA / GEOLOCALIZAÇÃO: Módulo 4G/GPS SIM7600SA
 * NUVEM: Google Cloud Platform (GCP) - Projeto: controle-passageiros (BigQuery)
 *
 * MAPEAMENTO DE PINOS:
 *  - Sensor 1 (Feixe Externo / Degrau):   GPIO 4  (Pino 3 da barra esquerda)
 *  - Sensor 2 (Feixe Interno / Corredor):  GPIO 5  (Pino 4 da barra esquerda)
 *  - Display OLED SDA:                    GPIO 1  (Pino 3 da barra direita / Silk "1")
 *  - Display OLED SCL:                    GPIO 2  (Pino 4 da barra direita / Silk "2")
 *  - SIM7600SA PWRKEY:                    GPIO 8  (Pulso para ligar o módulo)
 *  - SIM7600SA RX_ESP (ESP32 RX <- TX):   GPIO 17
 *  - SIM7600SA TX_ESP (ESP32 TX -> RX):   GPIO 18
 *
 * MOTOR DE DETECÇÃO (ALTA VELOCIDADE & BIDIRECIONAL):
 *  - Debounce ultrarrápido (5ms) para responder instantaneamente aos sensores E18-D80NK.
 *  - Máquina de estados sequencial sem bloqueio: não exige que ambos os feixes
 *    fiquem obstruídos juntos ao mesmo tempo.
 *  - Confirmação de ENTRADA ou SAÍDA no instante exato do cruzamento.
 *  - Filtro anti-dupla contagem (janela de bloqueio de 350ms para pernas/braços).
 *  - Teclas de bancada: 'i' inverte o sentido, 'd' ativa diagnóstico ao vivo, 'r' zera contadores.
 **********************************************************************************/

#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <LittleFS.h>

// ==============================================================================
// 1. CONFIGURAÇÕES DO GOOGLE CLOUD (BIGQUERY) & REDE MÓVEL 4G VIVO
// ==============================================================================
const char* GCP_PROJECT_ID      = "controle-passageiros-511515";
const char* CLOUD_FUNCTION_URL  = "https://registrar-passagem-188002135994.southamerica-east1.run.app";
const char* API_TOKEN           = "VAN_PASSAGEIROS_SEC_2026";
const char* VEICULO_ID          = "VAN_01";

// Configuração da Operadora VIVO
const char* APN_OPERADORA       = "zap.vivo.com.br";
const char* APN_USER            = "";
const char* APN_PASS            = "";

// ==============================================================================
// 2. MAPEAMENTO DE PINOS
// ==============================================================================
#define PIN_SENSOR_1          4    // Sensor 1 (Degrau / Externo)
#define PIN_SENSOR_2          5    // Sensor 2 (Corredor / Interno)

// Display OLED I2C (0.96" SSD1306)
#define PIN_OLED_SDA          1    // Dados I2C
#define PIN_OLED_SCL          2    // Clock I2C
#define SCREEN_WIDTH          128
#define SCREEN_HEIGHT         64
#define OLED_RESET            -1

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, OLED_RESET);
bool displayConectado = false;

// Módulo 4G/GPS SIM7600SA
#define PIN_SIM_PWRKEY        8    // Liga/Desliga SIM7600
#define PIN_SIM_RX            17   // ESP32 RX (Conectado ao TX do SIM7600)
#define PIN_SIM_TX            18   // ESP32 TX (Conectado ao RX do SIM7600)
#define SIM_BAUD              115200

HardwareSerial simSerial(1);       // UART 1 dedicada para comunicação com o SIM7600

// ==============================================================================
// 3. PARÂMETROS TEMPORAIS E FILTRO RÁPIDO
// ==============================================================================
const unsigned long DEBOUNCE_TIME_MS      = 5;      // 5ms: instantâneo, captura passagem rápida
const unsigned long TIMEOUT_PASSAGEM_MS   = 2000;   // 2s: tempo máximo entre feixes
const unsigned long JANELA_BLOQUEIO_MS    = 350;    // 350ms: evita dupla contagem da segunda perna
const unsigned long DISPLAY_REFRESH_MS    = 100;    // OLED a 10 FPS
const unsigned long GPS_POLL_INTERVAL_MS  = 1500;   // Consulta GNSS a cada 1.5 seg
const unsigned long INTERVALO_TEMPO_MS    = 600000; // 10 minutos (600.000 ms) se o ônibus estiver parado
const float DISTANCIA_MIN_DISPARO_M       = 100.0;  // Dispara a cada 100 metros percorridos

// ==============================================================================
// 4. VARIÁVEIS DOS SENSORES E CONTADORES
// ==============================================================================
#define OBSTACULO_DETECTADO  LOW
#define ESPACO_LIVRE         HIGH

bool s1_ativo = false;
bool s2_ativo = false;
bool s1_anterior = false;
bool s2_anterior = false;
unsigned long s1_ultimo_tempo = 0;
unsigned long s2_ultimo_tempo = 0;

// Máquina de estados bidirecional de alta sensibilidade
enum EstadoPassagem {
  ESTADO_OCIOSO,
  ESTADO_AGUARDANDO_S2,       // Feixe externo acionou primeiro -> Iniciando ENTRADA
  ESTADO_AGUARDANDO_S1,       // Feixe interno acionou primeiro -> Iniciando SAÍDA
  ESTADO_PASSAGEM_BLOQUEIO    // Evento confirmado -> aguarda liberação dos feixes
};

EstadoPassagem estadoAtual = ESTADO_OCIOSO;
unsigned long tempoInicioPassagem = 0;
unsigned long tempoBloqueioPassagem = 0;
bool inverterSentidoSensores = false; // Pode ser alternado via comando 'i'
bool modoDiagnosticoSensores = false; // Pode ser ativado via comando 'd'
unsigned long ultimoPrintDiag = 0;

// Contadores de fluxo
volatile int totalEntradas       = 0;
volatile int totalSaidas         = 0;
volatile int passageirosABordo   = 0;

String statusUltimoEvento = "PORTA LIVRE";
unsigned long tempoAlertaEvento = 0;
unsigned long ultimaAtualizacaoDisplay = 0;

// ==============================================================================
// 5. ESTRUTURA DE TELEMETRIA, GPS E FILA FREERTOS
// ==============================================================================
struct DadosGPS {
  bool fixValido;
  float latitude;
  float longitude;
  String dataUTC;
  String horaUTC;
  float velocidadeKmH;
  String linkMaps;
};

DadosGPS infoGPS = { false, 0.0, 0.0, "", "", 0.0, "" };
unsigned long ultimoGpsPoll = 0;
bool sim7600Iniciado = false;

// Estado da Conexão 4G
volatile bool rede4GConectada = false;
volatile int statusUltimoHTTP  = 0;  // Ex: 200 = Sucesso BigQuery
volatile bool enviandoHTTP     = false;

struct EventoTelemetria {
  char tipoEvento[16];   // "ENTRADA", "SAIDA", "PERIODICO"
  int totalEntradas;
  int totalSaidas;
  int passageirosABordo;
  float latitude;
  float longitude;
  float velocidadeKmH;
  bool fixValido;
  char dataUTC[16];
  char horaUTC[16];
};

QueueHandle_t filaTelemetria = NULL;
unsigned long ultimoHeartbeatEnvio = 0;

// ==============================================================================
// GESTÃO DE ARMAZENAMENTO OFFLINE NÃO-VOLÁTIL (LITTLEFS - ZERO PERDA DE DADOS)
// ==============================================================================
const char* ARQUIVO_OFFLINE       = "/eventos_offline.csv";
bool littleFsIniciado             = false;
volatile int totalEventosMemoria  = 0;
SemaphoreHandle_t mutexFlash      = NULL;

// Protótipos
void enfileirarEventoTelemetria(const char* tipo);
void tarefaTelemetriaCore0(void *pvParameters);
bool salvarEventoFlash(const EventoTelemetria &ev);
void descarregarEventosFlash();

// ==============================================================================
// 6. FUNÇÕES DE BAIXO NÍVEL DO SIM7600 (COMANDOS AT)
// ==============================================================================
String enviarComandoAT(const char* cmd, unsigned long timeoutMs = 1500) {
  while (simSerial.available()) simSerial.read();
  simSerial.println(cmd);

  String resposta = "";
  unsigned long inicio = millis();
  while (millis() - inicio < timeoutMs) {
    while (simSerial.available()) {
      char c = simSerial.read();
      resposta += c;
    }
    if (resposta.indexOf("OK") != -1 || resposta.indexOf("ERROR") != -1) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  return resposta;
}

void ligarSIM7600() {
  Serial.println("[SIM7600] Verificando alimentacao e pulso no PWRKEY...");
  pinMode(PIN_SIM_PWRKEY, OUTPUT);
  digitalWrite(PIN_SIM_PWRKEY, HIGH);
  delay(100);

  simSerial.println("AT");
  delay(200);
  if (simSerial.available() && simSerial.readString().indexOf("OK") != -1) {
    Serial.println("[SIM7600] Modulo ja estava ligado!");
  } else {
    Serial.println("[SIM7600] Ligando modulo via PWRKEY...");
    digitalWrite(PIN_SIM_PWRKEY, LOW);
    delay(1500);
    digitalWrite(PIN_SIM_PWRKEY, HIGH);
    delay(3000);
  }

  enviarComandoAT("ATE0", 500);

  Serial.println("[SIM7600] Ativando motor GNSS / GPS...");
  String respGPS = enviarComandoAT("AT+CGPS=1,1", 2000);
  if (respGPS.indexOf("OK") != -1 || respGPS.indexOf("already") != -1) {
    Serial.println("[SIM7600] >>> GPS ativado com sucesso! <<<");
    sim7600Iniciado = true;
  } else {
    enviarComandoAT("AT+CGPS=1", 1000);
    sim7600Iniciado = true;
  }
}

// ==============================================================================
// 7. GERENCIAMENTO DA CONEXÃO DE DADOS 4G LTE VIVO
// ==============================================================================
bool conectarRede4G() {
  Serial.println("\n[SIM7600 4G] Conectando a rede da VIVO...");

  String respPin = enviarComandoAT("AT+CPIN?", 2000);
  if (respPin.indexOf("READY") == -1) {
    Serial.println("[SIM7600 4G ERRO] SIM Card ausente ou bloqueado com PIN!");
    rede4GConectada = false;
    return false;
  }

  String respCSQ = enviarComandoAT("AT+CSQ", 1000);
  Serial.printf("[SIM7600 4G] Nivel de Sinal VIVO: %s\n", respCSQ.c_str());

  char cmdAPN[128];
  snprintf(cmdAPN, sizeof(cmdAPN), "AT+CGDCONT=1,\"IP\",\"%s\"", APN_OPERADORA);
  enviarComandoAT(cmdAPN, 2000);

  enviarComandoAT("AT+CGACT=1,1", 5000);

  // 5. Configuração SSL / TLS 1.2 para conexões HTTPS (Google Cloud)
  enviarComandoAT("AT+CSSLCFG=\"sslversion\",0,4", 1000); // TLS 1.2
  enviarComandoAT("AT+CSSLCFG=\"authmode\",0,0", 1000);   // Desativa checagem estrita de CA no modem
  enviarComandoAT("AT+CSSLCFG=\"ignorelocaltime\",0,1", 1000);

  // 6. Abre a pilha de sockets de rede
  String respNet = enviarComandoAT("AT+NETOPEN", 5000);
  if (respNet.indexOf("OK") != -1 || respNet.indexOf("already") != -1) {
    Serial.println("[SIM7600 4G] >>> Rede VIVO 4G CONECTADA com Sucesso! <<<");
    enviarComandoAT("AT+IPADDR", 2000);
    rede4GConectada = true;
    return true;
  } else {
    Serial.println("[SIM7600 4G AVISO] Conexao IP pendente. Tentando novamente em segundo plano...");
    rede4GConectada = false;
    return false;
  }
}

// ==============================================================================
// 8. ENVIO HTTPS PARA GOOGLE CLOUD FUNCTION (BIGQUERY)
// ==============================================================================
bool enviarHttpCloudFunction(const EventoTelemetria &ev) {
  if (!rede4GConectada) {
    Serial.println("[4G RECONEXAO] Reconectando 4G antes do envio...");
    if (!conectarRede4G()) {
      Serial.println("[4G FALHA] Sem sinal 4G. Evento retido na fila.");
      return false;
    }
  }

  enviandoHTTP = true;

  char jsonBody[512];
  snprintf(jsonBody, sizeof(jsonBody),
    "{\"veiculo_id\":\"%s\",\"veiculo\":\"%s\",\"a_bordo\":%d,\"passageiros_a_bordo\":%d,"
    "\"entradas\":%d,\"total_entradas\":%d,\"saidas\":%d,\"total_saidas\":%d,"
    "\"latitude\":%.6f,\"longitude\":%.6f,\"lat\":%.6f,\"lon\":%.6f,"
    "\"altitude_m\":550.0,\"velocidade_kmh\":%.1f,\"X-API-KEY\":\"%s\"}",
    VEICULO_ID, VEICULO_ID, ev.passageirosABordo, ev.passageirosABordo,
    ev.totalEntradas, ev.totalEntradas, ev.totalSaidas, ev.totalSaidas,
    ev.latitude, ev.longitude, ev.latitude, ev.longitude,
    ev.velocidadeKmH, API_TOKEN
  );

  int jsonLen = strlen(jsonBody);
  Serial.printf("\n[BIGQUERY POST] Enviando %d bytes para: %s\n", jsonLen, CLOUD_FUNCTION_URL);
  Serial.printf("[PAYLOAD] %s\n", jsonBody);

  enviarComandoAT("AT+HTTPTERM", 500);
  enviarComandoAT("AT+HTTPINIT", 2000);
  enviarComandoAT("AT+HTTPPARA=\"SSLCFG\",0", 1000); // Vincula perfil SSL 0 ao HTTP Client

  char cmdUrl[256];
  snprintf(cmdUrl, sizeof(cmdUrl), "AT+HTTPPARA=\"URL\",\"%s\"", CLOUD_FUNCTION_URL);
  enviarComandoAT(cmdUrl, 2000);

  enviarComandoAT("AT+HTTPPARA=\"CONTENT\",\"application/json\"", 1500);

  // Injeta o cabeçalho X-API-KEY exigido pela Cloud Function
  char cmdHeader[128];
  snprintf(cmdHeader, sizeof(cmdHeader), "AT+HTTPPARA=\"USERDATA\",\"X-API-KEY: %s\"", API_TOKEN);
  enviarComandoAT(cmdHeader, 1000);

  char cmdData[64];
  snprintf(cmdData, sizeof(cmdData), "AT+HTTPDATA=%d,8000", jsonLen);
  while (simSerial.available()) simSerial.read();
  simSerial.println(cmdData);

  unsigned long t0 = millis();
  bool promptRecebido = false;
  while (millis() - t0 < 3000) {
    if (simSerial.find("DOWNLOAD")) {
      promptRecebido = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  if (promptRecebido) {
    simSerial.print(jsonBody);
    delay(80);
  } else {
    Serial.println("[HTTP ERRO] Timeout aguardando DOWNLOAD prompt!");
    enviarComandoAT("AT+HTTPTERM", 500);
    enviandoHTTP = false;
    return false;
  }

  // Executa o POST (1 = POST)
  while (simSerial.available()) simSerial.read();
  simSerial.println("AT+HTTPACTION=1");

  // O SIM7600 responde 'OK' de imediato e alguns segundos depois envia '+HTTPACTION: 1,<status>,<len>'
  // É fundamental aguardar pelo '+HTTPACTION:' para não encerrar a sessão prematuramente!
  String respAction = "";
  unsigned long tAction = millis();
  while (millis() - tAction < 15000) {
    while (simSerial.available()) {
      char c = simSerial.read();
      respAction += c;
    }
    if (respAction.indexOf("+HTTPACTION:") != -1) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }

  int httpStatus = 0;
  int idx = respAction.indexOf("+HTTPACTION:");
  if (idx != -1) {
    int p1 = respAction.indexOf(',', idx);
    int p2 = respAction.indexOf(',', p1 + 1);
    if (p1 != -1 && p2 != -1) {
      httpStatus = respAction.substring(p1 + 1, p2).toInt();
    }
  }

  statusUltimoHTTP = httpStatus;
  Serial.printf("[BIGQUERY RESPOSTA] Codigo HTTP: %d (Modem: %s)\n", httpStatus, respAction.c_str());

  if (httpStatus == 200) {
    Serial.println(" >>> [SUCESSO] REGISTRO GRAVADO NO BIGQUERY! <<< \n");
    // Opcional: lê resposta do servidor
    enviarComandoAT("AT+HTTPREAD", 2000);
  } else if (httpStatus == 404) {
    Serial.println(" [ERRO 404] URL da Cloud Function nao encontrada no Google Cloud!");
    Serial.printf("  Confira a URL: %s\n\n", CLOUD_FUNCTION_URL);
  } else if (httpStatus == 401 || httpStatus == 403) {
    Serial.println(" [ERRO 401/403] Nao autorizado. Verifique se o API_TOKEN confere com a Cloud Function.\n");
  } else if (httpStatus == 601 || httpStatus == 603 || httpStatus == 701 || httpStatus == 0) {
    Serial.printf(" [ERRO DE REDE/SSL %d] Falha de conexao celular ou perda de sinal 4G.\n\n", httpStatus);
    rede4GConectada = false;
  } else {
    Serial.printf(" [AVISO] Servidor retornou HTTP: %d\n\n", httpStatus);
  }

  enviarComandoAT("AT+HTTPTERM", 800);
  enviandoHTTP = false;
  return (httpStatus == 200);
}

// ==============================================================================
// 9. LEITURA DO GPS NMEA
// ==============================================================================
float converterParaGrausDecimais(String valorNmea, char quadrante) {
  if (valorNmea.length() == 0) return 0.0;
  
  float raw = valorNmea.toFloat();
  int graus = (int)(raw / 100);
  float minutos = raw - (graus * 100);
  float decimal = graus + (minutos / 60.0);

  if (quadrante == 'S' || quadrante == 'W') {
    decimal = -decimal;
  }
  return decimal;
}

void atualizarGPS() {
  unsigned long agora = millis();
  if (agora - ultimoGpsPoll < GPS_POLL_INTERVAL_MS) return;
  ultimoGpsPoll = agora;

  if (enviandoHTTP) return;

  simSerial.println("AT+CGPSINFO");

  String linha = "";
  unsigned long t0 = millis();
  while (millis() - t0 < 600) {
    while (simSerial.available()) {
      char c = simSerial.read();
      linha += c;
    }
    if (linha.indexOf("OK") != -1) break;
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  int idx = linha.indexOf("+CGPSINFO:");
  if (idx == -1) return;

  String dados = linha.substring(idx + 10);
  dados.trim();

  if (dados.startsWith(",,,,,,,,")) {
    infoGPS.fixValido = false;
    return;
  }

  int pos[9];
  int count = 0;
  for (unsigned int i = 0; i < dados.length(); i++) {
    if (dados[i] == ',' && count < 9) {
      pos[count++] = i;
    }
  }

  if (count >= 5) {
    String strLat  = dados.substring(0, pos[0]);
    char dirLat    = dados.charAt(pos[0] + 1);
    String strLon  = dados.substring(pos[1] + 1, pos[2]);
    char dirLon    = dados.charAt(pos[2] + 1);
    String strData = dados.substring(pos[3] + 1, pos[4]);
    String strHora = dados.substring(pos[4] + 1, (count > 5 ? pos[5] : dados.length()));

    if (strLat.length() > 2 && strLon.length() > 2) {
      infoGPS.latitude  = converterParaGrausDecimais(strLat, dirLat);
      infoGPS.longitude = converterParaGrausDecimais(strLon, dirLon);

      if (strData.length() >= 6) {
        infoGPS.dataUTC = strData.substring(0, 2) + "/" + strData.substring(2, 4) + "/20" + strData.substring(4, 6);
      }
      if (strHora.length() >= 6) {
        infoGPS.horaUTC = strHora.substring(0, 2) + ":" + strHora.substring(2, 4) + ":" + strHora.substring(4, 6);
      }

      infoGPS.linkMaps = "https://maps.google.com/?q=" + String(infoGPS.latitude, 6) + "," + String(infoGPS.longitude, 6);
      infoGPS.fixValido = true;
    } else {
      infoGPS.fixValido = false;
    }
  }
}

// ==============================================================================
// CÁLCULO DE DISTÂNCIA GEODÉSICA (HAVERSINE) EM METROS
// ==============================================================================
float calcularDistanciaMetros(float lat1, float lon1, float lat2, float lon2) {
  if (lat1 == 0.0 || lon1 == 0.0 || lat2 == 0.0 || lon2 == 0.0) return 0.0;
  
  const float R = 6371000.0; // Raio da Terra em metros
  float dLat = (lat2 - lat1) * DEG_TO_RAD;
  float dLon = (lon2 - lon1) * DEG_TO_RAD;
  float a = sin(dLat / 2.0) * sin(dLat / 2.0) +
            cos(lat1 * DEG_TO_RAD) * cos(lat2 * DEG_TO_RAD) *
            sin(dLon / 2.0) * sin(dLon / 2.0);
  float c = 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
  return R * c;
}

// Variáveis de rastreamento de deslocamento e tempo
float ultimaLatEnviada = 0.0;
float ultimaLonEnviada = 0.0;
unsigned long ultimoTempoEnvio = 0;

// ==============================================================================
// 10. ARMAZENAMENTO NÃO-VOLÁTIL (LITTLEFS - ZERO PERDA DE DADOS)
// ==============================================================================
void recontarEventosFlash() {
  if (!littleFsIniciado || !LittleFS.exists(ARQUIVO_OFFLINE)) {
    totalEventosMemoria = 0;
    return;
  }
  File f = LittleFS.open(ARQUIVO_OFFLINE, FILE_READ);
  if (!f) {
    totalEventosMemoria = 0;
    return;
  }
  int contagem = 0;
  while (f.available()) {
    String l = f.readStringUntil('\n');
    l.trim();
    if (l.length() > 5) contagem++;
  }
  f.close();
  totalEventosMemoria = contagem;
}

void inicializarMemoriaFlash() {
  Serial.println("[LITTLEFS] Inicializando memoria Flash interna (Store & Forward)...");
  if (!LittleFS.begin(true)) {
    Serial.println("[LITTLEFS ERRO] Falha ao montar particao LittleFS na Flash!");
    littleFsIniciado = false;
    return;
  }
  littleFsIniciado = true;
  Serial.println("[LITTLEFS] Memoria Flash montada com sucesso!");
  recontarEventosFlash();
  if (totalEventosMemoria > 0) {
    Serial.printf("[MEMORIA FLASH] >>> ATENCAO: %d eventos pendentes de viagens anteriores encontrados na Flash! <<<\n", totalEventosMemoria);
  } else {
    Serial.println("[MEMORIA FLASH] 0 eventos pendentes. Flash limpa e pronta.");
  }
}

bool salvarEventoFlash(const EventoTelemetria &ev) {
  if (!littleFsIniciado || mutexFlash == NULL) return false;

  if (xSemaphoreTake(mutexFlash, pdMS_TO_TICKS(300)) == pdTRUE) {
    File f = LittleFS.open(ARQUIVO_OFFLINE, FILE_APPEND);
    if (!f) {
      xSemaphoreGive(mutexFlash);
      Serial.println("[FLASH ERRO] Falha ao abrir arquivo para gravar evento offline!");
      return false;
    }

    // Formato CSV compacto e seguro: tipo;passageiros;entradas;saidas;lat;lon;vel;fix;data;hora
    f.printf("%s;%d;%d;%d;%.6f;%.6f;%.1f;%d;%s;%s\n",
      ev.tipoEvento,
      ev.passageirosABordo,
      ev.totalEntradas,
      ev.totalSaidas,
      ev.latitude,
      ev.longitude,
      ev.velocidadeKmH,
      ev.fixValido ? 1 : 0,
      ev.dataUTC,
      ev.horaUTC
    );
    f.close();
    totalEventosMemoria++;
    xSemaphoreGive(mutexFlash);

    Serial.printf("[MEMORIA FLASH] Evento '%s' SALVO NA FLASH! (Total acumulado: %d eventos)\n",
                  ev.tipoEvento, totalEventosMemoria);
    return true;
  }
  return false;
}

bool parseLinhaCsv(const String &linha, EventoTelemetria &ev) {
  if (linha.length() < 10) return false;

  int idx0 = 0;
  int idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  strncpy(ev.tipoEvento, linha.substring(idx0, idx1).c_str(), sizeof(ev.tipoEvento) - 1);
  ev.tipoEvento[sizeof(ev.tipoEvento) - 1] = '\0';

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.passageirosABordo = linha.substring(idx0, idx1).toInt();

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.totalEntradas = linha.substring(idx0, idx1).toInt();

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.totalSaidas = linha.substring(idx0, idx1).toInt();

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.latitude = linha.substring(idx0, idx1).toFloat();

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.longitude = linha.substring(idx0, idx1).toFloat();

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.velocidadeKmH = linha.substring(idx0, idx1).toFloat();

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  ev.fixValido = (linha.substring(idx0, idx1).toInt() == 1);

  idx0 = idx1 + 1;
  idx1 = linha.indexOf(';', idx0);
  if (idx1 == -1) return false;
  strncpy(ev.dataUTC, linha.substring(idx0, idx1).c_str(), sizeof(ev.dataUTC) - 1);
  ev.dataUTC[sizeof(ev.dataUTC) - 1] = '\0';

  idx0 = idx1 + 1;
  String hora = linha.substring(idx0);
  hora.trim();
  strncpy(ev.horaUTC, hora.c_str(), sizeof(ev.horaUTC) - 1);
  ev.horaUTC[sizeof(ev.horaUTC) - 1] = '\0';

  return true;
}

void descarregarEventosFlash() {
  if (!littleFsIniciado || totalEventosMemoria <= 0 || !rede4GConectada || enviandoHTTP) return;
  if (mutexFlash == NULL || !LittleFS.exists(ARQUIVO_OFFLINE)) {
    totalEventosMemoria = 0;
    return;
  }

  if (xSemaphoreTake(mutexFlash, pdMS_TO_TICKS(500)) != pdTRUE) {
    return;
  }

  File fIn = LittleFS.open(ARQUIVO_OFFLINE, FILE_READ);
  if (!fIn) {
    xSemaphoreGive(mutexFlash);
    return;
  }

  const char* ARQUIVO_TEMP = "/eventos_temp.csv";
  File fOut = LittleFS.open(ARQUIVO_TEMP, FILE_WRITE);
  if (!fOut) {
    fIn.close();
    xSemaphoreGive(mutexFlash);
    return;
  }

  Serial.printf("\n========================================================\n");
  Serial.printf("[SYNC FLASH] Sincronizando %d eventos pendentes com o BigQuery...\n", totalEventosMemoria);
  Serial.printf("========================================================\n");

  bool falhaRede = false;
  int enviados = 0;

  while (fIn.available()) {
    // Se um passageiro cruzar a porta em tempo real, interrompe o envio offline imediatamente!
    if (uxQueueMessagesWaiting(filaTelemetria) > 0) {
      Serial.println("[SYNC FLASH] Passageiro detectado na porta! Pausando descarregamento offline...");
      while (fIn.available()) {
        fOut.println(fIn.readStringUntil('\n'));
      }
      break;
    }

    String linha = fIn.readStringUntil('\n');
    linha.trim();
    if (linha.length() < 5) continue;

    if (!falhaRede) {
      EventoTelemetria evOffline;
      if (parseLinhaCsv(linha, evOffline)) {
        Serial.printf("[SYNC FLASH] Enviando evento acumulado [%s] (A bordo: %d | IN: %d | OUT: %d)...\n",
                      evOffline.tipoEvento, evOffline.passageirosABordo, evOffline.totalEntradas, evOffline.totalSaidas);

        bool sucesso = enviarHttpCloudFunction(evOffline);
        if (sucesso) {
          enviados++;
          if (totalEventosMemoria > 0) totalEventosMemoria--;
          vTaskDelay(pdMS_TO_TICKS(150)); // Intervalo seguro entre requisições
        } else {
          Serial.println("[SYNC FLASH AVISO] Conexao oscilou. Mantendo eventos pendentes na memoria Flash.");
          falhaRede = true;
          fOut.println(linha); // Mantém o evento que falhou
        }
      }
    } else {
      // Falhou uma vez: copia o restante do arquivo sem tentar enviar
      fOut.println(linha);
    }
  }

  fIn.close();
  fOut.close();

  LittleFS.remove(ARQUIVO_OFFLINE);

  File fCheck = LittleFS.open(ARQUIVO_TEMP, FILE_READ);
  size_t bytesRestantes = fCheck ? fCheck.size() : 0;
  if (fCheck) fCheck.close();

  if (bytesRestantes > 0) {
    LittleFS.rename(ARQUIVO_TEMP, ARQUIVO_OFFLINE);
  } else {
    LittleFS.remove(ARQUIVO_TEMP);
    totalEventosMemoria = 0;
  }

  xSemaphoreGive(mutexFlash);

  Serial.printf("[SYNC FLASH] Concluido! %d enviados com sucesso. Pendentes na Flash: %d\n\n",
                enviados, totalEventosMemoria);
}

// ==============================================================================
// 11. TAREFA FREERTOS (CORE 0): GERENCIAMENTO DE TELEMETRIA INTELIGENTE
// ==============================================================================
void tarefaTelemetriaCore0(void *pvParameters) {
  Serial.printf("[FREERTOS] Tarefa de Telemetria 4G + BigQuery ativa no Core %d\n", xPortGetCoreID());

  conectarRede4G();
  ultimoTempoEnvio = millis();

  EventoTelemetria ev;
  while (true) {
    atualizarGPS();

    // 1. Prioridade Máxima: Eventos de Entrada ou Saída na Fila
    if (xQueueReceive(filaTelemetria, &ev, pdMS_TO_TICKS(150)) == pdPASS) {
      Serial.printf("[FILA] Disparando evento de passageiro: %s | A bordo: %d\n", ev.tipoEvento, ev.passageirosABordo);
      bool sucesso = enviarHttpCloudFunction(ev);
      if (!sucesso) {
        Serial.printf("[4G OFFLINE] Falha no envio de '%s'. Salvando na memoria Flash nao-volatil!\n", ev.tipoEvento);
        salvarEventoFlash(ev);
      }
      
      ultimoTempoEnvio = millis();
      if (ev.fixValido && ev.latitude != 0.0) {
        ultimaLatEnviada = ev.latitude;
        ultimaLonEnviada = ev.longitude;
      }
    } else {
      // 2. Se a fila de tempo real estiver livre, sincroniza eventos acumulados na Flash
      if (rede4GConectada && totalEventosMemoria > 0 && !enviandoHTTP) {
        descarregarEventosFlash();
      }

      unsigned long agora = millis();
      bool dispararPorDistancia = false;
      bool dispararPorTempo = false;
      float distanciaPercorrida = 0.0;

      // 3. Verificação de Deslocamento do Ônibus (100 metros)
      if (infoGPS.fixValido && infoGPS.latitude != 0.0 && infoGPS.longitude != 0.0) {
        if (ultimaLatEnviada == 0.0 && ultimaLonEnviada == 0.0) {
          // Primeiro fix obtido -> inicializa posição de referência
          ultimaLatEnviada = infoGPS.latitude;
          ultimaLonEnviada = infoGPS.longitude;
        } else {
          distanciaPercorrida = calcularDistanciaMetros(ultimaLatEnviada, ultimaLonEnviada, infoGPS.latitude, infoGPS.longitude);
          if (distanciaPercorrida >= DISTANCIA_MIN_DISPARO_M) {
            dispararPorDistancia = true;
          }
        }
      }

      // 4. Verificação de Tempo (5 minutos se o ônibus estiver parado/ocioso)
      if (agora - ultimoTempoEnvio >= INTERVALO_TEMPO_MS) {
        dispararPorTempo = true;
      }

      // 5. Executa envio periódico inteligente (Distância ou Tempo)
      if (dispararPorDistancia || dispararPorTempo) {
        EventoTelemetria rastro;
        if (dispararPorDistancia) {
          strncpy(rastro.tipoEvento, "DISTANCIA_100M", sizeof(rastro.tipoEvento));
          Serial.printf("\n[DISPARO GPS] Onibus deslocou %.1f metros (> 100m)! Enviando rastro ao BigQuery...\n", distanciaPercorrida);
        } else {
          strncpy(rastro.tipoEvento, "TEMPO_10MIN", sizeof(rastro.tipoEvento));
          Serial.println("\n[DISPARO TEMPO] 10 minutos decorridos (Heartbeat). Enviando status ao BigQuery...\n");
        }

        rastro.totalEntradas = totalEntradas;
        rastro.totalSaidas = totalSaidas;
        rastro.passageirosABordo = passageirosABordo;
        rastro.latitude = infoGPS.latitude;
        rastro.longitude = infoGPS.longitude;
        rastro.velocidadeKmH = infoGPS.velocidadeKmH;
        rastro.fixValido = infoGPS.fixValido;
        strncpy(rastro.dataUTC, infoGPS.dataUTC.c_str(), sizeof(rastro.dataUTC));
        strncpy(rastro.horaUTC, infoGPS.horaUTC.c_str(), sizeof(rastro.horaUTC));

        bool sucesso = enviarHttpCloudFunction(rastro);
        if (!sucesso && dispararPorDistancia) {
          Serial.println("[4G OFFLINE] Rastro de 100m salvo na Flash para manter o historico do percurso.");
          salvarEventoFlash(rastro);
        }

        ultimoTempoEnvio = agora;
        if (infoGPS.fixValido && infoGPS.latitude != 0.0) {
          ultimaLatEnviada = infoGPS.latitude;
          ultimaLonEnviada = infoGPS.longitude;
        }
      }
    }
    vTaskDelay(pdMS_TO_TICKS(40));
  }
}

void enfileirarEventoTelemetria(const char* tipo) {
  EventoTelemetria ev;
  strncpy(ev.tipoEvento, tipo, sizeof(ev.tipoEvento));
  ev.totalEntradas = totalEntradas;
  ev.totalSaidas = totalSaidas;
  ev.passageirosABordo = passageirosABordo;
  ev.latitude = infoGPS.latitude;
  ev.longitude = infoGPS.longitude;
  ev.velocidadeKmH = infoGPS.velocidadeKmH;
  ev.fixValido = infoGPS.fixValido;
  strncpy(ev.dataUTC, infoGPS.dataUTC.c_str(), sizeof(ev.dataUTC));
  strncpy(ev.horaUTC, infoGPS.horaUTC.c_str(), sizeof(ev.horaUTC));

  if (filaTelemetria != NULL) {
    if (xQueueSend(filaTelemetria, &ev, 0) != pdPASS) {
      Serial.println("[FILA RAM CHEIA] Salvando evento diretamente na Flash nao-volatil!");
      salvarEventoFlash(ev);
    }
  } else {
    salvarEventoFlash(ev);
  }
}

void registrarEventoGeorreferenciado(const char* tipoEvento) {
  Serial.println("\n==================================================================");
  Serial.printf(" >>> [%s CONFIRMADA AGORA!] - A BORDO: %d (IN: %d | OUT: %d) <<<\n",
                tipoEvento, passageirosABordo, totalEntradas, totalSaidas);
  Serial.println("------------------------------------------------------------------");
  
  if (infoGPS.fixValido) {
    Serial.printf("   Coordenadas : %.6f, %.6f\n", infoGPS.latitude, infoGPS.longitude);
    Serial.printf("   Horario UTC : %s  (Data: %s)\n", infoGPS.horaUTC.c_str(), infoGPS.dataUTC.c_str());
    Serial.printf("   Google Maps : %s\n", infoGPS.linkMaps.c_str());
  } else {
    Serial.println("   Status GPS  : Buscando sinal de satelites");
  }
  Serial.printf("   4G BigQuery : %s | Ultimo HTTP: %d\n",
                rede4GConectada ? "VIVO 4G ONLINE" : "OFFLINE", statusUltimoHTTP);
  Serial.println("==================================================================\n");

  enfileirarEventoTelemetria(tipoEvento);
}

// ==============================================================================
// 11. DISPLAY OLED
// ==============================================================================
void inicializarDisplay() {
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  Wire.setClock(400000);
  Wire.setTimeOut(1000);

  if (display.begin(SSD1306_SWITCHCAPVCC, 0x3C) || display.begin(SSD1306_SWITCHCAPVCC, 0x3D)) {
    displayConectado = true;
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(16, 12);
    display.print("SISTEMA DE CONTROLE");
    display.setCursor(22, 26);
    display.print("VAN 4G VIVO");
    display.drawRect(10, 44, 108, 8, SSD1306_WHITE);
    display.fillRect(12, 46, 104, 4, SSD1306_WHITE);
    display.display();
    delay(800);
  }
}

void atualizarTelaOLED() {
  if (!displayConectado) return;

  unsigned long agora = millis();
  if (agora - ultimaAtualizacaoDisplay < DISPLAY_REFRESH_MS) return;
  ultimaAtualizacaoDisplay = agora;

  display.clearDisplay();

  // Cabeçalho Superior: GPS e 4G / Memória Flash
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  
  display.setCursor(0, 2);
  display.print(infoGPS.fixValido ? "GPS:OK" : "GPS:BUSCA");

  display.setCursor(56, 2);
  if (enviandoHTTP && totalEventosMemoria > 0) {
    display.printf("4G:SYNC %d", totalEventosMemoria);
  } else if (enviandoHTTP) {
    display.print("4G:ENV...");
  } else if (!rede4GConectada) {
    if (totalEventosMemoria > 0) {
      display.printf("OFF (M:%d)", totalEventosMemoria);
    } else {
      display.print("4G:OFF");
    }
  } else {
    if (totalEventosMemoria > 0) {
      display.printf("MEM:%d", totalEventosMemoria);
    } else {
      display.print(statusUltimoHTTP == 200 ? "4G:BQ OK" : "4G:VIVO");
    }
  }

  display.drawFastHLine(0, 12, 128, SSD1306_WHITE);

  // Passageiros A Bordo em Destaque
  display.setCursor(4, 18);
  display.setTextSize(1);
  display.print("A BORDO:");

  display.setTextSize(3);
  char bufBordo[6];
  sprintf(bufBordo, "%d", passageirosABordo);
  int xPos = (passageirosABordo < 10) ? 75 : ((passageirosABordo < 100) ? 62 : 48);
  display.setCursor(xPos, 16);
  display.print(bufBordo);

  display.drawFastHLine(0, 42, 128, SSD1306_WHITE);

  // Rodapé: Totais e Status
  display.setTextSize(1);
  display.setCursor(2, 46);
  display.printf("ENT: %-3d  SAI: %-3d", totalEntradas, totalSaidas);

  display.setCursor(2, 56);
  if (agora - tempoAlertaEvento < 2000) {
    display.print(statusUltimoEvento);
  } else {
    if (estadoAtual == ESTADO_OCIOSO) {
      display.print(inverterSentidoSensores ? "MODO: INVERTIDO" : "PORTA: LIVRE");
    } else if (estadoAtual == ESTADO_AGUARDANDO_S2) {
      display.print(">> ENTRANDO... >>");
    } else if (estadoAtual == ESTADO_AGUARDANDO_S1) {
      display.print("<< SAINDO... <<");
    } else {
      display.print("PASSAGEM OK!");
    }
  }

  display.display();
}

// ==============================================================================
// 12. SETUP
// ==============================================================================
void setup() {
  Serial.begin(115200);
  delay(500);

  Serial.println("\n========================================================");
  Serial.println("  CONTROLE DE PASSAGEIROS - SISTEMA DE ALTA VELOCIDADE  ");
  Serial.println("  Operadora: VIVO 4G | Google BigQuery: controle-passageiros");
  Serial.println("========================================================");
  Serial.printf(" [SENSORES] S1 (Externo) -> GPIO %d | S2 (Interno) -> GPIO %d\n", PIN_SENSOR_1, PIN_SENSOR_2);
  Serial.printf(" [OLED I2C] SDA -> GPIO %d | SCL -> GPIO %d\n", PIN_OLED_SDA, PIN_OLED_SCL);
  Serial.printf(" [SIM7600]  PWRKEY: %d | RX: %d | TX: %d\n", PIN_SIM_PWRKEY, PIN_SIM_RX, PIN_SIM_TX);
  Serial.println("--------------------------------------------------------");
  Serial.println(" [COMANDOS DO MONITOR SERIAL]");
  Serial.println("   'i' -> Inverte sentido dos sensores (S1 <-> S2)");
  Serial.println("   'd' -> Liga/Desliga Diagnostico ao vivo dos feixes");
  Serial.println("   'r' -> Zera contadores de passageiros");
  Serial.println("   'm' -> Exibe status da memoria Flash (eventos offline)");
  Serial.println("   'g' -> Diagnostico GPS e 4G");
  Serial.println("========================================================\n");

  pinMode(PIN_SENSOR_1, INPUT_PULLUP);
  pinMode(PIN_SENSOR_2, INPUT_PULLUP);

  inicializarDisplay();

  // Inicializacao da memoria Flash nao-volatil LittleFS
  inicializarMemoriaFlash();
  mutexFlash = xSemaphoreCreateMutex();

  simSerial.begin(SIM_BAUD, SERIAL_8N1, PIN_SIM_RX, PIN_SIM_TX);
  ligarSIM7600();

  filaTelemetria = xQueueCreate(20, sizeof(EventoTelemetria));

  xTaskCreatePinnedToCore(
    tarefaTelemetriaCore0,
    "Telemetria4G_Task",
    8192,
    NULL,
    1,
    NULL,
    0 // Executa exclusivamente no Core 0
  );

  Serial.println("\n[PRONTO] Monitoramento ativo com latencia instantanea (5ms debounce)!\n");
}

// ==============================================================================
// 13. LEITURA ULTRA-RÁPIDA DOS FEIXES (CORE 1)
// ==============================================================================
void lerSensores() {
  int raw1 = digitalRead(PIN_SENSOR_1);
  int raw2 = digitalRead(PIN_SENSOR_2);
  unsigned long agora = millis();

  bool l1 = (raw1 == OBSTACULO_DETECTADO);
  if (l1 != s1_anterior) {
    s1_ultimo_tempo = agora;
    s1_anterior = l1;
  }
  if ((agora - s1_ultimo_tempo) >= DEBOUNCE_TIME_MS) {
    s1_ativo = l1;
  }

  bool l2 = (raw2 == OBSTACULO_DETECTADO);
  if (l2 != s2_anterior) {
    s2_ultimo_tempo = agora;
    s2_anterior = l2;
  }
  if ((agora - s2_ultimo_tempo) >= DEBOUNCE_TIME_MS) {
    s2_ativo = l2;
  }

  // Diagnóstico ao vivo no terminal (caso ativado com 'd')
  if (modoDiagnosticoSensores && (agora - ultimoPrintDiag > 200)) {
    ultimoPrintDiag = agora;
    Serial.printf("[DIAG] S1 (GPIO %d): %s | S2 (GPIO %d): %s | Estado: %d\n",
                  PIN_SENSOR_1, s1_ativo ? "[OBSTACULO]" : "[LIVRE]    ",
                  PIN_SENSOR_2, s2_ativo ? "[OBSTACULO]" : "[LIVRE]    ",
                  estadoAtual);
  }
}

// ==============================================================================
// 14. MÁQUINA DE ESTADOS BIDIRECIONAL DE ALTA RESPOSTA (CORE 1)
// ==============================================================================
void processarPassagem() {
  unsigned long agora = millis();

  // Aplica inversão de sensores caso configurado
  bool ativo_externo = inverterSentidoSensores ? s2_ativo : s1_ativo;
  bool ativo_interno = inverterSentidoSensores ? s1_ativo : s2_ativo;

  // Timeout para cancelar travessias incompletas (ex: pessoa colocou o pé e desistiu)
  if ((estadoAtual == ESTADO_AGUARDANDO_S2 || estadoAtual == ESTADO_AGUARDANDO_S1) &&
      (agora - tempoInicioPassagem > TIMEOUT_PASSAGEM_MS)) {
    statusUltimoEvento = "PASSAGEM CANCELADA";
    tempoAlertaEvento = agora;
    Serial.println("\n[TIMEOUT] Travessia cancelada (feixe liberado sem conclusao).\n");
    estadoAtual = ESTADO_OCIOSO;
  }

  switch (estadoAtual) {
    case ESTADO_OCIOSO:
      if (ativo_externo && !ativo_interno) {
        // Feixe externo acionado primeiro -> Início de Entrada
        estadoAtual = ESTADO_AGUARDANDO_S2;
        tempoInicioPassagem = agora;
        Serial.println("[DETECCAO] >> Feixe EXTERNO (Degrau) acionado! Aguardando corredor...");
      } else if (ativo_interno && !ativo_externo) {
        // Feixe interno acionado primeiro -> Início de Saída
        estadoAtual = ESTADO_AGUARDANDO_S1;
        tempoInicioPassagem = agora;
        Serial.println("[DETECCAO] << Feixe INTERNO (Corredor) acionado! Aguardando degrau...");
      }
      break;

    case ESTADO_AGUARDANDO_S2: // Pessoa se movendo de fora para dentro (ENTRADA)
      if (ativo_interno) {
        // Atingiu o segundo feixe -> ENTRADA CONFIRMADA IMEDIATAMENTE!
        totalEntradas++;
        passageirosABordo++;
        statusUltimoEvento = "+ ENTRADA REGISTRADA";
        tempoAlertaEvento = agora;
        tempoBloqueioPassagem = agora + JANELA_BLOQUEIO_MS;
        estadoAtual = ESTADO_PASSAGEM_BLOQUEIO;
        registrarEventoGeorreferenciado("ENTRADA");
      }
      break;

    case ESTADO_AGUARDANDO_S1: // Pessoa se movendo de dentro para fora (SAÍDA)
      if (ativo_externo) {
        // Atingiu o segundo feixe -> SAÍDA CONFIRMADA IMEDIATAMENTE!
        totalSaidas++;
        if (passageirosABordo > 0) passageirosABordo--;
        statusUltimoEvento = "- SAIDA REGISTRADA";
        tempoAlertaEvento = agora;
        tempoBloqueioPassagem = agora + JANELA_BLOQUEIO_MS;
        estadoAtual = ESTADO_PASSAGEM_BLOQUEIO;
        registrarEventoGeorreferenciado("SAIDA");
      }
      break;

    case ESTADO_PASSAGEM_BLOQUEIO:
      // Aguarda desocupação completa dos feixes e o fim da janela anti-repique
      if (!ativo_externo && !ativo_interno && (agora >= tempoBloqueioPassagem)) {
        estadoAtual = ESTADO_OCIOSO;
      }
      break;
  }
}

// ==============================================================================
// 15. COMANDOS VIA SERIAL
// ==============================================================================
void checarComandosSerial() {
  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') {
      totalEntradas = 0;
      totalSaidas = 0;
      passageirosABordo = 0;
      estadoAtual = ESTADO_OCIOSO;
      statusUltimoEvento = "CONTADORES ZERADOS";
      tempoAlertaEvento = millis();
      Serial.println("\n[RESET] Contadores reiniciados para zero!\n");
      enfileirarEventoTelemetria("RESET");
    } else if (c == 'i' || c == 'I') {
      inverterSentidoSensores = !inverterSentidoSensores;
      Serial.printf("\n[CONFIG] Sentido dos sensores invertido! Modo Invertido: %s\n\n",
                    inverterSentidoSensores ? "ATIVADO (S2=Ext, S1=Int)" : "PADRAO (S1=Ext, S2=Int)");
    } else if (c == 'd' || c == 'D') {
      modoDiagnosticoSensores = !modoDiagnosticoSensores;
      Serial.printf("\n[DIAGNOSTICO] Leitura ao vivo dos feixes: %s\n\n",
                    modoDiagnosticoSensores ? "LIGADA" : "DESLIGADA");
    } else if (c == 'm' || c == 'M') {
      Serial.println("\n--- STATUS DA MEMORIA FLASH (STORE & FORWARD) ---");
      Serial.printf(" LittleFS Ativo   : %s\n", littleFsIniciado ? "SIM" : "NAO");
      Serial.printf(" Eventos na Flash : %d pendentes de envio\n", totalEventosMemoria);
      if (littleFsIniciado) {
        size_t totalBytes = LittleFS.totalBytes();
        size_t usedBytes = LittleFS.usedBytes();
        Serial.printf(" Espaco Flash     : %u KB usados de %u KB totais\n", (unsigned int)(usedBytes / 1024), (unsigned int)(totalBytes / 1024));
      }
      Serial.println("-------------------------------------------------\n");
    } else if (c == 'g' || c == 'G') {
      Serial.println("\n--- DIAGNOSTICO DO GPS E 4G VIVO ---");
      Serial.printf(" Fix GPS     : %s\n", infoGPS.fixValido ? "SIM (Sincronizado)" : "NAO (Buscando)");
      Serial.printf(" Rede 4G     : %s\n", rede4GConectada ? "VIVO ONLINE" : "OFFLINE");
      Serial.printf(" Ultimo HTTP : %d\n", statusUltimoHTTP);
      if (infoGPS.fixValido) {
        Serial.printf(" Coordenadas : %.6f, %.6f\n", infoGPS.latitude, infoGPS.longitude);
        Serial.printf(" Google Maps : %s\n", infoGPS.linkMaps.c_str());
      }
      Serial.println("------------------------------------\n");
    }
  }
}

// ==============================================================================
// 16. LOOP PRINCIPAL (EXECUTA NO CORE 1)
// ==============================================================================
void loop() {
  lerSensores();           // Leitura a 5ms
  processarPassagem();     // FSM instantânea
  atualizarTelaOLED();     // Display a 10 FPS
  checarComandosSerial();  // Comandos interativos
}
