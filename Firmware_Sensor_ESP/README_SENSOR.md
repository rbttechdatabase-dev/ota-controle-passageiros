# Firmware Sensor ESP32 (Transmissor da Porta - v1.1.0+)

Este firmware foi desenvolvido para o **ESP32-S3 (Freenove / Placa Personalizada)** instalado próximo à porta do ônibus/van.

---

## 1. Principais Recursos
* **Comunicação Sem Fio ESP-NOW (2.4 GHz):** Transmite os dados de lotação e status diretamente para o painel do motorista (Display JC3248W535) sem passar nenhum cabo de sinal pela carroceria do veículo.
* **Máquina de Estados Instantânea + Bloqueio por Velocidade (> 5.0 km/h):**
  * Debounce de 5ms nos sensores industriais E18-D80NK.
  * **Proteção da Escada em Movimento:** Quando o GPS registra velocidade acima de **`5.0 km/h`**, qualquer movimentação na escada (ex: líder de equipe orientando a direção dos talhões) é ignorada. Abaixo de `5.0 km/h` (ou sem satélite em galpão coberto), a contagem opera normalmente.
  * **Proteção Anti-Permanência:** Se alguém permanecer parado obstruindo um feixe na escada, a máquina de estados aguarda a liberação completa de ambos os sensores antes de armar uma nova passagem.
* **Mapeamento de Rota a cada 50 metros (Envio em Lote a cada 30s):**
  * Calcula deslocamento real via fórmula de Haversine (64 bits) e grava um ponto `"ROTA"` com horário exato a cada **50 metros percorridos**.
  * Agrupa os pontos de rota em lotes enviados a cada **30 segundos** num único POST HTTPS (mantendo eventos de `ENTRADA` e `SAIDA` com envio imediato).
  * Em talhões sem cobertura celular, persiste todos os pontos na Flash **LittleFS** e descarrega em lotes rápidos quando o sinal 4G retorna.
* **Atualização Remota via GitHub (OTA 100% pelo 4G SIM7600SA):**
  * Consulta `raw.githubusercontent.com/<GITHUB_USUARIO>/<GITHUB_REPOSITORIO>/main/ota_github/ota_info.txt` na inicialização, a cada 5 minutos ou sob comando `'u'`.
  * Baixa o binário fatiado em blocos Base64 de 6 KB (`ota_github/chunks/v<VERSAO>/c_0000.txt...`), validando **CRC32** em cada bloco e o **MD5** completo na partição OTA secundária (`app0` / `app1`) antes de reiniciar.
  * **Persistência NVS (`Preferences`):** Preserva `passageirosABordo`, `totalEntradas`, `totalSaidas`, `seqEventoGlobal` e `inverterSentidoSensores` após o reboot de atualização ou oscilações de bateria.
* **Ordem Cronológica Estrita (FIFO) + Deduplicação Idempotente no BigQuery:**
  * Descarrega sempre os registros retidos offline na Flash (`LittleFS`) e no buffer de rota **antes** de enviar qualquer evento novo ao vivo (`despacharEventoComOrdemFifo`), impedindo inversão de contadores após retorno de áreas de sombra 4G.
  * Captura o horário de Brasília com precisão de milissegundos (`ms_evento`) no instante exato do sensor (com cálculo retroativo caso o relógio sincronize segundos após o boot) e anexa `seq_evento` monotônico para deduplicação automática via `row_ids` no Cloud Run / BigQuery.

---

## 2. Configuração Obrigatória na Arduino IDE (Para Suporte a OTA)
* **Placa (Board):** `ESP32S3 Dev Module`
* **Flash Size:** `8MB (64Mb)`
* **Partition Scheme:** **`8M with spiffs (3MB APP/1.5MB SPIFFS)`** *(Obrigatório para possuir `app0`, `app1` e `LittleFS`)*
* **PSRAM:** `OPI PSRAM`

---

## 3. Pinout da Placa do Sensor

| Periférico | Função | Pino na Placa | GPIO do ESP32 |
| :--- | :--- | :--- | :--- |
| **Sensor 1 (Externo / Degrau)** | Sinal Digital NPN | Barra Esquerda, Pino 3 | **GPIO 4** |
| **Sensor 2 (Interno / Corredor)**| Sinal Digital NPN | Barra Esquerda, Pino 4 | **GPIO 5** |
| **SIM7600SA (PWRKEY)** | Ligar Módulo 4G | Barra Esquerda, Pino 11 | **GPIO 8** |
| **SIM7600SA (TXD)** | Serial RX do ESP32 | Barra Esquerda, Pino 9 | **GPIO 17** |
| **SIM7600SA (RXD)** | Serial TX do ESP32 | Barra Esquerda, Pino 10| **GPIO 18** |

---

## 4. Comandos Interativos no Monitor Serial (115200 baud)
* `i` : Inverte o sentido dos sensores (S1 vira Corredor e S2 vira Degrau).
* `d` : Liga/Desliga o diagnóstico ao vivo no terminal mostrando os feixes e bloqueio de velocidade.
* `r` : Zera os contadores de passageiros manualmente (também limpa na memória NVS).
* `m` : Exibe versão atual do firmware, registros offline na Flash LittleFS e pontos de rota em RAM.
* `g` : Exibe diagnóstico do GPS, velocidade atual, status da trava de escada e conexão 4G VIVO.
* `s` : Força o envio de um pacote ESP-NOW para a tela imediatamente.
* `u` : Força a verificação e instalação imediata de Atualização Remota no GitHub via 4G.

---

## 5. Como Atualizar Remotamente via GitHub
1. Altere o código em `Firmware_Sensor_ESP.ino` e incremente `#define FIRMWARE_VERSION` (ex: `"1.2.0"`).
2. Dê dois cliques em `PUBLICAR_OTA_GITHUB.bat` na pasta raiz do projeto.
3. Ele compila automaticamente o `.ino`, gera os blocos validados em `ota_github/` e executa `git commit` + `git push` para o GitHub!
