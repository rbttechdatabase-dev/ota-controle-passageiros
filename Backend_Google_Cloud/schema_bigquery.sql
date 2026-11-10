-- ==============================================================================
-- SCRIPT DDL: CRIAÇÃO DO DATASET E TABELA NO GOOGLE BIGQUERY
-- Projeto: controle-passageiros
-- ==============================================================================

-- 1. Criação do Dataset de Telemetria (Região São Paulo: southamerica-east1)
CREATE SCHEMA IF NOT EXISTS `controle-passageiros.telemetria_frota`
OPTIONS(
  location="southamerica-east1",
  description="Dataset contendo registros de contagem de passageiros e coordenadas GPS da frota"
);

-- 2. Criação da Tabela com Particionamento Diário por Data/Hora
CREATE TABLE IF NOT EXISTS `controle-passageiros.telemetria_frota.registros_passageiros`
(
  veiculo_id STRING NOT NULL OPTIONS(description="Identificador único da van ou ônibus (ex: VAN-01)"),
  timestamp TIMESTAMP NOT NULL OPTIONS(description="Data e hora UTC do registro"),
  tipo_evento STRING NOT NULL OPTIONS(description="Tipo de ocorrência: ENTRADA, SAIDA ou PERIODICO"),
  entradas_total INT64 NOT NULL OPTIONS(description="Contador acumulado de passageiros que entraram"),
  saidas_total INT64 NOT NULL OPTIONS(description="Contador acumulado de passageiros que saíram"),
  passageiros_a_bordo INT64 NOT NULL OPTIONS(description="Saldo atual de passageiros no interior do veículo"),
  latitude FLOAT64 OPTIONS(description="Coordenada de latitude em graus decimais"),
  longitude FLOAT64 OPTIONS(description="Coordenada de longitude em graus decimais"),
  velocidade_kmh FLOAT64 OPTIONS(description="Velocidade aferida pelo módulo GPS"),
  gps_fix BOOL OPTIONS(description="Indica se as coordenadas possuem sinal estável de satélites"),
  data_utc STRING OPTIONS(description="Data formatada no padrão DD/MM/AAAA"),
  hora_utc STRING OPTIONS(description="Horário formatado no padrão HH:MM:SS"),
  ip_origem STRING OPTIONS(description="IP público da conexão celular 4G")
)
PARTITION BY DATE(timestamp)
CLUSTER BY veiculo_id, tipo_evento
OPTIONS(
  description="Eventos de fluxo de passageiros e geolocalização coletados via SIM7600SA",
  require_partition_filter=false
);

-- 3. Consulta de Exemplo para Monitoramento em Tempo Real
/*
SELECT 
  veiculo_id,
  timestamp,
  tipo_evento,
  passageiros_a_bordo,
  latitude,
  longitude,
  CONCAT('https://maps.google.com/?q=', CAST(latitude AS STRING), ',', CAST(longitude AS STRING)) AS link_maps
FROM `controle-passageiros.telemetria_frota.registros_passageiros`
ORDER BY timestamp DESC
LIMIT 50;
*/
