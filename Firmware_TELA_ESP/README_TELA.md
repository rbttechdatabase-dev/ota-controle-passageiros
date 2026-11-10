# Firmware Tela do Motorista (JC3248W535 Touch ESP32-S3)

Este firmware foi desenvolvido especificamente para o módulo inteligente **JC3248W535 (3.5" IPS 320x480 Capacitive Touch)**, que já conta com um microcontrolador **ESP32-S3 com 16MB Flash e 8MB PSRAM Octal**.

Ele funciona como a Interface Homem-Máquina (IHM) para o motorista da Van/Ônibus, recebendo telemetria via **ESP-NOW** do sensor da porta e permitindo comandos por toque na tela.

---

## 1. Configurações Obrigatórias na Arduino IDE

Ao gravar o código na placa JC3248W535 via cabo USB-C, configure o menu **Ferramentas (Tools)** da Arduino IDE com os seguintes parâmetros:

* **Placa (Board):** `ESP32S3 Dev Module`
* **Porta:** Selecione a porta COM correspondente ao cabo USB-C da tela
* **USB CDC On Boot:** `Enabled` *(essencial para visualizar os prints do Serial)*
* **CPU Frequency:** `240MHz (WiFi)`
* **Flash Mode:** `QIO 80MHz`
* **Flash Size:** `16MB (128Mb)`
* **Partition Scheme:** `16M Flash (3MB APP/9.9MB FATFS)` ou `Default 4MB with spiffs`
* **PSRAM:** **`OPI PSRAM`** *(MUITO IMPORTANTE: A alocação do Canvas gráfico de alta velocidade requer a PSRAM ativada)*
* **Upload Mode:** `UART0 / Hardware CDC`
* **Upload Speed:** `921600`

---

## 2. Bibliotecas Necessárias (Instalação em 1 Clique)

Abra o **Gerenciador de Bibliotecas** da Arduino IDE (`Ctrl + Shift + I` ou menu *Sketch -> Incluir Biblioteca -> Gerenciar Bibliotecas*):

1. Pesquise por: **`GFX Library for Arduino`** (autor: *MoonOnOurNation*)
   * Clique em **Instalar**.
2. As demais bibliotecas (`WiFi.h`, `Wire.h`, `esp_now.h`) já vêm integradas no pacote oficial de placas do ESP32.

---

## 3. Elementos do Painel do Motorista

### Barra Superior (Header)
* **Link Porta:** 
  * `[LINK: PORTA OK]` em Verde: Conexão sem fio ativa e recebendo dados a cada 400ms.
  * `[PORTA OFFLINE]` em Vermelho Piscante: Sensor desligado ou fora de alcance há mais de 2.5s.
* **Identificação:** `VAN 01 - FROTA`.
* **Nuvem / 4G:** `[NUVEM OK]` em Verde quando o evento é gravado no BigQuery com status HTTP 200, ou `[4G: ENV...]` em Roxo durante upload.
* **GPS & Velocímetro:** Mostra a velocidade instantânea do veículo em km/h e o fix dos satélites GNSS.

### Bloco Principal
* **Card "A BORDO AGORA":**
  * Número gigante com a lotação em tempo real.
  * Cor dinâmica: Verde (<80%), Amarelo (80-99%) e Vermelho (Lotado).
  * Barra de preenchimento proporcional à capacidade máxima (configurável em `CAPACIDADE_MAXIMA_VEICULO = 20`).
* **Cards Secundários:**
  * **Total Entradas (+):** Acumulado da viagem.
  * **Total Saídas (-):** Acumulado de desembarques.
  * **Monitor da Porta:** Exibe `PORTA LIVRE`, `>> ENTRANDO >>` ou `<< SAINDO <<` no instante do cruzamento dos feixes, além dos estados individuais de cada sensor óptico (`S1: DEG` e `S2: COR`).

### Botões Touch na Barra Inferior
* **[ ZERAR VIAGEM ]:** Zera os contadores. Possui proteção contra toque acidental (ao clicar uma vez, pede confirmação "Toque p/ Zerar" por 3.5 segundos antes de executar).
* **[ SENTIDO ]:** Alterna entre `[ PADRAO ]` e `[ INVERTIDO ]` enviando ordem sem fio para o sensor da porta.
* **[ BRILHO ]:** Alterna entre 100% de brilho (Modo Dia) e 24% de brilho (Modo Noite com iluminação suave para não ofuscar o motorista).

---

## 4. Mapeamento de Hardware Interno do JC3248W535

| Periférico | Função | GPIO Interno do ESP32-S3 |
| :--- | :--- | :--- |
| **Display QSPI** | CS | **GPIO 45** |
| **Display QSPI** | SCLK / PCLK | **GPIO 47** |
| **Display QSPI** | D0 | **GPIO 21** |
| **Display QSPI** | D1 | **GPIO 48** |
| **Display QSPI** | D2 | **GPIO 40** |
| **Display QSPI** | D3 | **GPIO 39** |
| **Backlight** | Controle de Brilho PWM | **GPIO 1** |
| **Touch I2C** | SDA | **GPIO 4** |
| **Touch I2C** | SCL | **GPIO 8** |
| **Touch INT** | Interrupção TP_INT | **GPIO 3** |
