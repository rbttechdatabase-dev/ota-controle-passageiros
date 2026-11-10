import cv2
import time
import argparse
from ultralytics import YOLO

# ====================================================================
# SCRIPT DE VISÃO COMPUTACIONAL COM IA (YOLOv8 + RASTREAMENTO MULTI-PESSOAS)
# Conecta diretamente no fluxo de vídeo do ESP32-CAM (OV2640)
# ====================================================================

def main():
    parser = argparse.ArgumentParser(description="Detector e Rastreador de Pessoas com IA (YOLOv8)")
    parser.add_argument("--ip", type=str, default="", help="Endereço IP do ESP32 (ex: 192.168.1.100)")
    args = parser.parse_args()

    ip = args.ip
    if not ip:
        print("\n=======================================================")
        print("   SISTEMA DE DETECCAO E CONTAGEM COM IA (YOLOv8)      ")
        print("=======================================================")
        entrada = input("Digite o IP do ESP32 (ou pressione ENTER para 192.168.4.1): ").strip()
        ip = entrada if entrada else "192.168.4.1"

    stream_url = f"http://{ip}:81/stream"
    print(f"\n[CONEXAO] Conectando ao fluxo de video: {stream_url} ...")

    cap = cv2.VideoCapture(stream_url)
    if not cap.isOpened():
        print(f"[ERRO] Nao foi possivel conectar ao stream em: {stream_url}")
        print("Dicas:")
        print("1. Verifique se o ESP32 esta ligado e conectado ao Wi-Fi.")
        print(f"2. Teste abrir no seu navegador: http://{ip}")
        print("3. Certifique-se de que o computador esta na mesma rede do ESP32.")
        return

    print("\n[IA] Carregando modelo ultraleve YOLOv8 Nano (yolov8n.pt)...")
    model = YOLO("yolov8n.pt")

    # Contadores
    total_in = 0
    total_out = 0
    a_bordo = 0

    # Rotação da imagem (0, 90, 180, 270 graus)
    # A IA precisa que as pessoas estejam 'em pé' para detectar com precisão!
    rotation_deg = 270 # Começa em 270 para corrigir a câmera deitada

    # Rastreamento de posições anteriores {track_id: x_anterior}
    track_history = {}
    counted_ids = {}

    prev_time = time.time()
    fps = 0.0

    print("\n[OK] Streaming e IA iniciados!")
    print("=======================================================")
    print(" COMANDOS NO TECLADO (com a janela do video ativa):")
    print("  [G] -> Girar imagem 90 graus (ajuste ate ficar 'em pe')")
    print("  [R] -> Zerar contadores de passageiros")
    print("  [Q] -> Fechar e sair")
    print("=======================================================\n")

    while True:
        ret, frame = cap.read()
        if not ret or frame is None:
            time.sleep(0.05)
            continue

        # Aplica rotação para a IA enxergar a pessoa na vertical correta
        if rotation_deg == 90:
            frame = cv2.rotate(frame, cv2.ROTATE_90_CLOCKWISE)
        elif rotation_deg == 180:
            frame = cv2.rotate(frame, cv2.ROTATE_180)
        elif rotation_deg == 270:
            frame = cv2.rotate(frame, cv2.ROTATE_90_COUNTERCLOCKWISE)

        h, w = frame.shape[:2]
        line_x = w // 2 # Linha no meio da tela

        # FPS real
        curr_time = time.time()
        fps = 0.9 * fps + 0.1 * (1.0 / max(0.001, (curr_time - prev_time)))
        prev_time = curr_time

        # Rastreia pessoas (classe 0) com sensibilidade calibrada (conf=0.20)
        results = model.track(frame, persist=True, classes=[0], conf=0.20, verbose=False)

        # Desenha a linha de contagem amarela
        cv2.line(frame, (line_x, 0), (line_x, h), (0, 255, 255), 2)
        cv2.putText(frame, "LINHA DE CONTAGEM", (line_x - 70, 25),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.45, (0, 255, 255), 1)

        # Processa cada pessoa detectada
        if results and results[0].boxes is not None:
            boxes = results[0].boxes.xyxy.cpu().numpy().astype(int)
            confidences = results[0].boxes.conf.cpu().numpy()
            track_ids = results[0].boxes.id.cpu().numpy().astype(int) if results[0].boxes.id is not None else [None] * len(boxes)

            for box, track_id, conf in zip(boxes, track_ids, confidences):
                x1, y1, x2, y2 = box
                cx = (x1 + x2) // 2
                cy = (y1 + y2) // 2

                # Desenha a caixa verde na pessoa
                cv2.rectangle(frame, (x1, y1), (x2, y2), (0, 255, 0), 2)
                cv2.circle(frame, (cx, cy), 4, (0, 0, 255), -1)

                id_label = f"Pessoa #{track_id}" if track_id is not None else "Detectando..."
                label = f"{id_label} ({int(conf * 100)}%)"
                cv2.putText(frame, label, (x1, max(18, y1 - 6)),
                            cv2.FONT_HERSHEY_SIMPLEX, 0.48, (0, 255, 0), 1)

                # Verifica cruzamento de linha para contagem
                if track_id is not None:
                    if track_id in track_history:
                        prev_cx = track_history[track_id]

                        # Esquerda -> Direita = ENTRADA (+1)
                        if prev_cx < line_x and cx >= line_x:
                            if track_id not in counted_ids or counted_ids[track_id] != 'in':
                                total_in += 1
                                a_bordo += 1
                                counted_ids[track_id] = 'in'
                                print(f">>> [IA] PESSOA #{track_id} ENTROU (+1)! Total a bordo: {a_bordo}")

                        # Direita -> Esquerda = SAÍDA (-1)
                        elif prev_cx > line_x and cx <= line_x:
                            if track_id not in counted_ids or counted_ids[track_id] != 'out':
                                total_out += 1
                                if a_bordo > 0:
                                    a_bordo -= 1
                                counted_ids[track_id] = 'out'
                                print(f">>> [IA] PESSOA #{track_id} SAIU (-1)! Total a bordo: {a_bordo}")

                    track_history[track_id] = cx

        # Barra de Telemetria Inferior
        cv2.rectangle(frame, (0, h - 35), (w, h), (15, 23, 42), -1)
        hud = f"Entradas: {total_in} | Saidas: {total_out} | A Bordo: {a_bordo} | FPS: {fps:.1f} | Rot: {rotation_deg}* (Tecle G)"
        cv2.putText(frame, hud, (8, h - 11), cv2.FONT_HERSHEY_SIMPLEX, 0.45, (255, 255, 255), 1)

        # Redimensiona para visualização confortável na tela do notebook
        display_frame = cv2.resize(frame, (w * 2, h * 2), interpolation=cv2.INTER_LINEAR)
        cv2.imshow("Monitor de Passageiros - IA YOLOv8 (ESP32-CAM)", display_frame)

        key = cv2.waitKey(1) & 0xFF
        if key == ord('q') or key == ord('Q') or key == 27:
            break
        elif key == ord('r') or key == ord('R'):
            total_in = 0
            total_out = 0
            a_bordo = 0
            counted_ids.clear()
            print("[INFO] Contadores zerados!")
        elif key == ord('g') or key == ord('G'):
            rotation_deg = (rotation_deg + 90) % 360
            print(f"[ORIENTACAO] Rotacao da camera alterada para: {rotation_deg} graus")

    cap.release()
    cv2.destroyAllWindows()
    print("\n[FIM] Monitoramento encerrado com sucesso.")

if __name__ == "__main__":
    main()
