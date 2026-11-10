# Guia Completo: Controle de Passageiros + ESP32-S3 + E18-D80NK + OLED + SIM7600SA (4G & GPS) + BigQuery

Este guia documenta o funcionamento e teste completo da **Motherboard** personalizada com os sensores infravermelhos industriais, o visor OLED e o módulo **SIM7600SA** para registro georreferenciado e transmissão em tempo real para o **Google BigQuery** (Projeto GCP: `controle-passageiros`).

---

## 1. Mapeamento de Pinos da Placa Personalizada

| Módulo / Periférico | Função | Pino Freenove | GPIO Firmware | Notas |
| :--- | :--- | :--- | :--- | :--- |
| **Sensor 1 (Externo / Degrau)** | Sinal Digital NPN | Barra Esq, Pino 3 (Silk `4`) | **GPIO 4** | Primeiro feixe da passagem |
| **Sensor 2 (Interno / Corredor)** | Sinal Digital NPN | Barra Esq, Pino 4 (Silk `5`) | **GPIO 5** | Segundo feixe da passagem |
| **Display OLED (SDA)** | Dados I2C | Barra Dir, Pino 3 (Silk `1`) | **GPIO 1** | Barramento I2C a 400 kHz |
| **Display OLED (SCL)** | Clock I2C | Barra Dir, Pino 4 (Silk `2`) | **GPIO 2** | Barramento I2C a 400 kHz |
| **SIM7600SA (PWRKEY)** | Ligar Módulo 4G | Barra Esq, Pino 11 (Silk `8`) | **GPIO 8** | Pulso LOW de 1.5s no boot |
| **SIM7600SA (TXD)** | Comunicação Serial | Barra Esq, Pino 9 (Silk `17`) | **GPIO 17 (RX_ESP)** | Recebe respostas e NMEA |
| **SIM7600SA (RXD)** | Comunicação Serial | Barra Esq, Pino 10 (Silk `18`)| **GPIO 18 (TX_ESP)** | Envia comandos AT |

---

## 2. Arquitetura Dual-Core e Fluxo com Google BigQuery

O sistema aproveita os dois núcleos do **ESP32-S3** para garantir máxima confiabilidade:
1. **Core 1 (Visão / Sensores e Display):**
   * Processamento com latência zero (microsegundos).
   * Debounce digital de 30ms nos feixes ópticos infravermelhos.
   * Ao detectar uma travessia, insere o evento instantaneamente na fila assíncrona do FreeRTOS.
2. **Core 0 (Módulo 4G SIM7600SA & Cloud BigQuery):**
   * Inicializa a rede celular 4G LTE e abre o contexto de dados IP (`AT+NETOPEN`).
   * Consulta as coordenadas de satélites GNSS continuamente.
   * Descarrega a fila de eventos disparando requisições **HTTPS POST** para a Cloud Function do projeto `controle-passageiros`.
   * A Cloud Function grava o registro diretamente no **BigQuery** (`telemetria_frota.registros_passageiros`).
   * Envia batimento periódico de posição e lotação (Heartbeat) a cada 30 segundos, mesmo sem movimento na porta.

---

## 3. Visualização no Display OLED 0.96"

O cabeçalho superior do OLED agora exibe o diagnóstico de conectividade em tempo real:
* **Topo Esquerdo (GPS):**
  * `GPS:BUSCA`: Aguardando sincronização de satélites.
  * `GPS:OK`: Coordenadas de latitude e longitude travadas com sucesso.
* **Topo Direito (4G & Nuvem):**
  * `4G:OFF`: Sem conexão de dados celulares.
  * `4G:ON`: Registrado na rede 4G da operadora.
  * `4G:ENV...`: Transmitindo pacote HTTPS para o Google Cloud.
  * `4G:BQ OK`: Confirmação de recebimento com status HTTP 200 do BigQuery.

---

## 4. Dicas de Bancada (Antenas e Conectores)

> [!IMPORTANT]
> 1. **Antena GPS:** Conecte a antena GPS quadrada (cerâmica/ativa) no conector rotulado como **`GNSS`** ou **`GPS`** do módulo SIM7600SA. Posicione-a próxima a uma janela para fix rápido.
> 2. **Antena 4G/LTE:** Conecte a antena haste/flexível no conector rotulado **`MAIN`** do SIM7600SA para recepção ideal de dados 4G.
> 3. **Alimentação:** Durante a transmissão 4G, o SIM7600SA pode drenar picos de corrente de até 2A. Garanta que o regulador Step-Down LM2596 esteja fornecendo 5V estáveis com terra comum.

---

## 5. Como Fazer o Deploy do Backend no Google Cloud

Na pasta `Backend_Google_Cloud`:
1. Abra o prompt de comando nessa pasta.
2. Execute o arquivo:
   ```cmd
   deploy_cloud_function.bat
   ```
3. O script ativará as APIs do BigQuery e Cloud Functions no projeto `controle-passageiros` e fará o deploy automático da função `registrar-telemetria`.
4. Copie a URL HTTPS gerada e atualize a variável `CLOUD_FUNCTION_URL` em `Teste_Sensor_E18_D80NK.ino` caso seja diferente da padrão.
