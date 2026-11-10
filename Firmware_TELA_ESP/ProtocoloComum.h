#ifndef PROTOCOLO_COMUM_H
#define PROTOCOLO_COMUM_H

#include <Arduino.h>

// ==============================================================================
// CONFIGURAÇÕES GLOBAIS DE REDE ESP-NOW
// ==============================================================================
#define CANAL_WIFI_PADRAO       1           // Ambos os ESP32 DEVEM operar no mesmo canal Wi-Fi
#define ESPNOW_MAGIC_NUMBER     0x56414E31  // Chave mágica "VAN1" em HEX para validação de integridade

// Endereço de Broadcast para comunicação sem necessidade de configurar MAC manualmente
static const uint8_t ENDERECO_BROADCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

// ==============================================================================
// TIPOS DE MENSAGEM: SENSOR -> TELA
// ==============================================================================
enum TipoMsgSensor : uint8_t {
    MSG_STATUS_COMPLETO = 1,    // Heartbeat periódico (a cada ~400ms)
    MSG_EVENTO_PASSAGEM = 2,    // Disparo imediato no momento exato do cruzamento dos feixes
    MSG_ACK_COMANDO     = 3     // Confirmação de recebimento de comando enviado pela tela
};

// ==============================================================================
// ESTADOS DA PORTA (FEEDBACK VISUAL NA TELA)
// ==============================================================================
enum EstadoPortaDisplay : uint8_t {
    PORTA_LIVRE               = 0,
    PORTA_PASSAGEIRO_ENTRANDO = 1,
    PORTA_PASSAGEIRO_SAINDO   = 2,
    PORTA_BLOQUEIO_ANTI_DUPLO = 3
};

// ==============================================================================
// ESTRUTURA DO PACOTE DE TELEMETRIA: SENSOR -> TELA (Tamanho total: ~48 bytes)
// ==============================================================================
struct __attribute__((packed)) PacoteStatusSensor {
    uint32_t magic;                 // Deve ser ESPNOW_MAGIC_NUMBER
    uint8_t  tipoMsg;               // TipoMsgSensor
    uint32_t seqNumero;             // Número sequencial (para detectar perda de pacotes)
    uint32_t uptimeSegundos;        // Tempo ligado (segundos)

    // Contadores de fluxo de passageiros
    int16_t  totalEntradas;         // Total acumulado de entradas na viagem
    int16_t  totalSaidas;           // Total acumulado de saídas na viagem
    int16_t  passageirosABordo;     // Lotação atual instantânea

    // Status da porta e dos sensores ópticos
    uint8_t  estadoPorta;           // EstadoPortaDisplay
    uint8_t  s1_ativo;              // 1 = Feixe Externo/Degrau obstruído, 0 = Livre
    uint8_t  s2_ativo;              // 1 = Feixe Interno/Corredor obstruído, 0 = Livre
    uint8_t  sentidoInvertido;      // 0 = Padrão (S1->S2 Entrada), 1 = Invertido

    // Telemetria Celular 4G & Google Cloud (BigQuery)
    uint8_t  rede4GConectada;       // 1 = Conectado na rede VIVO 4G LTE, 0 = Sem sinal
    uint8_t  enviandoHTTP;          // 1 = Transmitindo para BigQuery agora
    int16_t  statusUltimoHTTP;      // 200 = Sucesso BigQuery, etc.
    uint16_t eventosOfflineMemoria; // Quantidade de registros na memória LittleFS

    // Telemetria GNSS / GPS
    uint8_t  gpsFixValido;          // 1 = Coordenadas válidas de satélites, 0 = Em busca
    float    velocidadeKmH;         // Velocidade instantânea do ônibus
    float    latitude;              // Coordenada Latitude
    float    longitude;             // Coordenada Longitude
};

// ==============================================================================
// TIPOS DE COMANDOS: TELA TOUCH -> SENSOR
// ==============================================================================
enum TipoComandoTela : uint8_t {
    CMD_ZERAR_CONTADORES   = 0x10,  // Motorista tocou em "Zerar Viagem"
    CMD_INVERTER_SENTIDO   = 0x20,  // Motorista tocou em "Inverter Sentido"
    CMD_FORCAR_SINCRONIA   = 0x30,  // Motorista solicitou envio manual para Cloud
    CMD_SOLICITAR_STATUS   = 0x40   // Tela ligou e quer sincronizar imediatamente
};

// ==============================================================================
// ESTRUTURA DO PACOTE DE COMANDOS: TELA -> SENSOR (Tamanho total: 12 bytes)
// ==============================================================================
struct __attribute__((packed)) PacoteComandoDisplay {
    uint32_t magic;                 // Deve ser ESPNOW_MAGIC_NUMBER
    uint8_t  tipoComando;           // TipoComandoTela
    uint32_t parametro;             // Parâmetro numérico opcional
    uint16_t seqComando;            // Identificador sequencial da ordem
};

#endif // PROTOCOLO_COMUM_H
