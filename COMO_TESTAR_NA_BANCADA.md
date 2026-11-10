# Guia Prático de Teste na Bancada - Freenove ESP32-S3 WROOM

Este guia traz a alocação oficial e limpa dos pinos para o sensor VL53L0X e display I2C na placa **Freenove ESP32-S3 WROOM**, livre de qualquer conflito de hardware interno.

---

## 1. Conexões de Hardware (Pinos Limpos)

A placa Freenove possui conectores fêmea de 20 pinos de cada lado. As conexões abaixo utilizam **pinos 100% livres de câmeras, memórias PSRAM, cartão SD e LEDs integrados**:

| Fio do Sensor VL53L0X | Pino no ESP32-S3 | Localização Exata na Placa Freenove |
| :--- | :--- | :--- |
| **VCC** | **5V** | **Barra Esquerda, Pino 20** *(Último pino de baixo, lado esquerdo)* |
| **GND** | **GND** | **Barra Direita, Pino 20** *(Último pino de baixo, lado direito)* |
| **SDA** | **GPIO 21** | **Barra Direita, Pino 17** *(4º pino de baixo para cima, logo acima do USB)* |
| **SCL** | **GPIO 47** | **Barra Direita, Pino 16** *(5º pino de baixo para cima, logo acima do 21)* |
| **XSHUT** | **GPIO 14** | **Barra Esquerda, Pino 19** *(Penúltimo pino de baixo para cima, logo acima do 5V)* |
| **GPIO1 (INT)** | *Não conectar* | Deixar livre |

> **IMPORTANTE:**
> 1. Se a **Câmera OV2640** estiver conectada no soquete FPC (o conector branco no meio da placa), desconecte o cabo flat dela para garantir isolamento elétrico total durante o teste de bancada.
> 2. Mantenha a protoboard e os cabos **firmes e apoiados na mesa**. Não mexa nos fios com o circuito ligado. Mova apenas a mão na frente da lente.

---

## 2. Bibliotecas Necessárias na Arduino IDE

Abra a Arduino IDE, vá em **Ferramentas > Gerenciar Bibliotecas...** (ou `Ctrl + Shift + I`) e instale:

1. **`VL53L0X`** por **Pololu** (a mais estável e rápida para medição contínua).

---

## 3. Configurações da Arduino IDE

1. **Placa (Board):** `ESP32S3 Dev Module`
2. **Porta USB utilizada:**
   * Se conectado na porta USB da **Esquerda** (UART / CH343): Deixe `USB CDC On Boot: Disabled`.
   * Se conectado na porta USB da **Direita** (OTG / Nativa): Deixe `USB CDC On Boot: Enabled`.
3. **Upload Speed:** `921600`
4. **Porta:** Selecione a porta COM correspondente à placa.

---

## 4. O que Esperar no Monitor Serial (115200 baud)

Ao carregar o código e abrir o Monitor Serial:
1. `[XSHUT]` O ESP32 reinicia o sensor colocando o pino IO14 em nível alto.
2. `[I2C SCANNER]` O ESP32 envia um comando de handshake e confirma a resposta do endereço `0x29`.
3. `[CONFIG]` Inicializa os registradores e ativa o modo contínuo de 50ms.
4. **Medição:**
   * Ao apontar para o vazio: exibe `[ESPACO LIVRE]`.
   * Ao colocar a mão ou um caderno a 20 cm: exibe `[DISTANCIA]   200 mm ( 20.0 cm) |######|`.
