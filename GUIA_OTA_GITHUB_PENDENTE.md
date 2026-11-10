# Checklist Salvo: Ativação do OTA via GitHub, Rota 50m, Trava de Velocidade e API do Cliente

> **Status Atual (Salvo em 07/11/2026):** Todo o código das melhorias já está pronto, compilado e testado localmente na pasta do projeto. Aguardando apenas acesso ao GitHub e ao equipamento para realizar a ativação inicial.

---

## 1. O que já está pronto no código (`v1.1.0`)
1. **Bloqueio de Contagem em Movimento (`> 5.0 km/h`):**
   - Implementado em `Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino` (`VELOCIDADE_MAX_CONTAGEM_KMH = 5.0f` e `ESTADO_AGUARDANDO_LIBERACAO`).
   - Ignora movimentações do líder de equipe na escada com o ônibus andando; libera normalmente até `5.0 km/h` ou em galpão sem sinal de satélite.
   - Compatível 100% com o protocolo ESP-NOW atual (não precisa regravar a tela do motorista `JC3248W535`).
2. **Mapeamento de Rota a cada 50m (Envio em Lote a cada 30s):**
   - Implementado em `Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino` (Haversine 64 bits, `tipo_evento = "ROTA"`) e no `Backend_Google_Cloud/main.py` (suporte a `"lote"`).
   - Mantém `ENTRADA` e `SAIDA` com envio imediato e preserva registros offline na memória `LittleFS` caso falte sinal nos talhões.
3. **Atualização Remota via GitHub (`raw.githubusercontent.com` pelo 4G Vivo):**
   - Implementado em `Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino`, `preparar_ota_github.py` e `PUBLICAR_OTA_GITHUB.bat`.
   - Pacote inicial `ota_github/` (`v1.1.0`, 160 blocos com validação CRC32 + MD5) já gerado e validado.
   - Preserva `passageirosABordo`, `totalEntradas`, `totalSaidas` e `seqEventoGlobal` em memória NVS (`Preferences`) após reiniciar.
4. **Ordem Cronológica Estrita (FIFO) + Deduplicação de Retentativas 4G no BigQuery:**
   - Implementado em `Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino` (`despacharEventoComOrdemFifo`, `capturarHorarioBrasiliaEvento`, `gerarProximoSeqEvento`) e em `Backend_Google_Cloud/main.py` (`converter_horario_br_para_utc` + `row_ids`).
   - Impede que eventos ao vivo furem a fila dos eventos retidos offline em áreas de sombra 4G nos talhões, preserva o milissegundo real de cada passagem e evita linhas duplicadas quando torres rurais demoram a responder.

---

## 2. Passo a Passo Quando Estiver com Acesso ao GitHub e ao Equipamento

### Etapa A — Configurar o GitHub (1 única vez)
1. Acessar `https://github.com/new` e criar um repositório (ex.: `ota-controle-passageiros`).
   - Recomendado: **Public** (não exige token). Se criar **Private**, gerar um *Personal Access Token (classic)* com permissão `repo` e preencher `GITHUB_TOKEN`.
   - Deixar desmarcado *"Add a README file"* (repositório vazio).
2. Editar `Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino` (linhas 46–49) preenchendo:
   ```cpp
   const char* GITHUB_USUARIO      = "SEU_USUARIO_GITHUB";
   const char* GITHUB_REPOSITORIO  = "ota-controle-passageiros";
   const char* GITHUB_BRANCH       = "main";
   const char* GITHUB_TOKEN        = ""; // "" se Public, ou "ghp_..." se Private
   ```
3. No terminal, dentro da pasta raiz do projeto, conectar ao GitHub e subir os arquivos:
   ```powershell
   python preparar_ota_github.py
   git init
   git branch -M main
   git remote add origin https://github.com/<SEU_USUARIO>/<SEU_REPO>.git
   git add .gitignore ota_github Firmware_Sensor_ESP Backend_Google_Cloud PUBLICAR_OTA_GITHUB.bat preparar_ota_github.py GUIA_OTA_GITHUB_PENDENTE.md
   git commit -m "Setup inicial OTA v1.1.0"
   git push -u origin main
   ```

### Etapa B — Atualizar o Cloud Run (Lote de 50m no BigQuery)
1. Executar `Backend_Google_Cloud\deploy_cloud_function.bat` para publicar o `main.py` atualizado no serviço `registrar-passagem` (`controle-passageiros-511515`).

### Etapa C — Última Gravação via Cabo USB na Placa da Porta
1. Conectar o ESP32-S3 da porta via USB e gravar `Firmware_Sensor_ESP.ino` (`v1.1.0`) garantindo em *Tools*:
   - **Board:** `ESP32S3 Dev Module`
   - **Flash Size:** `8MB (64Mb)`
   - **Partition Scheme:** `8M with spiffs (3MB APP/1.5MB SPIFFS)`
   - **PSRAM:** `OPI PSRAM`

---

## 3. Como Enviar Novas Atualizações Remotamente Depois Disso
1. Alterar o código desejado em `Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino`.
2. Incrementar `#define FIRMWARE_VERSION` (ex.: `"1.2.0"`).
3. Executar `PUBLICAR_OTA_GITHUB.bat` (compila, fatia, valida CRC32/MD5 e faz `git push` sozinho).

---

## 4. Pendência Futura: API de Dados Brutos para o Cliente
- Assim que o cliente confirmar o formato desejado para consumir os dados brutos no dashboard próprio dele (ex.: `GET /telemetria?data_inicio=...&data_fim=...` com chave `X-API-KEY` exclusiva de leitura), adicionar a rota `GET` no `Backend_Google_Cloud/main.py`.

