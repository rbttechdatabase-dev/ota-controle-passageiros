@echo off
chcp 65001 > nul
setlocal
cd /d "%~dp0"

echo ==============================================================================
echo   PUBLICADOR AUTOMATICO DE OTA VIA GITHUB (ESP32-S3 + 4G VIVO SIM7600)
echo ==============================================================================
echo.

set "ARDUINO_CLI=%LOCALAPPDATA%\Programs\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
if not exist "%ARDUINO_CLI%" (
    set "ARDUINO_CLI=C:\Program Files\Arduino IDE\resources\app\lib\backend\resources\arduino-cli.exe"
)

set "SKETCH_DIR=%~dp0Firmware_Sensor_ESP"
set "BUILD_TEMP=%~dp0build_ota_temp"

if exist "%ARDUINO_CLI%" (
    echo [1/3] Compilando Firmware_Sensor_ESP.ino ^(ESP32-S3 8MB + Particao OTA + OPI PSRAM^)...
    if not exist "%BUILD_TEMP%" mkdir "%BUILD_TEMP%"
    "%ARDUINO_CLI%" compile ^
      --fqbn "esp32:esp32:esp32s3:UploadSpeed=921600,USBMode=hwcdc,CDCOnBoot=default,MSCOnBoot=default,DFUOnBoot=default,UploadMode=default,CPUFreq=240,FlashMode=qio,FlashSize=8M,PartitionScheme=default_8MB,DebugLevel=none,PSRAM=opi" ^
      --build-path "%BUILD_TEMP%" ^
      "%SKETCH_DIR%"
    if errorlevel 1 (
        echo.
        echo [ERRO] Falha na compilacao do Firmware_Sensor_ESP.ino! Corrija o codigo antes de publicar.
        pause
        exit /b 1
    )
) else (
    echo [1/3] arduino-cli nao encontrado no caminho padrao. Usando binario exportado pela Arduino IDE...
)

echo.
echo [2/3] Gerando blocos Base64 + CRC32 + MD5 na pasta ota_github/...
python preparar_ota_github.py
if errorlevel 1 (
    echo.
    echo [ERRO] Validacao do pacote OTA falhou! Publicacao cancelada.
    pause
    exit /b 1
)

if exist "%BUILD_TEMP%" rmdir /s /q "%BUILD_TEMP%"

echo.
echo [3/3] Enviando atualizacao para o GitHub ^(git add / commit / push^)...
if not exist ".git" (
    echo.
    echo [AVISO] Este diretorio ainda nao foi conectado ao repositorio GitHub ^(.git ausente^).
    echo Os arquivos em "ota_github\" ja estao prontos! Siga o passo a passo inicial do GitHub
    echo para rodar "git init" e "git remote add origin ..." uma unica vez.
    pause
    exit /b 0
)

for /f "tokens=3 delims=|" %%v in (ota_github\ota_info.txt) do set "VERSAO_OTA=%%v"

git add ota_github Firmware_Sensor_ESP/Firmware_Sensor_ESP.ino
git commit -m "OTA Firmware v%VERSAO_OTA%"
if errorlevel 1 (
    echo [AVISO] Nenhuma alteracao nova para commitar ^(ou versao ja commitada^). Tentando git push...
)

git push -u origin main
if errorlevel 1 (
    echo.
    echo [ERRO] Falha no git push! Verifique sua conexao ou credenciais do GitHub.
    pause
    exit /b 1
)

echo.
echo ==============================================================================
echo   SUCESSO! FIRMWARE v%VERSAO_OTA% PUBLICADO NO GITHUB!
echo   Em ate 5 minutos ^(ou ao reiniciar^), o ESP32 do onibus detectara a nova
echo   versao no GitHub pelo 4G Vivo, validara CRC32/MD5 e atualizara sozinho
echo   preservando a contagem atual de passageiros!
echo ==============================================================================
pause

