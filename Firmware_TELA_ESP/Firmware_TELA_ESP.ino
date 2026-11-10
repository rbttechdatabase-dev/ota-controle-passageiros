/**********************************************************************************
 * PROJETO: CONTROLE DE PASSAGEIROS - PAINEL DO MOTORISTA (DISPLAY TOUCH)
 * HARDWARE: Módulo Inteligente JC3248W535 (ESP32-S3 + Display IPS 3.5" 320x480)
 * ORIENTAÇÃO: VERTICAL / RETRATO (320px Largura x 480px Altura)
 * DRIVER DE TELA: AXS15231B via Quad-SPI (QSPI)
 * TOUCHSCREEN: Capacitivo AXS15231B via I2C (Endereço 0x3B, SDA=4, SCL=8, INT=3)
 * CONTROLE DE BRILHO (BACKLIGHT): GPIO 1 (via PWM LEDC - Modo Dia / Noite)
 * COMUNICAÇÃO: ESP-NOW (2.4 GHz direto com o ESP32 da porta, latência < 5ms)
 *
 * CONFIGURAÇÃO NA ARDUINO IDE:
 *  - Placa: "ESP32S3 Dev Module"
 *  - Flash Size: "16MB (128Mb)"
 *  - PSRAM: "OPI PSRAM"
 *  - USB CDC On Boot: "Enabled"
 *  - Partition Scheme: "16M Flash (3MB APP/9.9MB FATFS)" ou "Default 4MB with spiffs"
 **********************************************************************************/

#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Wire.h>
#include <Arduino_GFX_Library.h>
#include "ProtocoloComum.h"

// ==============================================================================
// 1. PINAGEM DO MÓDULO JC3248W535
// ==============================================================================
#define LCD_CS       45
#define LCD_CLK      47
#define LCD_D0       21
#define LCD_D1       48
#define LCD_D2       40
#define LCD_D3       39
#define LCD_BL        1   // Backlight PWM (Brilho da tela)

#define TOUCH_SDA       4   // I2C SDA do Touch
#define TOUCH_SCL       8   // I2C SCL do Touch
#define TOUCH_RST_PIN  12   // Pino de Reset do Touch AXS15231B
#define TOUCH_INT_PIN  11   // Pino de Interrupção TP_INT (alternativo)
#define TOUCH_INT       3   // Pino de Interrupção TP_INT (principal)
#define TOUCH_ADDR   0x3B   // Endereço I2C do chip de touch AXS15231B
#define AXS_MAX_TOUCH_NUMBER 1

// Resolução Nativa no modo Vertical (Portrait)
#define TELA_LARGURA  320
#define TELA_ALTURA   480

// Configurações do Veículo
const int CAPACIDADE_MAXIMA_VEICULO = 20; // Capacidade padrão de assentos da Van/Micro-ônibus

// ==============================================================================
// 2. PALETA DE CORES VEICULAR (DARK MODE ALTO CONTRASTE)
// ==============================================================================
#define COR_FUNDO           0x08A4   // #0B111E Azul Escuro Profundo (Anti-ofuscamento)
#define COR_HEADER          0x1106   // #151E2E Cabeçalho
#define COR_CARD_BG         0x1927   // #1B2538 Fundo dos Cartões
#define COR_CARD_BORDA      0x29E9   // #2E3D59 Borda sutil dos Cartões
#define COR_TEXTO_BRANCO    0xFFFF   // #FFFFFF Branco puro
#define COR_TEXTO_CINZA     0x9CD3   // #9CA3AF Cinza claro
#define COR_VERDE_OK        0x15D0   // #10B981 Verde Esmeralda (OK / Normal)
#define COR_AMARELO_ALERTA  0xFB80   // #F59E0B Âmbar / Amarelo (Atenção)
#define COR_VERMELHO_PERIGO 0xF224   // #EF4444 Vermelho (Lotado / Offline)
#define COR_AZUL_CIANO      0x05B9   // #06B6D4 Ciano Moderno (Velocidade / GPS)
#define COR_ROXO_NUVEM      0x83DF   // #8B5CF6 Violeta (BigQuery / Cloud)
#define COR_BOTAO_BG        0x21EB   // #243048 Fundo dos botões touch
#define COR_BOTAO_BORDA     0x3A8F   // #3B4B6E Borda dos botões

// ==============================================================================
// 3. OBJETOS GRÁFICOS (CANVAS EM PSRAM OCTAL - ZERO FLICKER)
// ==============================================================================
Arduino_DataBus *bus = new Arduino_ESP32QSPI(LCD_CS, LCD_CLK, LCD_D0, LCD_D1, LCD_D2, LCD_D3);
Arduino_GFX *g = new Arduino_AXS15231B(bus, GFX_NOT_DEFINED, 0, false, 320, 480);
Arduino_Canvas *gfx = new Arduino_Canvas(TELA_LARGURA, TELA_ALTURA, g, 0, 0, 0);

// ==============================================================================
// 4. ESTADO DO SISTEMA E TELEMETRIA RECEBIDA
// ==============================================================================
PacoteStatusSensor telemetriaPorta;
bool sensorConectado = false;
unsigned long ultimoPacoteRecebidoMillis = 0;
const unsigned long TIMEOUT_CONEXAO_MS = 6000; // 6.0s sem pacote = Alerta de Perda de Sinal (robusto contra interferencias)

uint16_t seqComandoEnvio = 0;

// Brilho Padrão da Tela (100% permanente)
const int BRILHO_PADRAO = 255;

// Controle de Acionamento e Feedback Visual do Botão "Zerar Viagem"
bool feedbackZerarAtivo = false;
unsigned long tempoFeedbackZerar = 0;
const unsigned long DURACAO_FEEDBACK_MS = 2000;  // 2s exibindo feedback de zerado
unsigned long ultimoToqueProcessado = 0;
const unsigned long DEBOUNCE_TOUCH_MS = 800;    // 800ms de debounce para evitar repiques acidentais

// Temporizador de Redesenho
unsigned long ultimoDesenhoMillis = 0;
const unsigned long INTERVALO_DESENHO_MS = 40; // ~25 FPS suave

// ==============================================================================
// 5. FUNÇÕES TOUCH SCREEN (LEITURA DO AXS15231B VIA I2C)
// ==============================================================================
void inicializarTouch() {
  Serial.println("[TOUCH] Inicializando pinos de controle e barramento I2C...");

  // Pulso de Hardware Reset no pino 12 para ativar o controlador AXS15231B
  pinMode(TOUCH_RST_PIN, OUTPUT);
  digitalWrite(TOUCH_RST_PIN, LOW);
  delay(150);
  digitalWrite(TOUCH_RST_PIN, HIGH);
  delay(150);

  pinMode(TOUCH_INT, INPUT_PULLUP);
  pinMode(TOUCH_INT_PIN, INPUT_PULLUP);

  Wire.begin(TOUCH_SDA, TOUCH_SCL);
  Wire.setClock(400000);

  // Testa se o controlador responde no endereço 0x3B
  Wire.beginTransmission(TOUCH_ADDR);
  byte erro = Wire.endTransmission();
  if (erro == 0) {
    Serial.println("[TOUCH] >>> Controlador AXS15231B DETECTADO com sucesso no endereco 0x3B! <<<");
  } else {
    Serial.printf("[TOUCH AVISO] Endereco 0x3B nao respondeu (erro I2C: %d). Varrendo barramento...\n", erro);
    for (byte addr = 1; addr < 127; addr++) {
      Wire.beginTransmission(addr);
      if (Wire.endTransmission() == 0) {
        Serial.printf("[TOUCH SCANNER] Dispositivo I2C encontrado no endereco: 0x%02X\n", addr);
      }
    }
  }
}

bool lerToque(int &touchX, int &touchY) {
  // Pacote de comando obrigatório de 11 bytes para interrogar o chip AXS15231B
  const uint8_t read_cmd[11] = {
    0xb5, 0xab, 0xa5, 0x5a, 0x00, 0x00,
    (uint8_t)((AXS_MAX_TOUCH_NUMBER * 6 + 2) >> 8),
    (uint8_t)((AXS_MAX_TOUCH_NUMBER * 6 + 2) & 0xff),
    0x00, 0x00, 0x00
  };

  Wire.beginTransmission(TOUCH_ADDR);
  Wire.write(read_cmd, 11);
  if (Wire.endTransmission() != 0) return false;

  uint8_t buf[AXS_MAX_TOUCH_NUMBER * 6 + 2] = {0};
  if (Wire.requestFrom((uint8_t)TOUCH_ADDR, (uint8_t)sizeof(buf)) != sizeof(buf)) return false;

  for (int i = 0; i < sizeof(buf); i++) {
    buf[i] = Wire.read();
  }

  // buf[1] indica o número de toques ativos
  if (buf[1] > 0 && buf[1] <= AXS_MAX_TOUCH_NUMBER) {
    uint16_t rawX = ((buf[2] & 0x0F) << 8) | buf[3];
    uint16_t rawY = ((buf[4] & 0x0F) << 8) | buf[5];

    if (rawX > 500 || rawY > 500) return false;

    // No modo vertical (Portrait 320x480):
    touchX = rawX;
    touchY = rawY;

    // Filtro de limites da tela
    if (touchX < 0) touchX = 0;
    if (touchX >= TELA_LARGURA) touchX = TELA_LARGURA - 1;
    if (touchY < 0) touchY = 0;
    if (touchY >= TELA_ALTURA) touchY = TELA_ALTURA - 1;

    return true;
  }
  return false;
}

// ==============================================================================
// 6. GESTÃO DO BACKLIGHT (PWM LEDC - COMPATÍVEL ESP32 CORE 2.x E 3.x)
// ==============================================================================
void definirBrilho(int valor) {
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  ledcWrite(LCD_BL, constrain(valor, 10, 255));
#else
  ledcWrite(0, constrain(valor, 10, 255));
#endif
}

void inicializarBacklight() {
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
  ledcAttach(LCD_BL, 5000, 8); // Pino, Frequência (5kHz), Resolução (8 bits: 0-255)
#else
  ledcSetup(0, 5000, 8);       // Canal 0, 5 kHz, 8 bits (0-255)
  ledcAttachPin(LCD_BL, 0);
#endif
  definirBrilho(BRILHO_PADRAO);
  Serial.println("[BACKLIGHT] PWM configurado no GPIO 1 (100% Brilho Ativo).");
}

// ==============================================================================
// 7. FUNÇÕES ESP-NOW (RECEPÇÃO DE TELEMETRIA E ENVIO DE ORDENS)
// ==============================================================================
#if ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
void onEspNowRecv(const esp_now_recv_info_t *esp_now_info, const uint8_t *data, int data_len) {
#else
void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int data_len) {
#endif
  if (data_len == sizeof(PacoteStatusSensor)) {
    PacoteStatusSensor pkt;
    memcpy(&pkt, data, sizeof(pkt));

    if (pkt.magic != ESPNOW_MAGIC_NUMBER) return;

    memcpy(&telemetriaPorta, &pkt, sizeof(telemetriaPorta));
    ultimoPacoteRecebidoMillis = millis();
    sensorConectado = true;
  }
}

void enviarComandoAoSensor(TipoComandoTela cmdTipo, uint32_t param = 0) {
  PacoteComandoDisplay cmd;
  cmd.magic       = ESPNOW_MAGIC_NUMBER;
  cmd.tipoComando = (uint8_t)cmdTipo;
  cmd.parametro   = param;
  cmd.seqComando  = ++seqComandoEnvio;

  esp_now_send(ENDERECO_BROADCAST, (uint8_t*)&cmd, sizeof(cmd));
  Serial.printf("[ESP-NOW ENVIADO] Comando: 0x%02X | Seq: %u\n", cmdTipo, cmd.seqComando);
}

void inicializarEspNow() {
  Serial.println("[ESP-NOW] Inicializando Wi-Fi Station no Canal 1...");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false); // Desativa economia de energia para evitar latencia e perda de pacotes
  WiFi.disconnect();

  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(CANAL_WIFI_PADRAO, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ESP-NOW ERRO] Falha ao iniciar ESP-NOW!");
    return;
  }

  esp_now_register_recv_cb(onEspNowRecv);

  esp_now_peer_info_t peerInfo = {};
  memcpy(peerInfo.peer_addr, ENDERECO_BROADCAST, 6);
  peerInfo.channel = CANAL_WIFI_PADRAO;
  peerInfo.encrypt = false;

  if (esp_now_add_peer(&peerInfo) != ESP_OK) {
    Serial.println("[ESP-NOW AVISO] Falha ao adicionar peer de broadcast.");
  } else {
    Serial.println("[ESP-NOW] Receptor conectado! Aguardando telemetria da porta.");
  }

  enviarComandoAoSensor(CMD_SOLICITAR_STATUS);
}

// ==============================================================================
// 8. INTERFACE VISUAL VERTICAL (320 LARGURA x 480 ALTURA)
// ==============================================================================

// 8.1 Cabeçalho Superior (y: 0 a 42)
void desenharHeader() {
  gfx->fillRect(0, 0, TELA_LARGURA, 42, COR_HEADER);
  gfx->drawFastHLine(0, 42, TELA_LARGURA, COR_CARD_BORDA);

  // Status da Conexão ESP-NOW
  if (sensorConectado) {
    gfx->fillRoundRect(6, 7, 86, 28, 4, COR_VERDE_OK);
    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(1);
    gfx->setCursor(12, 17);
    gfx->print("LINK: OK");
  } else {
    bool pisca = (millis() / 500) % 2;
    uint16_t corAlerta = pisca ? COR_VERMELHO_PERIGO : COR_CARD_BG;
    gfx->fillRoundRect(6, 7, 86, 28, 4, corAlerta);
    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(1);
    gfx->setCursor(12, 17);
    gfx->print("OFFLINE");
  }

  // Título Central
  gfx->setTextColor(COR_TEXTO_BRANCO);
  gfx->setTextSize(2);
  gfx->setCursor(104, 13);
  gfx->print("BUS 01");

  // Status 4G / Nuvem BigQuery
  if (telemetriaPorta.rede4GConectada) {
    if (telemetriaPorta.enviandoHTTP) {
      gfx->fillRoundRect(188, 7, 58, 28, 4, COR_ROXO_NUVEM);
      gfx->setTextColor(COR_TEXTO_BRANCO);
      gfx->setTextSize(1);
      gfx->setCursor(192, 17);
      gfx->print("4G:ENV");
    } else {
      gfx->fillRoundRect(188, 7, 58, 28, 4, telemetriaPorta.statusUltimoHTTP == 200 ? COR_VERDE_OK : COR_CARD_BG);
      gfx->setTextColor(COR_TEXTO_BRANCO);
      gfx->setTextSize(1);
      gfx->setCursor(192, 17);
      gfx->print(telemetriaPorta.statusUltimoHTTP == 200 ? "NUVEM" : "4G:OK");
    }
  } else {
    gfx->fillRoundRect(188, 7, 58, 28, 4, COR_CARD_BG);
    gfx->drawRoundRect(188, 7, 58, 28, 4, COR_VERMELHO_PERIGO);
    gfx->setTextColor(COR_VERMELHO_PERIGO);
    gfx->setTextSize(1);
    gfx->setCursor(192, 17);
    gfx->print("4G:OFF");
  }

  // Status GPS / Velocidade
  if (telemetriaPorta.gpsFixValido) {
    gfx->fillRoundRect(250, 7, 64, 28, 4, COR_AZUL_CIANO);
    gfx->setTextColor(0x0000); // Texto escuro no ciano
    gfx->setTextSize(1);
    gfx->setCursor(254, 17);
    gfx->printf("%2.0fkm/h", telemetriaPorta.velocidadeKmH);
  } else {
    gfx->fillRoundRect(250, 7, 64, 28, 4, COR_CARD_BG);
    gfx->drawRoundRect(250, 7, 64, 28, 4, COR_AMARELO_ALERTA);
    gfx->setTextColor(COR_AMARELO_ALERTA);
    gfx->setTextSize(1);
    gfx->setCursor(254, 17);
    gfx->print("GPS...");
  }
}

// 8.2 Card Principal: Lotação A Bordo (y: 48 a 196)
void desenharCardPrincipal() {
  int x = 8, y = 48, w = 304, h = 148;

  gfx->fillRoundRect(x, y, w, h, 8, COR_CARD_BG);
  gfx->drawRoundRect(x, y, w, h, 8, COR_CARD_BORDA);

  gfx->setTextColor(COR_TEXTO_CINZA);
  gfx->setTextSize(2);
  gfx->setCursor(x + 16, y + 12);
  gfx->print("A BORDO AGORA");

  int lotacao = telemetriaPorta.passageirosABordo;
  uint16_t corLotacao = COR_VERDE_OK;
  if (lotacao >= CAPACIDADE_MAXIMA_VEICULO) {
    corLotacao = COR_VERMELHO_PERIGO;
  } else if (lotacao >= (CAPACIDADE_MAXIMA_VEICULO * 0.8)) {
    corLotacao = COR_AMARELO_ALERTA;
  }

  // Número Gigante de Passageiros
  gfx->setTextColor(corLotacao);
  gfx->setTextSize(7);
  char bufNum[8];
  sprintf(bufNum, "%d", lotacao);
  int numX = (lotacao < 10) ? (x + 130) : ((lotacao < 100) ? (x + 105) : (x + 80));
  gfx->setCursor(numX, y + 36);
  gfx->print(bufNum);

  // Barra de Ocupação (Gauge)
  int barX = x + 16, barY = y + 102, barW = w - 32, barH = 14;
  gfx->fillRoundRect(barX, barY, barW, barH, 4, 0x08A4);
  gfx->drawRoundRect(barX, barY, barW, barH, 4, COR_CARD_BORDA);

  float percentual = constrain((float)lotacao / CAPACIDADE_MAXIMA_VEICULO, 0.0f, 1.0f);
  int preenchimento = (int)(percentual * (barW - 2));
  if (preenchimento > 0) {
    gfx->fillRoundRect(barX + 1, barY + 1, preenchimento, barH - 2, 3, corLotacao);
  }

  // Legenda de Ocupação
  gfx->setTextSize(1);
  gfx->setTextColor(COR_TEXTO_CINZA);
  gfx->setCursor(x + 16, y + 124);
  gfx->printf("%d de %d Lugares  (%.0f%% Ocupado)", lotacao, CAPACIDADE_MAXIMA_VEICULO, percentual * 100.0);

  if (lotacao >= CAPACIDADE_MAXIMA_VEICULO) {
    gfx->setTextColor(COR_VERMELHO_PERIGO);
    gfx->setCursor(x + 16, y + 136);
    gfx->print("! LOTACAO MAXIMA ATINGIDA !");
  }
}

// 8.3 Cards Secundários Lado a Lado: Entradas e Saídas (y: 202 a 274)
void desenharCardsSecundarios() {
  int y = 202, h = 72;
  int w = 148;

  // Card ENTRADAS (Esquerda)
  int x1 = 8;
  gfx->fillRoundRect(x1, y, w, h, 8, COR_CARD_BG);
  gfx->drawRoundRect(x1, y, w, h, 8, COR_CARD_BORDA);

  gfx->setTextColor(COR_TEXTO_CINZA);
  gfx->setTextSize(1);
  gfx->setCursor(x1 + 12, y + 10);
  gfx->print("ENTRADAS");

  gfx->setTextColor(COR_VERDE_OK);
  gfx->setTextSize(3);
  gfx->setCursor(x1 + 12, y + 28);
  gfx->printf("+%d", telemetriaPorta.totalEntradas);

  // Card SAÍDAS (Direita)
  int x2 = 164;
  gfx->fillRoundRect(x2, y, w, h, 8, COR_CARD_BG);
  gfx->drawRoundRect(x2, y, w, h, 8, COR_CARD_BORDA);

  gfx->setTextColor(COR_TEXTO_CINZA);
  gfx->setTextSize(1);
  gfx->setCursor(x2 + 12, y + 10);
  gfx->print("SAIDAS");

  gfx->setTextColor(COR_AMARELO_ALERTA);
  gfx->setTextSize(3);
  gfx->setCursor(x2 + 12, y + 28);
  gfx->printf("-%d", telemetriaPorta.totalSaidas);
}

// 8.4 Card do Monitor da Porta em Tempo Real (y: 280 a 354)
void desenharMonitorPorta() {
  int x = 8, y = 280, w = 304, h = 74;

  gfx->fillRoundRect(x, y, w, h, 8, COR_CARD_BG);
  gfx->drawRoundRect(x, y, w, h, 8, COR_CARD_BORDA);

  gfx->setTextColor(COR_TEXTO_CINZA);
  gfx->setTextSize(1);
  gfx->setCursor(x + 14, y + 8);
  gfx->print("MONITOR DA PORTA (TEMPO REAL)");

  // Faixa de status dinâmico
  int statusY = y + 22;
  if (telemetriaPorta.estadoPorta == PORTA_LIVRE) {
    gfx->setTextColor(COR_AZUL_CIANO);
    gfx->setTextSize(2);
    gfx->setCursor(x + 75, statusY);
    gfx->print("PORTA LIVRE");
  } else if (telemetriaPorta.estadoPorta == PORTA_PASSAGEIRO_ENTRANDO) {
    gfx->fillRoundRect(x + 10, statusY - 2, w - 20, 24, 4, COR_VERDE_OK);
    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(2);
    gfx->setCursor(x + 55, statusY + 2);
    gfx->print(">> ENTRANDO >>");
  } else if (telemetriaPorta.estadoPorta == PORTA_PASSAGEIRO_SAINDO) {
    gfx->fillRoundRect(x + 10, statusY - 2, w - 20, 24, 4, COR_AMARELO_ALERTA);
    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(2);
    gfx->setCursor(x + 65, statusY + 2);
    gfx->print("<< SAINDO <<");
  } else {
    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(2);
    gfx->setCursor(x + 75, statusY);
    gfx->print("PASSAGEM OK");
  }

  // Indicadores dos feixes ópticos S1 e S2
  gfx->setTextSize(1);
  gfx->setTextColor(telemetriaPorta.s1_ativo ? COR_AMARELO_ALERTA : COR_TEXTO_CINZA);
  gfx->setCursor(x + 14, y + 54);
  gfx->printf("S1 (Degrau) : %s", telemetriaPorta.s1_ativo ? "[OBST]" : "[LIVRE]");

  gfx->setTextColor(telemetriaPorta.s2_ativo ? COR_AMARELO_ALERTA : COR_TEXTO_CINZA);
  gfx->setCursor(x + 160, y + 54);
  gfx->printf("S2 (Corredor): %s", telemetriaPorta.s2_ativo ? "[OBST]" : "[LIVRE]");
}

// 8.5 Botão Touch do Motorista: ZERAR VIAGEM (y: 366 a 470)
void desenharBotoesTouch() {
  int x = 8, y = 366, w = 304, h = 104;

  if (feedbackZerarAtivo) {
    // Feedback visual verde indicando que foi zerado com sucesso
    gfx->fillRoundRect(x, y, w, h, 8, COR_VERDE_OK);
    gfx->drawRoundRect(x, y, w, h, 8, COR_TEXTO_BRANCO);

    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(3);
    gfx->setCursor(x + 60, y + 26);
    gfx->print("ZERADO!");

    gfx->setTextSize(1);
    gfx->setCursor(x + 72, y + 66);
    gfx->print("Nova viagem iniciada");
  } else {
    // Botão normal aguardando toque
    gfx->fillRoundRect(x, y, w, h, 8, COR_BOTAO_BG);
    gfx->drawRoundRect(x, y, w, h, 8, COR_AMARELO_ALERTA);

    gfx->setTextColor(COR_TEXTO_BRANCO);
    gfx->setTextSize(3);
    gfx->setCursor(x + 30, y + 26);
    gfx->print("ZERAR VIAGEM");

    gfx->setTextSize(1);
    gfx->setTextColor(COR_TEXTO_CINZA);
    gfx->setCursor(x + 56, y + 66);
    gfx->print("Toque para zerar contadores");
  }
}

void atualizarInterface() {
  gfx->fillScreen(COR_FUNDO);

  desenharHeader();
  desenharCardPrincipal();
  desenharCardsSecundarios();
  desenharMonitorPorta();
  desenharBotoesTouch();

  // Transfere o buffer completo da PSRAM para a tela via QSPI (Zero Flicker)
  gfx->flush();
}

// ==============================================================================
// 9. PROCESSAMENTO DE CLIQUES TOUCH
// ==============================================================================
void processarTouch() {
  int touchX = 0, touchY = 0;
  if (!lerToque(touchX, touchY)) return;

  unsigned long agora = millis();
  if (agora - ultimoToqueProcessado < DEBOUNCE_TOUCH_MS) {
    return; // Ignora repiques ou múltiplos quadros da mesma pressão
  }

  Serial.printf("[TOUCH DETECTADO] X: %d | Y: %d\n", touchX, touchY);

  // Botão ZERAR ocupa toda a área inferior (Y de 350 a 480)
  if (touchY >= 350 && touchY <= 480) {
    ultimoToqueProcessado = agora;
    Serial.println("[TOUCH] >>> BOTAO ZERAR VIAGEM ACIONADO! Enviando ao sensor... <<<");

    // 1. Zera contadores locais imediatamente (resposta visual instantânea < 1ms)
    telemetriaPorta.totalEntradas = 0;
    telemetriaPorta.totalSaidas = 0;
    telemetriaPorta.passageirosABordo = 0;

    // 2. Dispara feedback visual animado no botão
    feedbackZerarAtivo = true;
    tempoFeedbackZerar = agora;

    // 3. Envia ordem ao sensor da porta via ESP-NOW
    enviarComandoAoSensor(CMD_ZERAR_CONTADORES);
  }
}

// ==============================================================================
// 10. SETUP
// ==============================================================================
void setup() {
  Serial.begin(115200);
  delay(400);

  Serial.println("\n========================================================");
  Serial.println("  PAINEL DO MOTORISTA - DISPLAY TOUCH JC3248W535       ");
  Serial.println("  Resolucao: 320x480 Vertical | Protocolo: ESP-NOW     ");
  Serial.println("========================================================");

  // 1. Inicializa o Backlight no pino GPIO 1
  inicializarBacklight();

  // 2. Inicializa o display AXS15231B via QSPI e aloca o Canvas em PSRAM
  Serial.println("[DISPLAY] Inicializando barramento QSPI e Driver AXS15231B...");
  if (!gfx->begin()) {
    Serial.println("[ERRO CRITICO] Falha ao iniciar display JC3248W535!");
    while (1) delay(1000);
  }
  Serial.println("[DISPLAY] Display iniciado com sucesso! Canvas alocado na PSRAM.");

  // 3. Inicializa o Touchscreen I2C (DEVE ser após o display no chip AXS15231B)
  inicializarTouch();

  // 4. Inicializa o link sem fio ESP-NOW
  inicializarEspNow();

  // Tela inicial de Inicialização
  gfx->fillScreen(COR_FUNDO);
  gfx->setTextColor(COR_TEXTO_BRANCO);
  gfx->setTextSize(2);
  gfx->setCursor(35, 220);
  gfx->print("CONECTANDO AO");
  gfx->setCursor(35, 245);
  gfx->print("SENSOR DA PORTA...");
  gfx->flush();

  Serial.println("[SISTEMA] Painel pronto para operacao!\n");
}

// ==============================================================================
// 11. LOOP PRINCIPAL
// ==============================================================================
void loop() {
  unsigned long agora = millis();

  // 1. Processa toques do motorista na tela
  processarTouch();

  // 2. Retorna o botão ao estado normal após o tempo de feedback (2 segundos)
  if (feedbackZerarAtivo && (agora - tempoFeedbackZerar >= DURACAO_FEEDBACK_MS)) {
    feedbackZerarAtivo = false;
  }

  // 3. Monitora se o sinal com a porta foi perdido
  if (sensorConectado && (agora - ultimoPacoteRecebidoMillis > TIMEOUT_CONEXAO_MS)) {
    sensorConectado = false;
    Serial.println("[ALERTA] Sinal do sensor da porta perdido!");
  }

  // 4. Atualiza a renderização gráfica na taxa definida (~25 FPS)
  if (agora - ultimoDesenhoMillis >= INTERVALO_DESENHO_MS) {
    ultimoDesenhoMillis = agora;
    atualizarInterface();
  }
}
