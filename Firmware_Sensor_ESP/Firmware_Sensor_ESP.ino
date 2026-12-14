/**********************************************************************************
 * PROJETO: CONTROLE DE PASSAGEIROS (ÔNIBUS / VAN) - TRANSMISSOR DA PORTA
 * HARDWARE: Placa-Mãe Personalizada + Freenove ESP32-S3 WROOM (8MB Flash / OPI PSRAM)
 * SENSORES: 2x Infravermelhos E18-D80NK (NPN Coletor Aberto)
 * COMUNICAÇÃO LOCAL: ESP-NOW (2.4 GHz direto com o Display JC3248W535 do Motorista)
 * TELEMETRIA / GEOLOCALIZAÇÃO / OTA: Módulo 4G/GPS SIM7600SA
 * NUVEM TELEMETRIA: Google Cloud Platform (GCP) - BigQuery (controle-passageiros-511515)
 * SERVIDOR OTA REMOTO: GitHub (raw.githubusercontent.com via HTTPS 4G SIM7600)
 *
 * MELHORIAS DESTA VERSÃO:
 *  1. Bloqueio inteligente por velocidade: desconsidera acionamentos na escada acima de 5.0 km/h.
 *  2. Mapeamento de rota de alta precisão: grava ponto GPS a cada 50m e envia em lote a cada 30s.
 *  3. Atualização Remota via GitHub (OTA 100% pelo 4G SIM7600): download em blocos com CRC32 + MD5
 *     e preservação automática da contagem de passageiros em memória NVS após reinicialização.
 *  4. Ordem Cronológica Estrita (FIFO) + Idempotência: descarrega eventos offline (LittleFS) ANTES
 *     de eventos ao vivo, preserva timestamp com milissegundos da passagem e evita duplicatas no 4G.
 *
 * MAPEAMENTO DE PINOS:
 *  - Sensor 1 (Feixe Externo / Degrau):   GPIO 4  (Pino 3 da barra esquerda)
 *  - Sensor 2 (Feixe Interno / Corredor):  GPIO 5  (Pino 4 da barra esquerda)
 *  - SIM7600SA PWRKEY:                    GPIO 8  (Pulso para ligar o módulo)
 *  - SIM7600SA RX_ESP (ESP32 RX <- TX):   GPIO 17
 *  - SIM7600SA TX_ESP (ESP32 TX -> RX):   GPIO 18
 *
 * ARQUITETURA DUAL-CORE:
 *  - CORE 1: Leitura instantânea dos feixes E18-D80NK (5ms), FSM com trava de velocidade e ESP-NOW
 *  - CORE 0: Modem 4G SIM7600SA, GNSS 50m, Lote 30s, LittleFS offline, BigQuery e OTA via GitHub
 **********************************************************************************/

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include <math.h>
#include <time.h>
#include "ProtocoloComum.h"

// ==============================================================================
// 1. VERSÃO DO FIRMWARE & REPOSITÓRIO GITHUB (OTA REMOTO VIA 4G VIVO)
// ==============================================================================
#define FIRMWARE_VERSION        "1.1.1"

// Preencha com seu usuário e nome do repositório criado no GitHub:
const char* GITHUB_USUARIO      = "rbttechdatabase-dev";       // Organização/Usuário GitHub
const char* GITHUB_REPOSITORIO  = "ota-controle-passageiros";  // Nome do repositório
const char* GITHUB_BRANCH       = "main";                      // Branch padrão ("main")
const char* GITHUB_TOKEN        = "";                          // "" p/ repositório Público (recomendado)

// ==============================================================================
// CONFIGURAÇÕES DO GOOGLE CLOUD (BIGQUERY) & REDE MÓVEL 4G VIVO
// ==============================================================================
const char* GCP_PROJECT_ID      = "controle-passageiros-511515";
const char* CLOUD_FUNCTION_URL  = "https://registrar-passagem-188002135994.southamerica-east1.run.app";
const char* API_TOKEN           = "VAN_PASSAGEIROS_SEC_2026";
const char* VEICULO_ID          = "BUS_01";

// Configuração da Operadora VIVO
const char* APN_OPERADORA       = "zap.vivo.com.br";
const char* APN_USER            = "";
const char* APN_PASS            = "";

// ==============================================================================
// 2. MAPEAMENTO DE PINOS
// ==============================================================================
#define PIN_SENSOR_1          4    // Sensor 1 (Degrau / Externo)
#define PIN_SENSOR_2          5    // Sensor 2 (Corredor / Interno)

// Módulo 4G/GPS SIM7600SA
#define PIN_SIM_PWRKEY        8    // Liga/Desliga SIM7600
#define PIN_SIM_RX            17   // ESP32 RX (Conectado ao TX do SIM7600)
#define PIN_SIM_TX            18   // ESP32 TX (Conectado ao RX do SIM7600)
#define SIM_BAUD              115200

HardwareSerial simSerial(1);       // UART 1 dedicada para comunicação com o SIM7600

// ==============================================================================
// 3. PARÂMETROS TEMPORAIS, TRAVA DE VELOCIDADE, ROTA 50M E OTA
// ==============================================================================
const unsigned long DEBOUNCE_TIME_MS             = 5;      // 5ms: instantâneo, captura passagem rápida
const unsigned long TIMEOUT_PASSAGEM_MS          = 2000;   // 2s: tempo máximo entre feixes
const unsigned long JANELA_BLOQUEIO_MS           = 350;    // 350ms: evita dupla contagem da segunda perna
const unsigned long ESPNOW_HEARTBEAT_MS          = 250;    // Envia status completo à tela a cada 250ms (4x por segundo)
const unsigned long GPS_POLL_INTERVAL_MS         = 1500;   // Consulta GNSS a cada 1.5 seg
const unsigned long INTERVALO_ENVIO_PERIODICO_MS = 300000; // 5 minutos (300.000 ms) entre disparos periódicos parado

// 1ª Melhoria: Bloqueio de contagem com o ônibus em movimento (líder na escada)
const float VELOCIDADE_MAX_CONTAGEM_KMH          = 5.0f;   // Até 5.0 km/h conta normal; acima disso ignora escada

// 2ª Melhoria: Mapeamento de rota a cada 50m com envio em lote a cada 30s
const double DISTANCIA_MIN_ROTA_M                = 50.0;   // Registra coordenada da rota a cada 50 metros andados
const float VELOCIDADE_MIN_ROTA_KMH              = 2.0f;   // Filtra oscilação estática de GPS parado
const unsigned long INTERVALO_LOTE_ROTA_MS       = 30000;  // Despacha os pontos de 50m acumulados a cada 30 segundos
#define MAX_PONTOS_LOTE_ROTA                     20        // Despacha antes se atingir 20 pontos (1 km percorrido)

// 3ª Melhoria: Atualização Remota OTA via 4G SIM7600
const unsigned long INTERVALO_CHECAGEM_OTA_MS    = 300000; // Checagem preventiva de OTA a cada 5 min
const size_t OTA_CHUNK_RAW_BYTES                 = 6144;   // 6 KB binários por bloco (8 KB Base64 + CRC32)
const int OTA_MAX_TENTATIVAS_BLOCO               = 5;      // Retentativas por bloco em caso de oscilação 4G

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
  ESTADO_AGUARDANDO_S2,        // Feixe externo acionou primeiro -> Iniciando ENTRADA
  ESTADO_AGUARDANDO_S1,        // Feixe interno acionou primeiro -> Iniciando SAÍDA
  ESTADO_PASSAGEM_BLOQUEIO,    // Evento confirmado -> aguarda liberação dos feixes
  ESTADO_AGUARDANDO_LIBERACAO  // Pessoa parada na escada / fim de bloqueio -> aguarda liberar ambos os feixes
};

volatile EstadoPassagem estadoAtual = ESTADO_OCIOSO;
unsigned long tempoInicioPassagem = 0;
unsigned long tempoBloqueioPassagem = 0;
bool bloqueioMovimentoAtivo = false;
bool inverterSentidoSensores = false; // Pode ser alternado via serial ou touch da tela
bool modoDiagnosticoSensores = false; // Pode ser ativado via comando 'd'
unsigned long ultimoPrintDiag = 0;

// Contadores de fluxo (persistidos em NVS contra quedas de energia e reboots de OTA)
volatile int totalEntradas       = 0;
volatile int totalSaidas         = 0;
volatile int passageirosABordo   = 0;

String statusUltimoEvento = "PORTA LIVRE";
unsigned long tempoAlertaEvento = 0;
unsigned long ultimoEnvioHeartbeatEspNow = 0;
uint32_t seqPacoteEspNow = 0;

// Persistência não-volátil NVS para contadores, sequência monotônica e controle anti-loop de OTA
Preferences prefsSistema;
String ultimoMd5OtaInstalado = "";
String versaoAnteriorPosOta  = "";
volatile uint32_t seqEventoGlobal = 0;
portMUX_TYPE muxSeqEvento = portMUX_INITIALIZER_UNLOCKED;

// ==============================================================================
// 5. ESTRUTURA DE TELEMETRIA, GPS, ROTA 50M E FILA FREERTOS
// ==============================================================================
struct DadosGPS {
  volatile bool fixValido;
  volatile double latitude;
  volatile double longitude;
  volatile float velocidadeKmH;
  char dataUTC[16];
  char horaUTC[16];
};

DadosGPS infoGPS = { false, 0.0, 0.0, 0.0f, "", "" };
bool sim7600Iniciado = false;
unsigned long ultimoFixGpsOkMs = 0;
unsigned long ultimaChecagemEstadoGpsMs = 0;
unsigned long ultimoReinicioGpsMs = 0;
const unsigned long INTERVALO_CHECAGEM_ESTADO_GPS_MS  = 30000;  // Verifica AT+CGPS? a cada 30s quando sem fix
const unsigned long INTERVALO_REINICIO_GPS_TRAVADO_MS = 600000; // Reinicia motor GNSS se ficar >10 min sem fix

// Controle de âncora espacial para cálculo Haversine de 50 metros
bool ancoraRotaDefinida = false;
double ultimaLatRota    = 0.0;
double ultimaLonRota    = 0.0;

// Estado da Conexão 4G e OTA
volatile bool rede4GConectada             = false;
unsigned long ultimaTentativa4GFalhaMs    = 0;     // Cooldown para não travar fila durante sombra 4G
volatile int statusUltimoHTTP             = 0;     // Ex: 200 = Sucesso BigQuery
volatile bool enviandoHTTP                = false;
volatile bool otaEmAndamento              = false;
volatile bool otaSolicitadaPeloServidor   = false;
volatile bool otaSolicitadaManual         = false;

struct EventoTelemetria {
  char tipoEvento[16];       // "ENTRADA", "SAIDA", "ROTA", "PERIODICO", "RESET", "MANUAL", "OTA_OK"
  int totalEntradas;
  int totalSaidas;
  int passageirosABordo;
  double latitude;
  double longitude;
  float velocidadeKmH;
  bool fixValido;
  char horarioBrasilia[24];  // Timestamp exato ("YYYY-MM-DD HH:MM:SS") do momento em que o evento ocorreu
  uint16_t msEvento;         // Milissegundo exato (0..999) dentro do segundo para ordenação sub-segundo
  uint32_t seqEvento;        // Contador monotônico global (persistido em NVS) para ordem FIFO e deduplicação
  unsigned long uptimeMs;    // millis() da captura (permite retro-calcular horário se o RTC sincronizar depois)
};

QueueHandle_t filaTelemetria = NULL;

// Buffer em RAM para acumular os pontos de rota (50m) e enviar em lote a cada 30s
EventoTelemetria bufferRotaLote[MAX_PONTOS_LOTE_ROTA];
int qtdPontosRotaLote = 0;

// ==============================================================================
// GESTÃO DE ARMAZENAMENTO OFFLINE NÃO-VOLÁTIL (LITTLEFS)
// ==============================================================================
const char* ARQUIVO_OFFLINE       = "/eventos_offline.csv";
const char* ARQUIVO_OFFLINE_TMP   = "/eventos_offline.tmp";
bool littleFsIniciado             = false;
volatile int totalEventosMemoria  = 0;
SemaphoreHandle_t mutexFlash      = NULL;

// Protótipos
void carregarEstadoNVS();
void salvarContadoresNVS();
uint32_t gerarProximoSeqEvento();
void capturarHorarioBrasiliaEvento(EventoTelemetria &ev);
void preencherHorarioRetroativoSeNecessario(EventoTelemetria &ev);
void enfileirarEventoTelemetria(const char* tipo);
void despacharEventoComOrdemFifo(EventoTelemetria &ev);
void tarefaTelemetriaCore0(void *pvParameters);
bool salvarEventoFlash(const EventoTelemetria &ev);
void descarregarEventosFlash();
void limparMemoriaFlash();
void sincronizarRelogioInterno();
String obterHorarioBrasilia();
void transmitirStatusEspNow(TipoMsgSensor tipo);
void verificarEExecutarOTA(bool forcarVerificacao);

// ==============================================================================
// PERSISTÊNCIA EM NVS (PREFERENCES) - PRESERVA CONTADORES ENTRE REBOOTS E OTA
// ==============================================================================
void carregarEstadoNVS() {
  if (prefsSistema.begin("frota_nvs", false)) {
    totalEntradas           = prefsSistema.getInt("entradas", 0);
    totalSaidas             = prefsSistema.getInt("saidas", 0);
    passageirosABordo       = prefsSistema.getInt("abordo", 0);
    inverterSentidoSensores = prefsSistema.getBool("invertido", false);
    seqEventoGlobal         = prefsSistema.getUInt("seq_ev", 0);
    ultimoMd5OtaInstalado   = prefsSistema.getString("ota_md5", "");
    versaoAnteriorPosOta    = prefsSistema.getString("ota_ant", "");

    if (versaoAnteriorPosOta.length() > 0) {
      // Limpa o marcador pós-OTA para reportar apenas uma vez no boot
      prefsSistema.putString("ota_ant", "");
      Serial.printf("[NVS / OTA] >>> Atualizacao OTA concluida com sucesso: v%s -> v%s! <<<\n",
                    versaoAnteriorPosOta.c_str(), FIRMWARE_VERSION);
    }

    Serial.printf("[NVS] Estado restaurado -> A Bordo: %d | IN: %d | OUT: %d | Seq: %lu | Invertido: %s\n",
                  passageirosABordo, totalEntradas, totalSaidas, (unsigned long)seqEventoGlobal,
                  inverterSentidoSensores ? "SIM" : "NAO");
  }
}

void salvarContadoresNVS() {
  prefsSistema.putInt("entradas", totalEntradas);
  prefsSistema.putInt("saidas", totalSaidas);
  prefsSistema.putInt("abordo", passageirosABordo);
  prefsSistema.putBool("invertido", inverterSentidoSensores);
  prefsSistema.putUInt("seq_ev", seqEventoGlobal);
}

uint32_t gerarProximoSeqEvento() {
  portENTER_CRITICAL(&muxSeqEvento);
  uint32_t proximo = ++seqEventoGlobal;
  portEXIT_CRITICAL(&muxSeqEvento);
  prefsSistema.putUInt("seq_ev", proximo);
  return proximo;
}

// ==============================================================================
// 6. FUNÇÕES ESP-NOW (COMUNICAÇÃO COM A TELA JC3248W535)
// ==============================================================================
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
void onEspNowRecv(const esp_now_recv_info_t *esp_now_info, const uint8_t *data, int data_len) {
#else
void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int data_len) {
#endif
  if (data_len == sizeof(PacoteComandoDisplay)) {
    PacoteComandoDisplay cmd;
    memcpy(&cmd, data, sizeof(cmd));

    if (cmd.magic != ESPNOW_MAGIC_NUMBER) {
      Serial.println("[ESP-NOW ERRO] Pacote de comando rejeitado: Magic Number invalido.");
      return;
    }

    Serial.printf("[ESP-NOW COMANDO RECEBIDO] Tipo: 0x%02X | Seq: %u\n", cmd.tipoComando, cmd.seqComando);

    switch (cmd.tipoComando) {
      case CMD_ZERAR_CONTADORES:
        totalEntradas = 0;
        totalSaidas = 0;
        passageirosABordo = 0;
        estadoAtual = ESTADO_OCIOSO;
        qtdPontosRotaLote = 0;
        if (filaTelemetria != NULL) xQueueReset(filaTelemetria);
        salvarContadoresNVS();
        statusUltimoEvento = "CONTADORES ZERADOS VIA TELA";
        tempoAlertaEvento = millis();
        Serial.println("\n[RESET REMOTO] Motorista zerou os contadores atraves da tela touch!\n");
        limparMemoriaFlash();
        enfileirarEventoTelemetria("RESET");
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
        break;

      case CMD_INVERTER_SENTIDO:
        inverterSentidoSensores = !inverterSentidoSensores;
        salvarContadoresNVS();
        statusUltimoEvento = inverterSentidoSensores ? "MODO INVERTIDO" : "MODO NORMAL";
        tempoAlertaEvento = millis();
        Serial.printf("\n[CONFIG REMOTA] Sentido invertido via tela touch: %s\n\n",
                      inverterSentidoSensores ? "ATIVADO" : "PADRAO");
        transmitirStatusEspNow(MSG_ACK_COMANDO);
        break;

      case CMD_FORCAR_SINCRONIA:
        Serial.println("[SINCRONIA REMOTA] Disparando envio imediato para Cloud BigQuery...");
        enfileirarEventoTelemetria("MANUAL");
        transmitirStatusEspNow(MSG_ACK_COMANDO);
        break;

      case CMD_SOLICITAR_STATUS:
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
        break;

      default:
        Serial.printf("[ESP-NOW AVISO] Comando desconhecido: 0x%02X\n", cmd.tipoComando);
        break;
    }
  }
}

void inicializarEspNow() {
  Serial.println("[ESP-NOW] Inicializando radio Wi-Fi no canal fixo 1...");

  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false); // Desativa economia de energia para evitar latencia e perda de pacotes
  WiFi.disconnect();

  // Força o canal Wi-Fi 1 para garantir compatibilidade com o ESP-NOW da tela
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(CANAL_WIFI_PADRAO, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESP-NOW ERRO] Falha critica ao iniciar ESP-NOW!");
    return;
  }

  esp_now_register_recv_cb(onEspNowRecv);

  // Registra o peer de Broadcast (FF:FF:FF:FF:FF:FF)
  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, ENDERECO_BROADCAST, 6);
  peerInfo.channel = CANAL_WIFI_PADRAO;
  peerInfo.encrypt = false;

  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("[ESP-NOW AVISO] Falha ao adicionar peer de broadcast.");
  } else {
    Serial.println("[ESP-NOW] Conectado via Broadcast! Pronto para transmitir a tela.");
  }
}

void transmitirStatusEspNow(TipoMsgSensor tipo) {
  PacoteStatusSensor pkt;
  pkt.magic                 = ESPNOW_MAGIC_NUMBER;
  pkt.tipoMsg               = (uint8_t)tipo;
  pkt.seqNumero             = ++seqPacoteEspNow;
  pkt.uptimeSegundos        = millis() / 1000;

  pkt.totalEntradas         = totalEntradas;
  pkt.totalSaidas           = totalSaidas;
  pkt.passageirosABordo     = passageirosABordo;

  // Estado da porta (compatível 100% com o protocolo binário da tela)
  if (estadoAtual == ESTADO_OCIOSO || estadoAtual == ESTADO_AGUARDANDO_LIBERACAO) {
    pkt.estadoPorta = PORTA_LIVRE;
  } else if (estadoAtual == ESTADO_AGUARDANDO_S2) {
    pkt.estadoPorta = PORTA_PASSAGEIRO_ENTRANDO;
  } else if (estadoAtual == ESTADO_AGUARDANDO_S1) {
    pkt.estadoPorta = PORTA_PASSAGEIRO_SAINDO;
  } else {
    pkt.estadoPorta = PORTA_BLOQUEIO_ANTI_DUPLO;
  }

  pkt.s1_ativo              = s1_ativo ? 1 : 0;
  pkt.s2_ativo              = s2_ativo ? 1 : 0;
  pkt.sentidoInvertido      = inverterSentidoSensores ? 1 : 0;

  pkt.rede4GConectada       = rede4GConectada ? 1 : 0;
  pkt.enviandoHTTP          = (enviandoHTTP || otaEmAndamento) ? 1 : 0;
  pkt.statusUltimoHTTP      = statusUltimoHTTP;
  pkt.eventosOfflineMemoria = (uint16_t)(totalEventosMemoria + qtdPontosRotaLote);

  pkt.gpsFixValido          = infoGPS.fixValido ? 1 : 0;
  pkt.velocidadeKmH         = infoGPS.velocidadeKmH;
  pkt.latitude              = (float)infoGPS.latitude;
  pkt.longitude             = (float)infoGPS.longitude;

  esp_now_send(ENDERECO_BROADCAST, (uint8_t*)&pkt, sizeof(pkt));
}

// ==============================================================================
// 7. FUNÇÕES DE BAIXO NÍVEL DO SIM7600 (COMANDOS AT)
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

bool modemEstaRespondendo() {
  for (int i = 0; i < 3; i++) {
    while (simSerial.available()) simSerial.read();
    simSerial.println("AT");
    unsigned long start = millis();
    while (millis() - start < 500) {
      if (simSerial.available()) {
        String resp = simSerial.readString();
        if (resp.indexOf("OK") != -1) return true;
      }
      delay(20);
    }
  }
  return false;
}

bool ativarGPS() {
  // Garante que o proprio SIM7600 religue o motor GNSS apos qualquer oscilacao/reset de energia
  enviarComandoAT("AT+CGPSAUTO=1", 1000);

  String respCheck = enviarComandoAT("AT+CGPS?", 1000);
  if (respCheck.indexOf("+CGPS: 1") != -1) {
    Serial.println("[SIM7600] GPS ja estava ativo!");
    sim7600Iniciado = true;
    return true;
  }

  String respGPS = enviarComandoAT("AT+CGPS=1,1", 2000);
  if (respGPS.indexOf("OK") != -1 || respGPS.indexOf("already") != -1) {
    Serial.println("[SIM7600] >>> GPS ativado com sucesso (Standalone + Auto-Start)! <<<");
    sim7600Iniciado = true;
    return true;
  }

  String respGPS2 = enviarComandoAT("AT+CGPS=1", 1000);
  if (respGPS2.indexOf("OK") != -1 || respGPS2.indexOf("already") != -1) {
    Serial.println("[SIM7600] >>> GPS ativado com sucesso! <<<");
    sim7600Iniciado = true;
    return true;
  }

  Serial.println("[SIM7600 AVISO] Falha ao ativar GPS agora. Watchdog tentara novamente automaticamente.");
  sim7600Iniciado = true;
  return false;
}

void verificarERecuperarGPS() {
  if (otaEmAndamento) return;

  unsigned long agora = millis();
  if (infoGPS.fixValido) {
    ultimoFixGpsOkMs = agora;
    return;
  }

  if (agora - ultimaChecagemEstadoGpsMs < INTERVALO_CHECAGEM_ESTADO_GPS_MS) {
    return;
  }
  ultimaChecagemEstadoGpsMs = agora;

  String respCheck = enviarComandoAT("AT+CGPS?", 1000);
  if (respCheck.indexOf("+CGPS: 1") == -1) {
    Serial.println("\n[WATCHDOG GPS] Motor GNSS encontrado DESLIGADO (possivel reset do SIM7600)! Reativando...");
    enviarComandoAT("ATE0", 500);
    enviarComandoAT("AT+CTZU=1", 1000);
    ativarGPS();
    ultimoReinicioGpsMs = agora;
    return;
  }

  // Se o GNSS reporta ligado (+CGPS: 1), mas esta sem fix continuo ha >10 min, reinicia o motor GNSS
  if ((agora - ultimoFixGpsOkMs >= INTERVALO_REINICIO_GPS_TRAVADO_MS) &&
      (agora - ultimoReinicioGpsMs >= INTERVALO_REINICIO_GPS_TRAVADO_MS)) {
    Serial.println("\n[WATCHDOG GPS] GPS sem fix ha >10 min apesar de ativo. Reiniciando motor GNSS (AT+CGPS=0 -> 1,1)...");
    enviarComandoAT("AT+CGPS=0", 2000);
    vTaskDelay(pdMS_TO_TICKS(1000));
    ativarGPS();
    ultimoReinicioGpsMs = millis();
  }
}

void ligarSIM7600() {
  Serial.println("[SIM7600] Verificando se modem ja esta ligado e respondendo...");
  pinMode(PIN_SIM_PWRKEY, OUTPUT);
  digitalWrite(PIN_SIM_PWRKEY, HIGH);
  delay(100);

  if (modemEstaRespondendo()) {
    Serial.println("[SIM7600] Modulo ja estava ligado e respondendo aos comandos AT!");
  } else {
    Serial.println("[SIM7600] Modulo desligado. Enviando pulso PWRKEY (1.2s)...");
    digitalWrite(PIN_SIM_PWRKEY, LOW);
    delay(1200);
    digitalWrite(PIN_SIM_PWRKEY, HIGH);
    delay(4000); // Aguarda boot do modem

    if (modemEstaRespondendo()) {
      Serial.println("[SIM7600] Modulo ligado com sucesso via PWRKEY!");
    } else {
      Serial.println("[SIM7600 AVISO] Modulo ainda nao respondeu. Verifique alimentacao externa.");
    }
  }

  enviarComandoAT("ATE0", 500);
  enviarComandoAT("AT+CTZU=1", 1000); // Sincroniza fuso horario e relogio automaticamente com a rede celular Vivo

  Serial.println("[SIM7600] Ativando motor GNSS / GPS...");
  ativarGPS();
}

// ==============================================================================
// 8. GERENCIAMENTO DA CONEXÃO DE DADOS 4G LTE VIVO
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

  // Configuração SSL / TLS 1.2 + SNI (obrigatório para GitHub raw.githubusercontent.com e Google Cloud)
  enviarComandoAT("AT+CSSLCFG=\"sslversion\",0,4", 1000);      // TLS 1.2
  enviarComandoAT("AT+CSSLCFG=\"authmode\",0,0", 1000);        // Desativa checagem estrita de CA local no modem
  enviarComandoAT("AT+CSSLCFG=\"ignorelocaltime\",0,1", 1000);
  enviarComandoAT("AT+CSSLCFG=\"enableSNI\",0,1", 1000);       // Habilita SNI exigido pela CDN Fastly do GitHub

  // Abre a pilha de sockets de rede
  String respNet = enviarComandoAT("AT+NETOPEN", 5000);
  if (respNet.indexOf("OK") != -1 || respNet.indexOf("already") != -1) {
    Serial.println("[SIM7600 4G] >>> Rede VIVO 4G CONECTADA com Sucesso! <<<");
    enviarComandoAT("AT+IPADDR", 2000);
    rede4GConectada = true;
    ultimaTentativa4GFalhaMs = 0;
    sincronizarRelogioInterno(); // Sincroniza relógio da operadora celular imediatamente
    return true;
  } else {
    Serial.println("[SIM7600 4G AVISO] Conexao IP pendente. Tentando novamente em segundo plano...");
    rede4GConectada = false;
    ultimaTentativa4GFalhaMs = millis();
    return false;
  }
}

// ==============================================================================
// 9. RELÓGIO DE BRASÍLIA E ENVIO HTTPS (UNITÁRIO + LOTE + DETECÇÃO DE OTA)
// ==============================================================================
volatile time_t rtcEpochBase = 0;
volatile unsigned long rtcMillisBase = 0;

void sincronizarRelogioInterno() {
  // 1. Tenta obter horario sincronizado pela torre celular da Vivo (AT+CCLK?)
  String resp = enviarComandoAT("AT+CCLK?", 1000);
  int idx = resp.indexOf("+CCLK: \"");
  if (idx != -1) {
    int fim = resp.indexOf('"', idx + 8);
    if (fim != -1) {
      String clk = resp.substring(idx + 8, fim); // ex: "26/10/27,16:15:00-12"
      if (clk.length() >= 17 && !clk.startsWith("80/") && !clk.startsWith("04/")) {
        struct tm t;
        memset(&t, 0, sizeof(struct tm));
        int ano2d = clk.substring(0, 2).toInt();
        t.tm_year = (2000 + ano2d) - 1900;
        t.tm_mon  = clk.substring(3, 5).toInt() - 1;
        t.tm_mday = clk.substring(6, 8).toInt();
        t.tm_hour = clk.substring(9, 11).toInt();
        t.tm_min  = clk.substring(12, 14).toInt();
        t.tm_sec  = clk.substring(15, 17).toInt();

        time_t ep = mktime(&t);
        if (ep > 1700000000) {
          rtcEpochBase = ep;
          rtcMillisBase = millis();
          Serial.printf("[RTC SYNC] Relogio sincronizado com a rede celular Vivo: %04d-%02d-%02d %02d:%02d:%02d\n",
                        t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
          return;
        }
      }
    }
  }

  // 2. Fallback: Converte horario UTC do GPS para Horario de Brasilia (UTC-3)
  if (infoGPS.fixValido && strlen(infoGPS.dataUTC) >= 6 && strlen(infoGPS.horaUTC) >= 6) {
    String sData = String(infoGPS.dataUTC);
    String sHora = String(infoGPS.horaUTC);
    int dia   = sData.substring(0, 2).toInt();
    int mes   = sData.substring(2, 4).toInt();
    int ano2d = sData.substring(4, 6).toInt();
    int hora  = sHora.substring(0, 2).toInt();
    int min   = sHora.substring(2, 4).toInt();
    int seg   = sHora.substring(4, 6).toInt();

    hora -= 3;
    if (hora < 0) {
      hora += 24;
      dia -= 1;
      if (dia < 1) dia = 1;
    }

    struct tm t;
    memset(&t, 0, sizeof(struct tm));
    t.tm_year = (2000 + ano2d) - 1900;
    t.tm_mon  = mes - 1;
    t.tm_mday = dia;
    t.tm_hour = hora;
    t.tm_min  = min;
    t.tm_sec  = seg;

    time_t ep = mktime(&t);
    if (ep > 1700000000) {
      rtcEpochBase = ep;
      rtcMillisBase = millis();
      Serial.printf("[RTC SYNC] Relogio sincronizado via GPS: %04d-%02d-%02d %02d:%02d:%02d\n",
                    t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    }
  }
}

// Pode ser chamada de qualquer Core com segurança (não faz comandos AT se o RTC ainda não sincronizou)
String obterHorarioBrasilia() {
  if (rtcEpochBase > 0) {
    time_t agoraSec = rtcEpochBase + (millis() - rtcMillisBase) / 1000;
    struct tm tmLocal;
    localtime_r(&agoraSec, &tmLocal);
    char buf[32];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
             tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
             tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
    return String(buf);
  }
  // String vazia instrui o Cloud Run a usar o horario exato do servidor caso o RTC local ainda nao tenha fix
  return "";
}

void capturarHorarioBrasiliaEvento(EventoTelemetria &ev) {
  ev.uptimeMs = millis();
  if (rtcEpochBase > 0) {
    unsigned long decorridoMs = ev.uptimeMs - rtcMillisBase;
    time_t agoraSec = rtcEpochBase + (time_t)(decorridoMs / 1000UL);
    ev.msEvento = (uint16_t)(decorridoMs % 1000UL);
    struct tm tmLocal;
    localtime_r(&agoraSec, &tmLocal);
    snprintf(ev.horarioBrasilia, sizeof(ev.horarioBrasilia), "%04d-%02d-%02d %02d:%02d:%02d",
             tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
             tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
  } else {
    ev.horarioBrasilia[0] = '\0';
    ev.msEvento = (uint16_t)(ev.uptimeMs % 1000UL);
  }
}

void preencherHorarioRetroativoSeNecessario(EventoTelemetria &ev) {
  if (strlen(ev.horarioBrasilia) > 0) return;
  if (rtcEpochBase > 0) {
    time_t secEvento;
    if (ev.uptimeMs > 0 && ev.uptimeMs <= rtcMillisBase) {
      unsigned long antesMs = rtcMillisBase - ev.uptimeMs;
      secEvento = rtcEpochBase - (time_t)((antesMs + 999UL) / 1000UL);
    } else if (ev.uptimeMs > rtcMillisBase) {
      secEvento = rtcEpochBase + (time_t)((ev.uptimeMs - rtcMillisBase) / 1000UL);
    } else {
      secEvento = rtcEpochBase + (time_t)((millis() - rtcMillisBase) / 1000UL);
    }
    struct tm tmLocal;
    localtime_r(&secEvento, &tmLocal);
    snprintf(ev.horarioBrasilia, sizeof(ev.horarioBrasilia), "%04d-%02d-%02d %02d:%02d:%02d",
             tmLocal.tm_year + 1900, tmLocal.tm_mon + 1, tmLocal.tm_mday,
             tmLocal.tm_hour, tmLocal.tm_min, tmLocal.tm_sec);
  }
}

bool postarJsonSim7600(const char* jsonBody, int jsonLen) {
  if (!rede4GConectada) {
    // Em área de sombra 4G, respeita cooldown de 10s para salvar passagens rápido na Flash sem travar a fila
    if (ultimaTentativa4GFalhaMs != 0 && (millis() - ultimaTentativa4GFalhaMs < 10000)) {
      return false;
    }
    Serial.println("[4G RECONEXAO] Reconectando 4G antes do envio...");
    if (!conectarRede4G()) {
      Serial.println("[4G FALHA] Sem sinal 4G. Dados serao retidos na memoria em ordem FIFO.");
      return false;
    }
  }

  if (rtcEpochBase == 0) {
    sincronizarRelogioInterno();
  }

  enviandoHTTP = true;

  enviarComandoAT("AT+HTTPTERM", 500);
  enviarComandoAT("AT+HTTPINIT", 2000);
  enviarComandoAT("AT+HTTPPARA=\"SSLCFG\",0", 1000);

  char cmdUrl[256];
  snprintf(cmdUrl, sizeof(cmdUrl), "AT+HTTPPARA=\"URL\",\"%s\"", CLOUD_FUNCTION_URL);
  enviarComandoAT(cmdUrl, 2000);

  enviarComandoAT("AT+HTTPPARA=\"CONTENT\",\"application/json\"", 1500);

  char cmdHeader[128];
  snprintf(cmdHeader, sizeof(cmdHeader), "AT+HTTPPARA=\"USERDATA\",\"X-API-KEY: %s\"", API_TOKEN);
  enviarComandoAT(cmdHeader, 1000);

  char cmdData[64];
  snprintf(cmdData, sizeof(cmdData), "AT+HTTPDATA=%d,10000", jsonLen);
  while (simSerial.available()) simSerial.read();
  simSerial.println(cmdData);

  unsigned long t0 = millis();
  bool promptRecebido = false;
  while (millis() - t0 < 3500) {
    if (simSerial.find("DOWNLOAD")) {
      promptRecebido = true;
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }

  if (promptRecebido) {
    simSerial.write((const uint8_t*)jsonBody, jsonLen);
    delay(150);
  } else {
    Serial.println("[HTTP ERRO] Modem nao respondeu com DOWNLOAD.");
    enviarComandoAT("AT+HTTPTERM", 500);
    enviandoHTTP = false;
    return false;
  }

  // Executa o POST (1 = POST) com janela de 25s para torres rurais de sinal fraco
  while (simSerial.available()) simSerial.read();
  simSerial.println("AT+HTTPACTION=1");

  String respAction = "";
  unsigned long tAction = millis();
  while (millis() - tAction < 25000) {
    while (simSerial.available()) {
      char c = simSerial.read();
      respAction += c;
    }
    if (respAction.indexOf("+HTTPACTION:") != -1 && respAction.endsWith("\n")) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(40));
  }

  int httpCode = 0;
  int idx = respAction.indexOf("+HTTPACTION:");
  if (idx != -1) {
    int p1 = respAction.indexOf(',', idx);
    int p2 = respAction.indexOf(',', p1 + 1);
    if (p1 != -1 && p2 != -1) {
      httpCode = respAction.substring(p1 + 1, p2).toInt();
    }
  }

  statusUltimoHTTP = httpCode;
  Serial.printf("[BIGQUERY RESULTADO] Status HTTP: %d | Bytes enviados: %d\n", httpCode, jsonLen);

  enviarComandoAT("AT+HTTPTERM", 1000);
  enviandoHTTP = false;

  if (httpCode == 0) {
    // Falha na pilha IP -> força reconexão 4G no próximo ciclo
    rede4GConectada = false;
    ultimaTentativa4GFalhaMs = millis();
  }

  transmitirStatusEspNow(MSG_STATUS_COMPLETO);
  return (httpCode >= 200 && httpCode < 300);
}

bool enviarHttpCloudFunction(EventoTelemetria &ev) {
  preencherHorarioRetroativoSeNecessario(ev);
  String horarioEnvio = strlen(ev.horarioBrasilia) > 0 ? String(ev.horarioBrasilia) : obterHorarioBrasilia();
  if (strlen(ev.horarioBrasilia) == 0 && horarioEnvio.length() > 0) {
    strncpy(ev.horarioBrasilia, horarioEnvio.c_str(), sizeof(ev.horarioBrasilia) - 1);
  }

  char jsonBody[768];
  int jsonLen = snprintf(jsonBody, sizeof(jsonBody),
    "{\"veiculo_id\":\"%s\",\"veiculo\":\"%s\",\"versao_fw\":\"%s\","
    "\"tipo_evento\":\"%s\",\"horario_brasilia\":\"%s\",\"ms_evento\":%u,\"seq_evento\":%lu,"
    "\"a_bordo\":%d,\"passageiros_a_bordo\":%d,"
    "\"entradas\":%d,\"total_entradas\":%d,\"saidas\":%d,\"total_saidas\":%d,"
    "\"latitude\":%.6f,\"longitude\":%.6f,\"lat\":%.6f,\"lon\":%.6f,"
    "\"altitude_m\":550.0,\"velocidade_kmh\":%.1f,\"X-API-KEY\":\"%s\"}",
    VEICULO_ID, VEICULO_ID, FIRMWARE_VERSION,
    ev.tipoEvento, horarioEnvio.c_str(), (unsigned int)ev.msEvento, (unsigned long)ev.seqEvento,
    ev.passageirosABordo, ev.passageirosABordo,
    ev.totalEntradas, ev.totalEntradas, ev.totalSaidas, ev.totalSaidas,
    ev.latitude, ev.longitude, ev.latitude, ev.longitude,
    ev.velocidadeKmH, API_TOKEN
  );

  Serial.printf("\n[BIGQUERY POST] Evento '%s' (seq=%lu, %d bytes) -> %s\n",
                ev.tipoEvento, (unsigned long)ev.seqEvento, jsonLen, CLOUD_FUNCTION_URL);
  return postarJsonSim7600(jsonBody, jsonLen);
}

bool enviarLoteHttpCloudFunction(EventoTelemetria* lista, int qtd) {
  if (qtd <= 0) return true;
  if (qtd == 1) return enviarHttpCloudFunction(lista[0]);

  // Aloca buffer no heap para montar o JSON de lote (ex: 20 itens ~ 4.2 KB)
  const size_t TAM_BUF_JSON = 6144;
  char* jsonBuf = (char*)malloc(TAM_BUF_JSON);
  if (!jsonBuf) {
    Serial.println("[ERRO MEMORIA] Falha ao alocar buffer de lote JSON.");
    return false;
  }

  int pos = snprintf(jsonBuf, TAM_BUF_JSON,
    "{\"veiculo_id\":\"%s\",\"versao_fw\":\"%s\",\"X-API-KEY\":\"%s\",\"lote\":[",
    VEICULO_ID, FIRMWARE_VERSION, API_TOKEN
  );

  for (int i = 0; i < qtd; i++) {
    EventoTelemetria &ev = lista[i];
    preencherHorarioRetroativoSeNecessario(ev);
    String hBr = strlen(ev.horarioBrasilia) > 0 ? String(ev.horarioBrasilia) : obterHorarioBrasilia();
    if (strlen(ev.horarioBrasilia) == 0 && hBr.length() > 0) {
      strncpy(ev.horarioBrasilia, hBr.c_str(), sizeof(ev.horarioBrasilia) - 1);
    }

    int escrito = snprintf(jsonBuf + pos, TAM_BUF_JSON - pos - 16,
      "%s{\"tipo_evento\":\"%s\",\"horario_brasilia\":\"%s\",\"ms_evento\":%u,\"seq_evento\":%lu,"
      "\"a_bordo\":%d,\"entradas\":%d,\"saidas\":%d,"
      "\"lat\":%.6f,\"lon\":%.6f,\"velocidade_kmh\":%.1f}",
      (i > 0 ? "," : ""),
      ev.tipoEvento, hBr.c_str(), (unsigned int)ev.msEvento, (unsigned long)ev.seqEvento,
      ev.passageirosABordo, ev.totalEntradas, ev.totalSaidas,
      ev.latitude, ev.longitude, ev.velocidadeKmH
    );

    if (escrito < 0 || (size_t)(pos + escrito) >= (TAM_BUF_JSON - 16)) {
      break;
    }
    pos += escrito;
  }

  pos += snprintf(jsonBuf + pos, TAM_BUF_JSON - pos, "]}");

  Serial.printf("\n[BIGQUERY LOTE] Enviando %d registros agrupados em ordem FIFO (%d bytes)...\n", qtd, pos);
  bool sucesso = postarJsonSim7600(jsonBuf, pos);
  free(jsonBuf);
  return sucesso;
}

// ==============================================================================
// 10. ARMAZENAMENTO OFFLINE EM FLASH SPI (LITTLEFS - PRESERVADO NO BOOT)
// ==============================================================================
void limparMemoriaFlash() {
  if (!littleFsIniciado || mutexFlash == NULL) return;
  if (xSemaphoreTake(mutexFlash, pdMS_TO_TICKS(1000)) == pdTRUE) {
    if (LittleFS.exists(ARQUIVO_OFFLINE)) {
      LittleFS.remove(ARQUIVO_OFFLINE);
    }
    if (LittleFS.exists(ARQUIVO_OFFLINE_TMP)) {
      LittleFS.remove(ARQUIVO_OFFLINE_TMP);
    }
    totalEventosMemoria = 0;
    xSemaphoreGive(mutexFlash);
    Serial.println("[FLASH] Arquivo de eventos offline limpo com sucesso!");
  }
}

void inicializarMemoriaFlash() {
  if (!LittleFS.begin(true)) {
    Serial.println("[FLASH ERRO] Falha ao montar sistema de arquivos LittleFS!");
    littleFsIniciado = false;
    return;
  }
  littleFsIniciado = true;

  // Recuperação atômica caso tenha havido queda de energia exatamente durante reescrita parcial
  if (!LittleFS.exists(ARQUIVO_OFFLINE) && LittleFS.exists(ARQUIVO_OFFLINE_TMP)) {
    LittleFS.rename(ARQUIVO_OFFLINE_TMP, ARQUIVO_OFFLINE);
  }

  // Conta registros offline existentes (preserva dados gravados nos talhões sem sinal!)
  int cont = 0;
  if (LittleFS.exists(ARQUIVO_OFFLINE)) {
    File f = LittleFS.open(ARQUIVO_OFFLINE, "r");
    if (f) {
      while (f.available()) {
        String l = f.readStringUntil('\n');
        l.trim();
        if (l.length() > 5) cont++;
      }
      f.close();
    }
  }
  totalEventosMemoria = cont;
  Serial.printf("[FLASH] LittleFS pronto! %d registro(s) offline aguardando sincronia FIFO.\n", totalEventosMemoria);
}

bool salvarEventoFlash(const EventoTelemetria &ev) {
  if (!littleFsIniciado || mutexFlash == NULL) return false;

  if (xSemaphoreTake(mutexFlash, pdMS_TO_TICKS(500)) == pdTRUE) {
    // Proteção de segurança para nunca saturar 100% da partição LittleFS
    if (LittleFS.usedBytes() > (LittleFS.totalBytes() * 85 / 100)) {
      Serial.println("[FLASH AVISO] Memoria Flash acima de 85%. Protegendo particao contra lotacao.");
      xSemaphoreGive(mutexFlash);
      return false;
    }

    EventoTelemetria evGravar = ev;
    preencherHorarioRetroativoSeNecessario(evGravar);
    const char* horarioCsv = (strlen(evGravar.horarioBrasilia) > 0) ? evGravar.horarioBrasilia : "-";

    File f = LittleFS.open(ARQUIVO_OFFLINE, "a");
    if (!f) {
      xSemaphoreGive(mutexFlash);
      return false;
    }

    char linha[256];
    snprintf(linha, sizeof(linha), "%s;%d;%d;%d;%.6f;%.6f;%.1f;%d;%s;%u;%lu\n",
             evGravar.tipoEvento, evGravar.totalEntradas, evGravar.totalSaidas, evGravar.passageirosABordo,
             evGravar.latitude, evGravar.longitude, evGravar.velocidadeKmH, evGravar.fixValido ? 1 : 0,
             horarioCsv, (unsigned int)evGravar.msEvento, (unsigned long)evGravar.seqEvento);

    f.print(linha);
    f.flush();
    f.close();

    totalEventosMemoria++;
    xSemaphoreGive(mutexFlash);
    Serial.printf("[FLASH STORE] Evento '%s' (seq=%lu) salvo offline em ordem FIFO! Pendentes: %d\n",
                  evGravar.tipoEvento, (unsigned long)evGravar.seqEvento, totalEventosMemoria);
    return true;
  }
  return false;
}

bool parsearLinhaOffline(const String &linha, EventoTelemetria &ev) {
  memset(&ev, 0, sizeof(ev));
  char bufferLinha[256];
  strncpy(bufferLinha, linha.c_str(), sizeof(bufferLinha) - 1);
  bufferLinha[sizeof(bufferLinha) - 1] = '\0';

  char* token = strtok(bufferLinha, ";");
  if (!token) return false;
  strncpy(ev.tipoEvento, token, sizeof(ev.tipoEvento) - 1);

  token = strtok(NULL, ";");
  if (token) ev.totalEntradas = atoi(token);

  token = strtok(NULL, ";");
  if (token) ev.totalSaidas = atoi(token);

  token = strtok(NULL, ";");
  if (token) ev.passageirosABordo = atoi(token);

  token = strtok(NULL, ";");
  if (token) ev.latitude = atof(token);

  token = strtok(NULL, ";");
  if (token) ev.longitude = atof(token);

  token = strtok(NULL, ";");
  if (token) ev.velocidadeKmH = (float)atof(token);

  token = strtok(NULL, ";");
  if (token) ev.fixValido = (atoi(token) == 1);

  token = strtok(NULL, ";");
  if (token && strcmp(token, "-") != 0 && strlen(token) >= 10) {
    strncpy(ev.horarioBrasilia, token, sizeof(ev.horarioBrasilia) - 1);
  }

  token = strtok(NULL, ";");
  if (token) ev.msEvento = (uint16_t)strtoul(token, NULL, 10);

  token = strtok(NULL, ";");
  if (token) ev.seqEvento = (uint32_t)strtoul(token, NULL, 10);

  return true;
}

void descarregarEventosFlash() {
  if (!littleFsIniciado || totalEventosMemoria == 0 || !rede4GConectada || mutexFlash == NULL) return;

  if (xSemaphoreTake(mutexFlash, pdMS_TO_TICKS(1500)) == pdTRUE) {
    File f = LittleFS.open(ARQUIVO_OFFLINE, "r");
    if (!f) {
      xSemaphoreGive(mutexFlash);
      return;
    }

    Serial.printf("\n[FLASH SYNC] Descarregando %d eventos retidos em ordem FIFO estrita...\n", totalEventosMemoria);

    EventoTelemetria loteTemp[MAX_PONTOS_LOTE_ROTA];
    String linhasLoteAtual[MAX_PONTOS_LOTE_ROTA];
    int qtdNoLote = 0;
    int descarregadosComSucesso = 0;
    int restantesExatos = 0;
    bool falhaEnvio = false;
    File fTmp;

    while (f.available()) {
      String linha = f.readStringUntil('\n');
      linha.trim();
      if (linha.length() < 5) continue;

      if (falhaEnvio) {
        if (fTmp) {
          fTmp.println(linha);
          restantesExatos++;
        }
        continue;
      }

      EventoTelemetria ev;
      if (!parsearLinhaOffline(linha, ev)) continue;

      loteTemp[qtdNoLote] = ev;
      linhasLoteAtual[qtdNoLote] = linha;
      qtdNoLote++;

      if (qtdNoLote == MAX_PONTOS_LOTE_ROTA) {
        if (enviarLoteHttpCloudFunction(loteTemp, qtdNoLote)) {
          descarregadosComSucesso += qtdNoLote;
          qtdNoLote = 0;
          vTaskDelay(pdMS_TO_TICKS(350));
        } else {
          falhaEnvio = true;
          fTmp = LittleFS.open(ARQUIVO_OFFLINE_TMP, "w");
          if (fTmp) {
            for (int k = 0; k < qtdNoLote; k++) {
              fTmp.println(linhasLoteAtual[k]);
              restantesExatos++;
            }
          }
          qtdNoLote = 0;
        }
      }
    }
    f.close();

    // Envia eventual sobra (< 20 itens)
    if (!falhaEnvio && qtdNoLote > 0) {
      if (enviarLoteHttpCloudFunction(loteTemp, qtdNoLote)) {
        descarregadosComSucesso += qtdNoLote;
      } else {
        falhaEnvio = true;
        fTmp = LittleFS.open(ARQUIVO_OFFLINE_TMP, "w");
        if (fTmp) {
          for (int k = 0; k < qtdNoLote; k++) {
            fTmp.println(linhasLoteAtual[k]);
            restantesExatos++;
          }
        }
      }
    }

    if (falhaEnvio) {
      if (fTmp) {
        fTmp.flush();
        fTmp.close();
        LittleFS.remove(ARQUIVO_OFFLINE);
        LittleFS.rename(ARQUIVO_OFFLINE_TMP, ARQUIVO_OFFLINE);
        totalEventosMemoria = restantesExatos;
      }
    } else {
      LittleFS.remove(ARQUIVO_OFFLINE);
      if (LittleFS.exists(ARQUIVO_OFFLINE_TMP)) {
        LittleFS.remove(ARQUIVO_OFFLINE_TMP);
      }
      totalEventosMemoria = 0;
    }

    xSemaphoreGive(mutexFlash);
    Serial.printf("[FLASH SYNC] Concluido: %d sincronizados com BigQuery | %d pendentes.\n\n",
                  descarregadosComSucesso, totalEventosMemoria);
  }
}

// ==============================================================================
// 11. LEITURA GNSS/GPS + CÁLCULO HAVERSINE DE ROTA A CADA 50 METROS
// ==============================================================================
double converterNmeaParaGraus(const String& raw, char direcao) {
  if (raw.length() < 4) return 0.0;
  int ponto = raw.indexOf('.');
  if (ponto < 2) return 0.0;

  int grausLen = ponto - 2;
  double graus = raw.substring(0, grausLen).toDouble();
  double minutos = raw.substring(grausLen).toDouble();
  double dec = graus + (minutos / 60.0);

  if (direcao == 'S' || direcao == 'W') {
    dec = -dec;
  }
  return dec;
}

double calcularDistanciaMetros(double lat1, double lon1, double lat2, double lon2) {
  const double RAIO_TERRA_M = 6371000.0;
  double dLat = (lat2 - lat1) * DEG_TO_RAD;
  double dLon = (lon2 - lon1) * DEG_TO_RAD;
  double a = sin(dLat / 2.0) * sin(dLat / 2.0) +
             cos(lat1 * DEG_TO_RAD) * cos(lat2 * DEG_TO_RAD) *
             sin(dLon / 2.0) * sin(dLon / 2.0);
  double c = 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
  return RAIO_TERRA_M * c;
}

void registrarPontoRota50m() {
  if (qtdPontosRotaLote >= MAX_PONTOS_LOTE_ROTA) return;

  EventoTelemetria &ev = bufferRotaLote[qtdPontosRotaLote++];
  memset(&ev, 0, sizeof(ev));
  strncpy(ev.tipoEvento, "ROTA", sizeof(ev.tipoEvento) - 1);
  ev.totalEntradas     = totalEntradas;
  ev.totalSaidas       = totalSaidas;
  ev.passageirosABordo = passageirosABordo;
  ev.latitude          = infoGPS.latitude;
  ev.longitude         = infoGPS.longitude;
  ev.velocidadeKmH     = infoGPS.velocidadeKmH;
  ev.fixValido         = infoGPS.fixValido;
  ev.seqEvento         = gerarProximoSeqEvento();
  capturarHorarioBrasiliaEvento(ev);

  Serial.printf("[ROTA 50m] Ponto #%d gravado (seq=%lu | %.6f, %.6f | %.1f km/h)\n",
                qtdPontosRotaLote, (unsigned long)ev.seqEvento, ev.latitude, ev.longitude, ev.velocidadeKmH);
}

void despacharLoteRota(bool salvarApenasEmFlash = false) {
  if (qtdPontosRotaLote <= 0) return;

  for (int i = 0; i < qtdPontosRotaLote; i++) {
    preencherHorarioRetroativoSeNecessario(bufferRotaLote[i]);
  }

  if (salvarApenasEmFlash) {
    for (int i = 0; i < qtdPontosRotaLote; i++) {
      salvarEventoFlash(bufferRotaLote[i]);
    }
    qtdPontosRotaLote = 0;
    return;
  }

  // REGRA FIFO ESTRITA: Se existem eventos mais antigos retidos na Flash, descarrega-os PRIMEIRO!
  if (totalEventosMemoria > 0) {
    if (rede4GConectada) {
      descarregarEventosFlash();
    }
    if (totalEventosMemoria > 0) {
      // Ainda restam eventos antigos na Flash (sem sinal 4G) -> anexa este lote ao final da Flash
      for (int i = 0; i < qtdPontosRotaLote; i++) {
        salvarEventoFlash(bufferRotaLote[i]);
      }
      qtdPontosRotaLote = 0;
      return;
    }
  }

  if (!enviarLoteHttpCloudFunction(bufferRotaLote, qtdPontosRotaLote)) {
    for (int i = 0; i < qtdPontosRotaLote; i++) {
      salvarEventoFlash(bufferRotaLote[i]);
    }
  }
  qtdPontosRotaLote = 0;
}

void atualizarTelemetriaGPS() {
  if (!sim7600Iniciado) return;

  String resp = enviarComandoAT("AT+CGPSINFO", 1000);
  int idx = resp.indexOf("+CGPSINFO: ");
  if (idx == -1) return;

  String payload = resp.substring(idx + 11);
  payload.trim();

  if (payload.startsWith(",,,,,,,,") || payload.length() < 20) {
    infoGPS.fixValido = false;
    return;
  }

  char buf[128];
  strncpy(buf, payload.c_str(), sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = '\0';

  char* pLat   = strtok(buf, ",");
  char* pNS    = strtok(NULL, ",");
  char* pLon   = strtok(NULL, ",");
  char* pEW    = strtok(NULL, ",");
  char* pData  = strtok(NULL, ",");
  char* pUTC   = strtok(NULL, ",");
  char* pAlt   = strtok(NULL, ",");
  char* pSpeed = strtok(NULL, ",");
  (void)pAlt;

  if (pLat && pNS && pLon && pEW) {
    double lat = converterNmeaParaGraus(String(pLat), pNS[0]);
    double lon = converterNmeaParaGraus(String(pLon), pEW[0]);
    float vel  = pSpeed ? (String(pSpeed).toFloat() * 1.852f) : 0.0f;

    if (pData) {
      strncpy(infoGPS.dataUTC, pData, sizeof(infoGPS.dataUTC) - 1);
      infoGPS.dataUTC[sizeof(infoGPS.dataUTC) - 1] = '\0';
    }
    if (pUTC) {
      strncpy(infoGPS.horaUTC, pUTC, sizeof(infoGPS.horaUTC) - 1);
      infoGPS.horaUTC[sizeof(infoGPS.horaUTC) - 1] = '\0';
    }

    bool valido = (lat != 0.0 && lon != 0.0);
    infoGPS.latitude      = lat;
    infoGPS.longitude     = lon;
    infoGPS.velocidadeKmH = vel;
    infoGPS.fixValido     = valido;

    if (valido) {
      ultimoFixGpsOkMs = millis();
      if (rtcEpochBase == 0) {
        sincronizarRelogioInterno();
      }

      // Avaliação de deslocamento de 50 metros para traçado de rota
      if (!ancoraRotaDefinida) {
        ultimaLatRota = lat;
        ultimaLonRota = lon;
        ancoraRotaDefinida = true;
      } else {
        double distMetros = calcularDistanciaMetros(ultimaLatRota, ultimaLonRota, lat, lon);
        if (distMetros > 5000.0) {
          // Realinha âncora caso haja salto inicial de aquisição de satélites
          ultimaLatRota = lat;
          ultimaLonRota = lon;
        } else if (distMetros >= DISTANCIA_MIN_ROTA_M && vel >= VELOCIDADE_MIN_ROTA_KMH) {
          ultimaLatRota = lat;
          ultimaLonRota = lon;
          registrarPontoRota50m();
        }
      }
    }
  }
}

// ==============================================================================
// 12. MOTOR DE ATUALIZAÇÃO REMOTA (OTA 4G SIM7600 COM CRC32 + MD5)
// ==============================================================================
uint32_t calcularCRC32(const uint8_t *dados, size_t tamanho) {
  uint32_t crc = 0xFFFFFFFF;
  for (size_t i = 0; i < tamanho; i++) {
    crc ^= dados[i];
    for (int b = 0; b < 8; b++) {
      if (crc & 1) crc = (crc >> 1) ^ 0xEDB88320;
      else         crc >>= 1;
    }
  }
  return ~crc;
}

int valorCaractereBase64(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

size_t decodificarBase64(const char* entrada, size_t tamEntrada, uint8_t* saida, size_t capSaida) {
  size_t posSaida = 0;
  uint32_t acumulador = 0;
  int bits = 0;

  for (size_t i = 0; i < tamEntrada; i++) {
    char c = entrada[i];
    if (c == '=') break;
    int val = valorCaractereBase64(c);
    if (val < 0) continue; // Ignora eventuais quebras de linha

    acumulador = (acumulador << 6) | (uint32_t)val;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      if (posSaida < capSaida) {
        saida[posSaida++] = (uint8_t)((acumulador >> bits) & 0xFF);
      }
    }
  }
  return posSaida;
}

bool requisitarGetGitHubSim7600(const char* url, char* rxBuf, size_t rxBufCap, bool &sessaoAberta) {
  if (!sessaoAberta) {
    enviarComandoAT("AT+HTTPTERM", 500);
    if (enviarComandoAT("AT+HTTPINIT", 2000).indexOf("OK") == -1) {
      return false;
    }
    enviarComandoAT("AT+HTTPPARA=\"SSLCFG\",0", 1000);
    enviarComandoAT("AT+HTTPPARA=\"REDIR\",1", 1000);
    if (strlen(GITHUB_TOKEN) > 0) {
      char cmdAuth[192];
      snprintf(cmdAuth, sizeof(cmdAuth), "AT+HTTPPARA=\"USERDATA\",\"Authorization: token %s\"", GITHUB_TOKEN);
      enviarComandoAT(cmdAuth, 1000);
    }
    sessaoAberta = true;
  }

  char cmdUrl[420];
  snprintf(cmdUrl, sizeof(cmdUrl), "AT+HTTPPARA=\"URL\",\"%s\"", url);
  if (enviarComandoAT(cmdUrl, 2000).indexOf("OK") == -1) {
    enviarComandoAT("AT+HTTPTERM", 500);
    sessaoAberta = false;
    return false;
  }

  while (simSerial.available()) simSerial.read();
  simSerial.println("AT+HTTPACTION=0");

  String respAction = "";
  unsigned long t0 = millis();
  while (millis() - t0 < 20000) {
    while (simSerial.available()) {
      respAction += (char)simSerial.read();
    }
    if (respAction.indexOf("+HTTPACTION:") != -1 && respAction.endsWith("\n")) {
      break;
    }
    vTaskDelay(pdMS_TO_TICKS(15));
  }

  int httpCode = 0;
  int contentLen = 0;
  int idx = respAction.indexOf("+HTTPACTION:");
  if (idx != -1) {
    int p1 = respAction.indexOf(',', idx);
    int p2 = respAction.indexOf(',', p1 + 1);
    if (p1 != -1 && p2 != -1) {
      httpCode = respAction.substring(p1 + 1, p2).toInt();
      contentLen = respAction.substring(p2 + 1).toInt();
    }
  }

  if (httpCode != 200 || contentLen <= 0 || (size_t)(contentLen + 128) >= rxBufCap) {
    Serial.printf("[OTA GITHUB AVISO] HTTP=%d | Len=%d\n", httpCode, contentLen);
    enviarComandoAT("AT+HTTPTERM", 500);
    sessaoAberta = false;
    if (httpCode == 0) rede4GConectada = false;
    return false;
  }

  // Leitura paginada (<= 1024 bytes por comando) com parser de frames "+HTTPREAD: DATA,<n>"
  // Evita que cabeçalhos "+HTTPREAD: DATA,1500" do SIM7600SA vazem para o meio do Base64!
  const int MAX_HTTPREAD_FATIA = 1024;
  int lidos = 0;
  rxBuf[0] = '\0';
  bool erroLeitura = false;

  while (lidos < contentLen && !erroLeitura) {
    int pedir = contentLen - lidos;
    if (pedir > MAX_HTTPREAD_FATIA) pedir = MAX_HTTPREAD_FATIA;

    while (simSerial.available()) simSerial.read();
    char cmdRead[48];
    snprintf(cmdRead, sizeof(cmdRead), "AT+HTTPREAD=%d,%d", lidos, pedir);
    simSerial.println(cmdRead);

    int faltamFatia = pedir;
    bool viuFimFatia = false;
    unsigned long tInicioFatia = millis();

    while (faltamFatia > 0 && (millis() - tInicioFatia < 8000)) {
      String linha = "";
      unsigned long tLinha = millis();
      while (millis() - tLinha < 3000) {
        if (simSerial.available()) {
          char c = (char)simSerial.read();
          if (c == '\n') break;
          if (c != '\r') linha += c;
        } else {
          delay(1);
        }
      }
      linha.trim();
      if (linha.length() == 0 || linha == "OK") continue;
      if (linha == "ERROR" || linha.startsWith("+CME ERROR")) {
        erroLeitura = true;
        break;
      }

      int nBytesFrame = -1;
      int idxData = linha.indexOf("+HTTPREAD: DATA,");
      if (idxData != -1) {
        nBytesFrame = linha.substring(idxData + 16).toInt();
      } else {
        int idxHdr = linha.indexOf("+HTTPREAD:");
        if (idxHdr != -1) {
          String resto = linha.substring(idxHdr + 10);
          resto.trim();
          if (resto.length() > 0 && isDigit(resto[0])) {
            nBytesFrame = resto.toInt();
          }
        }
      }

      if (nBytesFrame == 0) {
        viuFimFatia = true;
        break;
      }

      if (nBytesFrame > 0) {
        int lidosFrame = 0;
        unsigned long tUltimoByte = millis();
        while (lidosFrame < nBytesFrame && (millis() - tUltimoByte < 2500)) {
          if (simSerial.available()) {
            char c = (char)simSerial.read();
            if ((size_t)lidos < rxBufCap - 1) {
              rxBuf[lidos++] = c;
            }
            lidosFrame++;
            tUltimoByte = millis();
          } else {
            delay(1);
          }
        }
        if (lidosFrame != nBytesFrame) {
          erroLeitura = true;
          break;
        }
        faltamFatia -= lidosFrame;
      }
    }

    if (erroLeitura || faltamFatia != 0) {
      erroLeitura = true;
      break;
    }

    // Drena o trailer "\r\n+HTTPREAD: 0\r\n" desta fatia antes de pedir a proxima
    if (!viuFimFatia) {
      String trailer = "";
      unsigned long tDrain = millis();
      unsigned long tSilencio = millis();
      while ((millis() - tDrain < 200) && (millis() - tSilencio < 35)) {
        if (simSerial.available()) {
          trailer += (char)simSerial.read();
          tSilencio = millis();
          if (trailer.indexOf("+HTTPREAD: 0") != -1) break;
        } else {
          delay(1);
        }
      }
    }
  }

  rxBuf[lidos] = '\0';

  if (erroLeitura || lidos != contentLen || strstr(rxBuf, "|END#") == NULL) {
    Serial.printf("[OTA GITHUB AVISO] Leitura HTTPREAD incompleta (%d/%d bytes).\n", lidos, contentLen);
    enviarComandoAT("AT+HTTPTERM", 500);
    sessaoAberta = false;
    return false;
  }
  return true;
}

void verificarEExecutarOTA(bool forcarVerificacao) {
  if (otaEmAndamento) return;

  if (strlen(GITHUB_USUARIO) == 0 || strcmp(GITHUB_USUARIO, "SEU_USUARIO_GITHUB") == 0 ||
      strlen(GITHUB_REPOSITORIO) == 0) {
    if (forcarVerificacao) {
      Serial.println("[OTA GITHUB AVISO] Defina GITHUB_USUARIO e GITHUB_REPOSITORIO no topo do Firmware_Sensor_ESP.ino!");
    }
    return;
  }

  if (!rede4GConectada && !conectarRede4G()) return;

  const esp_partition_t* particaoDestino = esp_ota_get_next_update_partition(NULL);
  if (particaoDestino == NULL) {
    Serial.println("[OTA ERRO] Esquema de particoes atual nao possui slot OTA (use '8M with spiffs')!");
    return;
  }

  const size_t TAM_RX_OTA = 11264; // Comporta confortavelmente 8192 bytes Base64 + cabecalhos AT
  char* rxBuf = (char*)malloc(TAM_RX_OTA);
  uint8_t* rawBuf = (uint8_t*)malloc(OTA_CHUNK_RAW_BYTES + 64);
  if (!rxBuf || !rawBuf) {
    if (rxBuf) free(rxBuf);
    if (rawBuf) free(rawBuf);
    Serial.println("[OTA ERRO] Memoria insuficiente para buffers de OTA.");
    return;
  }

  bool sessaoHttp = false;
  char urlInfo[384];
  snprintf(urlInfo, sizeof(urlInfo),
           "https://raw.githubusercontent.com/%s/%s/%s/ota_github/ota_info.txt?t=%lu",
           GITHUB_USUARIO, GITHUB_REPOSITORIO, GITHUB_BRANCH, millis());

  if (forcarVerificacao) {
    Serial.printf("\n[OTA GITHUB] Consultando %s/%s (Atual: v%s)...\n",
                  GITHUB_USUARIO, GITHUB_REPOSITORIO, FIRMWARE_VERSION);
  }

  if (!requisitarGetGitHubSim7600(urlInfo, rxBuf, TAM_RX_OTA, sessaoHttp)) {
    enviarComandoAT("AT+HTTPTERM", 500);
    free(rxBuf);
    free(rawBuf);
    return;
  }

  // Formato esperado: #OTA_INFO|<disp>|<versao>|<tamanho>|<md5>|<total_blocos>|END#
  char* pInicio = strstr(rxBuf, "#OTA_INFO|");
  char* pFim    = pInicio ? strstr(pInicio, "|END#") : NULL;
  if (!pInicio || !pFim) {
    enviarComandoAT("AT+HTTPTERM", 500);
    free(rxBuf);
    free(rawBuf);
    return;
  }

  *pFim = '\0';
  char* cursor  = pInicio + 10; // Pula "#OTA_INFO|"
  char* tDisp   = strtok(cursor, "|");
  char* tVer    = strtok(NULL, "|");
  char* tTam    = strtok(NULL, "|");
  char* tMd5    = strtok(NULL, "|");
  char* tBlocos = strtok(NULL, "|");

  int flagDisponivel = tDisp ? atoi(tDisp) : 0;
  String novaVersao  = tVer ? String(tVer) : "";
  size_t tamanhoBin  = tTam ? (size_t)strtoul(tTam, NULL, 10) : 0;
  String md5Esperado = tMd5 ? String(tMd5) : "";
  int totalBlocos    = tBlocos ? atoi(tBlocos) : 0;
  md5Esperado.toLowerCase();

  if (flagDisponivel != 1 || novaVersao.length() == 0 || novaVersao == String(FIRMWARE_VERSION)) {
    if (forcarVerificacao) {
      Serial.printf("[OTA GITHUB] Firmware ja esta na versao mais recente (v%s).\n", FIRMWARE_VERSION);
    }
    enviarComandoAT("AT+HTTPTERM", 500);
    free(rxBuf);
    free(rawBuf);
    return;
  }

  // Proteção anti-loop: impede reinstalar exatamente o mesmo binário MD5 caso já tenha sido aplicado
  if (!otaSolicitadaManual && ultimoMd5OtaInstalado.length() == 32 && md5Esperado == ultimoMd5OtaInstalado) {
    Serial.printf("[OTA PROTECAO] Binario MD5 %s ja instalado anteriormente. Ignorando.\n", md5Esperado.c_str());
    enviarComandoAT("AT+HTTPTERM", 500);
    free(rxBuf);
    free(rawBuf);
    return;
  }

  if (tamanhoBin < 100000 || tamanhoBin > particaoDestino->size || md5Esperado.length() != 32 || totalBlocos <= 0) {
    Serial.printf("[OTA ERRO] Manifesto GitHub invalido (Tam=%u, Blocos=%d, MD5=%s).\n",
                  (unsigned int)tamanhoBin, totalBlocos, md5Esperado.c_str());
    enviarComandoAT("AT+HTTPTERM", 500);
    free(rxBuf);
    free(rawBuf);
    return;
  }

  Serial.println("\n================================================================");
  Serial.printf(" [OTA GITHUB 4G] Baixando Firmware v%s -> v%s\n", FIRMWARE_VERSION, novaVersao.c_str());
  Serial.printf(" Repositorio   : %s/%s (%s)\n", GITHUB_USUARIO, GITHUB_REPOSITORIO, GITHUB_BRANCH);
  Serial.printf(" Tamanho Total : %u bytes (%.1f KB em %d blocos)\n",
                (unsigned int)tamanhoBin, tamanhoBin / 1024.0f, totalBlocos);
  Serial.printf(" MD5 Esperado  : %s\n", md5Esperado.c_str());
  Serial.printf(" Particao Alvo : %s\n", particaoDestino->label);
  Serial.println("================================================================");

  otaEmAndamento = true;
  transmitirStatusEspNow(MSG_STATUS_COMPLETO);

  if (!Update.begin(tamanhoBin, U_FLASH)) {
    Serial.printf("[OTA ERRO] Update.begin falhou: %s\n", Update.errorString());
    enviarComandoAT("AT+HTTPTERM", 500);
    otaEmAndamento = false;
    free(rxBuf);
    free(rawBuf);
    return;
  }
  Update.setMD5(md5Esperado.c_str());

  size_t offsetAtual = 0;
  int ultimoPercentualExibido = -1;
  bool downloadConcluido = true;

  for (int indiceBloco = 0; indiceBloco < totalBlocos; indiceBloco++) {
    size_t bytesEsperados = OTA_CHUNK_RAW_BYTES;
    if (offsetAtual + bytesEsperados > tamanhoBin) {
      bytesEsperados = tamanhoBin - offsetAtual;
    }

    char urlChunk[384];
    snprintf(urlChunk, sizeof(urlChunk),
             "https://raw.githubusercontent.com/%s/%s/%s/ota_github/chunks/v%s/c_%04d.txt",
             GITHUB_USUARIO, GITHUB_REPOSITORIO, GITHUB_BRANCH, novaVersao.c_str(), indiceBloco);

    bool blocoValidado = false;
    for (int tentativa = 1; tentativa <= OTA_MAX_TENTATIVAS_BLOCO; tentativa++) {
      if (!rede4GConectada && !conectarRede4G()) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        continue;
      }

      if (!requisitarGetGitHubSim7600(urlChunk, rxBuf, TAM_RX_OTA, sessaoHttp)) {
        Serial.printf("[OTA RETRY %d/%d] Falha HTTP no bloco c_%04d.txt. Reiniciando sessao...\n",
                      tentativa, OTA_MAX_TENTATIVAS_BLOCO, indiceBloco);
        vTaskDelay(pdMS_TO_TICKS(600));
        continue;
      }

      // Formato: #OTA|<offset>|<raw_len>|<crc32_hex>|<base64>|END#
      char* pIni = strstr(rxBuf, "#OTA|");
      char* pEnd = pIni ? strstr(pIni, "|END#") : NULL;
      if (!pIni || !pEnd) {
        enviarComandoAT("AT+HTTPTERM", 500);
        sessaoHttp = false;
        continue;
      }

      *pEnd = '\0';
      char* p1 = pIni + 5; // offset
      char* sep1 = strchr(p1, '|');
      if (!sep1) continue;
      *sep1 = '\0';

      char* p2 = sep1 + 1; // raw_len
      char* sep2 = strchr(p2, '|');
      if (!sep2) continue;
      *sep2 = '\0';

      char* p3 = sep2 + 1; // crc32_hex
      char* sep3 = strchr(p3, '|');
      if (!sep3) continue;
      *sep3 = '\0';

      char* pBase64 = sep3 + 1;

      size_t offRecebido = (size_t)strtoul(p1, NULL, 10);
      size_t lenRecebido = (size_t)strtoul(p2, NULL, 10);
      uint32_t crcEsperado = (uint32_t)strtoul(p3, NULL, 16);

      if (offRecebido != offsetAtual || lenRecebido != bytesEsperados) {
        Serial.printf("[OTA AVISO] Offset/Tamanho divergente no bloco %d (%u != %u).\n",
                      indiceBloco, (unsigned int)offRecebido, (unsigned int)offsetAtual);
        continue;
      }

      size_t decodificados = decodificarBase64(pBase64, strlen(pBase64), rawBuf, OTA_CHUNK_RAW_BYTES + 32);
      if (decodificados != lenRecebido) {
        Serial.printf("[OTA AVISO] Tamanho Base64 divergente (%u != %u).\n",
                      (unsigned int)decodificados, (unsigned int)lenRecebido);
        continue;
      }

      uint32_t crcCalculado = calcularCRC32(rawBuf, decodificados);
      if (crcCalculado != crcEsperado) {
        Serial.printf("[OTA CRC ERRO] Tentativa %d: CRC32 %08X != %08X no bloco %d!\n",
                      tentativa, crcCalculado, crcEsperado, indiceBloco);
        continue;
      }

      // No primeiro bloco, confere byte mágico 0xE9 de imagem de aplicação ESP32
      if (indiceBloco == 0 && rawBuf[0] != 0xE9) {
        Serial.printf("[OTA ERRO CRITICO] Byte magico invalido (0x%02X != 0xE9)! Abortando.\n", rawBuf[0]);
        tentativa = OTA_MAX_TENTATIVAS_BLOCO + 1;
        break;
      }

      if (Update.write(rawBuf, decodificados) != decodificados) {
        Serial.printf("[OTA ERRO FLASH] Falha ao gravar na particao: %s\n", Update.errorString());
        tentativa = OTA_MAX_TENTATIVAS_BLOCO + 1;
        break;
      }

      blocoValidado = true;
      break;
    }

    if (!blocoValidado) {
      downloadConcluido = false;
      break;
    }

    offsetAtual += bytesEsperados;

    int percentual = (int)((offsetAtual * 100ULL) / tamanhoBin);
    if (percentual / 5 != ultimoPercentualExibido / 5 || offsetAtual == tamanhoBin) {
      ultimoPercentualExibido = percentual;
      Serial.printf("[OTA GITHUB] Progresso: %3d%% (%u / %u bytes | Bloco %d/%d) - CRC32 OK\n",
                    percentual, (unsigned int)offsetAtual, (unsigned int)tamanhoBin,
                    indiceBloco + 1, totalBlocos);
    }

    // Mantém a leitura de velocidade GPS e rota de 50m viva durante o download em segundo plano!
    if ((indiceBloco + 1) % 3 == 0) {
      atualizarTelemetriaGPS();
    }
    vTaskDelay(pdMS_TO_TICKS(15));
  }

  enviarComandoAT("AT+HTTPTERM", 500);
  free(rxBuf);
  free(rawBuf);

  if (!downloadConcluido) {
    Serial.println("[OTA CANCELADO] Download interrompido por falta de sinal. Sistema segue operando normalmente!");
    Update.abort();
    otaEmAndamento = false;
    transmitirStatusEspNow(MSG_STATUS_COMPLETO);
    return;
  }

  if (!Update.end(true)) {
    Serial.printf("[OTA ERRO MD5] Validacao final da imagem falhou: %s\n", Update.errorString());
    otaEmAndamento = false;
    transmitirStatusEspNow(MSG_STATUS_COMPLETO);
    return;
  }

  Serial.println("\n================================================================");
  Serial.printf(" [OTA 4G VALIDADO!] Imagem v%s gravada e conferida por MD5!\n", novaVersao.c_str());
  Serial.println(" Salvando contadores de passageiros e eventos antes do reboot...");
  Serial.println("================================================================");

  // 1. Persiste contadores atuais e hash MD5 em NVS para restaurar tudo intacto após 0.5s
  salvarContadoresNVS();
  prefsSistema.putString("ota_md5", md5Esperado);
  prefsSistema.putString("ota_ant", FIRMWARE_VERSION);
  prefsSistema.end();

  // 2. Salva na Flash LittleFS eventuais eventos da fila ou pontos de rota em RAM
  EventoTelemetria evPendente;
  while (filaTelemetria != NULL && xQueueReceive(filaTelemetria, &evPendente, 0) == pdTRUE) {
    salvarEventoFlash(evPendente);
  }
  if (qtdPontosRotaLote > 0) {
    despacharLoteRota(true);
  }

  // 3. Se alguém estiver no meio da porta exatamente agora, aguarda até 3s concluir o passo
  unsigned long tEsperaPorta = millis();
  while (estadoAtual != ESTADO_OCIOSO && (millis() - tEsperaPorta < 3000)) {
    vTaskDelay(pdMS_TO_TICKS(50));
  }

  Serial.println("[OTA REBOOT] Reiniciando ESP32-S3 para o novo firmware agora!\n");
  delay(200);
  ESP.restart();
}

// ==============================================================================
// 13. GESTÃO DE EVENTOS COM ORDEM CRONOLÓGICA ESTRITA (FIFO) E TASK CORE 0
// ==============================================================================
void enfileirarEventoTelemetria(const char* tipo) {
  EventoTelemetria ev;
  memset(&ev, 0, sizeof(ev));
  strncpy(ev.tipoEvento, tipo, sizeof(ev.tipoEvento) - 1);
  ev.totalEntradas       = totalEntradas;
  ev.totalSaidas         = totalSaidas;
  ev.passageirosABordo   = passageirosABordo;
  ev.latitude            = infoGPS.latitude;
  ev.longitude           = infoGPS.longitude;
  ev.velocidadeKmH       = infoGPS.velocidadeKmH;
  ev.fixValido           = infoGPS.fixValido;
  ev.seqEvento           = gerarProximoSeqEvento();
  capturarHorarioBrasiliaEvento(ev);

  if (filaTelemetria != NULL) {
    if (xQueueSend(filaTelemetria, &ev, 0) != pdPASS) {
      Serial.println("[FILA CHEIA] Drenando fila em ordem FIFO estrita para Flash antes do novo evento!");
      EventoTelemetria evAntigo;
      while (xQueueReceive(filaTelemetria, &evAntigo, 0) == pdTRUE) {
        salvarEventoFlash(evAntigo);
      }
      salvarEventoFlash(ev);
    }
  } else {
    salvarEventoFlash(ev);
  }
}

void despacharEventoComOrdemFifo(EventoTelemetria &ev) {
  preencherHorarioRetroativoSeNecessario(ev);

  // 1. Se existem eventos mais antigos retidos em LittleFS (/eventos_offline.csv),
  //    JAMAIS envia um evento novo na frente deles (evita saltos de contagem no BigQuery)!
  if (totalEventosMemoria > 0) {
    if (rede4GConectada) {
      descarregarEventosFlash();
    }
    if (totalEventosMemoria > 0) {
      // Ainda há pendências antigas na Flash (4G offline/oscilando):
      // Descarrega eventuais pontos de rota anteriores e anexa este evento ao final da fila offline.
      if (qtdPontosRotaLote > 0) {
        despacharLoteRota(true);
      }
      salvarEventoFlash(ev);
      return;
    }
  }

  // 2. Se há pontos de rota de 50m gravados em RAM ANTES deste evento, envia-os primeiro!
  if (qtdPontosRotaLote > 0) {
    despacharLoteRota(false);
    if (totalEventosMemoria > 0) {
      // O envio do lote de rota falhou e foi para a Flash -> mantém este evento atrás dele na Flash
      salvarEventoFlash(ev);
      return;
    }
  }

  // 3. Com Flash e buffer de rota 100% vazios, despacha o evento ao vivo imediatamente!
  if (!enviarHttpCloudFunction(ev)) {
    salvarEventoFlash(ev);
  }
}

void registrarEventoGeorreferenciado(const char* tipo) {
  // 1. Persiste imediatamente em NVS para sobreviver a qualquer queda de bateria ou OTA
  salvarContadoresNVS();

  // 2. Transmissão imediata via ESP-NOW para o motorista (< 5ms)
  transmitirStatusEspNow(MSG_EVENTO_PASSAGEM);

  // 3. Notificação Serial
  Serial.printf("\n======================================================\n");
  Serial.printf(" [EVENTO CONFIRMADO: %s] (FW v%s)\n", tipo, FIRMWARE_VERSION);
  Serial.printf(" Lotação Atual: %d passageiros\n", passageirosABordo);
  Serial.printf(" Totais da Viagem: %d Entradas | %d Saidas\n", totalEntradas, totalSaidas);
  if (infoGPS.fixValido) {
    Serial.printf(" Localizacao: %.6f, %.6f (Vel: %.1f km/h)\n", infoGPS.latitude, infoGPS.longitude, infoGPS.velocidadeKmH);
  } else {
    Serial.println(" GPS: Aguardando sinal de satelites (contagem permitida)...");
  }
  Serial.printf("======================================================\n\n");

  // 4. Enfileira para envio imediato ao Google BigQuery
  enfileirarEventoTelemetria(tipo);
}

void tarefaTelemetriaCore0(void *pvParameters) {
  Serial.printf("[TASK CORE 0] Tarefa 4G + Rota 50m + OTA Remoto INICIADA (FW v%s).\n", FIRMWARE_VERSION);

  vTaskDelay(pdMS_TO_TICKS(3000));
  // Se acabou de atualizar via OTA, enfileira confirmacao garantida para o BigQuery
  if (versaoAnteriorPosOta.length() > 0) {
    enfileirarEventoTelemetria("OTA_OK");
    versaoAnteriorPosOta = "";
  }
  if (conectarRede4G()) {
    // Descarrega eventuais eventos offline retidos antes de checar novo OTA
    descarregarEventosFlash();
    verificarEExecutarOTA(true);
  }

  unsigned long ultimoGpsPoll        = 0;
  unsigned long ultimoEnvioLoteRota  = millis();
  unsigned long ultimoHeartbeatEnvio = millis();
  unsigned long ultimoWatchdogModem  = millis();
  unsigned long ultimaChecagemOta    = millis();

  for (;;) {
    unsigned long agora = millis();

    // 1. Consulta GPS a cada 1.5s e avalia deslocamento de 50 metros
    if (agora - ultimoGpsPoll >= GPS_POLL_INTERVAL_MS) {
      ultimoGpsPoll = agora;
      atualizarTelemetriaGPS();
    }

    // 2. Watchdog de Conexão 4G e Sobrevivência do Modem (a cada 15 segundos)
    if (agora - ultimoWatchdogModem >= 15000) {
      ultimoWatchdogModem = agora;

      if (!modemEstaRespondendo()) {
        Serial.println("\n[WATCHDOG MODEM] Modem parou de responder! Reativando via PWRKEY...");
        ligarSIM7600();
      }

      if (!rede4GConectada) {
        Serial.println("\n[WATCHDOG 4G] Reconectando a rede 4G da Vivo em segundo plano...");
        if (conectarRede4G()) {
          descarregarEventosFlash();
        }
      }

      // Garante que o motor GNSS/GPS continue ligado mesmo apos oscilacoes/resets silenciosos do SIM7600
      verificarERecuperarGPS();
    }

    // 3. Processa eventos prioritários imediatos (ENTRADA, SAIDA, RESET, MANUAL) em ordem FIFO estrita
    EventoTelemetria ev;
    if (xQueueReceive(filaTelemetria, &ev, pdMS_TO_TICKS(50)) == pdTRUE) {
      Serial.printf("[CORE 0] Processando evento em ordem FIFO: %s (seq=%lu)\n",
                    ev.tipoEvento, (unsigned long)ev.seqEvento);
      if (ev.fixValido) {
        ultimaLatRota = ev.latitude;
        ultimaLonRota = ev.longitude;
        ancoraRotaDefinida = true;
      }

      bool haviaRotaPendente = (qtdPontosRotaLote > 0);
      despacharEventoComOrdemFifo(ev);
      if (haviaRotaPendente && qtdPontosRotaLote == 0) {
        ultimoEnvioLoteRota = millis();
      }
    }

    // 4. Despacho em Lote dos pontos de Rota (50m) a cada 30 segundos ou se buffer encher
    agora = millis();
    if ((qtdPontosRotaLote > 0 && (agora - ultimoEnvioLoteRota >= INTERVALO_LOTE_ROTA_MS)) ||
        (qtdPontosRotaLote >= MAX_PONTOS_LOTE_ROTA)) {
      ultimoEnvioLoteRota = agora;
      despacharLoteRota(false);
    }

    // 5. Heartbeat periódico para o BigQuery (5 minutos quando parado)
    if (agora - ultimoHeartbeatEnvio >= INTERVALO_ENVIO_PERIODICO_MS) {
      ultimoHeartbeatEnvio = agora;
      if (uxQueueMessagesWaiting(filaTelemetria) == 0 && qtdPontosRotaLote == 0) {
        enfileirarEventoTelemetria("PERIODICO");
      }
    }

    // 6. Atualização Remota OTA (imediata quando sinalizada pelo servidor/comando 'u', ou periódica)
    if (otaSolicitadaPeloServidor || otaSolicitadaManual ||
        (agora - ultimaChecagemOta >= INTERVALO_CHECAGEM_OTA_MS)) {
      bool forcarLog = otaSolicitadaPeloServidor || otaSolicitadaManual;
      otaSolicitadaPeloServidor = false;
      ultimaChecagemOta = agora;
      verificarEExecutarOTA(forcarLog);
      otaSolicitadaManual = false;
    }

    vTaskDelay(pdMS_TO_TICKS(30));
  }
}

// ==============================================================================
// 14. SETUP
// ==============================================================================
void setup() {
  Serial.begin(115200);
  delay(500);

  // Confirma para o bootloader ESP32-S3 que a partição recém-atualizada inicializou perfeitamente
  esp_ota_mark_app_valid_cancel_rollback();

  Serial.println("\n========================================================");
  Serial.printf("  CONTROLE DE PASSAGEIROS - SENSOR DA PORTA (v%s)\n", FIRMWARE_VERSION);
  Serial.println("  VIVO 4G | Rota 50m | Trava >5km/h | OTA Remoto 4G");
  Serial.println("========================================================");
  Serial.printf(" [SENSORES] S1 (Externo) -> GPIO %d | S2 (Interno) -> GPIO %d\n", PIN_SENSOR_1, PIN_SENSOR_2);
  Serial.printf(" [SIM7600]  PWRKEY: %d | RX: %d | TX: %d\n", PIN_SIM_PWRKEY, PIN_SIM_RX, PIN_SIM_TX);

  const esp_partition_t* partRunning = esp_ota_get_running_partition();
  const esp_partition_t* partNext    = esp_ota_get_next_update_partition(NULL);
  if (partRunning && partNext) {
    Serial.printf(" [PARTICAO] Rodando em: %s | Slot OTA pronto: %s (%u KB)\n",
                  partRunning->label, partNext->label, (unsigned int)(partNext->size / 1024));
  } else {
    Serial.println(" [AVISO OTA] Particao OTA secundaria nao encontrada! Selecione '8M with spiffs'.");
  }

  Serial.println("--------------------------------------------------------");
  Serial.println(" [COMANDOS DO MONITOR SERIAL]");
  Serial.println("   'i' -> Inverte sentido dos sensores (S1 <-> S2)");
  Serial.println("   'd' -> Liga/Desliga Diagnostico ao vivo dos feixes");
  Serial.println("   'r' -> Zera contadores de passageiros");
  Serial.println("   'm' -> Exibe status da memoria Flash e Lote Rota 50m");
  Serial.println("   'g' -> Diagnostico GPS, Velocidade e 4G");
  Serial.println("   's' -> Transmite status via ESP-NOW manualmente");
  Serial.println("   'u' -> Verifica e aplica Atualizacao Remota (OTA 4G) agora");
  Serial.println("========================================================\n");

  pinMode(PIN_SENSOR_1, INPUT_PULLUP);
  pinMode(PIN_SENSOR_2, INPUT_PULLUP);

  // Restaura contadores de passageiros e estado salvo em NVS
  carregarEstadoNVS();

  // Inicializa o link de comunicação sem fio ESP-NOW para falar com a tela
  inicializarEspNow();
  transmitirStatusEspNow(MSG_STATUS_COMPLETO);

  // Inicialização da memória Flash não-volátil LittleFS
  inicializarMemoriaFlash();
  mutexFlash = xSemaphoreCreateMutex();

  // Amplia buffer RX da UART do SIM7600 para 20 KB (essencial para download OTA rápido e sem perdas)
  simSerial.setRxBufferSize(20480);
  simSerial.begin(SIM_BAUD, SERIAL_8N1, PIN_SIM_RX, PIN_SIM_TX);
  ligarSIM7600();

  filaTelemetria = xQueueCreate(100, sizeof(EventoTelemetria));

  xTaskCreatePinnedToCore(
    tarefaTelemetriaCore0,
    "Telemetria4G_Task",
    16384, // 16 KB de stack para suportar HTTPS, lotes e OTA com folga
    NULL,
    1,
    NULL,
    0      // Executa exclusivamente no Core 0
  );

  Serial.println("\n[PRONTO] Monitoramento ativo (Debounce 5ms | Bloqueio > 5.0 km/h | Rota 50m)!\n");
}

// ==============================================================================
// 15. LEITURA ULTRA-RÁPIDA DOS FEIXES (CORE 1)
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
    Serial.printf("[DIAG] S1: %s | S2: %s | Estado: %d | Vel: %.1f km/h %s\n",
                  s1_ativo ? "[OBST]" : "[LIVRE]",
                  s2_ativo ? "[OBST]" : "[LIVRE]",
                  estadoAtual,
                  infoGPS.velocidadeKmH,
                  (infoGPS.fixValido && infoGPS.velocidadeKmH > VELOCIDADE_MAX_CONTAGEM_KMH) ? "[BLOQ MOVIMENTO]" : "");
  }
}

// ==============================================================================
// 16. MÁQUINA DE ESTADOS BIDIRECIONAL COM BLOQUEIO EM MOVIMENTO (CORE 1)
// ==============================================================================
bool veiculoEmMovimentoBloqueado() {
  // Bloqueia contagem apenas quando há fix válido de satélite e velocidade > 5.0 km/h.
  // Se estiver sem sinal de GPS (ex: partida em galpão coberto), mantém contagem liberada.
  return (infoGPS.fixValido && infoGPS.velocidadeKmH > VELOCIDADE_MAX_CONTAGEM_KMH);
}

void processarPassagem() {
  unsigned long agora = millis();

  bool ativo_externo = inverterSentidoSensores ? s2_ativo : s1_ativo;
  bool ativo_interno = inverterSentidoSensores ? s1_ativo : s2_ativo;

  // 1. REGRA DE VELOCIDADE: Acima de 5.0 km/h desconsidera qualquer movimentação na escada!
  if (veiculoEmMovimentoBloqueado()) {
    if (!bloqueioMovimentoAtivo || estadoAtual != ESTADO_OCIOSO) {
      bloqueioMovimentoAtivo = true;
      if (estadoAtual != ESTADO_OCIOSO) {
        estadoAtual = ESTADO_OCIOSO;
        statusUltimoEvento = "IGN. EM MOVIMENTO";
        Serial.printf("[BLOQUEIO ESCADA] Movimento na porta ignorado (%.1f km/h > %.1f km/h).\n",
                      infoGPS.velocidadeKmH, VELOCIDADE_MAX_CONTAGEM_KMH);
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
      }
    }
    return;
  }

  // Ao parar o ônibus (<= 5.0 km/h), se o líder já estava obstruindo um feixe na escada,
  // exige liberação completa dos feixes antes de armar uma nova contagem!
  if (bloqueioMovimentoAtivo) {
    bloqueioMovimentoAtivo = false;
    if (ativo_externo || ativo_interno) {
      estadoAtual = ESTADO_AGUARDANDO_LIBERACAO;
    }
  }

  // 2. Timeout para cancelar travessias incompletas (ex: pessoa parada na escada conversando)
  if ((estadoAtual == ESTADO_AGUARDANDO_S2 || estadoAtual == ESTADO_AGUARDANDO_S1) &&
      (agora - tempoInicioPassagem > TIMEOUT_PASSAGEM_MS)) {
    statusUltimoEvento = "PASSAGEM CANCELADA";
    tempoAlertaEvento = agora;
    Serial.println("\n[TIMEOUT] Pessoa permaneceu parada na escada sem concluir travessia. Aguardando liberar feixes...\n");
    // Aguarda liberar ambos os feixes para não rearmar enquanto a pessoa continua parada no degrau
    estadoAtual = (ativo_externo || ativo_interno) ? ESTADO_AGUARDANDO_LIBERACAO : ESTADO_OCIOSO;
    transmitirStatusEspNow(MSG_STATUS_COMPLETO);
  }

  switch (estadoAtual) {
    case ESTADO_OCIOSO:
      if (ativo_externo && !ativo_interno) {
        estadoAtual = ESTADO_AGUARDANDO_S2;
        tempoInicioPassagem = agora;
        Serial.println("[DETECCAO] >> Feixe EXTERNO (Degrau) acionado! Aguardando corredor...");
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
      } else if (ativo_interno && !ativo_externo) {
        estadoAtual = ESTADO_AGUARDANDO_S1;
        tempoInicioPassagem = agora;
        Serial.println("[DETECCAO] << Feixe INTERNO (Corredor) acionado! Aguardando degrau...");
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
      }
      break;

    case ESTADO_AGUARDANDO_S2: // Pessoa se movendo de fora para dentro (ENTRADA)
      if (ativo_interno) {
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
      if (!ativo_externo && !ativo_interno && (agora >= tempoBloqueioPassagem)) {
        estadoAtual = ESTADO_OCIOSO;
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
      }
      break;

    case ESTADO_AGUARDANDO_LIBERACAO:
      if (!ativo_externo && !ativo_interno) {
        estadoAtual = ESTADO_OCIOSO;
        Serial.println("[PORTA LIVRE] Feixes da escada liberados. Contagem pronta.");
        transmitirStatusEspNow(MSG_STATUS_COMPLETO);
      }
      break;
  }
}

// ==============================================================================
// 17. COMANDOS VIA SERIAL
// ==============================================================================
void checarComandosSerial() {
  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'r' || c == 'R') {
      totalEntradas = 0;
      totalSaidas = 0;
      passageirosABordo = 0;
      estadoAtual = ESTADO_OCIOSO;
      qtdPontosRotaLote = 0;
      if (filaTelemetria != NULL) xQueueReset(filaTelemetria);
      salvarContadoresNVS();
      statusUltimoEvento = "CONTADORES ZERADOS";
      tempoAlertaEvento = millis();
      Serial.println("\n[RESET] Contadores reiniciados para zero via comando Serial!\n");
      limparMemoriaFlash();
      enfileirarEventoTelemetria("RESET");
      transmitirStatusEspNow(MSG_STATUS_COMPLETO);
    } else if (c == 'c' || c == 'C') {
      limparMemoriaFlash();
    } else if (c == 'i' || c == 'I') {
      inverterSentidoSensores = !inverterSentidoSensores;
      salvarContadoresNVS();
      Serial.printf("\n[CONFIG] Sentido dos sensores invertido! Modo Invertido: %s\n\n",
                    inverterSentidoSensores ? "ATIVADO (S2=Ext, S1=Int)" : "PADRAO (S1=Ext, S2=Int)");
      transmitirStatusEspNow(MSG_STATUS_COMPLETO);
    } else if (c == 'd' || c == 'D') {
      modoDiagnosticoSensores = !modoDiagnosticoSensores;
      Serial.printf("\n[DIAGNOSTICO] Leitura ao vivo dos feixes: %s\n\n",
                    modoDiagnosticoSensores ? "LIGADA" : "DESLIGADA");
    } else if (c == 'm' || c == 'M') {
      Serial.println("\n--- STATUS DA MEMORIA FLASH & LOTE ROTA 50m ---");
      Serial.printf(" Versao Firmware   : v%s\n", FIRMWARE_VERSION);
      Serial.printf(" LittleFS Ativo    : %s\n", littleFsIniciado ? "SIM" : "NAO");
      Serial.printf(" Eventos na Flash  : %d pendentes\n", totalEventosMemoria);
      Serial.printf(" Pontos Rota (RAM) : %d / %d aguardando lote de 30s\n", qtdPontosRotaLote, MAX_PONTOS_LOTE_ROTA);
      if (littleFsIniciado) {
        size_t totalBytes = LittleFS.totalBytes();
        size_t usedBytes = LittleFS.usedBytes();
        Serial.printf(" Espaco Flash      : %u KB usados de %u KB totais\n",
                      (unsigned int)(usedBytes / 1024), (unsigned int)(totalBytes / 1024));
      }
      Serial.println("-----------------------------------------------\n");
    } else if (c == 'g' || c == 'G') {
      Serial.println("\n--- DIAGNOSTICO DO GPS, ESCADA E 4G VIVO ---");
      Serial.printf(" Versao FW   : v%s\n", FIRMWARE_VERSION);
      Serial.printf(" Fix GPS     : %s\n", infoGPS.fixValido ? "SIM (Sincronizado)" : "NAO (Buscando)");
      Serial.printf(" Velocidade  : %.1f km/h (Limite escada: %.1f km/h -> %s)\n",
                    infoGPS.velocidadeKmH, VELOCIDADE_MAX_CONTAGEM_KMH,
                    veiculoEmMovimentoBloqueado() ? "CONTAGEM BLOQUEADA" : "CONTAGEM LIBERADA");
      Serial.printf(" Rede 4G     : %s\n", rede4GConectada ? "VIVO ONLINE" : "OFFLINE");
      Serial.printf(" Ultimo HTTP : %d\n", statusUltimoHTTP);
      if (infoGPS.fixValido) {
        Serial.printf(" Coordenadas : %.6f, %.6f\n", infoGPS.latitude, infoGPS.longitude);
        Serial.printf(" Google Maps : https://maps.google.com/?q=%.6f,%.6f\n", infoGPS.latitude, infoGPS.longitude);
      }
      Serial.println("--------------------------------------------\n");
    } else if (c == 's' || c == 'S') {
      Serial.println("[ESP-NOW] Forcando envio manual de pacote de status...");
      transmitirStatusEspNow(MSG_STATUS_COMPLETO);
    } else if (c == 'u' || c == 'U') {
      Serial.println("[OTA MANUAL] Solicitando verificacao imediata de atualizacao remota via 4G...");
      otaSolicitadaManual = true;
    }
  }
}

// ==============================================================================
// 18. LOOP PRINCIPAL (EXECUTA NO CORE 1)
// ==============================================================================
void loop() {
  lerSensores();           // Leitura a 5ms
  processarPassagem();     // FSM instantânea com bloqueio > 5.0 km/h

  // Envio periódico de Heartbeat para a tela (a cada 250ms)
  unsigned long agora = millis();
  if (agora - ultimoEnvioHeartbeatEspNow >= ESPNOW_HEARTBEAT_MS) {
    ultimoEnvioHeartbeatEspNow = agora;
    transmitirStatusEspNow(MSG_STATUS_COMPLETO);
  }

  checarComandosSerial();  // Comandos interativos via terminal
}
