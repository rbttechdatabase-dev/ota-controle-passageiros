"""
Script de Teste de Ingestão de Telemetria no BigQuery
Envia evento com o cabeçalho oficial X-API-KEY para a Cloud Function registrar-passagem
"""

import urllib.request
import json
import time

URL_ENDPOINT = "https://registrar-passagem-188002135994.southamerica-east1.run.app"
API_KEY = "VAN_PASSAGEIROS_SEC_2026"

def simular_evento(a_bordo, entradas, saidas, lat, lon):
    from datetime import datetime, timezone, timedelta
    fuso_br = timezone(timedelta(hours=-3))
    horario_agora = datetime.now(fuso_br).strftime("%Y-%m-%d %H:%M:%S")

    payload = {
        "veiculo_id": "BUS_01",
        "veiculo": "BUS_01",
        "horario_brasilia": horario_agora,
        "a_bordo": a_bordo,
        "passageiros_a_bordo": a_bordo,
        "entradas": entradas,
        "total_entradas": entradas,
        "saidas": saidas,
        "total_saidas": saidas,
        "latitude": lat,
        "longitude": lon,
        "lat": lat,
        "lon": lon,
        "altitude_m": 550.0,
        "velocidade_kmh": 0.0
    }

    data_bytes = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        URL_ENDPOINT,
        data=data_bytes,
        headers={
            "Content-Type": "application/json",
            "X-API-KEY": API_KEY,
            "User-Agent": "ESP32-SIM7600-Simulator"
        }
    )

    print(f"\n[ENVIANDO TESTE] A Bordo: {a_bordo} | IN: {entradas} | OUT: {saidas}")
    try:
        with urllib.request.urlopen(req) as resp:
            print(f"Status HTTP: {resp.status}")
            print(f"Resposta: {resp.read().decode('utf-8')}")
    except urllib.error.HTTPError as e:
        print(f"Erro HTTP {e.code}: {e.read().decode('utf-8')}")
    except Exception as e:
        print(f"Erro de conexao: {e}")

if __name__ == "__main__":
    print("=== TESTE DE INGESTAO BIGQUERY: PROJETO controle-passageiros-511515 ===")
    simular_evento(a_bordo=4, entradas=4, saidas=0, lat=-20.825184, lon=-49.381607)
