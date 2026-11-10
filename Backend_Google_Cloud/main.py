"""
Cloud Function / Cloud Run para Ingestao de Telemetria no Google BigQuery
Suporta envio unitario (ENTRADA / SAIDA imediata) e envio em lote ("lote" para Rota a cada 50m).

Projeto Google Cloud: controle-passageiros-511515
Dataset BigQuery: telemetria_transporte
Tabela BigQuery: eventos_passageiros
"""

import os
import json
import time
from datetime import datetime, timezone, timedelta
import functions_framework
from google.cloud import bigquery

# ==============================================================================
# CONFIGURACOES DO GOOGLE CLOUD
# ==============================================================================
PROJECT_ID = os.environ.get("GCP_PROJECT", "controle-passageiros-511515")
DATASET_ID = os.environ.get("BQ_DATASET", "telemetria_transporte")
TABLE_ID = os.environ.get("BQ_TABLE", "eventos_passageiros")

# Chaves de seguranca aceitas
AUTH_TOKENS_ACEITOS = {
    "VAN_PASSAGEIROS_SEC_2026",
    "SENHA_SEGURA_FROTA_2026",
}
_env_token = os.environ.get("API_SECRET_TOKEN", "").strip()
if _env_token:
    AUTH_TOKENS_ACEITOS.add(_env_token)

tabela_completa = f"{PROJECT_ID}.{DATASET_ID}.{TABLE_ID}"

# Cliente BigQuery com inicializacao protegida (nao quebra o startup do container)
_bq_client = None


def get_bq_client():
    global _bq_client
    if _bq_client is None:
        try:
            _bq_client = bigquery.Client(project=PROJECT_ID)
        except Exception:
            _bq_client = bigquery.Client()
    return _bq_client


def extrair_token(request, dados_json=None):
    token = None
    if isinstance(dados_json, dict):
        token = dados_json.get("X-API-KEY") or dados_json.get("token")
    if not token:
        token = (
            request.args.get("token")
            or request.args.get("X-API-KEY")
            or request.headers.get("X-API-KEY")
            or request.headers.get("X-Api-Key")
        )
    return str(token).strip() if token else ""


def token_eh_valido(token_recebido: str) -> bool:
    if not token_recebido:
        return False
    return (
        token_recebido in AUTH_TOKENS_ACEITOS
        or "VAN_PASSAGEIROS_SEC_2026" in token_recebido
    )


def converter_horario_br_para_utc(
    horario_br: str,
    fallback_utc: datetime,
    ms_evento: int = 0,
    seq_evento: int = 0,
) -> tuple[str, int, bool]:
    """
    Converte 'YYYY-MM-DD HH:MM:SS' (UTC-3) capturado no ESP32 para ISO UTC com precisao sub-segundo.
    Retorna (iso_utc, epoch_ms_evento, veio_do_dispositivo).
    """
    ms_clamped = max(0, min(999, int(ms_evento or 0)))
    micro_tiebreak = max(0, int(seq_evento or 0)) % 1000
    microseg = (ms_clamped * 1000) + micro_tiebreak

    if horario_br:
        texto = str(horario_br).strip()
        if texto and texto != "-":
            try:
                fuso_br = timezone(timedelta(hours=-3))
                dt_br = datetime.strptime(texto[:19], "%Y-%m-%d %H:%M:%S").replace(
                    microsecond=microseg,
                    tzinfo=fuso_br,
                )
                if dt_br.year >= 2025:
                    dt_utc = dt_br.astimezone(timezone.utc)
                    epoch_ms = int(dt_br.replace(microsecond=0).timestamp() * 1000) + ms_clamped
                    return dt_utc.isoformat(), epoch_ms, True
            except Exception:
                pass

    return fallback_utc.isoformat(), int(fallback_utc.timestamp() * 1000), False


def montar_registro_bigquery(item: dict, padrao: dict, idx: int, agora_utc: datetime, horario_br_servidor: str) -> dict:
    """Monta um dicionario pronto para insercao na tabela eventos_passageiros."""
    def obter(chave1, chave2=None, valor_default=None):
        if chave1 in item and item[chave1] is not None:
            return item[chave1]
        if chave2 and chave2 in item and item[chave2] is not None:
            return item[chave2]
        if chave1 in padrao and padrao[chave1] is not None:
            return padrao[chave1]
        if chave2 and chave2 in padrao and padrao[chave2] is not None:
            return padrao[chave2]
        return valor_default

    a_bordo = int(obter("passageiros_a_bordo", "a_bordo", 0))
    entradas = int(obter("total_entradas", "entradas", 0))
    saidas = int(obter("total_saidas", "saidas", 0))

    lat_raw = obter("latitude", "lat", None)
    lon_raw = obter("longitude", "lon", None)
    lat = float(lat_raw) if (lat_raw is not None and str(lat_raw).strip() != "") else None
    lon = float(lon_raw) if (lon_raw is not None and str(lon_raw).strip() != "") else None
    if lat == 0.0 and lon == 0.0:
        lat = None
        lon = None

    altitude = float(obter("altitude_m", None, 0.0) or 0.0)
    velocidade = float(obter("velocidade_kmh", None, 0.0) or 0.0)

    ponto_geo = f"POINT({lon} {lat})" if (lat is not None and lon is not None) else None
    veiculo_nome = str(obter("veiculo_id", "veiculo", "BUS_01"))
    tipo_evento = str(obter("tipo_evento", "evento", "REGISTRO"))

    ms_raw = item.get("ms_evento")
    if ms_raw is None and idx == 0 and "lote" not in padrao:
        ms_raw = padrao.get("ms_evento")
    try:
        ms_evento = int(ms_raw) if ms_raw is not None else 0
    except Exception:
        ms_evento = 0

    seq_raw = item.get("seq_evento")
    if seq_raw is None and idx == 0 and "lote" not in padrao:
        seq_raw = padrao.get("seq_evento")
    try:
        seq_evento = int(seq_raw) if seq_raw is not None else 0
    except Exception:
        seq_evento = 0

    horario_br_disp = item.get("horario_brasilia") or item.get("timestamp_brasilia")
    if not horario_br_disp and idx == 0 and "lote" not in padrao:
        horario_br_disp = padrao.get("horario_brasilia") or padrao.get("timestamp_brasilia")

    horario_br_limpo = str(horario_br_disp).strip() if horario_br_disp else ""
    if horario_br_limpo == "-":
        horario_br_limpo = ""

    horario_br_final = horario_br_limpo if horario_br_limpo else horario_br_servidor
    timestamp_ingestao_iso = agora_utc.isoformat()
    timestamp_evento_iso, epoch_evento_ms, ts_veio_do_disp = converter_horario_br_para_utc(
        horario_br_limpo,
        agora_utc,
        ms_evento=ms_evento,
        seq_evento=seq_evento,
    )

    # ID deterministico quando seq_evento esta presente -> deduplicacao nativa no BigQuery em retentativas 4G
    if seq_evento > 0:
        if ts_veio_do_disp:
            id_evento = f"{veiculo_nome}_{epoch_evento_ms}_{seq_evento:07d}"
        else:
            id_evento = f"{veiculo_nome}_seq_{seq_evento:07d}"
    else:
        epoch_srv_ms = int(time.time() * 1000)
        id_evento = f"{veiculo_nome}_{epoch_srv_ms}" if idx == 0 else f"{veiculo_nome}_{epoch_srv_ms}_{idx}"

    return {
        "id_evento": id_evento,
        "tipo_evento": tipo_evento,
        "veiculo_id": veiculo_nome,
        "passageiros_a_bordo": a_bordo,
        "total_entradas": entradas,
        "total_saidas": saidas,
        "latitude": lat,
        "longitude": lon,
        "ponto_geografico": ponto_geo,
        "altitude_m": altitude,
        "velocidade_kmh": velocidade,
        "timestamp_evento": timestamp_evento_iso,
        "timestamp_ingestao": timestamp_ingestao_iso,
        "horario_brasilia": horario_br_final
    }


def processar_requisicao(request):
    """Logica principal de ingestao de telemetria (unitario e lote de rota 50m)."""
    if request.method == "OPTIONS":
        headers = {
            "Access-Control-Allow-Origin": "*",
            "Access-Control-Allow-Methods": "POST, OPTIONS",
            "Access-Control-Allow-Headers": "Content-Type, Authorization, X-Api-Key, X-API-KEY",
            "Access-Control-Max-Age": "3600"
        }
        return ("", 204, headers)

    if request.method != "POST":
        return (
            json.dumps({"erro": "Metodo nao permitido. Utilize POST."}),
            405,
            {"Content-Type": "application/json"}
        )

    try:
        dados = request.get_json(silent=True)
        if not dados or not isinstance(dados, dict):
            return (json.dumps({"erro": "JSON invalido ou vazio."}), 400, {"Content-Type": "application/json"})
    except Exception as e:
        return (json.dumps({"erro": f"Falha ao ler JSON: {str(e)}"}), 400, {"Content-Type": "application/json"})

    token_recebido = extrair_token(request, dados)
    if token_recebido and not token_eh_valido(token_recebido):
        print(f"[SEGURANCA] Token invalido recebido: {token_recebido}")
        return (json.dumps({"erro": "Nao autorizado. Token invalido."}), 401, {"Content-Type": "application/json"})

    try:
        agora_utc = datetime.now(timezone.utc)
        fuso_br = timezone(timedelta(hours=-3))
        horario_br_calculado = datetime.now(fuso_br).strftime("%Y-%m-%d %H:%M:%S")

        lista_itens = dados.get("lote")
        if isinstance(lista_itens, list):
            if len(lista_itens) == 0:
                return (json.dumps({"erro": "Lista 'lote' vazia."}), 400, {"Content-Type": "application/json"})
            itens_validos = [item for item in lista_itens if isinstance(item, dict)]
            # Se os itens possuem seq_evento do ESP32, garante ordenacao cronologica crescente no lote
            if all(int(it.get("seq_evento") or 0) > 0 for it in itens_validos):
                itens_validos.sort(key=lambda it: int(it.get("seq_evento") or 0))
            registros = [
                montar_registro_bigquery(item, dados, idx, agora_utc, horario_br_calculado)
                for idx, item in enumerate(itens_validos)
            ]
        else:
            registros = [montar_registro_bigquery(dados, dados, 0, agora_utc, horario_br_calculado)]

        client = get_bq_client()
        row_ids = [reg["id_evento"] for reg in registros]
        erros = client.insert_rows_json(
            tabela_completa,
            registros,
            row_ids=row_ids,
            ignore_unknown_values=True,
        )

        if erros:
            print(f"[BIGQUERY ERRO] Falha ao inserir {len(registros)} registro(s): {erros}")
            return (
                json.dumps({"erro": "Erro ao gravar no BigQuery", "detalhes": str(erros)}),
                500,
                {"Content-Type": "application/json"}
            )

        ultimo_reg = registros[-1]
        versao_fw = str(dados.get("versao_fw") or "").strip()

        print(
            f"[SUCESSO] {len(registros)} evento(s) gravado(s) p/ {ultimo_reg['veiculo_id']} "
            f"(FW={versao_fw or 'legado'}) | Ultimo={ultimo_reg['tipo_evento']} "
            f"| A bordo={ultimo_reg['passageiros_a_bordo']}"
        )

        return (
            json.dumps({
                "status": "sucesso",
                "gravados": len(registros),
                "id_evento": ultimo_reg["id_evento"],
                "veiculo": ultimo_reg["veiculo_id"],
                "a_bordo": ultimo_reg["passageiros_a_bordo"],
                "horario_brasilia": ultimo_reg["horario_brasilia"]
            }),
            200,
            {"Content-Type": "application/json"}
        )

    except Exception as e:
        print(f"[ERRO PROCESSAMENTO] {str(e)}")
        return (json.dumps({"erro": f"Erro interno: {str(e)}"}), 500, {"Content-Type": "application/json"})


# ==============================================================================
# ENTRY POINTS COMPATIVEIS COM QUALQUER CONFIGURACAO NO GOOGLE CLOUD
# ==============================================================================
@functions_framework.http
def registrar_passagem(request):
    return processar_requisicao(request)


@functions_framework.http
def registrar_telemetria(request):
    return processar_requisicao(request)


@functions_framework.http
def main(request):
    return processar_requisicao(request)
