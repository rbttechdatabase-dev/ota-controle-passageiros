# Guia de Integração e Teste em Bancada: Sistema Distribuído via ESP-NOW

Este documento orienta como testar e validar o novo sistema de contagem e telemetria veicular distribuído, composto por:
1. **Transmissor da Porta:** ESP32-S3 (Placa-Mãe Freenove) + 2x Sensores E18-D80NK + Módulo 4G/GPS SIM7600SA -> Pasta [Firmware_Sensor_ESP](file:///c:/Users/Acer%20Nitro%20V15/Documents/Projetos/Projeto%20-%20Controle%20de%20Entrada%20Onibus%20e%20Van/Firmware_Sensor_ESP)
2. **Painel do Motorista:** Display Inteligente JC3248W535 (ESP32-S3 + Tela IPS 3.5" Touch 320x480) -> Pasta [Firmware_TELA_ESP](file:///c:/Users/Acer%20Nitro%20V15/Documents/Projetos/Projeto%20-%20Controle%20de%20Entrada%20Onibus%20e%20Van/Firmware_TELA_ESP)
3. **Backup Intacto:** Código original com tela OLED antiga mantido 100% preservado em [Firmware_OLED](file:///c:/Users/Acer%20Nitro%20V15/Documents/Projetos/Projeto%20-%20Controle%20de%20Entrada%20Onibus%20e%20Van/Firmware_OLED).

---

## 1. Diagrama de Comunicação do Sistema

```
+------------------------------------+                  +-----------------------------------+
|      ESP32-S3 DA PORTA             |                  |   JC3248W535 (PAINEL DO MOTORISTA)|
|  (Firmware_Sensor_ESP.ino)         |                  |   (Firmware_TELA_ESP.ino)         |
+------------------------------------+                  +-----------------------------------+
| * 2x Sensores E18-D80NK            |                  | * Display IPS 3.5" (480x320)      |
| * Debounce 5ms instantâneo         |     ESP-NOW      | * Touchscreen Capacitivo          |
| * Modem 4G/GPS SIM7600SA           | <=============>  | * Indicador Lotação (A Bordo)     |
| * Upload Google Cloud (BigQuery)   | (Canal Wi-Fi 1)  | * Botões Touch (Zerar, Inverter)  |
| * Memória Offline (LittleFS)       |  Latência < 5ms  | * Modo Dia / Noite (PWM GPIO 1)   |
+------------------------------------+                  +-----------------------------------+
```

---

## 2. Passo a Passo do Teste em Bancada

### Passo 1: Gravar a Tela JC3248W535
1. Conecte o cabo USB-C da tela **JC3248W535** ao computador.
2. Na Arduino IDE, abra o arquivo [Firmware_TELA_ESP.ino](file:///c:/Users/Acer%20Nitro%20V15/Documents/Projetos/Projeto%20-%20Controle%20de%20Entrada%20Onibus%20e%20Van/Firmware_TELA_ESP/Firmware_TELA_ESP.ino).
3. No menu **Ferramentas (Tools)**, certifique-se de configurar:
   - **Placa:** `ESP32S3 Dev Module`
   - **PSRAM:** `OPI PSRAM` *(Obrigatório!)*
   - **Flash Size:** `16MB (128Mb)`
   - **USB CDC On Boot:** `Enabled`
4. Instale a biblioteca **`GFX Library for Arduino`** pelo Gerenciador de Bibliotecas.
5. Clique em **Carregar (Upload)**.
6. **Resultado Esperado:** A tela ligará com backlight ativo, exibindo a mensagem inicial `CONECTANDO AO SENSOR DA PORTA...` e em seguida o painel completo com o badge vermelho piscante `[PORTA OFFLINE]` (pois o sensor ainda não foi ligado).

---

### Passo 2: Gravar o ESP32 da Porta (Sensor)
1. Conecte a placa-mãe Freenove (com os sensores E18-D80NK) ao computador.
2. Na Arduino IDE, abra o arquivo [Firmware_Sensor_ESP.ino](file:///c:/Users/Acer%20Nitro%20V15/Documents/Projetos/Projeto%20-%20Controle%20de%20Entrada%20Onibus%20e%20Van/Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino).
3. No menu **Ferramentas (Tools)**:
   - **Placa:** `ESP32S3 Dev Module` (ou `Freenove ESP32-S3-WROOM`)
   - **PSRAM:** `OPI PSRAM`
4. Clique em **Carregar (Upload)**.
5. **Resultado Esperado:** 
   - Ao inicializar o ESP-NOW no canal 1, o sensor passará a emitir o pacote de status a cada 400ms.
   - Imediatamente, a tela **JC3248W535** mudará o badge superior para verde: `[LINK: PORTA OK]`.

---

### Passo 3: Testar o Fluxo de Passageiros
1. Passe a mão no **Sensor 1 (Degrau)** e logo em seguida no **Sensor 2 (Corredor)** (movimento de Entrada):
   - A tela exibirá instantaneamente `>> ENTRANDO >>` no quadro da porta.
   - O número de **A BORDO** subirá (+1) e o total de **ENTRADAS** também.
   - O sensor enviará o evento para o modem 4G sincronizar com o BigQuery.
2. Passe a mão no sentido inverso (Sensor 2 -> Sensor 1):
   - A tela exibirá `<< SAINDO <<`.
   - O número de **A BORDO** diminuirá (-1) e o total de **SAÍDAS** subirá (+1).

---

### Passo 4: Testar os Comandos Touch do Motorista
1. **Zerar Viagem:**
   - Toque no botão inferior esquerdo **[ ZERAR ]**.
   - O botão mudará para **[ CONFIRMA? Toque p/ Zerar ]** em amarelo.
   - Toque novamente dentro de 3.5 segundos: os contadores zerarão imediatamente na tela e no sensor da porta!
2. **Inverter Sentido:**
   - Toque no botão central **[ SENTIDO ]**.
   - O sensor inverterá a ordem lógica dos feixes sem precisar mexer em fios.
3. **Modo Noturno (Anti-ofuscamento):**
   - Toque no botão direito **[ BRILHO ]**.
   - O backlight da tela (GPIO 1) reduzirá a intensidade para 24% para não atrapalhar a visão do motorista à noite. Toque novamente para retornar a 100%.

---

## 3. Vantagens Desta Solução no Veículo
* **Instalação Simplificada:** A tela no painel precisa apenas de alimentação 5V (via porta USB do veículo ou conversor Step-Down 12V/24V para 5V). Não há cabos de sinal atravessando a carroceria.
* **Tamanho e Legibilidade:** A tela colorida de 3.5 polegadas é ~14 vezes maior em área útil do que o visor OLED 0.96", permitindo que o motorista enxergue a lotação sem tirar a atenção da via.
* **Segurança e Confiabilidade:** Se por qualquer motivo a tela for desligada ou reiniciada, a contagem física e o envio para a nuvem continuam operando normalmente na placa da porta. Ao religar a tela, ela sincroniza o estado em menos de meio segundo.
