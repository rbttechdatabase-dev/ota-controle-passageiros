# Como Esse Código Funciona? (Explicado Passo a Passo)

Imagine que a sua van tem um **mini-computador mágico** (o chip ESP32) trabalhando como um **porteiro eletrônico superinteligente**. Ele nunca dorme, nunca pisca os olhos e anota tudo o que acontece na porta da van centenas de vezes por segundo!

Este documento explica todos os segredos desse código de um jeito tão simples que até uma criança de 10 anos vai entender e achar incrível!

---

## 1. Conhecendo os Personagens da Nossa História

Para fazer a mágica acontecer, o nosso robô conta com 4 ajudantes principais:

```
          +------------------------------------------------+
          |            O CÉREBRO: ESP32-S3                 |
          |       (Pensa, faz contas e toma decisões)      |
          +---+----------------+----------------+----------+
              |                |                |
      (Feixes de Luz)    (Telinha Azul)   (Rádio Espacial)
              |                |                |
     [ 2x Sensores IR ]   [ Display OLED ]  [ Módulo 4G/GPS ]
         (Os Olhos)          (A Lousa)        (O Mapa Vivo)
```

1. **O Cérebro (ESP32-S3):** É o chefe de tudo. Ele executa as linhas de código, faz contas matemáticas e guarda na memória quantos passageiros estão dentro da van.
2. **Os Guardinhas da Porta (Sensores E18-D80NK):** São dois sensores com raios invisíveis (luz infravermelha) colocados na porta. O **Sensor 1** fica do lado de fora (no degrau) e o **Sensor 2** fica do lado de dentro (no corredor).
3. **A Lousinha Mágica (Display OLED):** Uma telinha brilhante que mostra para o motorista o número de pessoas a bordo em tamanho gigante.
4. **O Espião no Espaço (SIM7600SA - GPS):** Um módulo com antena que conversa com satélites voando a milhares de quilômetros de altura para saber a rua e a cidade onde a van está agora.

---

## 2. Como os Sensores Enxergam? (O Feixe Invisível)

Cada sensor E18-D80NK atira um feixe de luz que o olho humano não consegue ver:

```
SEM NINGUÉM NA PORTA:
   Sensor ---> (Luz vai embora no ar) . . . . . . . . . . . . . . . . . 
   Resultado: O fio fica com energia (Nível 1 / HIGH). LED traseiro APAGADO.

QUANDO UMA PESSOA PASSA:
   Sensor ---> (Luz bate na roupa) ===> (Luz rebate de volta pro sensor!)
   Resultado: O sensor aterra o fio para o chão (Nível 0 / LOW). LED ACENDE!
```

No código, quando o sensor lê `LOW` (zero volts), ele sabe: **"Opa! Tem alguém na frente do feixe!"**

---

## 3. O Segredo do "Anti-Tremores" (Debounce com `millis`)

Quando uma pessoa passa na porta, a camisa balança, a calça dobra e a borda do corpo pode fazer a luz do sensor piscar 10 vezes em uma fração de segundo. 

Se o computador fosse bobo, ele acharia que **10 pessoas passaram voando ao mesmo tempo**!

Para resolver isso, criamos a função `lerSensores()` com uma regra de ouro:
> *"Se a luz do sensor piscar por menos de 30 milissegundos (o tempo de um piscar de olhos), ignore! Só acredite que é uma pessoa de verdade se o feixe ficar bloqueado de forma firme e contínua."*

Isso se chama **Filtro de Debounce** e garante que o contador nunca fique louco.

---

## 4. A Dança dos Passos: Como Ele Sabe se Entrou ou Saiu?

Esta é a parte mais inteligente do programa: a **Máquina de Estados Bidirecional**.

Imagine que colocamos duas linhas desenhadas no chão da porta da van:
* **Linha 1 (Sensor 1):** Fica virada para a calçada/degrau.
* **Linha 2 (Sensor 2):** Fica virada para dentro da van.

### Caso 1: Uma Pessoa ENTRANDO na Van (+1)

```
Passo A: A pessoa pisa na Linha 1. 
         -> O cérebro anota: "Alguém começou a ENTRAR!" (ESTADO_ENTRANDO_1)

Passo B: O corpo da pessoa cobre a Linha 1 e a Linha 2 ao mesmo tempo.
         -> O cérebro anota: "A pessoa está no meio da porta!" (ESTADO_ENTRANDO_AMBOS)

Passo C: A pessoa dá o passo para dentro. Desobstrui a Linha 1, mas ainda corta a Linha 2.
         -> O cérebro anota: "Quase lá dentro!" (ESTADO_ENTRANDO_2)

Passo D: A pessoa entra totalmente no corredor e libera a Linha 2.
         -> O cérebro comemora: "ENTRADA CONFIRMADA! +1 PASSAGEIRO!"
```

### Caso 2: Uma Pessoa SAINDO da Van (-1)
Acontece a exata mesma dança, só que de **trás para frente**:
1. Corta a **Linha 2** primeiro.
2. Cobre **ambas as linhas**.
3. Deixa a Linha 2 para trás e fica cortando só a **Linha 1**.
4. Sai para a calçada e libera a Linha 1 -> **"SAÍDA CONFIRMADA! -1 PASSAGEIRO!"**

### E se a pessoa desistir no meio do caminho?
Se alguém colocar o pé no degrau (cortou a Linha 1), mas desistir de entrar e puxar o pé de volta para a calçada, o código percebe que a Linha 2 nunca foi tocada! Ele simplesmente cancela a contagem e volta a ficar quieto. **Zero passageiros falsos!**

### E se alguém travar na porta conversando?
Se a pessoa parar no meio dos sensores por mais de 3 segundos, o alarme de **Timeout** dispara (`TIMEOUT_PASSAGEM_MS = 3000`). O cérebro cancela aquela tentativa para não travar o sistema.

---

## 5. Por que NUNCA usamos `delay()`? (A Regra do Relógio de Pulso)

Em programas comuns de iniciante, as pessoas usam `delay(1000)` para esperar 1 segundo. Mas o `delay()` é como se o processador **fechasse os olhos e dormisse roncando**. Se alguém passar na porta enquanto o processador está dormindo no `delay()`, o passageiro entra e ninguém vê!

Por isso, o nosso código usa **`millis()`**:
* `millis()` é como um relógio de pulso que conta quantos milissegundos se passaram desde que a van foi ligada.
* O robô nunca para: ele olha os sensores, dá uma espiadinha rápida no relógio, desenha na tela e continua acordado, centenas de vezes por segundo sem nunca piscar!

---

## 6. O Espião no Espaço: Como o GPS Funciona?

O módulo **SIM7600SA** é como um rádio de comunicação avançado conectado ao ESP32 por dois fios de conversa:
* **Fio 18 (TX):** A boca do ESP32 falando com o ouvido do rádio.
* **Fio 17 (RX):** O ouvido do ESP32 escutando a resposta do rádio.
* **Fio 8 (PWRKEY):** O dedinho que aperta o botão de "Ligar" do rádio por 1,5 segundos.

### Como o GPS descobre onde estamos:
1. No início, o ESP32 manda uma ordem: `"AT+CGPS=1,1"` (*"Rádio, ligue as antenas de satélite!"*).
2. A cada 1,5 segundos, sem atrapalhar a porta, o ESP32 pergunta: `"AT+CGPSINFO"` (*"Onde estamos agora?"*).
3. O rádio responde uma sopa de letrinhas e números:
   `+CGPSINFO: 2332.1234,S,04638.5678,W,091026,150530.0...`
4. A função `converterParaGrausDecimais()` faz uma conta matemática de divisão e transforma aquilo em coordenadas limpas:
   * **Latitude:** `-23.535390`
   * **Longitude:** `-46.642790`
5. E monta o link direto do Google Maps:
   `https://maps.google.com/?q=-23.535390,-46.642790`

Quando um passageiro entra ou sai, o terminal imprime na hora o link exato de onde a porta abriu!

---

## 7. A Lousinha Mágica (O Display OLED 128x64)

O display tem 128 pontinhos luminosos de largura por 64 pontinhos de altura. Ele foi organizado como um prédio de 3 andares:

```
+-------------------------------------------------------------+
| GPS: FIX                       S1:[■] S2:[ ]                | <-- 1º Andar (Topo)
|-------------------------------------------------------------|
|  A BORDO:                                                   |
|                        12                                   | <-- 2º Andar (Destaque)
|-------------------------------------------------------------|
|  ENT: 15        SAI: 3                                      | <-- 3º Andar (Base)
|  LAT:-23.53 LON:-46.64                                      |
+-------------------------------------------------------------+
```

1. **Andar de Cima:** Mostra se o GPS encontrou os satélites (`GPS: FIX` ou `GPS: BUSCA`) e mostra dois quadradinhos (`S1` e `S2`). Se você colocar a mão na frente do sensor 1, a caixinha `S1` fica toda branca na hora!
2. **Andar do Meio:** É o mais importante para o motorista! O número de passageiros sentados dentro do veículo fica desenhado em **tamanho gigante (Tamanho 3)** para ser visto de longe sem esforço.
3. **Andar de Baixo:** Mostra a soma de quantas pessoas já entraram no dia todo, quantas já saíram e as coordenadas da van.

---

## 8. A Rotina Infinita: O que acontece dentro do `loop()`?

Quando a placa é ligada, o código roda o `setup()` uma única vez para preparar tudo. Depois, ele entra no `loop()`, que é um carrossel sem fim que roda centenas de vezes por segundo:

```text
       ┌───> [ 1. lerSensores() ]        -> "Tem alguém na frente dos feixes agora?"
       │
       ├───> [ 2. processarPassagem() ]  -> "Alguém completou um passo de entrada ou saída?"
       │
       ├───> [ 3. atualizarGPS() ]       -> "Os satélites mandaram novas coordenadas?"
       │
       ├───> [ 4. atualizarTelaOLED() ]  -> "Desenhe os novos números no visor OLED!"
       │
       └───> [ 5. checarComandosSerial()] -> "O operador apertou 'R' ou 'G' no teclado?"
         │
         └──────── Repete tudo de novo em fração de milissegundo! ────────┘
```

---

## Resumo em Uma Frase
**Este código transforma o ESP32 em um fiscal eletrônico de van que enxerga com luz invisível, nunca perde uma contagem mesmo se a pessoa vacilar no degrau, mostra tudo numa telinha bonita e avisa ao mundo no Google Maps o ponto exato onde cada passageiro subiu!**
