@echo off
chcp 65001 > nul
cd /d "%~dp0"

echo ==============================================================================
echo   DEPLOY DA CLOUD FUNCTION / CLOUD RUN - PROJETO: controle-passageiros-511515
echo   Servico: registrar-passagem (Telemetria BigQuery + Servidor OTA 4G)
echo ==============================================================================

echo [1/2] Definindo projeto ativo no gcloud (controle-passageiros-511515)...
call gcloud config set project controle-passageiros-511515

echo [2/2] Realizando deploy da funcao registrar-passagem em southamerica-east1...
call gcloud functions deploy registrar-passagem ^
  --gen2 ^
  --runtime=python311 ^
  --region=southamerica-east1 ^
  --source=. ^
  --entry-point=registrar_passagem ^
  --trigger-http ^
  --allow-unauthenticated ^
  --set-env-vars GCP_PROJECT=controle-passageiros-511515,BQ_DATASET=telemetria_transporte,BQ_TABLE=eventos_passageiros,API_SECRET_TOKEN=VAN_PASSAGEIROS_SEC_2026 ^
  --memory=256MB ^
  --timeout=120s

echo ==============================================================================
echo   DEPLOY CONCLUIDO!
echo   Endpoint ativo: https://registrar-passagem-188002135994.southamerica-east1.run.app
echo ==============================================================================
pause
