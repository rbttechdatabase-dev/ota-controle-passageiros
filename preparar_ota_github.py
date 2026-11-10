"""
Empacotador de Atualizacao Remota (OTA 4G SIM7600 via GitHub)
-------------------------------------------------------------
1. Localiza e valida o binario compilado Firmware_Sensor_ESP.ino.bin:
   - Confere o byte magico ESP32 (0xE9).
   - Confere se a constante FIRMWARE_VERSION do .ino esta gravada dentro do .bin
     (impede publicar binario antigo e causar loop de download).
2. Limpa pastas de blocos de versoes antigas para manter o repositorio GitHub leve (~1.3 MB).
3. Fatiamento seguro em blocos Base64 de 6 KB com CRC32 IEEE 802.3 individual:
   - Gera ota_github/ota_info.txt
   - Gera ota_github/chunks/v<VERSAO>/c_0000.txt ... c_NNNN.txt
"""

import os
import re
import sys
import zlib
import base64
import shutil
import hashlib
import argparse

PROJETO_ROOT = os.path.dirname(os.path.abspath(__file__))
INO_PATH = os.path.join(PROJETO_ROOT, "Firmware_Sensor_ESP", "Firmware_Sensor_ESP.ino")
OTA_GH_DIR = os.path.join(PROJETO_ROOT, "ota_github")
OTA_INFO_PATH = os.path.join(OTA_GH_DIR, "ota_info.txt")
OTA_CHUNKS_ROOT = os.path.join(OTA_GH_DIR, "chunks")

CHUNK_RAW_BYTES = 6144  # 6 KB binarios -> 8192 caracteres Base64 exatos por arquivo


def extrair_info_do_ino(caminho_ino: str):
    if not os.path.isfile(caminho_ino):
        raise FileNotFoundError(f"Arquivo nao encontrado: {caminho_ino}")
    with open(caminho_ino, "r", encoding="utf-8", errors="ignore") as f:
        conteudo = f.read()

    m_ver = re.search(r'#define\s+FIRMWARE_VERSION\s+"([^"]+)"', conteudo)
    if not m_ver:
        raise ValueError("Nao foi possivel localizar #define FIRMWARE_VERSION em Firmware_Sensor_ESP.ino")

    m_user = re.search(r'GITHUB_USUARIO\s*=\s*"([^"]*)"', conteudo)
    m_repo = re.search(r'GITHUB_REPOSITORIO\s*=\s*"([^"]*)"', conteudo)
    gh_user = m_user.group(1).strip() if m_user else ""
    gh_repo = m_repo.group(1).strip() if m_repo else ""

    return m_ver.group(1).strip(), gh_user, gh_repo


def localizar_binario_padrao() -> str:
    pasta_fw = os.path.join(PROJETO_ROOT, "Firmware_Sensor_ESP")
    candidatos = [
        os.path.join(PROJETO_ROOT, "build_ota_temp", "Firmware_Sensor_ESP.ino.bin"),
        os.path.join(pasta_fw, "build", "esp32.esp32.esp32s3", "Firmware_Sensor_ESP.ino.bin"),
        os.path.join(pasta_fw, "Firmware_Sensor_ESP.ino.esp32s3.bin"),
        os.path.join(pasta_fw, "Firmware_Sensor_ESP.ino.bin"),
    ]
    pasta_build = os.path.join(pasta_fw, "build")
    if os.path.isdir(pasta_build):
        for raiz, _, arquivos in os.walk(pasta_build):
            for arq in arquivos:
                if arq == "Firmware_Sensor_ESP.ino.bin":
                    candidatos.append(os.path.join(raiz, arq))

    existentes = [p for p in candidatos if os.path.isfile(p)]
    if not existentes:
        raise FileNotFoundError(
            "Nenhum arquivo Firmware_Sensor_ESP.ino.bin encontrado.\n"
            "Execute PUBLICAR_OTA_GITHUB.bat ou clique em 'Sketch -> Exportar Binario Compilado' na Arduino IDE."
        )
    existentes.sort(key=lambda p: os.path.getmtime(p), reverse=True)
    return existentes[0]


def gerar_pacote_github(caminho_bin: str, versao: str, gh_user: str, gh_repo: str):
    tamanho = os.path.getsize(caminho_bin)
    if tamanho < 100_000 or tamanho > 3_200_000:
        raise ValueError(
            f"Tamanho do binario invalido ({tamanho} bytes). "
            "Deve estar entre 100 KB e 3.2 MB (limite da particao OTA)."
        )

    with open(caminho_bin, "rb") as f:
        dados = f.read()

    if dados[0] != 0xE9:
        raise ValueError(
            f"Cabecalho invalido (0x{dados[0]:02X} != 0xE9). "
            "Use 'Firmware_Sensor_ESP.ino.bin' (NAO use .merged.bin nem .bootloader.bin)!"
        )

    if versao.encode("utf-8") not in dados:
        raise ValueError(
            f"A versao '{versao}' definida no .ino NAO consta dentro do binario compilado!\n"
            "Recompile o projeto antes de publicar para evitar loop infinito de OTA."
        )

    md5_hex = hashlib.md5(dados).hexdigest().lower()

    # Limpa chunks de versoes anteriores de forma resiliente no Windows (evita WinError 5 de indexador/antivirus)
    os.makedirs(OTA_CHUNKS_ROOT, exist_ok=True)
    pasta_versao = os.path.join(OTA_CHUNKS_ROOT, f"v{versao}")
    for nome_item in os.listdir(OTA_CHUNKS_ROOT):
        caminho_item = os.path.join(OTA_CHUNKS_ROOT, nome_item)
        if os.path.isdir(caminho_item):
            for arq_antigo in os.listdir(caminho_item):
                arq_path = os.path.join(caminho_item, arq_antigo)
                if os.path.isfile(arq_path):
                    os.remove(arq_path)
            if os.path.normcase(caminho_item) != os.path.normcase(pasta_versao):
                try:
                    os.rmdir(caminho_item)
                except OSError:
                    shutil.rmtree(caminho_item, ignore_errors=True)
        elif os.path.isfile(caminho_item):
            os.remove(caminho_item)

    os.makedirs(pasta_versao, exist_ok=True)

    offset = 0
    indice = 0
    while offset < tamanho:
        bloco = dados[offset: offset + CHUNK_RAW_BYTES]
        crc32_val = zlib.crc32(bloco) & 0xFFFFFFFF
        crc32_hex = f"{crc32_val:08x}"
        b64_str = base64.b64encode(bloco).decode("ascii")

        conteudo_bloco = f"#OTA|{offset}|{len(bloco)}|{crc32_hex}|{b64_str}|END#"
        caminho_bloco = os.path.join(pasta_versao, f"c_{indice:04d}.txt")
        with open(caminho_bloco, "w", encoding="ascii", newline="\n") as fc:
            fc.write(conteudo_bloco)

        offset += len(bloco)
        indice += 1

    # Formato: #OTA_INFO|<ativa>|<versao>|<tamanho_bytes>|<md5_hex>|<total_blocos>|END#
    os.makedirs(OTA_GH_DIR, exist_ok=True)
    conteudo_info = f"#OTA_INFO|1|{versao}|{tamanho}|{md5_hex}|{indice}|END#\n"
    with open(OTA_INFO_PATH, "w", encoding="ascii", newline="\n") as fi:
        fi.write(conteudo_info)

    print("==========================================================================")
    print("  PACOTE OTA GITHUB GERADO E VALIDADO COM SUCESSO!")
    print("==========================================================================")
    print(f"  Versao Publicada : v{versao}")
    print(f"  Tamanho Imagem   : {tamanho:,} bytes ({tamanho / 1024:.1f} KB)")
    print(f"  MD5 Completo     : {md5_hex}")
    print(f"  Total de Blocos  : {indice} arquivos em ota_github/chunks/v{versao}/")
    if gh_user and gh_user != "SEU_USUARIO_GITHUB" and gh_repo:
        print(f"  URL Manifesto    : https://raw.githubusercontent.com/{gh_user}/{gh_repo}/main/ota_github/ota_info.txt")
    else:
        print("  [LEMBRETE] Preencha GITHUB_USUARIO e GITHUB_REPOSITORIO no topo do Firmware_Sensor_ESP.ino!")
    print("==========================================================================")


def desativar_ota():
    os.makedirs(OTA_GH_DIR, exist_ok=True)
    with open(OTA_INFO_PATH, "w", encoding="ascii", newline="\n") as fi:
        fi.write("#OTA_INFO|0||0||0|END#\n")
    print("[OTA GITHUB] Atualizacao remota marcada como INATIVA em ota_github/ota_info.txt.")


def main():
    parser = argparse.ArgumentParser(description="Empacota firmware ESP32-S3 para OTA via GitHub.")
    parser.add_argument("--bin", default="", help="Caminho opcional do arquivo .bin")
    parser.add_argument("--versao", default="", help="Sobrescreve versao (padrao: le FIRMWARE_VERSION do .ino)")
    parser.add_argument("--desativar", action="store_true", help="Desativa OTA no manifesto ota_info.txt")
    args = parser.parse_args()

    if args.desativar:
        desativar_ota()
        return

    try:
        versao_ino, gh_user, gh_repo = extrair_info_do_ino(INO_PATH)
        versao = args.versao.strip() if args.versao.strip() else versao_ino
        caminho_bin = args.bin.strip() if args.bin.strip() else localizar_binario_padrao()
        gerar_pacote_github(caminho_bin, versao, gh_user, gh_repo)
    except Exception as e:
        print(f"\n[ERRO AO EMPACOTAR OTA GITHUB] {e}\n", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()

